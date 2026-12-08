/// @file image_renderer.cxx
/// @brief ImageRenderer 实现（Dawn 管线）。

#include "image_renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <new>
#include <vector>

#include "context.h"
#include "shader_loader.h"
#include "texture_prepare.h"

namespace voilut
{
    namespace
    {
        /// @brief 四边形（quad）的两个三角形（顶点索引）：0-1-2 与 0-2-3。
        constexpr std::array<uint16_t, 6> kQuadIndices = {0, 1, 2, 0, 2, 3};

        /// @brief 图像纹理格式：16 位无符号单通道。
        constexpr wgpu::TextureFormat kImageFormat = wgpu::TextureFormat::R16Uint;
        /// @brief 8 位无符号图像的纹理格式（位深 ≤ 8 的 TIFF / DICOM）。
        constexpr wgpu::TextureFormat kImage8Format = wgpu::TextureFormat::R8Uint;
        /// @brief 浮点图像的纹理格式：用 R32Uint 存 float 的位模式，着色器 bitcast。
        constexpr wgpu::TextureFormat kFloatImageFormat = wgpu::TextureFormat::R32Uint;

        /// @brief 顶点步长：pos.xy + uv.xy = 4 个 float。
        constexpr uint64_t kVertexStride = sizeof(float) * 4;

    } // namespace

    ImageRenderer::ImageRenderer(Context &context) : context_(context) {}

    ImageRenderer::~ImageRenderer() = default;

    std::expected<void, std::string> ImageRenderer::init()
    {
        const auto wgsl = ReadShaderSource("image.wgsl");
        if (!wgsl)
        {
            return std::unexpected(std::format("加载 image.wgsl 失败：{}", wgsl.error()));
        }
        // 顶点缓冲：4 个顶点 × 4 个 float
        {
            wgpu::BufferDescriptor desc{
                .usage = wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst,
                .size = kVertexStride * 4,
            };
            vertex_buffer_ = context_.device.CreateBuffer(&desc);
        }
        // 索引缓冲：固定 6 个索引，创建后写入一次
        {
            wgpu::BufferDescriptor desc{
                .usage = wgpu::BufferUsage::Index | wgpu::BufferUsage::CopyDst,
                .size = kQuadIndices.size() * sizeof(uint16_t),
            };
            index_buffer_ = context_.device.CreateBuffer(&desc);
            context_.device.GetQueue().WriteBuffer(index_buffer_, 0, kQuadIndices.data(),
                                                   kQuadIndices.size() * sizeof(uint16_t));
        }
        // uniform 缓冲：窗宽窗位参数
        {
            wgpu::BufferDescriptor desc{
                .usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst,
                .size = sizeof(WindowParams),
            };
            params_buffer_ = context_.device.CreateBuffer(&desc);
        }

        // 缓冲创建完成后再创建管线（create_pipelines 会引用 params_buffer_）
        if (!vertex_buffer_ || !index_buffer_ || !params_buffer_)
        {
            return std::unexpected(std::string("创建图形缓冲失败（显存不足或设备丢失）"));
        }
        if (auto pipelines = create_pipelines(wgsl.value()); !pipelines)
        {
            return std::unexpected(pipelines.error());
        }

        // 细节纹理数组：默认按整数 R16Uint 创建（128 MB）；浮点图像首次上传时
        // 会重建为 R32Uint（256 MB）。
        if (auto detail = ensure_detail_texture(false); !detail)
        {
            return std::unexpected(detail.error());
        }
        return {};
    }

    std::expected<void, std::string> ImageRenderer::ensure_detail_texture(bool is_float)
    {
        if (detail_texture_ && detail_is_float_ == is_float)
        {
            return {};
        }

        wgpu::TextureDescriptor desc{
            .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
            .dimension = wgpu::TextureDimension::e2D,
            .size = {.width = kDetailLayerSize,
                     .height = kDetailLayerSize,
                     .depthOrArrayLayers = kDetailLayerCount},
            .format = is_float ? kFloatImageFormat : kImageFormat,
            .mipLevelCount = 1,
            .sampleCount = 1,
        };
        wgpu::Texture texture = context_.device.CreateTexture(&desc);
        if (!texture)
        {
            return std::unexpected(std::string("创建细节纹理失败（显存不足或设备丢失）"));
        }
        const wgpu::TextureViewDescriptor view_desc{
            .dimension = wgpu::TextureViewDimension::e2DArray,
        };
        const wgpu::BindGroupEntry entry{.binding = 0,
                                         .textureView = texture.CreateView(&view_desc)};
        const wgpu::BindGroupDescriptor bg_desc{
            .layout = image_pipeline_.GetBindGroupLayout(2),
            .entryCount = 1,
            .entries = &entry,
        };
        wgpu::BindGroup bind_group = context_.device.CreateBindGroup(&bg_desc);
        if (!bind_group)
        {
            return std::unexpected(std::string("创建细节绑定组失败（显存不足或设备丢失）"));
        }

        detail_texture_ = std::move(texture);
        detail_bind_group_ = std::move(bind_group);
        detail_is_float_ = is_float;
        clear_detail();
        return {};
    }

