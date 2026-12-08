/// @file image_renderer.h
/// @brief 8 / 16 位灰度图像的 Dawn 渲染管线（窗宽窗位 / 反色 / 插值）。
/// @details 着色器为 `shaders/image.wgsl`：整数纹理（R8Uint / R16Uint）→ 窗宽窗位映射 → 8 位显示。

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <webgpu/webgpu_cpp.h>

#include "image_model.h"
#include "orientation.h"
#include "texture_prepare.h"
#include "viewport.h"

namespace voilut
{
    class Context;
}

namespace voilut
{
    /// @brief 窗宽窗位与细节层参数，与 `shaders/image.wgsl` 的 `WindowParams` 逐字段一致（128 字节）。
    struct WindowParams
    {
        float level = 0.0f;      ///< 窗位（Window Level）。
        float width = 1.0f;      ///< 窗宽（Window Width）。
        float invert = 0.0f;     ///< 反色开关（>0.5 反色）。
        float linear = 0.0f;     ///< 插值开关（>0.5 双线性）。
        float transform = 0.0f;  ///< 显示方向编码（见 `encode_orientation`）。
        float mode = 0.0f;       ///< 映射公式：0 = 简化，1 = DICOM 精确（见 `VoiMode`）。
        float value_type = 0.0f; ///< 像素类型：0 = uint16，1 = float32（纹理存位模式）。
        float pad0 = 0.0f;       ///< 对齐填充。
        /// 细节层矩形（原图像素坐标 x, y, w, h）；最多 4 层。
        float detail_rects[4][4] = {};
        /// 每层对应的纹理数组层号；<0 表示无效。
        float detail_layers[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        float source_width = 0.0f;  ///< 原图逻辑宽。
        float source_height = 0.0f; ///< 原图逻辑高。
        float pad1 = 0.0f;          ///< 对齐填充。
        float pad2 = 0.0f;          ///< 对齐填充。
    };

    static_assert(sizeof(WindowParams) == 128);

    /// @brief 一个已加载的细节区域。
    struct DetailLayer
    {
        uint32_t x = 0;       ///< 原图坐标 x。
        uint32_t y = 0;       ///< 原图坐标 y。
        uint32_t width = 0;   ///< 区域宽。
        uint32_t height = 0;  ///< 区域高。
        int32_t layer = -1;   ///< 纹理数组层号；<0 表示无效。
    };

    /// @brief 使用 Dawn 渲染 8 / 16 位灰度图像。
    class ImageRenderer
    {
    public:
        /// @brief 构造渲染器。
        /// @param context WebGPU 环境（不拥有，生命周期由调用方保证）。
        explicit ImageRenderer(Context &context);
        ~ImageRenderer();

        ImageRenderer(const ImageRenderer &) = delete;
        ImageRenderer &operator=(const ImageRenderer &) = delete;

        /// @brief 读取 WGSL 并创建管线（只需调用一次）。
        /// @return 失败时返回错误说明。
        [[nodiscard]] std::expected<void, std::string> init();

        /// @brief 设置视口逻辑尺寸（像素）。
        /// @param css_width 视口宽。
        /// @param css_height 视口高。
        void resize(double css_width, double css_height);

        /// @brief 上传整数像素（会重建 GPU 纹理与 mipmap 链）。
        /// @param image_width 原图逻辑宽（视口 / ROI / 探针使用）。
        /// @param image_height 原图逻辑高。
        /// @param pixels 行优先的 16 位像素容器（8 位图像的值仍放在 uint16 中）。
        /// @param data_size 可选的预览数据尺寸（虚拟切片路径）；为空时按图像尺寸，
        ///        超过设备上限会先降采样。
        /// @param bits_per_sample 文件的有效位深：≤ 8 时收窄为 `R8Uint`，其余用 `R16Uint`；
        ///        带 32768 偏移的有符号像素必须传 16（存储值超出 8 位）。
        ///        位深只影响纹理格式，窗宽窗位仍按存储值计算。
        /// @return 成功为空；内存不足时返回错误说明。
        /// @note 预览倍数通过 `preview_scale()` 查询。
        [[nodiscard("upload 必须检查返回值")]]
        std::expected<void, std::string> upload(
            uint32_t image_width, uint32_t image_height, std::span<const uint16_t> pixels,
            std::optional<std::pair<uint32_t, uint32_t>> data_size = std::nullopt,
            uint32_t bits_per_sample = 16);

        /// @brief 上传 32 位浮点像素（内部用 R32Uint 纹理存位模式，着色器 bitcast）。
        /// @param image_width 原图逻辑宽。
        /// @param image_height 原图逻辑高。
        /// @param pixels 行优先的 32 位浮点像素（NaN / Inf 也按位存储）。
        /// @param data_size 可选的预览数据尺寸（虚拟切片路径）。
        /// @return 成功为空；内存不足时返回错误说明。
        /// @note 预览倍数见 `preview_scale()`。
        [[nodiscard("upload_float 必须检查返回值")]]
        std::expected<void, std::string> upload_float(
            uint32_t image_width, uint32_t image_height, std::span<const float> pixels,
            std::optional<std::pair<uint32_t, uint32_t>> data_size = std::nullopt);

