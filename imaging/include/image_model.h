/// @file image_model.h
/// @brief 8 / 16 位灰度图像的数据模型与统计（窗宽窗位）。
/// @details 统计走 65536 桶直方图（一次遍历同时得到 min/max 与 p1/p99）。

#pragma once

#include <algorithm> // std::clamp
#include <array>     // std::array
#include <cmath>     // std::exp
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace voilut
{
    /// @brief 图像元数据与统计信息。
    struct ImageMeta
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t bits_per_sample = 0;
        uint32_t samples_per_pixel = 1;
        uint32_t frame_count = 1;   ///< 帧数（多页 TIFF / 多帧 DICOM）。
        bool is_float = false;      ///< 像素是否为 32 位浮点（影响窗宽下限与显示格式）。
        double min_value = 0.0;
        double max_value = 0.0;
        double p1 = 0.0;
        double p99 = 0.0;
        double value_range = 0.0;
    };

    /// @brief 窗宽窗位设置。
    struct WindowSetting
    {
        double level = 0.0;
        double width = 1.0;
    };

    /// @brief 图像坐标系的矩形（ROI）。
    struct Rect
    {
        double x = 0.0;
        double y = 0.0;
        double width = 0.0;
        double height = 0.0;
    };

    /// @brief 需要从统计 / 直方图 / ROI 中排除的像素值区间（如 DICOM 填充值）。
    /// @details 闭区间；`enabled == false` 时不排除任何值。
    struct ValueExclusion
    {
        bool enabled = false;
        double low = 0.0;
        double high = 0.0;

        /// @brief 判断某个值是否应被排除。
        [[nodiscard]] bool contains(double value) const noexcept
        {
            return enabled && value >= low && value <= high;
        }
    };

    /// @brief 存储域 ↔ 模态值（如 CT 的 HU）换算。
    /// @details 存储域是内部 uint16 像素：无符号原样，有符号加 `storage_offset`（32768）。
    ///          模态值 = `(storage - storage_offset) * slope + intercept`。
    struct ValueScale
    {
        double slope = 1.0;          ///< RescaleSlope（默认 1）。
        double intercept = 0.0;      ///< RescaleIntercept（默认 0）。
        double storage_offset = 0.0; ///< 有符号像素的内部偏移（32768 或 0）。
        bool is_float = false;       ///< 浮点图像直接使用存储值。

        /// @brief 存储值 → 模态值。
        [[nodiscard]] double to_modality(double storage) const noexcept
        {
            return is_float ? storage : (storage - storage_offset) * slope + intercept;
        }

        /// @brief 模态值 → 存储值。
        [[nodiscard]] double to_storage(double modality) const noexcept
        {
            if (is_float)
            {
                return modality;
            }
            const double safe_slope = slope != 0.0 ? slope : 1.0;
            return (modality - intercept) / safe_slope + storage_offset;
        }

        /// @brief 窗宽（存储域）→ 模态域窗宽（按 |slope| 缩放）。
        [[nodiscard]] double width_to_modality(double storage_width) const noexcept
        {
            return is_float ? storage_width : storage_width * std::abs(slope);
        }

        /// @brief 模态域窗宽 → 存储域窗宽。
        [[nodiscard]] double width_to_storage(double modality_width) const noexcept
        {
            if (is_float)
            {
                return modality_width;
            }
            const double safe_slope = std::max(std::abs(slope), 1e-12);
            return modality_width / safe_slope;
        }

        /// @brief 负 RescaleSlope 是否需要反转显示灰度。
        /// @details 显示管线在存储域工作：slope < 0 时模态值随存储值递减，
        ///          存储域的正向映射与模态域方向相反，因此显示时必须再反色一次。
        [[nodiscard]] bool flips_display() const noexcept
        {
            return !is_float && slope < 0.0;
        }
    };

    /// @brief 整数图像存储域的可表示跨度上限（按位深取 `2^bits - 1`）。
    /// @param bits_per_sample 有效位深（TIFF BitsPerSample / DICOM BitsStored）。
    /// @return 位深 8 / 12 / 16 分别返回 255 / 4095 / 65535。
    /// @note 缺省或超出 1..16 的位深按 16 位处理，避免窗口范围被错误压缩。
    [[nodiscard]] double max_stored_value(uint32_t bits_per_sample) noexcept;

    /// @brief 整数图像自动窗 / ROI 窗的最小窗宽（随位深缩放）。
    /// @param bits_per_sample 有效位深。
    /// @return 16 位为 100（沿用原经验下限），12 位约 6，8 位为 1。
    [[nodiscard]] double min_auto_width(uint32_t bits_per_sample) noexcept;

    /// @brief 像素存储值是否可安全收窄到 8 位（可用 `R8Uint` 纹理）。
    /// @param meta 图像元数据（位深 / 是否为浮点）。
    /// @param scale 存储域换算（有符号像素带 32768 偏移，不能用 8 位纹理）。
    [[nodiscard]] bool fits_uint8_storage(const ImageMeta &meta,
                                          const ValueScale &scale) noexcept;

    /// @brief 像素值 → 显示灰度系数的映射公式。
    /// @details 只影响「窗 → 灰度」的映射，不影响自动窗 / ROI 窗的计算。
    /// @note C++ 侧 `display_ratio` 与 `shaders/image.wgsl` 必须同时支持全部模式。
    enum class VoiMode
    {
        Simplified, ///< 本项目简化公式：`(v - (L - W/2)) / W`（默认，整数域更直观）。
        Dicom,      ///< DICOM PS3.3 C.11.2.1.2.1 线性公式：下界 `L-0.5-(W-1)/2`，分母 `W-1`。
        Sigmoid,    ///< DICOM SIGMOID：`1 / (1 + exp(-4 * (v - L) / W))`。
    };

    /// @brief 解码完成的图像。
    struct DecodedImage
    {
        /// @brief 像素数据类型。
        enum class PixelType
        {
            UInt16,  ///< 16 位无符号整数（常见医学影像）。
            Float32, ///< 32 位浮点（显微 / 科学相机）。
        };

        std::string name;                              ///< 文件名 / 数据源名。
        ImageMeta meta;                                ///< 元数据与统计（首帧）。
        PixelType pixel_type = PixelType::UInt16;      ///< 像素类型。
        /// 预览纹理的宽高；0 表示与 `meta.width/height` 相同（普通全量解码）。
        /// 虚拟切片路径会把原图降采样成预览：`meta` 保留原图尺寸，
        /// `pixels` / `float_pixels` 的长度按 `preview_width * preview_height` 计算。
        uint32_t preview_width = 0;
        uint32_t preview_height = 0;
        /// 已存储像素的起始帧号；预览路径只保存当前帧时指向该帧（全量解码为 0）。
        uint32_t stored_frame = 0;
        /// 16 位像素（行优先，连续存所有帧）：第 f 帧从 `f * texture_width * texture_height` 开始。
        std::vector<uint16_t> pixels;
        /// 32 位浮点像素（`pixel_type == Float32` 时使用，同样连续存所有帧）。
        std::vector<float> float_pixels;
        std::optional<WindowSetting> default_window;   ///< 文件自带的默认窗（DICOM）。
        /// DICOM 提供的多组 WindowCenter/WindowWidth（按 DICOM 顺序，已换算到像素域）。
        std::vector<WindowSetting> window_presets;
        /// 需要从统计 / 直方图 / ROI 中排除的像素值（DICOM PixelPaddingValue）。
        ValueExclusion padding;
        /// 存储域 ↔ 模态值换算（DICOM Rescale Slope/Intercept）。
        ValueScale scale;
        /// 模态值单位（DICOM RescaleType，如 "HU"；无则为空）。
        std::string modality_unit;
        bool initial_invert = false;                   ///< 初始是否反色（MONOCHROME1）。
        VoiMode default_voi = VoiMode::Simplified;    ///< 文件声明的 VOI 映射（DICOM）。
        /// 文件包含 VOI LUT / Modality LUT Sequence（当前未应用，UI 会提示）。
        bool has_voi_lut = false;
        /// 文件包含 Enhanced Multi-frame 的 PerFrameFunctionalGroupsSequence。
        bool has_per_frame_groups = false;

        /// @brief 预览纹理宽（普通图像等于原图宽）。
        [[nodiscard]] uint32_t texture_width() const noexcept
        {
            return preview_width != 0 ? preview_width : meta.width;
        }

        /// @brief 预览纹理高（普通图像等于原图高）。
        [[nodiscard]] uint32_t texture_height() const noexcept
        {
            return preview_height != 0 ? preview_height : meta.height;
        }

        /// @brief 取指定帧的 16 位像素视图（越界返回空 span）。
        /// @param index 帧序号（0-based）。
        [[nodiscard]] std::span<const uint16_t> frame_pixels(uint32_t index) const noexcept
        {
            if (pixel_type != PixelType::UInt16 || index >= meta.frame_count ||
                index < stored_frame || texture_width() == 0 || texture_height() == 0)
            {
                return {};
            }
            const size_t count = static_cast<size_t>(texture_width()) * texture_height();
            const size_t relative = index - stored_frame;
            if (pixels.size() < count * (relative + 1))
            {
                return {};
            }
            return {pixels.data() + count * relative, count};
        }

        /// @brief 取指定帧的浮点像素视图（越界返回空 span）。
        /// @param index 帧序号（0-based）。
        [[nodiscard]] std::span<const float> frame_floats(uint32_t index) const noexcept
        {
            if (pixel_type != PixelType::Float32 || index >= meta.frame_count ||
                index < stored_frame || meta.width == 0 || meta.height == 0)
            {
                return {};
            }
            const size_t count = static_cast<size_t>(texture_width()) * texture_height();
            const size_t relative = index - stored_frame;
            if (float_pixels.size() < count * (relative + 1))
            {
                return {};
            }
            return {float_pixels.data() + count * relative, count};
        }
    };

    /// @brief 像素统计结果。
    struct ImageStats
    {
        double min_value = 0.0;
        double max_value = 0.0;
        double p1 = 0.0;
        double p99 = 0.0;
        double value_range = 0.0;
    };

    /// @brief 统计 min/max 与 1% / 99% 分位数（直方图实现）。
    /// @param pixels 16 位像素。
    /// @param exclusion 要排除的值区间（如填充值）。
    /// @return 统计结果；空输入或全部被排除时返回全 0。
    [[nodiscard]] ImageStats compute_stats(std::span<const uint16_t> pixels,
                                           ValueExclusion exclusion = {});

    /// @brief 统计浮点像素的 min/max 与 p1/p99（量化为 65536 桶后取分位数）。
    /// @param pixels 浮点像素。
    /// @return 统计结果；空输入返回全 0。
    [[nodiscard]] ImageStats compute_stats_float(std::span<const float> pixels);

    /// @brief 依据 p1/p99 计算默认窗（窄窗拉伸对比度）。
    /// @param meta 含 p1/p99 的元数据。
    /// @return 默认窗设置。
    [[nodiscard]] WindowSetting auto_window(const ImageMeta &meta) noexcept;

    /// @brief 计算 ROI 内的 p1/p99 自动窗（步进采样，样本上限 50 万）。
    /// @param pixels 16 位像素。
    /// @param width 图像宽。
    /// @param height 图像高。
    /// @param roi ROI（图像坐标，越界部分裁剪）。
    /// @param exclusion 要排除的值区间。
    /// @param bits_per_sample 有效位深（决定最小窗宽，见 `min_auto_width`）。
    /// @return ROI 无效（宽或高 < 4）时返回 `std::nullopt`。
    [[nodiscard]] std::optional<WindowSetting> window_for_roi(std::span<const uint16_t> pixels,
                                                              uint32_t width, uint32_t height,
                                                              const Rect &roi,
                                                              ValueExclusion exclusion = {},
                                                              uint32_t bits_per_sample = 16);

    /// @brief 计算 ROI 内的 p1/p99 自动窗（浮点像素）。
    /// @param pixels 浮点像素。
    /// @param width 图像宽。
    /// @param height 图像高。
    /// @param roi ROI（图像坐标，越界部分裁剪）。
    /// @return ROI 无效（宽或高 < 4）时返回 `std::nullopt`。
    [[nodiscard]] std::optional<WindowSetting> window_for_roi_float(
        std::span<const float> pixels, uint32_t width, uint32_t height, const Rect &roi);

    /// @brief 读取指定图像坐标的像素值。
    /// @param pixels 16 位像素。
    /// @param width 图像宽。
    /// @param height 图像高。
    /// @param x 图像坐标 x（可为小数，向下取整）。
    /// @param y 图像坐标 y（可为小数，向下取整）。
    /// @return 越界时返回 `std::nullopt`。
    [[nodiscard]] std::optional<uint16_t> pixel_at(std::span<const uint16_t> pixels, uint32_t width,
                                                   uint32_t height, double x, double y) noexcept;

    /// @brief 读取浮点图像在指定坐标的像素值。
    /// @param pixels 浮点像素。
    /// @param width 图像宽。
    /// @param height 图像高。
    /// @param x 图像坐标 x（可为小数，向下取整）。
    /// @param y 图像坐标 y（可为小数，向下取整）。
    /// @return 越界时返回 `std::nullopt`。
    [[nodiscard]] std::optional<float> pixel_at_float(std::span<const float> pixels, uint32_t width,
                                                      uint32_t height, double x,
                                                      double y) noexcept;

    // ========================================================
    // 调窗核心 API：直方图（可视化）、预设窗（相对值域）、
    // 拖动调窗（鼠标灵敏度换算），以及像素值 → 显示灰度换算
    // （与着色器映射一致，供探针读数使用）。
    // =========================================================

    /// @brief 显示用直方图的桶数。
    inline constexpr uint32_t kHistogramBins = 256;

    /// @brief 显示用直方图（把 16 位值域压缩到 256 桶）。
    struct Histogram
    {
        std::array<uint32_t, kHistogramBins> bins{}; ///< 各桶计数。
        double low = 0.0;                            ///< 第 0 桶左边界（像素值）。
        double high = 1.0;                           ///< 末桶右边界（像素值）。
        uint32_t peak = 0;                           ///< 最大桶计数（绘制时用于归一化）。
    };

    /// @brief 在 `[low, high]` 区间上统计 256 桶直方图。
    /// @param pixels 16 位像素。
    /// @param low 区间下界（像素值，通常取 `meta.min_value`）。
    /// @param high 区间上界（像素值，通常取 `meta.max_value`）。
    /// @param exclusion 要排除的值区间（不计入柱）。
    /// @return 直方图；区间非法或输入为空时返回全零。
    [[nodiscard]] Histogram compute_histogram(std::span<const uint16_t> pixels, double low,
                                              double high, ValueExclusion exclusion = {});

    /// @brief 在 `[low, high]` 区间上统计浮点图像的 256 桶直方图。
    /// @param pixels 浮点像素。
    /// @param low 区间下界。
    /// @param high 区间上界。
    /// @return 直方图；区间非法或输入为空时返回全零。
    [[nodiscard]] Histogram compute_histogram_float(std::span<const float> pixels, double low,
                                                    double high);

    /// @brief 预设窗：以图像值域的比例描述，跨设备 / 跨模态通用。
    struct WindowPreset
    {
        const char *name = "";     ///< 按钮显示名。
        double center_ratio = 0.5;  ///< 窗位在值域中的相对位置（0 = min，1 = max）。
        double width_ratio = 1.0;   ///< 窗宽相对整个值域的比例。
    };

    /// @brief 内置预设窗（只依赖图像统计，无需为每个模态单独配置）。
    inline constexpr std::array<WindowPreset, 6> kWindowPresets = {{
        {"全范围", 0.5, 1.0},
        {"宽窗 80%", 0.5, 0.8},
        {"中窗 50%", 0.5, 0.5},
        {"窄窗 20%", 0.5, 0.2},
        {"低值窗", 0.25, 0.3},
        {"高值窗", 0.75, 0.3},
    }};

    /// @brief 把预设换算成具体窗设置。
    /// @param meta 图像元数据（用 `min_value` / `value_range`）。
    /// @param preset 预设。
    /// @return 窗设置；`width` 最小为 1。
    [[nodiscard]] WindowSetting preset_window(const ImageMeta &meta,
                                              const WindowPreset &preset) noexcept;

    /// @brief 一次鼠标拖动换算出的新窗（水平调窗宽、垂直调窗位）。
    /// @param window 当前窗（原地更新，并为返回值）。
    /// @param dx 屏幕水平位移（像素，右为正）。
    /// @param dy 屏幕垂直位移（像素，下为正）。
    /// @param min_width 窗宽下限（整数图像为 1，浮点图像按值域比例）。
    /// @param max_width 窗宽上限。
    /// @return 更新后的窗。
    /// @note 窗宽按指数缩放（不同窗宽下的操作灵敏度一致）；窗位按当前窗宽的比例平移
    ///       （窄窗时步进更小，宽窗时步进更大）。
    [[nodiscard]] WindowSetting drag_window(WindowSetting &window, double dx, double dy,
                                            double min_width = 1.0,
                                            double max_width = 65535.0) noexcept;

    /// @brief 像素值 → 显示灰度系数（0..1）。
    /// @param value 像素值。
    /// @param window 窗设置。
    /// @param invert 是否反色。
    /// @param mode 映射公式（默认简化公式）。
    /// @return 映射后的灰度系数；超出窗范围时限制到 0 或 1。
    /// @note DICOM 模式下 `width == 1` 退化为阈值：`value > level - 0.5` 输出 1。
    [[nodiscard]] double display_ratio(double value, const WindowSetting &window,
                                       bool invert = false,
                                       VoiMode mode = VoiMode::Simplified) noexcept;
} // namespace voilut
