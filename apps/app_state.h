/// @file app_state.h
/// @brief Windower 的共享应用状态（UI / 输入 / 图像 I/O 共用）。

#pragma once

#include <chrono>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "detail_cache.h"
#include "image_model.h"
#include "orientation.h"
#include "region_source.h"
#include "texture_prepare.h"
#include "viewport.h"

struct GLFWwindow;

namespace voilut
{
    class Context;
    class ImageRenderer;
}

namespace voilut::app
{
    /// @brief 虚拟切片预览纹理的最大边长（有界内存）。
    inline constexpr uint32_t kVirtualPreviewDimension = 4096;

    /// @brief 已记录的 ROI（原图坐标，缩放 / 平移 / 旋转后仍有效）。
    struct RoiRecord
    {
        std::size_t id = 0;
        std::string image_name;
        std::string image_path;
        voilut::Rect rect;
        voilut::WindowSetting window;
        voilut::ValueScale scale;
        std::string modality_unit;
    };

    /// @brief 后台解码结果：预览图像 + 可选区域源（虚拟切片）。
    struct LoadedImage
    {
        voilut::DecodedImage image;
        std::shared_ptr<voilut::RegionSource> source;
        /// 首帧显示直方图（在解码线程算好，避免主线程再遍历整幅图）。
        voilut::Histogram histogram;
        /// 已完成的降采样 / mipmap 预处理（在解码线程生成）。
        voilut::PreparedTexture prepared;
    };

    /// @brief 后台帧预览结果：单帧图像 + 该帧显示直方图。
    struct FrameLoadResult
    {
        voilut::DecodedImage image;
        voilut::Histogram histogram;
        voilut::PreparedTexture prepared;
    };

    /// @brief 一批细节区域读取结果（大视口并行读取多块）。
    using DetailBatch = std::vector<std::expected<voilut::PixelRegion, std::string>>;

    /// @brief 全量解码切帧的后台预处理结果（不替换 DecodedImage）。
    struct PreparedFrameResult
    {
        voilut::PreparedTexture prepared;
        voilut::Histogram histogram;
        voilut::ImageStats stats;
    };

    /// @brief 应用整体状态（回调通过 GLFW 的 user pointer 获取它）。
    struct AppState
    {
        GLFWwindow *window = nullptr;         ///< GLFW 窗口。
        voilut::Context *context = nullptr;   ///< WebGPU 环境（不拥有）。
        voilut::ImageRenderer *renderer = nullptr; ///< 渲染管线（不拥有）。
        voilut::DecodedImage *image = nullptr;     ///< 已加载图像（不拥有）。

        std::string current_path;                  ///< 当前文件路径。
        voilut::WindowSetting window_setting{};    ///< 当前窗（核心状态）。
        voilut::Histogram histogram{};             ///< 当前图像的显示直方图。
        bool invert = false;                       ///< 是否反色。
        bool linear = false;                       ///< 是否双线性插值。
        voilut::Orientation orientation{};         ///< 显示方向。
        voilut::Viewport viewport{};               ///< 视口（缩放 / 平移）。

        double viewport_width = 0.0;  ///< 视口宽（像素）。
        double viewport_height = 0.0; ///< 视口高（像素）。

        // 滑块范围（由图像统计得到）。
        double level_min = 0.0;
        double level_max = 65535.0;
        double width_min = 1.0;
        double width_max = 65535.0;

        // 拖动调窗。
        bool wl_dragging = false;         ///< 是否正在拖动调窗。
        double wl_start_x = 0.0;          ///< 拖动起点（屏幕 x）。
        double wl_start_y = 0.0;          ///< 拖动起点（屏幕 y）。
        voilut::WindowSetting wl_base{};  ///< 拖动起点处的窗（按位移换算，避免累积误差）。

        // 平移。
        bool pan_dragging = false; ///< 是否正在右键平移。
        double pan_start_x = 0.0;  ///< 平移起点（屏幕 x）。
        double pan_start_y = 0.0;  ///< 平移起点（屏幕 y）。

        // ROI 框选（左键）：原图坐标，缩放 / 平移 / 旋转后仍能跟随。
        bool roi_active = false;   ///< 是否正在框选。
        bool roi_done = false;     ///< 是否已完成一次框选。
        bool roi_windowed = false; ///< 当前窗是否来自 ROI 统计。
        double roi_start_x = 0.0;  ///< 框选起点（原图坐标）。
        double roi_start_y = 0.0;
        voilut::Rect roi_image{};  ///< 当前 ROI（原图坐标）。

        // 探针。
        bool hover_valid = false;
        int hover_x = 0;
        int hover_y = 0;
        double hover_value = 0.0; ///< 当前像素值（整数图像也为 double，便于统一格式化）。

        // 图像列表（同目录图像）。
        std::vector<std::string> playlist;
        std::size_t playlist_index = 0;

        // 操作记录：已保存的 ROI 及其窗值。
        std::vector<RoiRecord> roi_records;
        std::size_t next_roi_id = 1;

