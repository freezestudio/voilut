/// @file app_ops.cxx
/// @brief 窗值 / 视口 / ROI / 帧切换实现。

#include "app_ops.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <format>
#include <mutex>
#include <print>
#include <utility>

#include <GLFW/glfw3.h>

#include "context.h"
#include "image_model.h"
#include "image_renderer.h"
#include "orientation.h"
#include "viewport.h"

namespace voilut::app
{
    void apply_window(AppState *state)
    {
        if (state->renderer == nullptr)
        {
            return;
        }
        const bool is_float = state->image != nullptr && state->image->meta.is_float;
        const double min_width = is_float ? state->width_min : 1.0;
        // 整数窗宽上限按文件位深（TIFF BitsPerSample / DICOM BitsStored）取 2^bits-1；
        // 浮点窗宽按值域比例（否则 0..1 的数据会被扩成几千）。
        const double max_width =
            is_float ? std::max(state->width_max, min_width * 10.0)
                     : (state->image != nullptr
                            ? voilut::max_stored_value(state->image->meta.bits_per_sample)
                            : 65535.0);
        // 窗位限制在「数据范围 + 5% 余量」内。
        state->window_setting.level =
            std::clamp(state->window_setting.level, state->level_min, state->level_max);
        state->window_setting.width =
            std::clamp(state->window_setting.width, min_width, max_width);
        state->renderer->set_window(state->window_setting.level, state->window_setting.width);
    }

    bool effective_invert(const AppState *state) noexcept
    {
        if (state == nullptr)
        {
            return false;
        }
        const bool negative_slope =
            state->image != nullptr && state->image->scale.flips_display();
        return state->invert != negative_slope;
    }

    void refresh_invert(AppState *state)
    {
        if (state != nullptr && state->renderer != nullptr)
        {
            state->renderer->set_invert(effective_invert(state));
        }
    }

    /// @brief 记录并弹出一次错误（同时保留 stdout 日志）。
    void report_error(AppState *state, std::string message)
    {
        std::println("错误: {}", message);
        state->error_message = std::move(message);
        state->error_pending = true;
        if (state->window != nullptr)
        {
            glfwPostEmptyEvent();
        }
    }

    /// @brief 切换多页 / 多帧文件的当前帧（定义在 apply_image 之后）。
    void set_frame(AppState *state, uint32_t frame);

    /// @brief 按像素类型上传指定帧。
    std::expected<void, std::string> upload_frame(voilut::ImageRenderer &renderer,
                                                  const voilut::DecodedImage &image,
                                                  uint32_t frame)
    {
        std::optional<std::pair<uint32_t, uint32_t>> data_size;
        if (image.preview_width != 0)
        {
            data_size = std::pair<uint32_t, uint32_t>{image.preview_width, image.preview_height};
        }
        if (image.pixel_type == voilut::DecodedImage::PixelType::Float32)
        {
            return renderer.upload_float(image.meta.width, image.meta.height,
                                         image.frame_floats(frame), data_size);
        }
        // 位深来自文件属性：8 位无符号像素用 R8Uint 纹理，其余用 R16Uint。
        const uint32_t bits =
            voilut::fits_uint8_storage(image.meta, image.scale) ? 8u : 16u;
        return renderer.upload(image.meta.width, image.meta.height, image.frame_pixels(frame),
                               data_size, bits);
    }

    /// @brief 统计指定帧（整数 / 浮点分派；整数会排除填充值）。
    voilut::ImageStats frame_stats(const voilut::DecodedImage &image, uint32_t frame,
                                   voilut::ValueExclusion exclusion)
    {
        return image.pixel_type == voilut::DecodedImage::PixelType::Float32
                   ? voilut::compute_stats_float(image.frame_floats(frame))
                   : voilut::compute_stats(image.frame_pixels(frame), exclusion);
    }

    /// @brief 指定帧的 256 桶直方图（整数 / 浮点分派；整数会排除填充值）。
    voilut::Histogram frame_histogram(const voilut::DecodedImage &image, uint32_t frame, double low,
                                      double high, voilut::ValueExclusion exclusion)
    {
        return image.pixel_type == voilut::DecodedImage::PixelType::Float32
                   ? voilut::compute_histogram_float(image.frame_floats(frame), low, high)
                   : voilut::compute_histogram(image.frame_pixels(frame), low, high, exclusion);
    }

    voilut::Histogram compute_frame_histogram(const voilut::DecodedImage &image, uint32_t frame)
    {
        const voilut::ImageMeta &meta = image.meta;
        return frame_histogram(image, frame, meta.min_value,
                               std::max(meta.max_value, meta.min_value + 1.0), image.padding);
    }

    /// @brief 设置窗宽滑块范围与拖拽盘限（浮点按值域比例）。
    void set_width_limits(AppState *state, const voilut::ImageMeta &meta)
    {
        if (meta.is_float)
        {
            state->width_min = std::max(meta.value_range * 1e-4, 1e-12);
            state->width_max = std::max(meta.value_range * 1.2, state->width_min * 10.0);
        }
        else
        {
            state->width_min = 1.0;
            // 滑块上限至少覆盖该位深的最小自动窗宽，否则自动窗 / ROI 窗会
            // 超过滑块范围（例如低对比图像的 p99-p1 < 100，自动窗宽却取 100）。
            state->width_max = std::min(
                std::max(meta.value_range, voilut::min_auto_width(meta.bits_per_sample)),
                voilut::max_stored_value(meta.bits_per_sample));
        }
    }

    /// @brief 适应视口（等比缩放并居中）。
    void fit_to_window(AppState *state)
    {
        if (state->image == nullptr)
        {
            return;
        }
        const auto [display_width, display_height] = voilut::display_size(
            state->image->meta.width, state->image->meta.height, state->orientation);
        state->viewport = voilut::compute_fit(display_width, display_height,
                                              state->viewport_width, state->viewport_height);
        state->renderer->set_transform(state->viewport);
    }

