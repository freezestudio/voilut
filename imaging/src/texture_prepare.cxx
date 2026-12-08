/// @file texture_prepare.cxx
/// @brief 纹理上传前的 CPU 预处理实现（降采样 / 8 位收窄 / mipmap）。

#include "texture_prepare.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <new>

namespace voilut
{
    namespace
    {
        uint32_t mip_level_count(uint32_t width, uint32_t height) noexcept
        {
            uint32_t levels = 1;
            for (uint32_t size = std::max(width, height); size > 1; size /= 2)
            {
                ++levels;
            }
            return levels;
        }

        std::vector<uint16_t> downsample_2x2_u16(std::span<const uint16_t> src,
                                                 uint32_t src_width, uint32_t src_height,
                                                 uint32_t &out_width, uint32_t &out_height)
        {
            out_width = std::max(1u, src_width / 2);
            out_height = std::max(1u, src_height / 2);
            std::vector<uint16_t> dst(static_cast<size_t>(out_width) * out_height);
            for (uint32_t y = 0; y < out_height; ++y)
            {
                const uint32_t y0 = std::min(y * 2, src_height - 1);
                const uint32_t y1 = std::min(y * 2 + 1, src_height - 1);
                for (uint32_t x = 0; x < out_width; ++x)
                {
                    const uint32_t x0 = std::min(x * 2, src_width - 1);
                    const uint32_t x1 = std::min(x * 2 + 1, src_width - 1);
                    const uint32_t sum = src[static_cast<size_t>(y0) * src_width + x0] +
                                         src[static_cast<size_t>(y0) * src_width + x1] +
                                         src[static_cast<size_t>(y1) * src_width + x0] +
                                         src[static_cast<size_t>(y1) * src_width + x1];
                    dst[static_cast<size_t>(y) * out_width + x] =
                        static_cast<uint16_t>((sum + 2) / 4);
                }
            }
            return dst;
        }

        std::vector<float> downsample_2x2_f32(std::span<const float> src, uint32_t src_width,
                                              uint32_t src_height, uint32_t &out_width,
                                              uint32_t &out_height)
        {
            out_width = std::max(1u, src_width / 2);
            out_height = std::max(1u, src_height / 2);
            std::vector<float> dst(static_cast<size_t>(out_width) * out_height);
            for (uint32_t y = 0; y < out_height; ++y)
            {
                const uint32_t y0 = std::min(y * 2, src_height - 1);
                const uint32_t y1 = std::min(y * 2 + 1, src_height - 1);
                for (uint32_t x = 0; x < out_width; ++x)
                {
                    const uint32_t x0 = std::min(x * 2, src_width - 1);
                    const uint32_t x1 = std::min(x * 2 + 1, src_width - 1);
                    const float sum = src[static_cast<size_t>(y0) * src_width + x0] +
                                      src[static_cast<size_t>(y0) * src_width + x1] +
                                      src[static_cast<size_t>(y1) * src_width + x0] +
                                      src[static_cast<size_t>(y1) * src_width + x1];
                    dst[static_cast<size_t>(y) * out_width + x] = sum / 4.0f;
                }
            }
            return dst;
        }

        std::vector<uint16_t> downsample_u16(std::span<const uint16_t> src, uint32_t src_width,
                                             uint32_t src_height, uint32_t factor,
                                             uint32_t &out_width, uint32_t &out_height)
        {
            out_width = std::max(1u, src_width / factor);
            out_height = std::max(1u, src_height / factor);
            std::vector<uint16_t> dst(static_cast<size_t>(out_width) * out_height);
            std::vector<uint64_t> sums(out_width);
            for (uint32_t oy = 0; oy < out_height; ++oy)
            {
                std::fill(sums.begin(), sums.end(), 0);
                const uint32_t y0 = oy * factor;
                const uint32_t y1 = std::min(y0 + factor, src_height);
                for (uint32_t y = y0; y < y1; ++y)
                {
                    const uint16_t *row = src.data() + static_cast<size_t>(y) * src_width;
                    for (uint32_t ox = 0; ox < out_width; ++ox)
                    {
                        const uint32_t x0 = ox * factor;
                        const uint32_t x1 = std::min(x0 + factor, src_width);
                        uint64_t sum = 0;
                        for (uint32_t x = x0; x < x1; ++x)
                        {
                            sum += row[x];
                        }
                        sums[ox] += sum;
                    }
                }
                for (uint32_t ox = 0; ox < out_width; ++ox)
                {
                    const uint32_t x0 = ox * factor;
                    const uint32_t x1 = std::min(x0 + factor, src_width);
                    const uint64_t count = static_cast<uint64_t>(y1 - y0) * (x1 - x0);
                    dst[static_cast<size_t>(oy) * out_width + ox] =
                        static_cast<uint16_t>((sums[ox] + count / 2) / count);
                }
            }
            return dst;
        }

