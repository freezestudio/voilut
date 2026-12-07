/// @file dicom_decode_test.cxx
/// @brief DICOM 解码 / 区域读取回归（fixtures 由 make_test_dicom.py 现场生成）。

#include "decode/dicom_decode.h"
#include "image_model.h"
#include "region_source.h"

#include <cmath>
#include <cstdint>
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

    bool near(double a, double b, double eps = 1e-9) { return std::abs(a - b) <= eps; }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::printf("用法: dicom_decode_test <fixture.dcm>\n");
        return 2;
    }
    const std::string path = argv[1];

    std::printf("1) 全量解码\n");
    auto image = voilut::decode_dicom(path);
    check(image.has_value(), "decode_dicom 成功");
    if (!image)
    {
        std::printf("  错误: %s\n", image.error().c_str());
        return 1;
    }

    check(image->meta.width == 256 && image->meta.height == 256, "尺寸 256x256");
    check(image->meta.frame_count == 1, "单帧");
    check(image->meta.bits_per_sample == 16, "位深取自 BitsStored");
    check(image->pixel_type == voilut::DecodedImage::PixelType::UInt16, "16 位整数像素");
    check(image->default_window.has_value(), "包含 DICOM 默认窗");
    if (image->default_window)
    {
        // WindowCenter=40 / Width=400，Rescale intercept=-1024 → 存储域 level=1064。
        check(near(image->default_window->level, 1064.0), "窗位换算到存储域");
        check(near(image->default_window->width, 400.0), "窗宽换算到存储域");
    }
    check(near(image->scale.slope, 1.0) && near(image->scale.intercept, -1024.0),
          "Rescale 参数正确");
    check(image->modality_unit == "HU", "RescaleType = HU");
    const auto pixels = image->frame_pixels(0);
    check(pixels.size() == 256u * 256u, "像素数量正确");
    check(!pixels.empty() && pixels.front() == 1000 && pixels[255] == 1063,
          "像素渐变值正确");
    check(image->window_presets.size() == 1, "多组窗值解析为预设");

    std::printf("2) 区域源与区域读取\n");
    auto source = voilut::open_dicom_region_source(path);
    check(source.has_value(), "打开 DICOM 区域源");
    if (source)
    {
        check((*source)->info().width == 256 && (*source)->info().height == 256,
              "区域源尺寸正确");
        auto region = (*source)->read_region(10, 10, 32, 32, 0);
        check(region.has_value(), "read_region 成功");
        if (region)
        {
            check(region->width == 32 && region->height == 32, "区域尺寸正确");
            check(!region->u16.empty() && region->u16.front() == 1000 + (10 * 64) / 256,
                  "区域像素与全量解码一致");
        }
        auto preview = (*source)->preview(64);
        check(preview.has_value(), "预览生成成功");
        if (preview)
        {
            check(preview->texture_width() <= 64 && preview->texture_height() <= 64,
                  "预览尺寸受上限约束");
        }
    }

    std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败", g_failures);
    return g_failures == 0 ? 0 : 1;
}