    /// @brief 显示坐标 → 原图坐标（与着色器的 UV 变换互逆）。
    std::pair<double, double> display_to_original(const AppState *state, double x, double y)
    {
        const auto [display_width, display_height] = voilut::display_size(
            state->image->meta.width, state->image->meta.height, state->orientation);
        if (display_width == 0 || display_height == 0)
        {
            return {0.0, 0.0};
        }
        const double u = x / static_cast<double>(display_width);
        const double v = y / static_cast<double>(display_height);
        const auto [original_u, original_v] = voilut::display_uv_to_image_uv(u, v, state->orientation);
        return {original_u * static_cast<double>(state->image->meta.width),
                original_v * static_cast<double>(state->image->meta.height)};
    }

    /// @brief 屏幕坐标 → 原图坐标（组合视口变换与方向变换）。
    std::pair<double, double> screen_to_original(const AppState *state, double x, double y)
    {
        if (state->image == nullptr)
        {
            return {0.0, 0.0};
        }
        const auto [display_x, display_y] = voilut::screen_to_image(state->viewport, x, y);
        return display_to_original(state, display_x, display_y);
    }

    /// @brief 原图坐标 → 屏幕坐标（组合方向变换与视口变换）。
    std::pair<double, double> original_to_screen(const AppState *state, double x, double y)
    {
        if (state->image == nullptr || state->image->meta.width == 0 ||
            state->image->meta.height == 0)
        {
            return {0.0, 0.0};
        }
        const auto [display_width, display_height] = voilut::display_size(
            state->image->meta.width, state->image->meta.height, state->orientation);
        const double u = x / static_cast<double>(state->image->meta.width);
        const double v = y / static_cast<double>(state->image->meta.height);
        const auto [display_u, display_v] =
            voilut::image_uv_to_display_uv(u, v, state->orientation);
        return {
            state->viewport.x +
                display_u * static_cast<double>(display_width) * state->viewport.scale,
            state->viewport.y +
                display_v * static_cast<double>(display_height) * state->viewport.scale,
        };
    }

    /// @brief 把方向应用到渲染器并重新计算适应变换。
    void apply_orientation(AppState *state)
    {
        state->renderer->set_orientation(state->orientation);
        fit_to_window(state);
    }

    namespace
    {
        /// @brief 把外部来源（DICOM 默认窗 / 会话记忆）的窗值纳入滑块范围。
        /// @details 厂商默认窗可能宽于实际统计值域，不能因为滑块范围而把它夹窄。
        void ensure_window_limits(AppState *state, const voilut::WindowSetting &window)
        {
            if (state == nullptr)
            {
                return;
            }
            state->level_min = std::min(state->level_min, window.level);
            state->level_max = std::max(state->level_max, window.level);
            if (state->image != nullptr && !state->image->meta.is_float)
            {
                const double cap =
                    voilut::max_stored_value(state->image->meta.bits_per_sample);
                state->width_max = std::max(state->width_max, std::min(window.width, cap));
            }
            else
            {
                state->width_max = std::max(state->width_max, window.width);
            }
            state->width_max = std::max(state->width_max, state->width_min);
        }
    } // namespace

    /// @brief 重置窗：优先用 DICOM 自带窗，否则用 p1/p99 自动窗。
    void reset_window(AppState *state)
    {
        if (state->image == nullptr)
        {
            return;
        }
        if (state->image->default_window)
        {
            state->window_setting = *state->image->default_window;
            ensure_window_limits(state, state->window_setting);
        }
        else
        {
            state->window_setting = voilut::auto_window(state->image->meta);
        }
        state->roi_windowed = false;
        apply_window(state);
    }

    /// @brief 重置图像：清除窗值、反色、插值、方向、视口与 ROI，恢复打开时的状态。
    void reset_image(AppState *state)
    {
        if (state->image == nullptr)
        {
            return;
        }
        // 当前图像不再保留会话内的窗值记忆。
        state->remembered.erase(state->current_path);
        // 重置图像同时回到首帧（恢复打开时的状态）。
        if (state->frame_index != 0)
        {
            set_frame(state, 0);
        }

        state->invert = state->image->initial_invert;
        state->linear = false;
        state->orientation = {};
        state->viewport = {};

        state->wl_dragging = false;
        state->pan_dragging = false;
        state->roi_active = false;
        state->roi_done = false;
        state->roi_windowed = false;
        state->roi_start_x = 0.0;
        state->roi_start_y = 0.0;
        state->roi_image = {};

        state->renderer->set_invert(effective_invert(state));
        state->renderer->set_interpolation(state->linear);
        state->renderer->set_orientation(state->orientation);
        reset_window(state);
        fit_to_window(state);
    }

    /// @brief 应用预设窗。
    void apply_preset(AppState *state, std::size_t index)
    {
        if (state->image == nullptr || index >= voilut::kWindowPresets.size())
        {
            return;
        }
        state->window_setting = voilut::preset_window(state->image->meta,
                                                      voilut::kWindowPresets[index]);
        state->roi_windowed = false;
        apply_window(state);
    }

    /// @brief 微调窗：`level_delta` / `width_factor` 允许只提供其中一个。
    void nudge_window(AppState *state, double level_delta, double width_factor)
    {
        state->window_setting.width *= width_factor;
        state->window_setting.level += level_delta;
        state->roi_windowed = false;
        apply_window(state);
    }

    /// @brief 从框选起点和当前鼠标位置更新原图坐标 ROI。
    void update_roi_drag(AppState *state, double screen_x, double screen_y)
    {
        if (state->image == nullptr)
        {
            return;
        }
        const auto [image_x, image_y] = screen_to_original(state, screen_x, screen_y);
        const double image_width = static_cast<double>(state->image->meta.width);
        const double image_height = static_cast<double>(state->image->meta.height);
        const double x0 = std::clamp(std::min(state->roi_start_x, image_x), 0.0, image_width);
        const double y0 = std::clamp(std::min(state->roi_start_y, image_y), 0.0, image_height);
        const double x1 = std::clamp(std::max(state->roi_start_x, image_x), 0.0, image_width);
        const double y1 = std::clamp(std::max(state->roi_start_y, image_y), 0.0, image_height);
        state->roi_image = {
            .x = x0,
            .y = y0,
            .width = x1 - x0,
            .height = y1 - y0,
        };
    }

