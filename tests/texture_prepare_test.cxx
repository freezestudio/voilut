/// @file texture_prepare_test.cxx
/// @brief 纹理预处理：降采样 / 8 位收窄 / mipmap 链 / 预览数据。

#include "texture_prepare.h"

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace voilut;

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

int main()
{
    std::printf("1) U16 全分辨率 mipmap\n");
    std::vector<uint16_t> u16(16);
    for (uint16_t i = 0; i < u16.size(); ++i)
    {
        u16[i] = i;
    }
    auto p16 = prepare_texture_u16(4, 4, u16, std::nullopt, 16, 4);
    check(p16.has_value(), "U16 预处理成功");
    if (p16)
    {
        check(p16->type == TextureDataType::U16, "类型 U16");
        check(p16->width == 4 && p16->height == 4, "基底层 4x4");
        check(p16->preview_scale == 1, "原始分辨率");
        check(p16->levels.size() == 3, "mipmap 3 层（4→2→1）");
        check(p16->levels[0].size() == 4u * 4u * 2u, "第 0 层字节数");
        check(p16->levels[1].size() == 2u * 2u * 2u, "第 1 层字节数");
        check(p16->levels[2].size() == 1u * 1u * 2u, "第 2 层字节数");
        check(p16->level_width(1) == 2 && p16->level_height(1) == 2, "层级尺寸推导");
        check(p16->bytes_per_pixel() == 2, "U16 每像素 2 字节");
    }

    std::printf("2) 超过上限自动降采样\n");
    std::vector<uint16_t> large(64, 100);
    auto reduced = prepare_texture_u16(8, 8, large, std::nullopt, 16, 4);
    check(reduced.has_value(), "降采样预处理成功");
    if (reduced)
    {
        check(reduced->width == 4 && reduced->height == 4, "降采样到 4x4");
        check(reduced->preview_scale == 2, "预览倍数 2");
        check(reduced->levels.size() == 3, "降采样后仍有完整 mipmap");
        check(reduced->levels[0].size() == 4u * 4u * 2u, "降采样基底层字节数");
    }

    std::printf("3) 8 位收窄\n");
    const std::vector<uint16_t> u16_values = {0, 255, 300, 1000};
    auto u8 = prepare_texture_u16(2, 2, u16_values, std::nullopt, 8, 4);
    check(u8.has_value(), "U8 预处理成功");
    if (u8)
    {
        check(u8->type == TextureDataType::U8, "类型 U8");
        check(u8->levels.size() == 2, "2x2 的 mipmap 2 层");
        check(u8->levels[0].size() == 4, "U8 第 0 层 4 字节");
        check(u8->levels[0][0] == 0 && u8->levels[0][1] == 255 && u8->levels[0][2] == 255 &&
                  u8->levels[0][3] == 255,
              "超过 255 的值被钳制");
        check(u8->bytes_per_pixel() == 1, "U8 每像素 1 字节");
    }

    std::printf("4) 浮点 mipmap\n");
    const std::vector<float> f32 = {1.0f, 2.0f, 3.0f, 4.0f};
    auto pf = prepare_texture_f32(2, 2, f32, std::nullopt, 4);
    check(pf.has_value(), "F32 预处理成功");
    if (pf)
    {
        check(pf->type == TextureDataType::F32, "类型 F32");
        check(pf->levels.size() == 2, "F32 mipmap 2 层");
        check(pf->levels[0].size() == 4u * sizeof(float), "F32 第 0 层字节数");
        check(pf->bytes_per_pixel() == 4, "F32 每像素 4 字节");
    }

    std::printf("5) 预览数据路径与 DecodedImage\n");
    auto preview = prepare_texture_u16(8, 8, large, std::pair<uint32_t, uint32_t>{4, 4}, 16, 8);
    check(preview.has_value(), "预览数据预处理成功");
    if (preview)
    {
        check(preview->width == 4 && preview->height == 4 && preview->preview_scale == 2,
              "预览尺寸与倍数正确");
    }

    DecodedImage image;
    image.meta.width = 2;
    image.meta.height = 2;
    image.meta.frame_count = 2;
    image.meta.bits_per_sample = 16;
    image.stored_frame = 1;
    image.pixels = {10, 11, 12, 13};
    auto from_image = prepare_decoded_image(image, 1, 4);
    check(from_image.has_value(), "prepare_decoded_image 成功");
    if (from_image)
    {
        check(from_image->width == 2 && from_image->height == 2, "DecodedImage 尺寸正确");
        check(from_image->levels[0].size() == 2u * 2u * 2u, "DecodedImage 像素字节数");
    }

    std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败", g_failures);
    return g_failures == 0 ? 0 : 1;
}