        // 多页 / 多帧文件的当前帧（0-based）。
        uint32_t frame_index = 0;

        // 面板显隐（菜单栏可切换）。
        bool show_control_panel = true;
        bool show_history_panel = true;

        // 会话内的「每张图像记住窗值」。
        std::unordered_map<std::string, voilut::WindowSetting> remembered;
        bool remember_window = true;

        // 显示与 UI。
        voilut::VoiMode voi_mode = voilut::VoiMode::Simplified; ///< 映射公式（简化 / DICOM）。
        float ui_scale = 1.0f;                                  ///< HiDPI 缩放（按显示内容比例）。
        std::string error_message;                              ///< 最近一次错误的说明。
        bool error_pending = false;                             ///< 是否有待弹出的错误。

        bool quit_requested = false; ///< 退出请求（Esc / 关闭按钮）。

        // 异步解码：避免大图加载时冻结 UI。
        bool loading = false; ///< 是否正在后台解码。
        std::future<std::expected<LoadedImage, std::string>> load_future; ///< 后台结果。
        std::string load_path;                 ///< 正在加载的路径。
        std::size_t pending_index = 0;         ///< 加载期间用户请求的下一张。
        bool has_pending = false;              ///< 是否有待处理的翻页请求。
        uint64_t image_generation = 0;         ///< 每次换图递增，用于丢弃过期的帧预览结果。

        // 多帧预览（大图 / 大堆栈的按帧加载）。
        bool frame_loading = false;            ///< 是否正在后台加载指定帧。
        std::future<std::expected<FrameLoadResult, std::string>> frame_future;
        uint32_t frame_request_frame = 0;      ///< 正在加载的帧号。
        uint64_t frame_request_generation = 0; ///< 发起请求时的 image_generation。
        uint32_t pending_frame = 0;            ///< 加载期间请求的下一帧。
        bool has_pending_frame = false;

        // 全量解码多帧：切帧时把单帧复制到后台线程做纹理预处理。
        bool direct_frame_loading = false;
        std::future<std::expected<PreparedFrameResult, std::string>> direct_frame_future;
        uint32_t direct_frame_request = 0;
        uint64_t direct_frame_generation = 0;
        uint32_t pending_direct_frame = 0;
        bool has_pending_direct_frame = false;

        // 细节纹理（虚拟切片 Phase 1b）。
        std::shared_ptr<voilut::RegionSource> region_source; ///< 区域源（虚拟图像）。
        /// 串行化同一 RegionSource 上的预览 / 区域读取（接口约定见 region_source.h）。
        std::shared_ptr<std::mutex> region_mutex = std::make_shared<std::mutex>();
        bool detail_enabled = true;                         ///< 用户是否启用 1:1 细节。
        bool detail_enabled_last = true;                    ///< 上一帧的启用状态（检测开关边沿）。
        std::future<DetailBatch> detail_future;
        bool detail_inflight = false;
        uint64_t detail_generation = 0;
        uint64_t detail_request_generation = 0;
        bool detail_dirty = false;
        std::chrono::steady_clock::time_point detail_changed_at{};
        voilut::Rect detail_request{};
        uint32_t detail_request_frame = 0;
        voilut::Rect detail_loaded{};
        uint32_t detail_loaded_frame = 0;
        /// 细节层对应的 CPU 像素副本（探针 1:1 取值；上传成功后写入）。
        std::array<std::vector<uint16_t>, DetailCache::kCapacity> detail_pixels_u16;
        std::array<std::vector<float>, DetailCache::kCapacity> detail_pixels_f32;
        bool hover_from_detail = false; ///< 当前探针值是否来自细节层。
        DetailCache detail_cache;
        uint64_t detail_clock = 0;
        voilut::Viewport detail_last_viewport{};
        voilut::Orientation detail_last_orientation{};
        uint32_t detail_last_frame = 0;
    };

    /// @brief 是否已经加载出一张可用图像。
    /// @note 无参数启动时 `image` 指向一个宽高为 0 的占位对象，
    ///       因此不能只用 `image != nullptr` 判断。
    [[nodiscard]] inline bool has_image(const AppState &state) noexcept
    {
        return state.image != nullptr && state.image->meta.width != 0 &&
               state.image->meta.height != 0;
    }

    /// @brief 用户当前请求的帧号（帧加载中显示目标帧，而不是旧帧）。
    [[nodiscard]] inline uint32_t target_frame_index(const AppState &state) noexcept
    {
        if (state.has_pending_direct_frame)
        {
            return state.pending_direct_frame;
        }
        if (state.has_pending_frame)
        {
            return state.pending_frame;
        }
        if (state.direct_frame_loading &&
            state.direct_frame_generation == state.image_generation)
        {
            return state.direct_frame_request;
        }
        if (state.frame_loading && state.frame_request_generation == state.image_generation)
        {
            return state.frame_request_frame;
        }
        return state.frame_index;
    }

} // namespace voilut::app
