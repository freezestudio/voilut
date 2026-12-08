/// @file detail_cache_test.cxx
/// @brief 细节区域 LRU 缓存策略测试（无 GPU / ImGui 依赖）。

#include "detail_cache.h"

#include <array>
#include <cstdint>
#include <cstdio>

namespace
{
    int g_failures = 0;

    void check(bool ok, const char *what)
    {
        std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what);
        if (!ok)
        {
            ++g_failures;
        }
    }

    voilut::Rect rect(double x, double y, double width, double height)
    {
        return {.x = x, .y = y, .width = width, .height = height};
    }
} // namespace

int main()
{
    voilut::app::DetailCache cache;

    std::printf("1) 空缓存与层选择\n");
    check(cache.pick_layer() == 0, "空缓存优先第 0 层");
    check(!cache.covers(0.0, 0.0, 10.0, 10.0, 0), "空缓存不覆盖任何区域");

    std::printf("2) 存满 4 层后的 LRU\n");
    for (int32_t layer = 0; layer < 4; ++layer)
    {
        cache.store(layer, rect(layer * 100.0, 0.0, 100.0, 100.0), 0,
                    static_cast<uint64_t>(layer + 1));
    }
    check(cache.pick_layer() == 0, "无空闲层时选最久未用（layer 0）");
    cache.touch_covering(0.0, 0.0, 50.0, 50.0, 0, 11);
    check(cache.pick_layer() == 1, "touch layer 0 后最久未用变成 layer 1");

    std::printf("3) 覆盖判断（帧 / 边界）\n");
    // 覆盖当前区域（含 0.5 容差）。
    check(cache.covers(20.0, 20.0, 80.0, 80.0, 0), "同帧内部区域被覆盖");
    check(cache.covers(0.0, 0.0, 100.0, 100.0, 0), "同帧完整区域被覆盖");
    check(!cache.covers(90.0, 90.0, 110.0, 110.0, 0), "超出边界不覆盖");
    check(!cache.covers(20.0, 20.0, 80.0, 80.0, 9), "不同帧不覆盖");
    check(!cache.covers(-10.0, 0.0, 50.0, 50.0, 0), "左侧越界不覆盖");

    std::printf("4) 按帧收集有效层\n");
    std::array<voilut::app::DetailCacheEntry, voilut::app::DetailCache::kCapacity> collected{};
    check(cache.collect(0, collected) == 4, "frame 0 收集到 4 层");
    check(collected[0].layer == 0 && collected[0].frame == 0, "收集内容正确");
    cache.store(3, rect(300.0, 0.0, 100.0, 100.0), 1, 20);
    check(cache.collect(0, collected) == 3, "frame 0 过滤掉 frame 1");
    check(cache.collect(1, collected) == 1, "frame 1 只收集到 1 层");

    std::printf("5) 清空\n");
    cache.clear();
    check(cache.pick_layer() == 0, "清空后重新从第 0 层开始");
    check(!cache.covers(0.0, 0.0, 100.0, 100.0, 0), "清空后无覆盖");
    check(cache.collect(0, collected) == 0, "清空后收集为空");

    std::printf("6) 请求规划（区域尺寸不一定是 2048²）\n");
    const auto planned = voilut::app::plan_detail_request(cache, 20000, 2000, 4000.0, 600.0,
                                                          5280.0, 1320.0, 0);
    check(planned.has_value(), "大图可见区域生成请求");
    check(planned.has_value() && planned->width == 1600.0 && planned->height == 900.0,
          "1280×720 可见区域按 1.25 预取为 1600×900（不是层尺寸 2048）");
    const auto small = voilut::app::plan_detail_request(cache, 200, 100, 0.0, 0.0, 200.0,
                                                        100.0, 0);
    check(small.has_value() && small->width == 200.0 && small->height == 100.0,
          "小图请求被裁剪到图像尺寸");

    std::printf("7) 大视口分块覆盖\n");
    cache.clear();
    const auto tile1 = voilut::app::plan_detail_tile_request(cache, 3840, 2160, 0.0, 0.0,
                                                             3840.0, 2160.0, 0);
    check(tile1.has_value() && tile1->x == 0.0 && tile1->y == 0.0 &&
              tile1->width == 2048.0 && tile1->height == 2048.0,
          "4K 视口第一块 2048²");
    cache.store(0, *tile1, 0, 100);
    const auto tile2 = voilut::app::plan_detail_tile_request(cache, 3840, 2160, 0.0, 0.0,
                                                             3840.0, 2160.0, 0);
    check(tile2.has_value() && tile2->x == 2048.0 && tile2->y == 0.0 &&
              tile2->width == 1792.0,
          "第二块按网格对齐并裁剪到 3840");
    cache.store(1, *tile2, 0, 101);
    const auto tile3 = voilut::app::plan_detail_tile_request(cache, 3840, 2160, 0.0, 0.0,
                                                             3840.0, 2160.0, 0);
    check(tile3.has_value() && tile3->x == 0.0 && tile3->y == 2048.0 &&
              tile3->height == 112.0,
          "第三块覆盖底部 112 行");
    cache.store(2, *tile3, 0, 102);
    const auto tile4 = voilut::app::plan_detail_tile_request(cache, 3840, 2160, 0.0, 0.0,
                                                             3840.0, 2160.0, 0);
    check(tile4.has_value() && tile4->x == 2048.0 && tile4->y == 2048.0,
          "第四块补齐右下角");
    cache.store(3, *tile4, 0, 103);
    check(!voilut::app::plan_detail_tile_request(cache, 3840, 2160, 0.0, 0.0, 3840.0,
                                                 2160.0, 0)
               .has_value(),
          "四块覆盖 3840×2160 后不再请求");

    std::printf("8) 8K 视口批量瓦片（4096²）\n");
    cache.clear();
    const auto batch = voilut::app::plan_detail_tiles(cache, 8192, 8192, 0.0, 0.0, 8192.0,
                                                      8192.0, 0, 4, 4096);
    check(batch.size() == 4, "8K 视口规划 4 块 4096² 瓦片");
    check(batch.size() == 4 && batch[0].x == 0.0 && batch[0].y == 0.0 &&
              batch[0].width == 4096.0 && batch[0].height == 4096.0,
          "第一块 4096²");
    check(batch.size() == 4 && batch[3].x == 4096.0 && batch[3].y == 4096.0,
          "第四块位于右下角");
    for (int32_t layer = 0; layer < 4; ++layer)
    {
        cache.store(layer, batch[static_cast<size_t>(layer)], 0,
                    static_cast<uint64_t>(200 + layer));
    }
    check(voilut::app::plan_detail_tiles(cache, 8192, 8192, 0.0, 0.0, 8192.0, 8192.0, 0, 4,
                                         4096)
              .empty(),
          "四块覆盖 8K 视口后不再请求");
    const auto limited = voilut::app::plan_detail_tiles(cache, 8192, 8192, 0.0, 0.0, 8192.0,
                                                        8192.0, 1, 2, 4096);
    check(limited.size() == 2, "max_tiles 限制批量数量");

    std::printf("9) 细节像素下标（探针 1:1）\n");
    const auto detail_rect = rect(100.0, 50.0, 4.0, 3.0);
    const auto inside = voilut::app::detail_pixel_index(detail_rect, 100.5, 52.9, 12);
    check(inside.has_value() && *inside == 8, "区域内小数坐标 → 行优先下标");
    check(!voilut::app::detail_pixel_index(detail_rect, 99.9, 50.0, 12).has_value(),
          "左侧越界返回 nullopt");
    check(!voilut::app::detail_pixel_index(detail_rect, 104.0, 50.0, 12).has_value(),
          "右边界（x == x+w）返回 nullopt");
    check(!voilut::app::detail_pixel_index(detail_rect, 100.0, 52.0, 7).has_value(),
          "CPU 像素不足时返回 nullopt");

    std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败", g_failures);
    return g_failures == 0 ? 0 : 1;
}