        /// @brief 上传 CPU 预处理好的纹理（含完整 mipmap 链）。
        /// @details 只做 GPU 纹理创建与各层 `WriteTexture`，降采样 / mipmap 已在
        ///          `prepare_texture_*` 中完成，可在后台线程调用。
        [[nodiscard("upload_prepared 必须检查返回值")]]
        std::expected<void, std::string> upload_prepared(const PreparedTexture &prepared);

        /// @brief 当前纹理的降采样倍数（1 = 原始分辨率，>1 = 预览）。
        [[nodiscard]] uint32_t preview_scale() const noexcept { return preview_scale_; }

        /// @brief 设置窗宽窗位。
        void set_window(double level, double width);
        /// @brief 设置映射公式（简化 / DICOM 精确）。
        void set_voi_mode(VoiMode mode);
        /// @brief 设置是否反色。
        void set_invert(bool invert);
        /// @brief 设置是否线性插值。
        void set_interpolation(bool linear);
        /// @brief 设置显示方向（旋转 / 翻转）。
        void set_orientation(const Orientation &orientation);
        /// @brief 设置视口变换（缩放 / 平移）。
        void set_transform(const Viewport &vp);

        /// @brief 细节数组的层数。
        static constexpr uint32_t kDetailLayerCount = 4;
        /// @brief 每层细节纹理的边长（× 层数决定显存）。
        /// @details 4 层 4096² 可覆盖 8K 视口的 2×2（GPU 显存约 256 MB）。
        static constexpr uint32_t kDetailLayerSize = 4096;

        /// @brief 上传 1:1 细节区域到指定层（16 位）。
        /// @param layer 纹理数组层号（0..kDetailLayerCount-1）。
        /// @param x 原图坐标 x。
        /// @param y 原图坐标 y。
        /// @param width 区域宽（≤ kDetailLayerSize）。
        /// @param height 区域高。
        /// @param pixels 区域像素（行优先）。
        /// @return 成功为空；尺寸非法/内存不足时返回错误说明。
        [[nodiscard("upload_detail 必须检查返回值")]]
        std::expected<void, std::string> upload_detail(uint32_t layer, uint32_t x, uint32_t y,
                                                        uint32_t width, uint32_t height,
                                                        std::span<const uint16_t> pixels);

        /// @brief 上传 1:1 细节区域到指定层（32 位浮点）。
        [[nodiscard("upload_detail_float 必须检查返回值")]]
        std::expected<void, std::string> upload_detail_float(uint32_t layer, uint32_t x,
                                                              uint32_t y, uint32_t width,
                                                              uint32_t height,
                                                              std::span<const float> pixels);

        /// @brief 设置当前有效的细节层（最多 4 个；无效项的 layer < 0）。
        void set_detail_entries(std::span<const DetailLayer> entries);

        /// @brief 关闭所有细节层（只显示预览）。
        void clear_detail();

        /// @brief 把图像绘制命令编码到给定渲染通道，供上层与 UI 合并提交。
        /// @param pass 已开始的渲染通道。
        void record(wgpu::RenderPassEncoder &pass);

    private:
        [[nodiscard]] std::expected<void, std::string>
        create_pipelines(std::string_view image_wgsl);
        /// @brief 确保细节纹理数组与当前图像类型匹配（整数 R16Uint / 浮点 R32Uint）。
        [[nodiscard]] std::expected<void, std::string> ensure_detail_texture(bool is_float);
        void update_quad();

        Context &context_; ///< WebGPU 环境引用。

        wgpu::RenderPipeline image_pipeline_; ///< 图像渲染管线。
        wgpu::Buffer vertex_buffer_;          ///< 四边形（quad）顶点缓冲。
        wgpu::Buffer index_buffer_;           ///< 四边形（quad）索引缓冲。
        wgpu::Buffer params_buffer_;          ///< 窗宽窗位 uniform 缓冲。
        wgpu::BindGroup params_bind_group_;   ///< group 0 绑定。
        wgpu::Texture image_texture_;         ///< 预览/全图纹理。
        wgpu::BindGroup image_bind_group_;    ///< group 1 绑定。
        wgpu::Texture detail_texture_;        ///< 细节纹理数组（kDetailLayerCount 层）。
        wgpu::BindGroup detail_bind_group_;   ///< group 2 绑定。
        bool detail_is_float_ = false;        ///< 当前细节纹理是否为 R32Uint（浮点位模式）。

        uint32_t image_width_ = 0;  ///< 图像宽（逻辑尺寸，可能大于纹理）。
        uint32_t image_height_ = 0; ///< 图像高（逻辑尺寸）。
        uint32_t preview_scale_ = 1; ///< 纹理降采样倍数（1 = 原始分辨率）。
        double css_width_ = 1.0;    ///< 视口宽（逻辑像素）。
        double css_height_ = 1.0;   ///< 视口高（逻辑像素）。
        Viewport viewport_{};       ///< 当前视口变换。
        Orientation orientation_{}; ///< 当前显示方向。
        WindowParams params_{};     ///< 当前窗宽窗位参数。
    };
} // namespace voilut