    void ImageRenderer::resize(double css_width, double css_height)
    {
        css_width_ = css_width;
        css_height_ = css_height;
        update_quad();
    }

    std::expected<void, std::string> ImageRenderer::upload(
        uint32_t image_width, uint32_t image_height, std::span<const uint16_t> pixels,
        std::optional<std::pair<uint32_t, uint32_t>> data_size, uint32_t bits_per_sample)
    {
        auto prepared = prepare_texture_u16(image_width, image_height, pixels, data_size,
                                            bits_per_sample, context_.max_texture_dimension);
        if (!prepared)
        {
            return std::unexpected(prepared.error());
        }
        return upload_prepared(*prepared);
    }

    std::expected<void, std::string>
    ImageRenderer::upload_prepared(const PreparedTexture &prepared)
    {
        if (prepared.levels.empty() || prepared.width == 0 || prepared.height == 0)
        {
            return std::unexpected(std::string("预处理纹理为空"));
        }
        if (prepared.width > context_.max_texture_dimension ||
            prepared.height > context_.max_texture_dimension)
        {
            return std::unexpected(std::format("纹理尺寸 {}×{} 超过设备上限 {}", prepared.width,
                                               prepared.height,
                                               context_.max_texture_dimension));
        }
        // 整数图像用 R16Uint 细节纹理（128 MB），浮点用 R32Uint（256 MB）。
        if (auto detail = ensure_detail_texture(prepared.type == TextureDataType::F32); !detail)
        {
            return std::unexpected(detail.error());
        }

        wgpu::TextureFormat format = kImageFormat;
        switch (prepared.type)
        {
        case TextureDataType::U8:
            format = kImage8Format;
            break;
        case TextureDataType::U16:
            format = kImageFormat;
            break;
        case TextureDataType::F32:
            format = kFloatImageFormat;
            break;
        }

        const uint32_t bytes_per_pixel = prepared.bytes_per_pixel();
        wgpu::TextureDescriptor texDesc{
            .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
            .dimension = wgpu::TextureDimension::e2D,
            .size = {.width = prepared.width,
                     .height = prepared.height,
                     .depthOrArrayLayers = 1},
            .format = format,
            .mipLevelCount = static_cast<uint32_t>(prepared.levels.size()),
            .sampleCount = 1,
        };

        wgpu::Texture new_texture;
        try
        {
            new_texture = context_.device.CreateTexture(&texDesc);
            if (!new_texture)
            {
                return std::unexpected(std::string("创建图像纹理失败（显存不足或设备丢失）"));
            }
            for (uint32_t level = 0; level < prepared.levels.size(); ++level)
            {
                const uint32_t level_width = prepared.level_width(level);
                const uint32_t level_height = prepared.level_height(level);
                const size_t expected = static_cast<size_t>(level_width) * level_height *
                                        bytes_per_pixel;
                const std::vector<uint8_t> &data = prepared.levels[level];
                if (data.size() < expected)
                {
                    return std::unexpected(std::format("第 {} 层 mipmap 数据长度不足", level));
                }
                const wgpu::TexelCopyTextureInfo destination{
                    .texture = new_texture,
                    .mipLevel = level,
                };
                const wgpu::TexelCopyBufferLayout layout{
                    .offset = 0,
                    .bytesPerRow = level_width * bytes_per_pixel,
                    .rowsPerImage = level_height,
                };
                const wgpu::Extent3D write_size{
                    .width = level_width, .height = level_height, .depthOrArrayLayers = 1};
                context_.device.GetQueue().WriteTexture(&destination, data.data(), data.size(),
                                                        &layout, &write_size);
            }
        }
        catch (const std::bad_alloc &)
        {
            return std::unexpected(std::string("内存不足：创建纹理时分配失败"));
        }

        const wgpu::BindGroupEntry entry{.binding = 0,
                                         .textureView = new_texture.CreateView()};
        const wgpu::BindGroupDescriptor bgDesc{
            .layout = image_pipeline_.GetBindGroupLayout(1),
            .entryCount = 1,
            .entries = &entry,
        };
        wgpu::BindGroup new_bind_group = context_.device.CreateBindGroup(&bgDesc);
        if (!new_bind_group)
        {
            return std::unexpected(std::string("创建纹理绑定组失败（显存不足或设备丢失）"));
        }

        image_texture_ = std::move(new_texture);
        image_bind_group_ = std::move(new_bind_group);
        image_width_ = prepared.image_width;
        image_height_ = prepared.image_height;
        preview_scale_ = prepared.preview_scale;
        params_.source_width = static_cast<float>(prepared.image_width);
        params_.source_height = static_cast<float>(prepared.image_height);
        params_.value_type = prepared.type == TextureDataType::F32 ? 1.0f : 0.0f;
        clear_detail();
        update_quad();
        return {};
    }