        void narrow_u8(std::span<const uint16_t> src, std::span<uint8_t> dst)
        {
            const size_t count = std::min(src.size(), dst.size());
            for (size_t i = 0; i < count; ++i)
            {
                dst[i] = static_cast<uint8_t>(std::min<uint16_t>(src[i], 255));
            }
        }

        std::vector<uint8_t> downsample_u8(std::span<const uint16_t> src, uint32_t src_width,
                                           uint32_t src_height, uint32_t factor,
                                           uint32_t &out_width, uint32_t &out_height)
        {
            out_width = std::max(1u, src_width / factor);
            out_height = std::max(1u, src_height / factor);
            std::vector<uint8_t> dst(static_cast<size_t>(out_width) * out_height);
            std::vector<uint64_t> sums(out_width);
            for (uint32_t oy = 0; oy < out_height; ++oy)
            {
                std::fill(sums.begin(), sums.end(), 0);
                const uint32_t y0 = oy * factor;
                const uint32_t y1 = std::min(y0 + factor, src_height);
                for (uint32_t y = y0; y < y1; ++y)
                {
                    const uint16_t *row = src.data() + static_cast<size_t>(y) * src_width;
                    for (uint32_t ox = 0; ox < out_width; ++ox)
                    {
                        const uint32_t x0 = ox * factor;
                        const uint32_t x1 = std::min(x0 + factor, src_width);
                        uint64_t sum = 0;
                        for (uint32_t x = x0; x < x1; ++x)
                        {
                            sum += std::min<uint16_t>(row[x], 255);
                        }
                        sums[ox] += sum;
                    }
                }
                for (uint32_t ox = 0; ox < out_width; ++ox)
                {
                    const uint32_t x0 = ox * factor;
                    const uint32_t x1 = std::min(x0 + factor, src_width);
                    const uint64_t count = static_cast<uint64_t>(y1 - y0) * (x1 - x0);
                    dst[static_cast<size_t>(oy) * out_width + ox] = static_cast<uint8_t>(
                        std::min<uint64_t>((sums[ox] + count / 2) / count, 255));
                }
            }
            return dst;
        }

        std::vector<uint8_t> downsample_2x2_u8(std::span<const uint8_t> src, uint32_t src_width,
                                               uint32_t src_height, uint32_t &out_width,
                                               uint32_t &out_height)
        {
            out_width = std::max(1u, src_width / 2);
            out_height = std::max(1u, src_height / 2);
            std::vector<uint8_t> dst(static_cast<size_t>(out_width) * out_height);
            for (uint32_t y = 0; y < out_height; ++y)
            {
                const uint32_t y0 = std::min(y * 2, src_height - 1);
                const uint32_t y1 = std::min(y * 2 + 1, src_height - 1);
                for (uint32_t x = 0; x < out_width; ++x)
                {
                    const uint32_t x0 = std::min(x * 2, src_width - 1);
                    const uint32_t x1 = std::min(x * 2 + 1, src_width - 1);
                    const uint32_t sum = src[static_cast<size_t>(y0) * src_width + x0] +
                                         src[static_cast<size_t>(y0) * src_width + x1] +
                                         src[static_cast<size_t>(y1) * src_width + x0] +
                                         src[static_cast<size_t>(y1) * src_width + x1];
                    dst[static_cast<size_t>(y) * out_width + x] =
                        static_cast<uint8_t>((sum + 2) / 4);
                }
            }
            return dst;
        }