    /// @brief 按当前 ROI 统计 p1/p99 并设窗（ROI 窗）。
    /// @return ROI 有效且已应用时返回 true。
    bool apply_roi_window(AppState *state)
    {
        if (state->image == nullptr || state->roi_image.width < 1.0 ||
            state->roi_image.height < 1.0)
        {
            return false;
        }
        const auto &meta = state->image->meta;
        const uint32_t texture_width = state->image->texture_width();
        const uint32_t texture_height = state->image->texture_height();
        const double scale_x = static_cast<double>(texture_width) / meta.width;
        const double scale_y = static_cast<double>(texture_height) / meta.height;
        const voilut::Rect roi_scaled{
            .x = state->roi_image.x * scale_x,
            .y = state->roi_image.y * scale_y,
            .width = state->roi_image.width * scale_x,
            .height = state->roi_image.height * scale_y,
        };
        const auto setting =
            state->image->pixel_type == voilut::DecodedImage::PixelType::Float32
                ? voilut::window_for_roi_float(state->image->frame_floats(state->frame_index),
                                               texture_width, texture_height, roi_scaled)
                : voilut::window_for_roi(state->image->frame_pixels(state->frame_index),
                                         texture_width, texture_height, roi_scaled,
                                         state->image->padding, meta.bits_per_sample);
        if (!setting)
        {
            return false; // 选区太小，保持当前窗
        }
        state->window_setting = *setting;
        state->roi_windowed = true;
        apply_window(state);
        return true;
    }

    /// @brief 把当前 ROI 及其窗值写入操作记录。
    void record_current_roi(AppState *state)
    {
        if (state->image == nullptr || !state->roi_done || state->roi_image.width <= 0.0 ||
            state->roi_image.height <= 0.0)
        {
            return;
        }
        state->roi_records.push_back({
            .id = state->next_roi_id++,
            .image_name = state->image->name,
            .image_path = state->current_path,
            .rect = state->roi_image,
            .window = state->window_setting,
            .scale = state->image->scale,
            .modality_unit = state->image->modality_unit,
        });
    }

    /// @brief 更新窗口标题（多帧时带帧号）。
    void update_window_title(AppState *state)
    {
        if (state->window == nullptr || state->image == nullptr)
        {
            return;
        }
        std::string title = std::format("Windower — {}", state->image->name);
        const uint32_t count = state->image->meta.frame_count;
        if (count > 1)
        {
            title += std::format("（帧 {}/{}）", state->frame_index + 1, count);
        }
        const uint32_t preview =
            state->renderer != nullptr ? state->renderer->preview_scale() : 1;
        if (preview > 1)
        {
            title += std::format("（预览 1/{}）", preview);
        }
        glfwSetWindowTitle(state->window, title.c_str());
    }

    /// @brief 把解码结果应用到状态与渲染器。
    void apply_image(AppState *state, voilut::DecodedImage image, const std::string &path,
                     std::shared_ptr<voilut::RegionSource> source,
                     std::optional<voilut::Histogram> histogram,
                     voilut::PreparedTexture prepared)
    {
        // 先保存上一张的窗值。
        if (state->remember_window && state->image != nullptr && !state->current_path.empty())
        {
            state->remembered[state->current_path] = state->window_setting;
        }

        // 先上传纹理：失败时保留当前图像，并向用户报告原因（例如超过纹理上限）。
        const uint32_t initial_frame = image.stored_frame;
        if (state->renderer != nullptr)
        {
            std::expected<void, std::string> uploaded;
            if (!prepared.levels.empty())
            {
                uploaded = state->renderer->upload_prepared(prepared);
            }
            else
            {
                uploaded = upload_frame(*state->renderer, image, initial_frame);
            }
            if (!uploaded)
            {
                report_error(state, uploaded.error());
                return;
            }
        }

        // 新图完成后，之前发出的帧预览请求全部失效。
        ++state->image_generation;
        state->has_pending_frame = false;
        state->has_pending_direct_frame = false;

        *state->image = std::move(image);
        state->current_path = path;
        state->frame_index = initial_frame;
        state->region_source = std::move(source);
        ++state->detail_generation;
        state->detail_loaded = {};
        state->detail_loaded_frame = 0;
        state->detail_request = {};
        state->detail_cache.clear();
        for (auto &pixels : state->detail_pixels_u16)
        {
            pixels.clear();
        }
        for (auto &pixels : state->detail_pixels_f32)
        {
            pixels.clear();
        }
        state->detail_clock = 0;
        state->renderer->clear_detail();

        const voilut::ImageMeta &meta = state->image->meta;
        // 文件声明了 SIGMOID / LINEAR_EXACT 时按其默认映射；浮点图像只支持简化公式。
        state->voi_mode = meta.is_float ? voilut::VoiMode::Simplified
                                        : state->image->default_voi;
        state->renderer->set_voi_mode(state->voi_mode);
        state->level_min = meta.min_value - meta.value_range * 0.05;
        state->level_max = meta.max_value + meta.value_range * 0.05;
        set_width_limits(state, meta);
        state->invert = state->image->initial_invert;
        state->roi_active = false;
        state->roi_done = false;
        state->roi_windowed = false;
        state->roi_start_x = 0.0;
        state->roi_start_y = 0.0;
        state->roi_image = {};

        state->renderer->set_invert(effective_invert(state));
        state->renderer->set_interpolation(state->linear);
        state->renderer->set_orientation(state->orientation);

        // 直方图：后台解码线程通常已算好；缺失时再在主线程补算（兼容旧调用）。
        state->histogram = histogram ? std::move(*histogram)
                                     : compute_frame_histogram(*state->image, initial_frame);

        // 窗值：优先恢复该图的上次窗值，否则 DICOM 默认窗 → p1/p99 自动窗。
        const auto it = state->remembered.find(path);
        if (state->remember_window && it != state->remembered.end())
        {
            state->window_setting = it->second;
            ensure_window_limits(state, state->window_setting);
            apply_window(state);
        }
        else
        {
            reset_window(state);
        }
        fit_to_window(state);
        state->detail_last_viewport = state->viewport;
        state->detail_last_orientation = state->orientation;
        state->detail_last_frame = state->frame_index;
        state->detail_dirty = true;
        state->detail_changed_at = std::chrono::steady_clock::now();

        if (state->window != nullptr)
        {
            update_window_title(state);
        }
        if (meta.is_float)
        {
            std::println("已加载 {}（{}x{}，32 位浮点，值域 {:.6g} ~ {:.6g}）",
                         state->image->name, meta.width, meta.height, meta.min_value,
                         meta.max_value);
        }
        else
        {
            std::println("已加载 {}（{}x{}，{} bit，值域 {} ~ {}）", state->image->name,
                         meta.width, meta.height, meta.bits_per_sample,
                         static_cast<long long>(meta.min_value),
                         static_cast<long long>(meta.max_value));
        }
        if (!state->image->modality_unit.empty())
        {
            std::println("模态值（{}）：{:.6g} ~ {:.6g}", state->image->modality_unit,
                         state->image->scale.to_modality(meta.min_value),
                         state->image->scale.to_modality(meta.max_value));
        }
        if (state->image->has_voi_lut)
        {
            std::println("警告: 文件含 VOI/Modality LUT Sequence，当前仅应用线性窗映射");
        }
        if (state->image->has_per_frame_groups)
        {
            std::println("警告: Enhanced Multi-frame 每帧功能组尚未逐帧应用，使用首帧/线性窗");
        }
        if (meta.frame_count > 1)
        {
            std::println("多帧/多页文件：共 {} 帧，可用 , / . 或面板滑块切换", meta.frame_count);
        }
        if (state->renderer->preview_scale() > 1)
        {
            if (state->region_source)
            {
                std::println("大图预览：按 1/{} 显示，放大后按需加载 1:1 细节",
                             state->renderer->preview_scale());
            }
            else
            {
                std::println("大图预览：按 1/{} 降采样显示（放大不会恢复原始像素）",
                             state->renderer->preview_scale());
            }
        }
    }