    std::expected<void, std::string> ImageRenderer::upload_float(
        uint32_t image_width, uint32_t image_height, std::span<const float> pixels,
        std::optional<std::pair<uint32_t, uint32_t>> data_size)
    {
        auto prepared = prepare_texture_f32(image_width, image_height, pixels, data_size,
                                            context_.max_texture_dimension);
        if (!prepared)
        {
            return std::unexpected(prepared.error());
        }
        return upload_prepared(*prepared);
    }

    std::expected<void, std::string> ImageRenderer::upload_detail(
        uint32_t layer, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
        std::span<const uint16_t> pixels)
    {
        (void)x;
        (void)y;
        if (layer >= kDetailLayerCount)
        {
            return std::unexpected(std::format("细节层号越界：{}", layer));
        }
        if (width == 0 || height == 0 || width > kDetailLayerSize || height > kDetailLayerSize)
        {
            return std::unexpected(
                std::format("细节区域尺寸 {}×{} 非法（上限 {}）", width, height, kDetailLayerSize));
        }
        if (pixels.size() < static_cast<size_t>(width) * height)
        {
            return std::unexpected(std::string("细节像素数据长度不足"));
        }
        if (auto detail = ensure_detail_texture(false); !detail)
        {
            return std::unexpected(detail.error());
        }
        const wgpu::TexelCopyTextureInfo destination{
            .texture = detail_texture_,
            .origin = {0, 0, layer},
        };
        const wgpu::TexelCopyBufferLayout layout{
            .offset = 0,
            .bytesPerRow = width * static_cast<uint32_t>(sizeof(uint16_t)),
            .rowsPerImage = height,
        };
        const wgpu::Extent3D size{.width = width, .height = height, .depthOrArrayLayers = 1};
        context_.device.GetQueue().WriteTexture(
            &destination, pixels.data(),
            static_cast<size_t>(width) * height * sizeof(uint16_t), &layout, &size);
        return {};
    }

    std::expected<void, std::string> ImageRenderer::upload_detail_float(
        uint32_t layer, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
        std::span<const float> pixels)
    {
        (void)x;
        (void)y;
        if (layer >= kDetailLayerCount)
        {
            return std::unexpected(std::format("细节层号越界：{}", layer));
        }
        if (width == 0 || height == 0 || width > kDetailLayerSize || height > kDetailLayerSize)
        {
            return std::unexpected(
                std::format("浮点细节区域尺寸 {}×{} 非法（上限 {}）", width, height, kDetailLayerSize));
        }
        if (pixels.size() < static_cast<size_t>(width) * height)
        {
            return std::unexpected(std::string("浮点细节像素数据长度不足"));
        }
        if (auto detail = ensure_detail_texture(true); !detail)
        {
            return std::unexpected(detail.error());
        }
        const wgpu::TexelCopyTextureInfo destination{
            .texture = detail_texture_,
            .origin = {0, 0, layer},
        };
        const wgpu::TexelCopyBufferLayout layout{
            .offset = 0,
            .bytesPerRow = width * static_cast<uint32_t>(sizeof(float)),
            .rowsPerImage = height,
        };
        const wgpu::Extent3D size{.width = width, .height = height, .depthOrArrayLayers = 1};
        context_.device.GetQueue().WriteTexture(&destination, pixels.data(),
                                                pixels.size() * sizeof(float), &layout, &size);
        return {};
    }