        std::vector<float> downsample_f32(std::span<const float> src, uint32_t src_width,
                                          uint32_t src_height, uint32_t factor,
                                          uint32_t &out_width, uint32_t &out_height)
        {
            out_width = std::max(1u, src_width / factor);
            out_height = std::max(1u, src_height / factor);
            std::vector<float> dst(static_cast<size_t>(out_width) * out_height);
            std::vector<double> sums(out_width);
            for (uint32_t oy = 0; oy < out_height; ++oy)
            {
                std::fill(sums.begin(), sums.end(), 0.0);
                const uint32_t y0 = oy * factor;
                const uint32_t y1 = std::min(y0 + factor, src_height);
                for (uint32_t y = y0; y < y1; ++y)
                {
                    const float *row = src.data() + static_cast<size_t>(y) * src_width;
                    for (uint32_t ox = 0; ox < out_width; ++ox)
                    {
                        const uint32_t x0 = ox * factor;
                        const uint32_t x1 = std::min(x0 + factor, src_width);
                        double sum = 0.0;
                        for (uint32_t x = x0; x < x1; ++x)
                        {
                            sum += row[x];
                        }
                        sums[ox] += sum;
                    }
                }
                for (uint32_t ox = 0; ox < out_width; ++ox)
                {
                    const uint32_t x0 = ox * factor;
                    const uint32_t x1 = std::min(x0 + factor, src_width);
                    const double count = static_cast<double>(y1 - y0) * (x1 - x0);
                    dst[static_cast<size_t>(oy) * out_width + ox] =
                        static_cast<float>(sums[ox] / count);
                }
            }
            return dst;
        }

        void append_bytes(std::vector<std::vector<uint8_t>> &levels,
                          std::span<const uint8_t> data)
        {
            levels.emplace_back(data.begin(), data.end());
        }

        void append_u16(std::vector<std::vector<uint8_t>> &levels,
                        std::span<const uint16_t> data)
        {
            const auto *begin = reinterpret_cast<const uint8_t *>(data.data());
            levels.emplace_back(begin, begin + data.size() * sizeof(uint16_t));
        }

        void append_f32(std::vector<std::vector<uint8_t>> &levels,
                        std::span<const float> data)
        {
            const auto *begin = reinterpret_cast<const uint8_t *>(data.data());
            levels.emplace_back(begin, begin + data.size() * sizeof(float));
        }
    } // namespace

    uint32_t PreparedTexture::bytes_per_pixel() const noexcept
    {
        switch (type)
        {
        case TextureDataType::U8:
            return 1;
        case TextureDataType::U16:
            return 2;
        case TextureDataType::F32:
            return 4;
        }
        return 2;
    }

    uint32_t PreparedTexture::level_width(uint32_t level) const noexcept
    {
        return level >= 32 ? 1 : std::max(1u, width >> level);
    }

    uint32_t PreparedTexture::level_height(uint32_t level) const noexcept
    {
        return level >= 32 ? 1 : std::max(1u, height >> level);
    }