    namespace
    {
        /// @brief 启动一次后台帧预览（仅虚拟切片 / 大堆栈路径）。
        void start_frame_load(AppState *state, uint32_t frame)
        {
            if (state->region_source == nullptr || state->image == nullptr)
            {
                return;
            }
            state->frame_loading = true;
            state->frame_request_frame = frame;
            state->frame_request_generation = state->image_generation;
            auto source = state->region_source;
            auto region_mutex = state->region_mutex;
            GLFWwindow *window = state->window;
            const uint32_t max_texture_dimension =
                state->context != nullptr ? state->context->max_texture_dimension : 8192;
            try
            {
                state->frame_future = std::async(
                    std::launch::async,
                    [source, region_mutex, frame, window, max_texture_dimension]() {
                        std::expected<FrameLoadResult, std::string> result;
                        try
                        {
                            std::lock_guard<std::mutex> lock(*region_mutex);
                            auto image = source->preview_frame(kVirtualPreviewDimension, frame);
                            if (!image)
                            {
                                result = std::unexpected(image.error());
                            }
                            else
                            {
                                voilut::Histogram histogram =
                                    compute_frame_histogram(*image, image->stored_frame);
                                auto prepared = voilut::prepare_decoded_image(
                                    *image, image->stored_frame, max_texture_dimension);
                                if (!prepared)
                                {
                                    result = std::unexpected(prepared.error());
                                }
                                else
                                {
                                    result = FrameLoadResult{
                                        .image = std::move(*image),
                                        .histogram = std::move(histogram),
                                        .prepared = std::move(*prepared),
                                    };
                                }
                            }
                        }
                        catch (const std::exception &error)
                        {
                            result =
                                std::unexpected(std::format("帧预览失败：{}", error.what()));
                        }
                        catch (...)
                        {
                            result = std::unexpected(std::string("帧预览失败：未知异常"));
                        }
                        if (window != nullptr)
                        {
                            glfwPostEmptyEvent();
                        }
                        return result;
                    });
            }
            catch (const std::exception &error)
            {
                state->frame_loading = false;
                report_error(state, std::format("无法启动帧预览：{}", error.what()));
            }
            catch (...)
            {
                state->frame_loading = false;
                report_error(state, std::string("无法启动帧预览：未知异常"));
            }
        }

        /// @brief 全量解码切帧：复制单帧到后台线程，生成纹理与直方图。
        void start_direct_frame(AppState *state, uint32_t frame)
        {
            if (state->image == nullptr)
            {
                return;
            }
            voilut::DecodedImage copy;
            copy.name = state->image->name;
            copy.meta = state->image->meta;
            copy.meta.frame_count = 1;
            copy.pixel_type = state->image->pixel_type;
            copy.scale = state->image->scale;
            copy.padding = state->image->padding;
            copy.default_window = state->image->default_window;
            copy.window_presets = state->image->window_presets;
            copy.modality_unit = state->image->modality_unit;
            copy.initial_invert = state->image->initial_invert;
            copy.default_voi = state->image->default_voi;
            copy.has_voi_lut = state->image->has_voi_lut;
            copy.has_per_frame_groups = state->image->has_per_frame_groups;
            try
            {
                if (copy.pixel_type == voilut::DecodedImage::PixelType::Float32)
                {
                    const auto pixels = state->image->frame_floats(frame);
                    if (pixels.empty())
                    {
                        report_error(state, "切帧失败：浮点帧数据不可用");
                        return;
                    }
                    copy.float_pixels.assign(pixels.begin(), pixels.end());
                }
                else
                {
                    const auto pixels = state->image->frame_pixels(frame);
                    if (pixels.empty())
                    {
                        report_error(state, "切帧失败：帧数据不可用");
                        return;
                    }
                    copy.pixels.assign(pixels.begin(), pixels.end());
                }
            }
            catch (const std::bad_alloc &)
            {
                report_error(state, "切帧失败：内存不足，无法复制帧数据");
                return;
            }

            state->direct_frame_loading = true;
            state->direct_frame_request = frame;
            state->direct_frame_generation = state->image_generation;
            const uint32_t max_texture_dimension =
                state->context != nullptr ? state->context->max_texture_dimension : 8192;
            GLFWwindow *window = state->window;
            try
            {
                state->direct_frame_future = std::async(
                    std::launch::async,
                    [image = std::move(copy), max_texture_dimension, window]() mutable {
                        std::expected<PreparedFrameResult, std::string> result;
                        try
                        {
                            const voilut::ImageStats stats =
                                image.pixel_type == voilut::DecodedImage::PixelType::Float32
                                    ? voilut::compute_stats_float(image.float_pixels)
                                    : voilut::compute_stats(image.pixels, image.padding);
                            image.meta.min_value = stats.min_value;
                            image.meta.max_value = stats.max_value;
                            image.meta.p1 = stats.p1;
                            image.meta.p99 = stats.p99;
                            image.meta.value_range = stats.value_range;
                            voilut::Histogram histogram = compute_frame_histogram(image, 0);
                            auto prepared = voilut::prepare_decoded_image(
                                image, 0, max_texture_dimension);
                            if (!prepared)
                            {
                                result = std::unexpected(prepared.error());
                            }
                            else
                            {
                                result = PreparedFrameResult{
                                    .prepared = std::move(*prepared),
                                    .histogram = std::move(histogram),
                                    .stats = stats,
                                };
                            }
                        }
                        catch (const std::exception &error)
                        {
                            result = std::unexpected(
                                std::format("切帧预处理失败：{}", error.what()));
                        }
                        catch (...)
                        {
                            result = std::unexpected(std::string("切帧预处理失败：未知异常"));
                        }
                        if (window != nullptr)
                        {
                            glfwPostEmptyEvent();
                        }
                        return result;
                    });
            }
            catch (const std::exception &error)
            {
                state->direct_frame_loading = false;
                report_error(state, std::format("无法启动切帧：{}", error.what()));
            }
            catch (...)
            {
                state->direct_frame_loading = false;
                report_error(state, std::string("无法启动切帧：未知异常"));
            }
        }
    } // namespace