    void ImageRenderer::set_detail_entries(std::span<const DetailLayer> entries)
    {
        for (uint32_t i = 0; i < kDetailLayerCount; ++i)
        {
            params_.detail_layers[i] = -1.0f;
            for (uint32_t j = 0; j < 4; ++j)
            {
                params_.detail_rects[i][j] = 0.0f;
            }
        }
        for (size_t i = 0; i < entries.size() && i < kDetailLayerCount; ++i)
        {
            const DetailLayer &entry = entries[i];
            if (entry.layer < 0 || entry.width == 0 || entry.height == 0)
            {
                continue;
            }
            params_.detail_layers[i] = static_cast<float>(entry.layer);
            params_.detail_rects[i][0] = static_cast<float>(entry.x);
            params_.detail_rects[i][1] = static_cast<float>(entry.y);
            params_.detail_rects[i][2] = static_cast<float>(entry.width);
            params_.detail_rects[i][3] = static_cast<float>(entry.height);
        }
    }

    void ImageRenderer::clear_detail()
    {
        for (uint32_t i = 0; i < kDetailLayerCount; ++i)
        {
            params_.detail_layers[i] = -1.0f;
        }
    }
    void ImageRenderer::set_window(double level, double width)
    {
        params_.level = static_cast<float>(level);
        params_.width = static_cast<float>(width);
    }

    void ImageRenderer::set_voi_mode(VoiMode mode)
    {
        switch (mode)
        {
        case VoiMode::Simplified:
            params_.mode = 0.0f;
            break;
        case VoiMode::Dicom:
            params_.mode = 1.0f;
            break;
        case VoiMode::Sigmoid:
            params_.mode = 2.0f;
            break;
        }
    }

    void ImageRenderer::set_invert(bool invert)
    {
        params_.invert = invert ? 1.0f : 0.0f;
    }

    void ImageRenderer::set_interpolation(bool linear)
    {
        params_.linear = linear ? 1.0f : 0.0f;
    }

    void ImageRenderer::set_orientation(const Orientation &orientation)
    {
        orientation_ = orientation;
        params_.transform = static_cast<float>(encode_orientation(orientation));
        update_quad();
    }

    void ImageRenderer::set_transform(const Viewport &vp)
    {
        viewport_ = vp;
        update_quad();
    }

    void ImageRenderer::record(wgpu::RenderPassEncoder &pass)
    {
        if (!image_bind_group_)
        {
            return;
        }
        context_.device.GetQueue().WriteBuffer(params_buffer_, 0, &params_, sizeof(params_));
        pass.SetPipeline(image_pipeline_);
        pass.SetVertexBuffer(0, vertex_buffer_);
        pass.SetIndexBuffer(index_buffer_, wgpu::IndexFormat::Uint16);
        pass.SetBindGroup(0, params_bind_group_);
        pass.SetBindGroup(1, image_bind_group_);
        pass.SetBindGroup(2, detail_bind_group_);
        pass.DrawIndexed(static_cast<uint32_t>(kQuadIndices.size()));
    }

    std::expected<void, std::string>
    ImageRenderer::create_pipelines(std::string_view image_wgsl)
    {
        wgpu::ShaderSourceWGSL source{{.code = image_wgsl.data()}};
        wgpu::ShaderModuleDescriptor moduleDesc{.nextInChain = &source};
        wgpu::ShaderModule module = context_.device.CreateShaderModule(&moduleDesc);
        if (!module)
        {
            return std::unexpected(std::string("创建着色器模块失败（WGSL 编译失败或设备丢失）"));
        }

        // group 0：窗宽窗位 uniform
        wgpu::BindGroupLayoutEntry uniformEntry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Fragment,
            .buffer = {.type = wgpu::BufferBindingType::Uniform,
                       .minBindingSize = sizeof(WindowParams)},
        };
        wgpu::BindGroupLayoutDescriptor uniformLayoutDesc{.entryCount = 1, .entries = &uniformEntry};
        wgpu::BindGroupLayout uniformLayout =
            context_.device.CreateBindGroupLayout(&uniformLayoutDesc);