    std::expected<PreparedTexture, std::string> prepare_texture_u16(
        uint32_t image_width, uint32_t image_height, std::span<const uint16_t> pixels,
        std::optional<std::pair<uint32_t, uint32_t>> data_size, uint32_t bits_per_sample,
        uint32_t max_texture_dimension)
    {
        if (image_width == 0 || image_height == 0 || max_texture_dimension == 0)
        {
            return std::unexpected(std::string("纹理尺寸为 0"));
        }
        try
        {
            const bool use_u8 = bits_per_sample > 0 && bits_per_sample <= 8;
            PreparedTexture out;
            out.type = use_u8 ? TextureDataType::U8 : TextureDataType::U16;
            out.image_width = image_width;
            out.image_height = image_height;

            uint32_t base_width = image_width;
            uint32_t base_height = image_height;
            uint32_t preview_scale = 1;
            std::span<const uint16_t> base16 = pixels;
            std::vector<uint16_t> reduced16;
            std::vector<uint8_t> base8;

            if (data_size)
            {
                base_width = data_size->first;
                base_height = data_size->second;
                if (base_width == 0 || base_height == 0 ||
                    base_width > max_texture_dimension || base_height > max_texture_dimension)
                {
                    return std::unexpected(std::format(
                        "预览纹理尺寸 {}×{} 非法（上限 {}）", base_width, base_height,
                        max_texture_dimension));
                }
                const size_t count = static_cast<size_t>(base_width) * base_height;
                if (pixels.size() < count)
                {
                    return std::unexpected(std::string("预览像素数据长度不足"));
                }
                base16 = pixels.first(count);
                preview_scale = std::max(
                    1u, static_cast<uint32_t>(std::lround(
                            static_cast<double>(image_width) / base_width)));
            }
            else if (image_width > max_texture_dimension ||
                     image_height > max_texture_dimension)
            {
                const uint32_t factor = std::max(
                    (image_width + max_texture_dimension - 1) / max_texture_dimension,
                    (image_height + max_texture_dimension - 1) / max_texture_dimension);
                uint32_t reduced_width = 1;
                uint32_t reduced_height = 1;
                if (use_u8)
                {
                    base8 = downsample_u8(pixels, image_width, image_height, factor,
                                          reduced_width, reduced_height);
                }
                else
                {
                    reduced16 = downsample_u16(pixels, image_width, image_height, factor,
                                               reduced_width, reduced_height);
                    base16 = reduced16;
                }
                base_width = reduced_width;
                base_height = reduced_height;
                preview_scale = factor;
            }
            else if (use_u8)
            {
                base8.resize(static_cast<size_t>(base_width) * base_height);
                narrow_u8(pixels, base8);
            }

            out.width = base_width;
            out.height = base_height;
            out.preview_scale = preview_scale;
            const uint32_t level_count = mip_level_count(base_width, base_height);
            out.levels.reserve(level_count);

            if (use_u8)
            {
                if (base8.empty())
                {
                    base8.resize(static_cast<size_t>(base_width) * base_height);
                    narrow_u8(base16, base8);
                }
                append_bytes(out.levels, base8);
                std::span<const uint8_t> source = base8;
                uint32_t source_width = base_width;
                uint32_t source_height = base_height;
                std::vector<uint8_t> next;
                for (uint32_t level = 1; level < level_count; ++level)
                {
                    uint32_t level_width = 1;
                    uint32_t level_height = 1;
                    next = downsample_2x2_u8(source, source_width, source_height, level_width,
                                             level_height);
                    append_bytes(out.levels, next);
                    source = next;
                    source_width = level_width;
                    source_height = level_height;
                }
            }
            else
            {
                if (base16.size() < static_cast<size_t>(base_width) * base_height)
                {
                    return std::unexpected(std::string("像素数据长度不足"));
                }
                append_u16(out.levels, base16);
                std::span<const uint16_t> source = base16;
                uint32_t source_width = base_width;
                uint32_t source_height = base_height;
                std::vector<uint16_t> next;
                for (uint32_t level = 1; level < level_count; ++level)
                {
                    uint32_t level_width = 1;
                    uint32_t level_height = 1;
                    next = downsample_2x2_u16(source, source_width, source_height, level_width,
                                              level_height);
                    append_u16(out.levels, next);
                    source = next;
                    source_width = level_width;
                    source_height = level_height;
                }
            }
            return out;
        }
        catch (const std::bad_alloc &)
        {
            return std::unexpected(std::string("内存不足：生成纹理 mipmap 时分配失败"));
        }
    }

