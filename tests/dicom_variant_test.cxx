/// @file dicom_variant_test.cxx
/// @brief DICOM 变体回归：HighBit 左对齐 / 大端显式 VR。
/// @details 用法：dicom_variant_test <fixture.dcm> <expected_bits> <expected_first>

#include "decode/dicom_decode.h"
#include "region_source.h"

#include <cstdio>
#include <string>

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
} // namespace

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        std::printf("用法: dicom_variant_test <fixture.dcm> <expected_bits> <expected_first>\n");
        return 2;
    }
    const std::string path = argv[1];
    const unsigned expected_bits = static_cast<unsigned>(std::stoul(argv[2]));
    const unsigned expected_first = static_cast<unsigned>(std::stoul(argv[3]));
    const int expected_voi = argc >= 5 ? std::stoi(argv[4]) : -1;
    const int expected_flags = argc >= 6 ? std::stoi(argv[5]) : -1;

    std::printf("1) 全量解码\n");
    auto image = voilut::decode_dicom(path);
    check(image.has_value(), "decode_dicom 成功");
    if (!image)
    {
        std::printf("  错误: %s\n", image.error().c_str());
        return 1;
    }
    check(image->meta.width == 32 && image->meta.height == 32, "尺寸 32x32");
    check(image->meta.frame_count == 1, "单帧");
    check(image->meta.bits_per_sample == expected_bits, "BitsStored 正确");
    if (expected_voi >= 0)
    {
        check(static_cast<int>(image->default_voi) == expected_voi,
              "VOI 映射与 VOILUTFunction 一致");
    }
    if (expected_flags >= 0)
    {
        check(image->has_voi_lut == ((expected_flags & 1) != 0), "VOI LUT 标记正确");
        check(image->has_per_frame_groups == ((expected_flags & 2) != 0),
              "每帧功能组标记正确");
    }
    const auto pixels = image->frame_pixels(0);
    check(!pixels.empty(), "像素数据非空");
    if (!pixels.empty())
    {
        std::printf("    first=%u last=%u min=%.0f max=%.0f\n", pixels.front(), pixels.back(),
                    image->meta.min_value, image->meta.max_value);
        check(pixels.front() == expected_first, "首像素已还原到实际值");
        check(pixels.back() == expected_first + 62, "末像素已还原到实际值");
        check(image->meta.min_value == static_cast<double>(expected_first) &&
                  image->meta.max_value == static_cast<double>(expected_first + 62),
              "统计值域基于还原后的像素");
    }

    std::printf("2) 区域读取与预览\n");
    auto source = voilut::open_dicom_region_source(path);
    check(source.has_value(), "打开区域源");
    if (!source)
    {
        std::printf("\n存在失败（失败 %d 项）\n", g_failures);
        return 1;
    }
    check((*source)->info().bits_per_sample == expected_bits, "区域源 BitsStored 正确");
    if (expected_voi >= 0)
    {
        check(static_cast<int>((*source)->info().default_voi) == expected_voi,
              "区域源 VOI 映射一致");
    }
    if (expected_flags >= 0)
    {
        check((*source)->info().has_voi_lut == ((expected_flags & 1) != 0),
              "区域源 VOI LUT 标记正确");
        check((*source)->info().has_per_frame_groups == ((expected_flags & 2) != 0),
              "区域源每帧功能组标记正确");
    }
    auto region = (*source)->read_region(0, 0, 8, 4, 0);
    check(region.has_value(), "read_region 成功");
    if (region && !region->u16.empty())
    {
        check(region->u16.front() == expected_first, "区域首像素已还原");
    }
    auto preview = (*source)->preview_frame(16, 0);
    check(preview.has_value(), "流式预览成功");
    if (preview && !preview->pixels.empty())
    {
        // 16x16 预览把 2×2 源像素平均；首像素附近为 v / v+2。
        check(preview->pixels.front() == expected_first + 1, "流式预览按还原后的像素平均");
    }
    auto full_preview = (*source)->preview_frame(64, 0);
    check(full_preview.has_value(), "小图预览成功");
    if (full_preview && !full_preview->pixels.empty())
    {
        check(full_preview->pixels.front() == expected_first, "小图预览首像素已还原");
        if (expected_voi >= 0)
        {
            check(static_cast<int>(full_preview->default_voi) == expected_voi,
                  "预览保留 VOI 映射");
        }
    }

    std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败", g_failures);
    return g_failures == 0 ? 0 : 1;
}
