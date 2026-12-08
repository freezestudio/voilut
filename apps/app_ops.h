/// @file app_ops.h
/// @brief 窗值 / 视口 / ROI / 帧切换等显示状态操作。

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "app_state.h"
#include "texture_prepare.h"

namespace voilut::app
{
    /// @brief 计算指定帧的显示直方图（整数排除填充值；浮点走独立路径）。
    [[nodiscard]] voilut::Histogram compute_frame_histogram(const voilut::DecodedImage &image,
                                                            uint32_t frame);

    void apply_window(AppState *state);
    /// @brief 实际传给显示管线的反色状态（用户反色 XOR 负 RescaleSlope）。
    [[nodiscard]] bool effective_invert(const AppState *state) noexcept;
    /// @brief 按 effective_invert() 重新设置渲染器反色。
    void refresh_invert(AppState *state);
    void report_error(AppState *state, std::string message);
    void fit_to_window(AppState *state);
    [[nodiscard]] std::pair<double, double> screen_to_original(const AppState *state, double x,
                                                               double y);
    [[nodiscard]] std::pair<double, double> original_to_screen(const AppState *state, double x,
                                                               double y);
    void apply_orientation(AppState *state);
    void reset_window(AppState *state);
    void reset_image(AppState *state);
    void apply_preset(AppState *state, std::size_t index);
    void nudge_window(AppState *state, double level_delta, double width_factor);
    void update_roi_drag(AppState *state, double screen_x, double screen_y);
    bool apply_roi_window(AppState *state);
    void record_current_roi(AppState *state);
    void update_window_title(AppState *state);
    void apply_image(AppState *state, voilut::DecodedImage image, const std::string &path,
                     std::shared_ptr<voilut::RegionSource> source = {},
                     std::optional<voilut::Histogram> histogram = std::nullopt,
                     voilut::PreparedTexture prepared = {});
    void set_frame(AppState *state, uint32_t frame);
    /// @brief 主循环每帧调用：应用已完成的后台帧预览。
    void poll_frame(AppState *state);
    /// @brief 主循环每帧调用：应用全量解码切帧的后台预处理。
    void poll_direct_frame(AppState *state);
    void update_hover(AppState *state);
    void update_detail(AppState *state);
} // namespace voilut::app
