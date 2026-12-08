/// @file texture_prepare.h
/// @brief 纹理上传前的 CPU 预处理：降采样、8 位收窄与 mipmap 生成。
/// @details 不依赖 GPU / Dawn，放在 `voilut_model` 中，可在后台线程执行；
///          渲染器只负责把 `PreparedTexture` 的各层写入 GPU 纹理。

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "image_model.h"

namespace voilut
{
    /// @brief 预处理结果的像素类型。
    enum class TextureDataType : uint8_t
    {
        U8,
        U16,
        F32,
    };

    /// @brief 已准备好上传的纹理：基底层 + 完整 mipmap 链。
    struct PreparedTexture
    {
        TextureDataType type = TextureDataType::U16;
        uint32_t image_width = 0;   ///< 原图逻辑宽。
        uint32_t image_height = 0;  ///< 原图逻辑高。
        uint32_t preview_scale = 1; ///< 1 = 原始分辨率，>1 = 预览降采样倍数。
        uint32_t width = 0;         ///< 基底层宽。
        uint32_t height = 0;        ///< 基底层高。
        /// levels[0] 为基底层，其后每层由上一层 2×2 盒式滤波得到；
        /// 每层为紧密打包的原始字节（U8 / U16 / F32）。
        std::vector<std::vector<std::uint8_t>> levels;

        /// @brief 每像素字节数（1 / 2 / 4）。
        [[nodiscard]] uint32_t bytes_per_pixel() const noexcept;

        /// @brief 第 `level` 层的宽（与 2×2 下采样规则一致）。
        [[nodiscard]] uint32_t level_width(uint32_t level) const noexcept;

        /// @brief 第 `level` 层的高。
        [[nodiscard]] uint32_t level_height(uint32_t level) const noexcept;
    };

    /// @brief 预处理整数像素（8 位无符号可收窄为 U8，其余为 U16）。
    /// @param image_width 原图逻辑宽。
    /// @param image_height 原图逻辑高。
    /// @param pixels 行优先像素；可以是全图，也可以是已降采样的预览数据。
    /// @param data_size 预览数据尺寸；为空时按原图尺寸，超过上限时自动盒式降采样。
    /// @param bits_per_sample 有效位深；`1..8` 且无符号偏移时可生成 U8。
    /// @param max_texture_dimension 设备允许的最大纹理边长。
    /// @return 预处理结果；尺寸非法 / 数据不足 / 内存不足时返回错误说明。
    [[nodiscard]] std::expected<PreparedTexture, std::string> prepare_texture_u16(
        uint32_t image_width, uint32_t image_height, std::span<const uint16_t> pixels,
        std::optional<std::pair<uint32_t, uint32_t>> data_size, uint32_t bits_per_sample,
        uint32_t max_texture_dimension);

    /// @brief 预处理 32 位浮点像素（R32Uint 存位模式）。
    [[nodiscard]] std::expected<PreparedTexture, std::string> prepare_texture_f32(
        uint32_t image_width, uint32_t image_height, std::span<const float> pixels,
        std::optional<std::pair<uint32_t, uint32_t>> data_size, uint32_t max_texture_dimension);

    /// @brief 按 `DecodedImage` 的像素类型与预览尺寸准备纹理。
    /// @param image 已解码图像（使用其中保存的当前帧）。
    /// @param frame 帧序号（`image.stored_frame`）。
    /// @param max_texture_dimension 设备允许的最大纹理边长。
    [[nodiscard]] std::expected<PreparedTexture, std::string> prepare_decoded_image(
        const DecodedImage &image, uint32_t frame, uint32_t max_texture_dimension);
} // namespace voilut