    /// @brief 切换多页 / 多帧文件的当前帧（保持窗值，重算该帧统计与直方图）。
    void set_frame(AppState *state, uint32_t frame)
    {
        if (state->image == nullptr || state->loading)
        {
            return;
        }
        const uint32_t count = state->image->meta.frame_count;
        if (count <= 1)
        {
            return;
        }
        frame %= count;
        if (frame == target_frame_index(*state))
        {
            return;
        }

        // 虚拟切片 / 大堆栈：当前只把一帧保存在内存里，切帧需要后台重新生成预览。
        if (state->region_source != nullptr)
        {
            if (state->frame_loading)
            {
                state->pending_frame = frame;
                state->has_pending_frame = true;
                return;
            }
            start_frame_load(state, frame);
            return;
        }

        // 全量解码：把单帧复制到后台线程生成纹理与直方图，避免主线程做 mipmap。
        if (state->direct_frame_loading)
        {
            state->pending_direct_frame = frame;
            state->has_pending_direct_frame = true;
            return;
        }
        start_direct_frame(state, frame);
    }

    /// @brief 应用后台完成的帧预览（主循环每帧调用）。
    void poll_frame(AppState *state)
    {
        if (!state->frame_loading || !state->frame_future.valid())
        {
            return;
        }
        if (state->frame_future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return;
        }
        std::expected<FrameLoadResult, std::string> result;
        try
        {
            result = state->frame_future.get();
        }
        catch (const std::exception &error)
        {
            result = std::unexpected(std::format("帧预览失败：{}", error.what()));
        }
        catch (...)
        {
            result = std::unexpected(std::string("帧预览失败：未知异常"));
        }
        state->frame_loading = false;

        const bool current = state->image != nullptr && state->region_source != nullptr &&
                             !state->loading &&
                             state->frame_request_generation == state->image_generation;
        if (result && current)
        {
            voilut::DecodedImage image = std::move(result->image);
            voilut::Histogram histogram = std::move(result->histogram);
            voilut::PreparedTexture prepared = std::move(result->prepared);
            const uint32_t frame = image.stored_frame;
            std::expected<void, std::string> uploaded;
            if (!prepared.levels.empty())
            {
                uploaded = state->renderer->upload_prepared(prepared);
            }
            else
            {
                uploaded = upload_frame(*state->renderer, image, frame);
            }
            if (!uploaded)
            {
                report_error(state, uploaded.error());
            }
            else
            {
                *state->image = std::move(image);
                state->frame_index = frame;
                voilut::ImageMeta &meta = state->image->meta;
                // preview_frame 与直方图都已在后台算好。
                state->level_min = meta.min_value - meta.value_range * 0.05;
                state->level_max = meta.max_value + meta.value_range * 0.05;
                state->level_min = std::min(state->level_min, state->window_setting.level);
                state->level_max = std::max(state->level_max, state->window_setting.level);
                set_width_limits(state, meta);
                ensure_window_limits(state, state->window_setting);
                state->histogram = std::move(histogram);
                apply_window(state);

                // 旧帧的细节纹理与 CPU 副本全部失效。
                ++state->detail_generation;
                state->detail_loaded = {};
                state->detail_loaded_frame = 0;
                state->detail_request = {};
                state->detail_cache.clear();
                for (auto &pixels : state->detail_pixels_u16)
                {
                    pixels.clear();
                }
                for (auto &pixels : state->detail_pixels_f32)
                {
                    pixels.clear();
                }
                state->detail_clock = 0;
                state->renderer->clear_detail();
                state->detail_last_viewport = state->viewport;
                state->detail_last_orientation = state->orientation;
                state->detail_last_frame = frame;
                state->detail_dirty = true;
                state->detail_changed_at = std::chrono::steady_clock::now();

                update_window_title(state);
                std::println("当前帧 {}/{}（后台预览，值域 {:.6g} ~ {:.6g}）", frame + 1,
                             meta.frame_count, meta.min_value, meta.max_value);
            }
        }
        else if (!result && current)
        {
            report_error(state, result.error());
        }
        // 换图 / 换源后旧结果直接丢弃；若用户已在新图上请求下一帧，
        // has_pending_frame 会保留下来，下面用新的 source 继续加载。

        if (state->has_pending_frame)
        {
            const uint32_t next = state->pending_frame;
            state->has_pending_frame = false;
            start_frame_load(state, next);
        }
        glfwPostEmptyEvent();
    }