    std::expected<PreparedTexture, std::string> prepare_texture_f32(
        uint32_t image_width, uint32_t image_height, std::span<const float> pixels,
        std::optional<std::pair<uint32_t, uint32_t>> data_size, uint32_t max_texture_dimension)
    {
        if (image_width == 0 || image_height == 0 || max_texture_dimension == 0)
        {
            return std::unexpected(std::string("浮点纹理尺寸为 0"));
        }
        try
        {
            PreparedTexture out;
            out.type = TextureDataType::F32;
            out.image_width = image_width;
            out.image_height = image_height;

            uint32_t base_width = image_width;
            uint32_t base_height = image_height;
            uint32_t preview_scale = 1;
            std::span<const float> base = pixels;
            std::vector<float> reduced;

            if (data_size)
            {
                base_width = data_size->first;
                base_height = data_size->second;
                if (base_width == 0 || base_height == 0 ||
                    base_width > max_texture_dimension || base_height > max_texture_dimension)
                {
                    return std::unexpected(std::format(
                        "浮点预览纹理尺寸 {}×{} 非法（上限 {}）", base_width, base_height,
                        max_texture_dimension));
                }
                const size_t count = static_cast<size_t>(base_width) * base_height;
                if (pixels.size() < count)
                {
                    return std::unexpected(std::string("浮点预览像素数据长度不足"));
                }
                base = pixels.first(count);
                preview_scale = std::max(
                    1u, static_cast<uint32_t>(std::lround(
                            static_cast<double>(image_width) / base_width)));
            }
            else if (image_width > max_texture_dimension ||
                     image_height > max_texture_dimension)
            {
                const uint32_t factor = std::max(
                    (image_width + max_texture_dimension - 1) / max_texture_dimension,
                    (image_height + max_texture_dimension - 1) / max_texture_dimension);
                uint32_t reduced_width = 1;
                uint32_t reduced_height = 1;
                reduced = downsample_f32(pixels, image_width, image_height, factor,
                                         reduced_width, reduced_height);
                base = reduced;
                base_width = reduced_width;
                base_height = reduced_height;
                preview_scale = factor;
            }

            out.width = base_width;
            out.height = base_height;
            out.preview_scale = preview_scale;
            const uint32_t level_count = mip_level_count(base_width, base_height);
            out.levels.reserve(level_count);
            if (base.size() < static_cast<size_t>(base_width) * base_height)
            {
                return std::unexpected(std::string("浮点像素数据长度不足"));
            }
            append_f32(out.levels, base);
            std::span<const float> source = base;
            uint32_t source_width = base_width;
            uint32_t source_height = base_height;
            std::vector<float> next;
            for (uint32_t level = 1; level < level_count; ++level)
            {
                uint32_t level_width = 1;
                uint32_t level_height = 1;
                next = downsample_2x2_f32(source, source_width, source_height, level_width,
                                          level_height);
                append_f32(out.levels, next);
                source = next;
                source_width = level_width;
                source_height = level_height;
            }
            return out;
        }
        catch (const std::bad_alloc &)
        {
            return std::unexpected(std::string("内存不足：生成浮点 mipmap 时分配失败"));
        }
    }

    std::expected<PreparedTexture, std::string> prepare_decoded_image(
        const DecodedImage &image, uint32_t frame, uint32_t max_texture_dimension)
    {
        if (image.meta.width == 0 || image.meta.height == 0)
        {
            return std::unexpected(std::string("图像尺寸为 0"));
        }
        std::optional<std::pair<uint32_t, uint32_t>> data_size;
        if (image.preview_width != 0)
        {
            data_size = std::pair<uint32_t, uint32_t>{image.preview_width, image.preview_height};
        }
        if (image.pixel_type == DecodedImage::PixelType::Float32)
        {
            const auto pixels = image.frame_floats(frame);
            if (pixels.empty())
            {
                return std::unexpected(std::string("浮点帧像素数据不可用"));
            }
            return prepare_texture_f32(image.meta.width, image.meta.height, pixels, data_size,
                                       max_texture_dimension);
        }
        const auto pixels = image.frame_pixels(frame);
        if (pixels.empty())
        {
            return std::unexpected(std::string("帧像素数据不可用"));
        }
        const uint32_t bits = fits_uint8_storage(image.meta, image.scale) ? 8u : 16u;
        return prepare_texture_u16(image.meta.width, image.meta.height, pixels, data_size, bits,
                                   max_texture_dimension);
    }
} // namespace voilut
