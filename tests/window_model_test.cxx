/// @file window_model_test.cxx
/// @brief 纯计算单元测试：自动窗 / ROI 窗 / 拖动调窗 / 预设窗四条路径。
/// @details 不创建窗口、不初始化 Dawn，无 GPU 环境也能运行（CTest 目标 `window_model_test`）。
#include "image_model.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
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

    bool near(double a, double b, double eps = 1e-9) { return std::abs(a - b) <= eps; }
} // namespace

int main()
{
    constexpr uint32_t W = 256;
    constexpr uint32_t H = 256;
    std::vector<uint16_t> pixels(static_cast<size_t>(W) * H);
    for (uint32_t y = 0; y < H; ++y)
    {
        for (uint32_t x = 0; x < W; ++x)
        {
            // 左半低值区 [1000, 2000)，右半高值区 [30000, 40000)，叠加轻微纹理
            const uint32_t v = x < W / 2
                                   ? 1000u + x * 1000u / (W / 2) + (x * y) % 13u
                                   : 30000u + (x - W / 2) * 10000u / (W / 2) + (x * y) % 13u;
            pixels[static_cast<size_t>(y) * W + x] = static_cast<uint16_t>(v);
        }
    }

    const ImageStats stats = compute_stats(pixels);
    ImageMeta meta;
    meta.width = W;
    meta.height = H;
    meta.bits_per_sample = 16;
    meta.min_value = stats.min_value;
    meta.max_value = stats.max_value;
    meta.p1 = stats.p1;
    meta.p99 = stats.p99;
    meta.value_range = stats.value_range;

    std::printf("统计: min=%.0f max=%.0f p1=%.0f p99=%.0f\n", stats.min_value, stats.max_value,
                stats.p1, stats.p99);

    // ---------------- 1) 自动窗 ----------------
    std::printf("1) 自动窗\n");
    const WindowSetting auto_w = auto_window(meta);
    std::printf("     level=%.1f width=%.1f\n", auto_w.level, auto_w.width);
    check(auto_w.width >= 1.0, "窗宽 >= 1");
    check(auto_w.level > stats.min_value && auto_w.level < stats.max_value, "窗位落在值域内");
    check(near(auto_w.level, (stats.p1 + stats.p99) / 2.0, 1e-6), "窗位 = (p1+p99)/2");
    const double auto_lo = display_ratio(auto_w.level - auto_w.width / 2.0, auto_w);
    const double auto_hi = display_ratio(auto_w.level + auto_w.width / 2.0, auto_w);
    check(auto_lo < 0.02 && auto_hi > 0.98, "窗边界映射到 0 / 1");

    // ---------------- 2) ROI 窗 ----------------
    std::printf("2) ROI 窗\n");
    const Rect roi{static_cast<double>(W) / 2.0, 0.0, static_cast<double>(W) / 2.0,
                   static_cast<double>(H)};
    const auto roi_w = window_for_roi(pixels, W, H, roi);
    check(roi_w.has_value(), "右半 ROI 有效");
    if (roi_w)
    {
        std::printf("     level=%.1f width=%.1f\n", roi_w->level, roi_w->width);
        check(std::abs(roi_w->level - auto_w.level) > 1000.0, "ROI 窗与整图自动窗明显不同");
        check(roi_w->level > auto_w.level + 1000.0, "ROI 窗偏向高值区");
        check(window_for_roi(pixels, W, H, Rect{0, 0, 2, 2}).has_value() == false, "过小 ROI 返回 nullopt");
    }

    // ---------------- 3) 拖动调窗 ----------------
    std::printf("3) 拖动调窗\n");
    WindowSetting wider = auto_w;
    const WindowSetting wider_after = drag_window(wider, 40.0, 0.0);
    check(wider_after.width > auto_w.width, "右拖增大窗宽");
    WindowSetting narrower = auto_w;
    const WindowSetting narrower_after = drag_window(narrower, -40.0, 0.0);
    check(narrower_after.width < auto_w.width, "左拖减小窗宽");
    WindowSetting shifted = auto_w;
    const WindowSetting shifted_after = drag_window(shifted, 0.0, 30.0);
    check(shifted_after.level < auto_w.level, "下拖降低窗位（上拖变亮）");
    // 沿窗边界取探针值：窗变窄后同一像素必然落到窗外（映射被钳制）
    const double probe_value = auto_w.level - auto_w.width * 0.45;
    WindowSetting narrow_drag = auto_w;
    const WindowSetting narrow_drag_after = drag_window(narrow_drag, -200.0, 0.0);
    check(std::abs(display_ratio(probe_value, auto_w) -
                   display_ratio(probe_value, narrow_drag_after)) > 1e-3,
          "调窗改变同一像素的显示灰度");
    WindowSetting clamp_wide{32768.0, 65535.0};
    check(drag_window(clamp_wide, 100000.0, 0.0).width <= 65535.0, "窗宽上限 65535");
    WindowSetting clamp_narrow{32768.0, 1.0};
    check(drag_window(clamp_narrow, -100000.0, 0.0).width >= 1.0, "窗宽下限 1");

    // ---------------- 4) 预设窗 ----------------
    std::printf("4) 预设窗\n");
    WindowSetting previous = preset_window(meta, kWindowPresets[0]);
    check(previous.width >= 1.0, "预设窗宽 >= 1");
    bool descending = true;
    for (size_t i = 1; i < 4; ++i) // 全范围 / 宽 / 中 / 窄：窗宽应递减
    {
        const WindowSetting current = preset_window(meta, kWindowPresets[i]);
        std::printf("     %s: level=%.1f width=%.1f\n", kWindowPresets[i].name, current.level,
                    current.width);
        descending = descending && current.width < previous.width;
        previous = current;
    }
    check(descending, "全范围 → 宽 → 中 → 窄 窗宽递减");
    const WindowSetting low = preset_window(meta, kWindowPresets[4]);
    const WindowSetting high = preset_window(meta, kWindowPresets[5]);
    check(low.level < high.level, "低值窗窗位低于高值窗");
    const WindowSetting narrow = preset_window(meta, kWindowPresets[3]);
    check(std::abs(display_ratio(probe_value, auto_w) - display_ratio(probe_value, narrow)) > 1e-3,
          "预设窗改变同一像素的显示灰度");

    // ---------------- 5) VOI 映射公式（简化 / DICOM） ----------------
    std::printf("5) VOI 映射公式\n");
    const WindowSetting sample{100.0, 100.0};
    // 简化公式：下界 50，上界 150，中心 100。
    check(near(display_ratio(50.0, sample), 0.0), "简化：下界 → 0");
    check(near(display_ratio(100.0, sample), 0.5), "简化：中心 → 0.5");
    check(near(display_ratio(150.0, sample), 1.0), "简化：上界 → 1");
    // DICOM 精确公式：下界 50、上界 149、中心 99.5，分母 W-1。
    check(near(display_ratio(50.0, sample, false, VoiMode::Dicom), 0.0), "DICOM：下界 → 0");
    check(near(display_ratio(99.5, sample, false, VoiMode::Dicom), 0.5), "DICOM：中心 → 0.5");
    check(near(display_ratio(149.0, sample, false, VoiMode::Dicom), 1.0), "DICOM：上界 → 1");
    check(std::abs(display_ratio(149.0, sample) -
                   display_ratio(149.0, sample, false, VoiMode::Dicom)) > 1e-6,
          "两模式在边界附近结果不同");
    check(near(display_ratio(50.0, sample, true, VoiMode::Dicom), 1.0), "DICOM：反色生效");
    // W == 1：DICOM 退化为阈值。
    const WindowSetting unit_width{100.0, 1.0};
    check(near(display_ratio(99.5, unit_width, false, VoiMode::Dicom), 0.0),
          "DICOM：W=1 阈值以下 → 0");
    check(near(display_ratio(100.0, unit_width, false, VoiMode::Dicom), 1.0),
          "DICOM：W=1 阈值以上 → 1");
    // DICOM SIGMOID：中心 0.5，v = L + W/2 时 x=0.5 → 1/(1+exp(-2))。
    check(near(display_ratio(100.0, sample, false, VoiMode::Sigmoid), 0.5),
          "SIGMOID：中心 → 0.5");
    const double sigmoid_hi = display_ratio(150.0, sample, false, VoiMode::Sigmoid);
    check(near(sigmoid_hi, 1.0 / (1.0 + std::exp(-2.0)), 1e-9),
          "SIGMOID：L+W/2 的值正确");
    check(near(display_ratio(150.0, sample, true, VoiMode::Sigmoid),
               1.0 - sigmoid_hi, 1e-9),
          "SIGMOID：反色取补");
    check(display_ratio(151.0, sample, false, VoiMode::Sigmoid) >
              display_ratio(149.0, sample, false, VoiMode::Sigmoid),
          "SIGMOID：单调递增");

    // ---------------- 6) 浮点图像（统计 / 窗宽相对下限） ----------------
    std::printf("6) 浮点图像\n");
    const std::vector<float> floats = {0.0f, 0.5f, 1.0f, 1.5f, 2.0f};
    const ImageStats float_stats = compute_stats_float(floats);
    check(near(float_stats.min_value, 0.0) && near(float_stats.max_value, 2.0),
          "浮点 min/max 正确");
    check(float_stats.p1 >= 0.0 && float_stats.p99 <= 2.0, "浮点分位数在值域内");
    ImageMeta float_meta;
    float_meta.width = 5;
    float_meta.height = 1;
    float_meta.is_float = true;
    float_meta.min_value = float_stats.min_value;
    float_meta.max_value = float_stats.max_value;
    float_meta.p1 = float_stats.p1;
    float_meta.p99 = float_stats.p99;
    float_meta.value_range = float_stats.value_range;
    const WindowSetting float_auto = auto_window(float_meta);
    check(float_auto.width > 0.0 && float_auto.width <= 2.0, "浮点自动窗不被 100 下限扩大");
    const WindowSetting float_full = preset_window(float_meta, kWindowPresets[0]);
    check(near(float_full.width, 2.0), "浮点全范围预设宽度 = 值域");
    WindowSetting float_drag = float_auto;
    check(drag_window(float_drag, -1000.0, 0.0, 1e-3, 10.0).width >= 1e-3,
          "浮点拖动窗宽遵循自定义下限");
    check(pixel_at_float(floats, 5, 1, 2.2, 0.0).has_value() &&
              near(*pixel_at_float(floats, 5, 1, 2.2, 0.0), 1.0),
          "浮点探针取值正确");
    const Histogram float_hist = compute_histogram_float(floats, 0.0, 2.01);
    uint32_t float_sum = 0;
    for (const uint32_t count : float_hist.bins)
    {
        float_sum += count;
    }
    check(float_sum == floats.size(), "浮点直方图计数完整");

    // ---------------- 7) 填充值排除（DICOM PixelPaddingValue） ----------------
    std::printf("7) 填充值排除\n");
    std::vector<uint16_t> padded(16, 0); // 前 8 个为填充值 0
    for (size_t i = 8; i < padded.size(); ++i)
    {
        padded[i] = static_cast<uint16_t>(100 + i);
    }
    const ValueExclusion exclude_padding{.enabled = true, .low = 0.0, .high = 0.0};
    const ImageStats padded_stats = compute_stats(padded, exclude_padding);
    check(padded_stats.min_value == 108.0, "统计排除填充值后的最小值");
    check(padded_stats.max_value == 115.0, "统计排除填充值后的最大值");
    const Histogram padded_hist = compute_histogram(padded, 0.0, 200.0, exclude_padding);
    uint32_t padded_sum = 0;
    for (const uint32_t count : padded_hist.bins)
    {
        padded_sum += count;
    }
    check(padded_sum == 8, "直方图排除填充值");
    const auto padded_roi = window_for_roi(padded, 4, 4, Rect{0.0, 0.0, 4.0, 4.0},
                                           exclude_padding);
    check(padded_roi.has_value(), "ROI 窗在排除填充值后仍有效");
    check(padded_roi.has_value() && padded_roi->level >= 108.0, "ROI 窗不被填充值拉低");

    // ---------------- 8) 存储域 ↔ 模态值（DICOM Rescale） ----------------
    std::printf("8) 模态值换算\n");
    const ValueScale ct_scale{.slope = 1.0, .intercept = -1024.0, .storage_offset = 32768.0};
    check(near(ct_scale.to_modality(32768.0), -1024.0), "HU：存储偏移后得到 -1024");
    check(near(ct_scale.to_storage(40.0), 33832.0), "HU：40 → 33832（存储域）");
    check(near(ct_scale.width_to_modality(400.0), 400.0), "HU：窗宽换算（slope=1）");
    const ValueScale slope_scale{.slope = 0.5, .intercept = -100.0, .storage_offset = 0.0};
    check(near(slope_scale.to_modality(1000.0), 400.0), "slope=0.5：存储 1000 → 400");
    check(near(slope_scale.to_storage(400.0), 1000.0), "slope=0.5：400 → 1000");
    check(near(slope_scale.width_to_modality(200.0), 100.0), "slope=0.5：窗宽换算");
    check(near(slope_scale.width_to_storage(100.0), 200.0), "slope=0.5：窗宽反算");
    const ValueScale negative_scale{.slope = -2.0, .intercept = 0.0, .storage_offset = 0.0};
    check(near(negative_scale.to_modality(10.0), -20.0), "负 slope：模态值取反");
    check(near(negative_scale.width_to_modality(5.0), 10.0), "负 slope：窗宽用绝对值");
    check(negative_scale.flips_display(), "负 slope：显示需要反转灰度");
    check(!ct_scale.flips_display() && !slope_scale.flips_display(),
          "正 slope：显示不额外反转");

    // ---------------- 9) 位深（TIFF / DICOM 文件属性） ----------------
    std::printf("9) 位深\n");
    check(near(max_stored_value(8), 255.0) && near(max_stored_value(12), 4095.0) &&
              near(max_stored_value(16), 65535.0),
          "窗宽上限按位深：8 / 12 / 16 位");
    check(near(max_stored_value(0), 65535.0), "缺失位深按 16 位兜底");
    check(near(min_auto_width(8), 1.0), "8 位最小自动窗宽为 1");
    check(min_auto_width(16) > min_auto_width(8), "最小窗宽随位深增大");

    ImageMeta meta8;
    meta8.width = 64;
    meta8.height = 64;
    meta8.bits_per_sample = 8;
    meta8.min_value = 50;
    meta8.max_value = 50;
    meta8.p1 = 50;
    meta8.p99 = 50;
    meta8.value_range = 0.0;
    const WindowSetting auto8 = auto_window(meta8);
    check(near(auto8.width, 1.0), "8 位均匀图像自动窗宽不是 16 位的 100");

    const std::vector<uint16_t> pixels8(static_cast<size_t>(64) * 64, 50);
    const auto roi8 = window_for_roi(pixels8, 64, 64, Rect{0.0, 0.0, 64.0, 64.0}, {}, 8);
    check(roi8.has_value() && near(roi8->width, 1.0), "8 位 ROI 窗最小宽为 1");

    const ValueScale unsigned8;
    meta8.max_value = 200.0;
    check(fits_uint8_storage(meta8, unsigned8), "8 位无符号 → 可用 R8Uint");
    const ValueScale signed8{.storage_offset = 32768.0};
    check(!fits_uint8_storage(meta8, signed8), "有符号偏移 → 仍用 R16Uint");
    meta8.bits_per_sample = 12;
    check(!fits_uint8_storage(meta8, unsigned8), "12 位 → 仍用 R16Uint");

    // ---------------- 10) 直方图端点（值 == low/high） ----------------
    std::printf("10) 直方图端点\n");
    const std::vector<uint16_t> edges = {10, 20};
    const Histogram edge_hist = compute_histogram(edges, 10.0, 20.0);
    check(edge_hist.bins.front() == 1, "值 == low 落入第 0 桶");
    check(edge_hist.bins.back() == 1, "值 == high 落入末桶");
    check(edge_hist.peak == 1, "端点直方图 peak 正确");
    const std::vector<float> float_edges = {10.0f, 20.0f};
    const Histogram float_edge_hist = compute_histogram_float(float_edges, 10.0, 20.0);
    check(float_edge_hist.bins.front() == 1 && float_edge_hist.bins.back() == 1,
          "浮点直方图两端闭合");

    // ---------------- 11) 预览只保存当前帧（stored_frame 偏移） ----------------
    std::printf("11) 预览帧偏移\n");
    DecodedImage preview;
    preview.meta.width = 2;
    preview.meta.height = 2;
    preview.meta.frame_count = 3;
    preview.meta.bits_per_sample = 16;
    preview.stored_frame = 1;
    preview.pixels = {10, 11, 12, 13};
    check(preview.frame_pixels(0).empty(), "stored_frame 之前的帧不可用");
    check(preview.frame_pixels(1).size() == 4 && preview.frame_pixels(1).front() == 10,
          "stored_frame 对应的帧可读");
    check(preview.frame_pixels(2).empty(), "stored_frame 之后的帧不可用");
    DecodedImage float_preview;
    float_preview.meta.width = 2;
    float_preview.meta.height = 2;
    float_preview.meta.frame_count = 2;
    float_preview.meta.is_float = true;
    float_preview.pixel_type = DecodedImage::PixelType::Float32;
    float_preview.stored_frame = 1;
    float_preview.float_pixels = {1.5f, 2.5f, 3.5f, 4.5f};
    check(float_preview.frame_floats(1).size() == 4 &&
              near(float_preview.frame_floats(1).front(), 1.5),
          "浮点预览按 stored_frame 取帧");

    std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败", g_failures);
    return g_failures == 0 ? 0 : 1;
}
