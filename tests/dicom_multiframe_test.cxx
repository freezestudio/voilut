/// @file dicom_multiframe_test.cxx
/// @brief 多帧 DICOM：全量解码、区域读取与按帧预览。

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
    if (argc < 2)
    {
        std::printf("用法: dicom_multiframe_test <fixture.dcm>\n");
        return 2;
    }
    const std::string path = argv[1];

    std::printf("1) 多帧全量解码\n");
    auto image = voilut::decode_dicom(path);
    check(image.has_value(), "decode_dicom 成功");
    if (!image)
    {
        std::printf("  错误: %s\n", image.error().c_str());
        return 1;
    }
    check(image->meta.width == 32 && image->meta.height == 32, "尺寸 32x32");
    check(image->meta.frame_count == 2, "frame_count = 2");
    const auto frame0 = image->frame_pixels(0);
    const auto frame1 = image->frame_pixels(1);
    check(frame0.size() == 32u * 32u && frame1.size() == 32u * 32u, "两帧像素数量正确");
    check(!frame0.empty() && frame0.front() == 1000, "第 0 帧首像素 1000");
    check(!frame1.empty() && frame1.front() == 2000, "第 1 帧首像素 2000");

    std::printf("2) 区域源按帧预览\n");
    auto source = voilut::open_dicom_region_source(path);
    check(source.has_value(), "打开 DICOM 区域源");
    if (!source)
    {
        std::printf("\n存在失败（失败 %d 项）\n", g_failures);
        return 1;
    }
    check((*source)->info().frame_count == 2, "区域源 frame_count = 2");

    // 小图路径：max_dimension 足够大，直接全量解码后取指定帧。
    auto preview0 = (*source)->preview_frame(64, 0);
    auto preview1 = (*source)->preview_frame(64, 1);
    check(preview0.has_value() && preview1.has_value(), "小图路径按帧预览成功");
    if (preview1)
    {
        check(preview1->stored_frame == 1 && preview1->meta.frame_count == 2,
              "预览记录 stored_frame 与总帧数");
        check(preview1->frame_pixels(0).empty() && !preview1->frame_pixels(1).empty(),
              "预览只保存当前帧");
        check(!preview1->pixels.empty() && preview1->pixels.front() == 2000,
              "第 1 帧预览首像素 2000");
    }

    // 流式路径：max_dimension 小于图像边长，按块读取后降采样。
    auto streamed = (*source)->preview_frame(16, 1);
    check(streamed.has_value(), "流式路径按帧预览成功");
    if (streamed)
    {
        check(streamed->preview_width == 16 && streamed->preview_height == 16,
              "流式预览尺寸 16x16");
        check(streamed->stored_frame == 1 && streamed->meta.frame_count == 2,
              "流式预览记录帧信息");
        // 16×16 预览把 2×2 源像素平均：第 1 帧 (0,0) 附近为 2000/2002，
        // 平均后为 2001。
        check(!streamed->pixels.empty() && streamed->pixels.front() == 2001,
              "流式预览第 1 帧首像素为 2×2 平均值");
    }

    auto region = (*source)->read_region(0, 0, 4, 4, 1);
    check(region.has_value() && !region->u16.empty() && region->u16.front() == 2000,
          "区域读取第 1 帧首像素 2000");

    auto out_of_range = (*source)->preview_frame(16, 2);
    check(!out_of_range.has_value(), "越界帧预览返回错误");

    std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败", g_failures);
    return g_failures == 0 ? 0 : 1;
}