        // group 1：16 位整数纹理
        wgpu::BindGroupLayoutEntry textureEntry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Fragment,
            .texture = {.sampleType = wgpu::TextureSampleType::Uint},
        };
        wgpu::BindGroupLayoutDescriptor textureLayoutDesc{.entryCount = 1, .entries = &textureEntry};
        wgpu::BindGroupLayout textureLayout =
            context_.device.CreateBindGroupLayout(&textureLayoutDesc);

        wgpu::BindGroupLayoutEntry detailTextureEntry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Fragment,
            .texture = {.sampleType = wgpu::TextureSampleType::Uint,
                        .viewDimension = wgpu::TextureViewDimension::e2DArray},
        };
        wgpu::BindGroupLayoutDescriptor detailTextureLayoutDesc{
            .entryCount = 1, .entries = &detailTextureEntry};
        wgpu::BindGroupLayout detailTextureLayout =
            context_.device.CreateBindGroupLayout(&detailTextureLayoutDesc);
        if (!uniformLayout || !textureLayout || !detailTextureLayout)
        {
            return std::unexpected(std::string("创建绑定组布局失败（设备丢失）"));
        }
        const std::array<wgpu::BindGroupLayout, 3> layouts = {uniformLayout, textureLayout,
                                                               detailTextureLayout};
        wgpu::PipelineLayoutDescriptor layoutDesc{
            .bindGroupLayoutCount = layouts.size(),
            .bindGroupLayouts = layouts.data(),
        };
        wgpu::PipelineLayout pipelineLayout = context_.device.CreatePipelineLayout(&layoutDesc);
        if (!pipelineLayout)
        {
            return std::unexpected(std::string("创建管线布局失败（设备丢失）"));
        }

        // group 0 的绑定（params_buffer_ 已在 init() 中创建；
        // params_bind_group_ 随后使用管线自带的布局创建）。
        const std::array<wgpu::VertexAttribute, 2> attributes = {
            wgpu::VertexAttribute{.format = wgpu::VertexFormat::Float32x2,
                                  .offset = 0,
                                  .shaderLocation = 0},
            wgpu::VertexAttribute{.format = wgpu::VertexFormat::Float32x2,
                                  .offset = 8,
                                  .shaderLocation = 1},
        };
        wgpu::VertexBufferLayout vertexLayout{
            .stepMode = wgpu::VertexStepMode::Vertex,
            .arrayStride = kVertexStride,
            .attributeCount = attributes.size(),
            .attributes = attributes.data(),
        };
        wgpu::VertexState vertexState{
            .module = module,
            .entryPoint = "vs",
            .bufferCount = 1,
            .buffers = &vertexLayout,
        };
        wgpu::ColorTargetState colorTarget{.format = context_.format};
        wgpu::FragmentState fragmentState{
            .module = module,
            .entryPoint = "fs",
            .targetCount = 1,
            .targets = &colorTarget,
        };
        wgpu::RenderPipelineDescriptor pipelineDesc{
            .layout = pipelineLayout,
            .vertex = vertexState,
            .fragment = &fragmentState,
        };
        image_pipeline_ = context_.device.CreateRenderPipeline(&pipelineDesc);
        if (!image_pipeline_)
        {
            return std::unexpected(std::string("创建渲染管线失败（着色器入口或设备丢失）"));
        }

        const wgpu::BindGroupEntry paramsEntry{
            .binding = 0,
            .buffer = params_buffer_,
            .size = sizeof(WindowParams),
        };
        const wgpu::BindGroupDescriptor paramsBgDesc{
            .layout = image_pipeline_.GetBindGroupLayout(0),
            .entryCount = 1,
            .entries = &paramsEntry,
        };
        params_bind_group_ = context_.device.CreateBindGroup(&paramsBgDesc);
        if (!params_bind_group_)
        {
            return std::unexpected(std::string("创建窗宽窗位绑定组失败（设备丢失）"));
        }
        return {};
    }

    void ImageRenderer::update_quad()
    {
        if (image_width_ == 0 || image_height_ == 0)
        {
            return;
        }
        const auto [display_width, display_height] =
            display_size(image_width_, image_height_, orientation_);
        const auto quad = quad_positions(viewport_.scale, viewport_.x, viewport_.y,
                                         static_cast<double>(display_width),
                                         static_cast<double>(display_height), css_width_,
                                         css_height_);
        const auto vertices = quad_vertex_buffer(quad);
        context_.device.GetQueue().WriteBuffer(vertex_buffer_, 0, vertices.data(),
                                               sizeof(float) * vertices.size());
    }
} // namespace voilut