    /// @brief 应用全量解码切帧的后台预处理（主循环每帧调用）。
    void poll_direct_frame(AppState *state)
    {
        if (!state->direct_frame_loading || !state->direct_frame_future.valid())
        {
            return;
        }
        if (state->direct_frame_future.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
        {
            return;
        }
        std::expected<PreparedFrameResult, std::string> result;
        try
        {
            result = state->direct_frame_future.get();
        }
        catch (const std::exception &error)
        {
            result = std::unexpected(std::format("切帧预处理失败：{}", error.what()));
        }
        catch (...)
        {
            result = std::unexpected(std::string("切帧预处理失败：未知异常"));
        }
        state->direct_frame_loading = false;

        const uint32_t frame = state->direct_frame_request;
        const bool current = state->image != nullptr && !state->loading &&
                             state->direct_frame_generation == state->image_generation;
        if (result && current)
        {
            PreparedFrameResult prepared = std::move(*result);
            if (auto uploaded = state->renderer->upload_prepared(prepared.prepared); !uploaded)
            {
                report_error(state, uploaded.error());
            }
            else
            {
                state->frame_index = frame;
                voilut::ImageMeta &meta = state->image->meta;
                meta.min_value = prepared.stats.min_value;
                meta.max_value = prepared.stats.max_value;
                meta.p1 = prepared.stats.p1;
                meta.p99 = prepared.stats.p99;
                meta.value_range = prepared.stats.value_range;
                state->level_min = meta.min_value - meta.value_range * 0.05;
                state->level_max = meta.max_value + meta.value_range * 0.05;
                state->level_min = std::min(state->level_min, state->window_setting.level);
                state->level_max = std::max(state->level_max, state->window_setting.level);
                set_width_limits(state, meta);
                ensure_window_limits(state, state->window_setting);
                state->histogram = std::move(prepared.histogram);
                apply_window(state);

                ++state->detail_generation;
                state->detail_loaded = {};
                state->detail_loaded_frame = 0;
                state->detail_request = {};
                state->detail_cache.clear();
                for (auto &pixels : state->detail_pixels_u16)
                {
                    pixels.clear();
                }
                for (auto &pixels : state->detail_pixels_f32)
                {
                    pixels.clear();
                }
                state->detail_clock = 0;
                state->renderer->clear_detail();
                state->detail_last_viewport = state->viewport;
                state->detail_last_orientation = state->orientation;
                state->detail_last_frame = frame;
                state->detail_dirty = true;
                state->detail_changed_at = std::chrono::steady_clock::now();

                update_window_title(state);
                std::println("当前帧 {}/{}（后台预处理，值域 {:.6g} ~ {:.6g}）", frame + 1,
                             meta.frame_count, meta.min_value, meta.max_value);
            }
        }
        else if (!result && current)
        {
            report_error(state, result.error());
        }

        if (state->has_pending_direct_frame)
        {
            const uint32_t next = state->pending_direct_frame;
            state->has_pending_direct_frame = false;
            start_direct_frame(state, next);
        }
        glfwPostEmptyEvent();
    }

    /// @brief 启动后台解码（完成后通过 glfwPostEmptyEvent 唤醒主循环）。
    /// @param state 应用状态（窗口指针用于唤醒）。

    void update_hover(AppState *state)
    {
        if (!has_image(*state))
        {
            return;
        }
        double mouse_x = 0.0;
        double mouse_y = 0.0;
        glfwGetCursorPos(state->window, &mouse_x, &mouse_y);
        const auto [image_x, image_y] = screen_to_original(state, mouse_x, mouse_y);
        const uint32_t frame = state->frame_index;
        const uint32_t texture_width = state->image->texture_width();
        const uint32_t texture_height = state->image->texture_height();
        const double sample_x =
            image_x * static_cast<double>(texture_width) / state->image->meta.width;
        const double sample_y =
            image_y * static_cast<double>(texture_height) / state->image->meta.height;
        bool valid = false;
        bool from_detail = false;
        state->hover_from_detail = false;

        // 大图优先进细节层：缓存里有当前帧、包含光标位置的 1:1 像素。
        if (state->region_source != nullptr)
        {
            std::array<DetailCacheEntry, DetailCache::kCapacity> cached{};
            const size_t count = state->detail_cache.collect(frame, cached);
            const bool is_float =
                state->image->pixel_type == voilut::DecodedImage::PixelType::Float32;
            for (size_t i = 0; i < count; ++i)
            {
                const voilut::Rect &r = cached[i].rect;
                const size_t layer = static_cast<size_t>(cached[i].layer);
                if (is_float)
                {
                    const auto &pixels = state->detail_pixels_f32[layer];
                    const auto index = detail_pixel_index(r, image_x, image_y, pixels.size());
                    if (index)
                    {
                        state->hover_value = static_cast<double>(pixels[*index]);
                        valid = true;
                        from_detail = true;
                        break;
                    }
                }
                else
                {
                    const auto &pixels = state->detail_pixels_u16[layer];
                    const auto index = detail_pixel_index(r, image_x, image_y, pixels.size());
                    if (index)
                    {
                        state->hover_value = static_cast<double>(pixels[*index]);
                        valid = true;
                        from_detail = true;
                        break;
                    }
                }
            }
        }

        if (!valid && state->image->pixel_type == voilut::DecodedImage::PixelType::Float32)
        {
            const auto value = voilut::pixel_at_float(state->image->frame_floats(frame),
                                                      texture_width, texture_height, sample_x,
                                                      sample_y);
            if (value)
            {
                state->hover_value = static_cast<double>(*value);
                valid = true;
            }
        }
        else if (!valid)
        {
            const auto value = voilut::pixel_at(state->image->frame_pixels(frame),
                                                texture_width, texture_height, sample_x,
                                                sample_y);
            if (value)
            {
                state->hover_value = static_cast<double>(*value);
                valid = true;
            }
        }
        state->hover_from_detail = from_detail;
        if (valid)
        {
            state->hover_valid = true;
            state->hover_x = static_cast<int>(std::floor(image_x));
            state->hover_y = static_cast<int>(std::floor(image_y));
        }
        else
        {
            state->hover_valid = false;
        }
    }

    namespace
    {
        /// @brief 单批细节请求上限：浮点 / HighBit 左对齐时降低并发内存峰值。
        [[nodiscard]] uint32_t max_detail_batch(const AppState *state) noexcept
        {
            if (state->image != nullptr &&
                state->image->pixel_type == voilut::DecodedImage::PixelType::Float32)
            {
                return 2;
            }
            if (state->region_source != nullptr &&
                state->region_source->info().right_shift > 0)
            {
                return 1;
            }
            return DetailCache::kCapacity;
        }

        /// @brief 把当前缓存中的有效层写进渲染器 uniform。
        void sync_detail_entries(AppState *state)
        {
            std::array<DetailCacheEntry, DetailCache::kCapacity> cached{};
            size_t count = 0;
            const bool active = state->image != nullptr && state->region_source != nullptr &&
                                state->detail_enabled && !state->loading &&
                                state->viewport.scale >= 0.75;
            if (active)
            {
                count = state->detail_cache.collect(state->frame_index, cached);
            }
            std::array<voilut::DetailLayer, DetailCache::kCapacity> entries{};
            for (size_t i = 0; i < count; ++i)
            {
                entries[i] = voilut::DetailLayer{
                    .x = static_cast<uint32_t>(cached[i].rect.x),
                    .y = static_cast<uint32_t>(cached[i].rect.y),
                    .width = static_cast<uint32_t>(cached[i].rect.width),
                    .height = static_cast<uint32_t>(cached[i].rect.height),
                    .layer = cached[i].layer,
                };
            }
            state->renderer->set_detail_entries(
                std::span<const voilut::DetailLayer>(entries.data(), count));
        }

        /// @brief 计算当前视口对应的原图可见 AABB（已裁剪到图像范围）。
        /// @return 可见区域有效时返回 true。
        bool visible_source_rect(const AppState *state, double &min_x, double &min_y,
                                 double &max_x, double &max_y)
        {
            if (state->image == nullptr)
            {
                return false;
            }
            const std::array<std::pair<double, double>, 4> corners = {
                screen_to_original(state, 0.0, 0.0),
                screen_to_original(state, state->viewport_width, 0.0),
                screen_to_original(state, 0.0, state->viewport_height),
                screen_to_original(state, state->viewport_width, state->viewport_height),
            };
            min_x = max_x = corners[0].first;
            min_y = max_y = corners[0].second;
            for (const auto &corner : corners)
            {
                min_x = std::min(min_x, corner.first);
                max_x = std::max(max_x, corner.first);
                min_y = std::min(min_y, corner.second);
                max_y = std::max(max_y, corner.second);
            }
            min_x = std::clamp(min_x, 0.0, static_cast<double>(state->image->meta.width));
            max_x = std::clamp(max_x, 0.0, static_cast<double>(state->image->meta.width));
            min_y = std::clamp(min_y, 0.0, static_cast<double>(state->image->meta.height));
            max_y = std::clamp(max_y, 0.0, static_cast<double>(state->image->meta.height));
            return max_x - min_x >= 1.0 && max_y - min_y >= 1.0;
        }
    } // namespace

    /// @brief 视口停止变化后按需加载 1:1 细节纹理（虚拟切片 Phase 1b）。
    void update_detail(AppState *state)
    {
        if (state->image == nullptr || state->renderer == nullptr)
        {
            return;
        }
        const auto now = std::chrono::steady_clock::now();

        // 菜单开关从「关闭」切到「开启」时，视口并没有变化；必须主动标脏，
        // 否则下面的 !detail_dirty 分支会直接返回，细节永远不再加载。
        if (state->detail_enabled != state->detail_enabled_last)
        {
            state->detail_enabled_last = state->detail_enabled;
            if (state->detail_enabled)
            {
                state->detail_dirty = true;
                state->detail_changed_at = now;
            }
        }

        if (state->detail_inflight && state->detail_future.valid() &&
            state->detail_future.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready)
        {
            DetailBatch results;
            try
            {
                results = state->detail_future.get();
            }
            catch (const std::exception &error)
            {
                std::println("细节批量读取失败：{}", error.what());
            }
            catch (...)
            {
                std::println("细节批量读取失败：未知异常");
            }
            state->detail_inflight = false;

            const bool current = state->detail_request_generation == state->detail_generation &&
                                 state->detail_request_frame == state->frame_index &&
                                 !state->loading;
            if (current && state->region_source != nullptr && state->image != nullptr &&
                state->renderer != nullptr)
            {
                const bool is_float =
                    state->image->pixel_type == voilut::DecodedImage::PixelType::Float32;
                for (auto &item : results)
                {
                    if (!item)
                    {
                        std::println("细节读取失败：{}", item.error());
                        continue;
                    }
                    voilut::PixelRegion region = std::move(*item);
                    const int32_t layer = state->detail_cache.pick_layer();
                    const auto uploaded =
                        is_float
                            ? state->renderer->upload_detail_float(
                                  static_cast<uint32_t>(layer), region.x, region.y, region.width,
                                  region.height, region.f32)
                            : state->renderer->upload_detail(
                                  static_cast<uint32_t>(layer), region.x, region.y, region.width,
                                  region.height, region.u16);
                    if (!uploaded)
                    {
                        std::println("细节上传失败：{}", uploaded.error());
                        continue;
                    }
                    if (is_float)
                    {
                        state->detail_pixels_f32[static_cast<size_t>(layer)] =
                            std::move(region.f32);
                        state->detail_pixels_u16[static_cast<size_t>(layer)].clear();
                    }
                    else
                    {
                        state->detail_pixels_u16[static_cast<size_t>(layer)] =
                            std::move(region.u16);
                        state->detail_pixels_f32[static_cast<size_t>(layer)].clear();
                    }
                    if (state->detail_loaded.width == 0.0)
                    {
                        std::println("细节纹理已启用：{}×{}（层 {}）", region.width, region.height,
                                     layer);
                    }
                    const voilut::Rect rect{
                        .x = static_cast<double>(region.x),
                        .y = static_cast<double>(region.y),
                        .width = static_cast<double>(region.width),
                        .height = static_cast<double>(region.height),
                    };
                    state->detail_cache.store(layer, rect, state->frame_index,
                                              ++state->detail_clock);
                    state->detail_loaded = rect;
                    state->detail_loaded_frame = state->frame_index;
                }
                sync_detail_entries(state);

                // 批量上传完成后，如果缓存仍有空位且可见区域还有未覆盖瓦片，
                // 再排一批（失败重试 / 12K 以上视口分多轮，受 4 层容量限制）。
                double vx0 = 0.0;
                double vy0 = 0.0;
                double vx1 = 0.0;
                double vy1 = 0.0;
                if (visible_source_rect(state, vx0, vy0, vx1, vy1))
                {
                    std::array<DetailCacheEntry, DetailCache::kCapacity> cached{};
                    const size_t cached_count =
                        state->detail_cache.collect(state->frame_index, cached);
                    if (cached_count < DetailCache::kCapacity)
                    {
                        const auto next = plan_detail_tiles(
                            state->detail_cache, state->image->meta.width,
                            state->image->meta.height, vx0, vy0, vx1, vy1,
                            state->frame_index, max_detail_batch(state),
                            voilut::ImageRenderer::kDetailLayerSize);
                        if (!next.empty())
                        {
                            state->detail_dirty = true;
                            state->detail_changed_at = now;
                        }
                    }
                }
            }
            glfwPostEmptyEvent();
        }
        if (state->region_source == nullptr || !state->detail_enabled || state->loading)
        {
            state->renderer->clear_detail();
            state->detail_loaded = {};
            state->detail_dirty = false;
            return;
        }

        const auto &meta = state->image->meta;
        const auto &vp = state->viewport;
        const auto &last_vp = state->detail_last_viewport;
        const auto &orientation = state->orientation;
        const auto &last_orientation = state->detail_last_orientation;
        const bool changed = vp.scale != last_vp.scale || vp.x != last_vp.x ||
                             vp.y != last_vp.y ||
                             orientation.rotation != last_orientation.rotation ||
                             orientation.flip_h != last_orientation.flip_h ||
                             orientation.flip_v != last_orientation.flip_v ||
                             state->frame_index != state->detail_last_frame;
        if (changed)
        {
            state->detail_last_viewport = vp;
            state->detail_last_orientation = orientation;
            state->detail_last_frame = state->frame_index;
            // 让进行中的旧区域结果失效。
            ++state->detail_generation;
            state->detail_dirty = true;
            state->detail_changed_at = now;
        }

        if (vp.scale < 0.75)
        {
            state->renderer->clear_detail();
            state->detail_loaded = {};
            state->detail_dirty = false;
            return;
        }
        sync_detail_entries(state);

        if (!state->detail_dirty)
        {
            return;
        }
        if (now - state->detail_changed_at < std::chrono::milliseconds(120))
        {
            return;
        }
        if (state->detail_inflight)
        {
            return;
        }

        double min_x = 0.0;
        double min_y = 0.0;
        double max_x = 0.0;
        double max_y = 0.0;
        if (!visible_source_rect(state, min_x, min_y, max_x, max_y))
        {
            state->detail_dirty = false;
            return;
        }

        if (state->detail_cache.covers(min_x, min_y, max_x, max_y, state->frame_index))
        {
            state->detail_cache.touch_covering(min_x, min_y, max_x, max_y,
                                               state->frame_index, ++state->detail_clock);
            state->detail_dirty = false;
            sync_detail_entries(state);
            return;
        }

        const double layer_size = static_cast<double>(voilut::ImageRenderer::kDetailLayerSize);
        const bool large_viewport = (max_x - min_x) > layer_size || (max_y - min_y) > layer_size;
        std::vector<voilut::Rect> requests;
        if (large_viewport)
        {
            requests = plan_detail_tiles(state->detail_cache, meta.width, meta.height, min_x,
                                         min_y, max_x, max_y, state->frame_index,
                                         max_detail_batch(state),
                                         voilut::ImageRenderer::kDetailLayerSize);
        }
        else
        {
            const auto planned = plan_detail_request(
                state->detail_cache, meta.width, meta.height, min_x, min_y, max_x, max_y,
                state->frame_index, voilut::ImageRenderer::kDetailLayerSize);
            if (planned)
            {
                requests.push_back(*planned);
            }
        }
        if (requests.empty())
        {
            state->detail_dirty = false;
            return;
        }

        state->detail_dirty = false;
        ++state->detail_generation;
        state->detail_request_generation = state->detail_generation;
        state->detail_request = requests.front();
        state->detail_request_frame = state->frame_index;
        state->detail_inflight = true;
        const std::string path = state->current_path;
        GLFWwindow *window = state->window;
        const uint32_t frame = state->frame_index;
        try
        {
            state->detail_future = std::async(
                std::launch::async, [path, requests, frame, window]() {
                    DetailBatch results(requests.size());
                    std::vector<std::future<std::expected<voilut::PixelRegion, std::string>>>
                        futures;
                    futures.reserve(requests.size());
                    for (const voilut::Rect &request : requests)
                    {
                        futures.push_back(std::async(
                            std::launch::async, [path, request, frame]()
                                -> std::expected<voilut::PixelRegion, std::string> {
                                try
                                {
                                    auto source = voilut::open_region_source(path);
                                    if (!source)
                                    {
                                        return std::unexpected(source.error());
                                    }
                                    return (*source)->read_region(
                                        static_cast<uint32_t>(request.x),
                                        static_cast<uint32_t>(request.y),
                                        static_cast<uint32_t>(request.width),
                                        static_cast<uint32_t>(request.height), frame);
                                }
                                catch (const std::exception &error)
                                {
                                    return std::unexpected(
                                        std::format("细节读取失败：{}", error.what()));
                                }
                                catch (...)
                                {
                                    return std::unexpected(
                                        std::string("细节读取失败：未知异常"));
                                }
                            }));
                    }
                    for (size_t i = 0; i < futures.size(); ++i)
                    {
                        try
                        {
                            results[i] = futures[i].get();
                        }
                        catch (const std::exception &error)
                        {
                            results[i] =
                                std::unexpected(std::format("细节读取失败：{}", error.what()));
                        }
                        catch (...)
                        {
                            results[i] =
                                std::unexpected(std::string("细节读取失败：未知异常"));
                        }
                    }
                    if (window != nullptr)
                    {
                        glfwPostEmptyEvent();
                    }
                    return results;
                });
        }
        catch (const std::exception &error)
        {
            state->detail_inflight = false;
            state->detail_dirty = false;
            std::println("无法启动细节读取：{}", error.what());
        }
        catch (...)
        {
            state->detail_inflight = false;
            state->detail_dirty = false;
            std::println("无法启动细节读取：未知异常");
        }
    }
} // namespace voilut::app
