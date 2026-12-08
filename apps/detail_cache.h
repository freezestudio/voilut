/// @file detail_cache.h
/// @brief 细节区域的 LRU 缓存策略（不依赖 GPU / ImGui，可单测）。
/// @details 只负责“选层、覆盖判断、LRU 时间戳、按帧收集”；纹理数组由渲染器持有。

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "image_model.h"

namespace voilut::app
{
    /// @brief 一个已缓存的细节区域（纹理数组层）。
    struct DetailCacheEntry
    {
        voilut::Rect rect;       ///< 原图坐标矩形。
        int32_t layer = -1;      ///< 纹理数组层号；<0 表示无效。
        uint32_t frame = 0;      ///< 帧序号。
        uint64_t last_used = 0;  ///< LRU 时间戳。
        bool valid = false;      ///< 是否有效。
    };

    /// @brief 固定容量的细节区域 LRU 缓存。
    class DetailCache
    {
    public:
        static constexpr std::size_t kCapacity = 4;

        /// @brief 选一个层：优先空闲层，否则最久未使用层。
        [[nodiscard]] int32_t pick_layer() const noexcept
        {
            int32_t free_layer = -1;
            int32_t lru_layer = 0;
            uint64_t oldest = UINT64_MAX;
            for (std::size_t i = 0; i < entries_.size(); ++i)
            {
                const DetailCacheEntry &entry = entries_[i];
                if (!entry.valid)
                {
                    free_layer = static_cast<int32_t>(i);
                    break;
                }
                if (entry.last_used < oldest)
                {
                    oldest = entry.last_used;
                    lru_layer = static_cast<int32_t>(i);
                }
            }
            return free_layer >= 0 ? free_layer : lru_layer;
        }

        /// @brief 是否有同帧的有效层完整覆盖给定可见区域。
        [[nodiscard]] bool covers(double x0, double y0, double x1, double y1,
                                  uint32_t frame) const noexcept
        {
            for (const DetailCacheEntry &entry : entries_)
            {
                if (!entry.valid || entry.layer < 0 || entry.frame != frame)
                {
                    continue;
                }
                if (entry.rect.x <= x0 + 0.5 && entry.rect.y <= y0 + 0.5 &&
                    entry.rect.x + entry.rect.width >= x1 - 0.5 &&
                    entry.rect.y + entry.rect.height >= y1 - 0.5)
                {
                    return true;
                }
            }
            return false;
        }

        /// @brief 更新所有覆盖该区域的层的 LRU 时间戳。
        void touch_covering(double x0, double y0, double x1, double y1, uint32_t frame,
                            uint64_t tick) noexcept
        {
            for (DetailCacheEntry &entry : entries_)
            {
                if (!entry.valid || entry.layer < 0 || entry.frame != frame)
                {
                    continue;
                }
                if (entry.rect.x <= x0 + 0.5 && entry.rect.y <= y0 + 0.5 &&
                    entry.rect.x + entry.rect.width >= x1 - 0.5 &&
                    entry.rect.y + entry.rect.height >= y1 - 0.5)
                {
                    entry.last_used = tick;
                }
            }
        }

        /// @brief 把一块区域写入指定层（覆盖该层旧内容）。
        void store(int32_t layer, const voilut::Rect &rect, uint32_t frame,
                   uint64_t tick) noexcept
        {
            if (layer < 0 || static_cast<std::size_t>(layer) >= entries_.size())
            {
                return;
            }
            DetailCacheEntry &entry = entries_[static_cast<std::size_t>(layer)];
            entry.rect = rect;
            entry.layer = layer;
            entry.frame = frame;
            entry.last_used = tick;
            entry.valid = true;
        }

        /// @brief 清空全部缓存。
        void clear() noexcept { entries_ = {}; }

        /// @brief 收集指定帧的有效层（供渲染器写 uniform）。
        /// @param frame 当前帧。
        /// @param out 输出数组（容量至少 kCapacity）。
        /// @return 有效层数量。
        [[nodiscard]] std::size_t collect(uint32_t frame,
                                          std::span<DetailCacheEntry> out) const noexcept
        {
            std::size_t count = 0;
            for (const DetailCacheEntry &entry : entries_)
            {
                if (!entry.valid || entry.layer < 0 || entry.frame != frame ||
                    count >= out.size())
                {
                    continue;
                }
                out[count++] = entry;
            }
            return count;
        }

        /// @brief 只读访问全部层（测试 / 诊断用）。
        [[nodiscard]] const std::array<DetailCacheEntry, kCapacity> &entries() const noexcept
        {
            return entries_;
        }

    private:
        std::array<DetailCacheEntry, kCapacity> entries_{};
    };

    /// @brief 计算光标在细节区域内的像素下标（原图坐标 → 区域内行优先下标）。
    /// @param rect 细节区域（原图坐标，宽高为整数）。
    /// @param x 原图坐标 x（可为小数）。
    /// @param y 原图坐标 y。
    /// @param pixel_count 该层 CPU 像素数量（用于越界保护）。
    /// @return 有效下标；点不在区域内或下标越界时返回 `std::nullopt`。
    [[nodiscard]] inline std::optional<size_t> detail_pixel_index(
        const voilut::Rect &rect, double x, double y, size_t pixel_count) noexcept
    {
        if (rect.width < 1.0 || rect.height < 1.0 || x < rect.x || y < rect.y ||
            x >= rect.x + rect.width || y >= rect.y + rect.height)
        {
            return std::nullopt;
        }
        const size_t width = static_cast<size_t>(rect.width);
        const size_t height = static_cast<size_t>(rect.height);
        const size_t lx = static_cast<size_t>(std::floor(x - rect.x));
        const size_t ly = static_cast<size_t>(std::floor(y - rect.y));
        if (lx >= width || ly >= height)
        {
            return std::nullopt;
        }
        const size_t index = ly * width + lx;
        if (index >= pixel_count)
        {
            return std::nullopt;
        }
        return index;
    }

    /// @brief 计算下一次细节读取请求（缓存已覆盖可见区域时返回 nullopt）。
    /// @param cache 当前缓存。
    /// @param image_width 原图宽。
    /// @param image_height 原图高。
    /// @param x0 可见区域左上 x（原图坐标）。
    /// @param y0 可见区域左上 y。
    /// @param x1 可见区域右下 x。
    /// @param y1 可见区域右下 y。
    /// @param frame 当前帧。
    /// @param layer_size 细节纹理层边长（默认 2048）。
    /// @return 需要读取的区域；不需要读取（已缓存 / 空区域）时返回 `std::nullopt`。
    [[nodiscard]] inline std::optional<voilut::Rect> plan_detail_request(
        const DetailCache &cache, uint32_t image_width, uint32_t image_height, double x0,
        double y0, double x1, double y1, uint32_t frame, uint32_t layer_size = 2048)
    {
        if (image_width == 0 || image_height == 0)
        {
            return std::nullopt;
        }
        x0 = std::clamp(x0, 0.0, static_cast<double>(image_width));
        x1 = std::clamp(x1, 0.0, static_cast<double>(image_width));
        y0 = std::clamp(y0, 0.0, static_cast<double>(image_height));
        y1 = std::clamp(y1, 0.0, static_cast<double>(image_height));
        if (x1 - x0 < 1.0 || y1 - y0 < 1.0)
        {
            return std::nullopt;
        }
        if (cache.covers(x0, y0, x1, y1, frame))
        {
            return std::nullopt;
        }

        constexpr double kPrefetchMargin = 1.25;
        const uint32_t max_width = std::min(layer_size, image_width);
        const uint32_t max_height = std::min(layer_size, image_height);
        const uint32_t min_width = std::min<uint32_t>(256, max_width);
        const uint32_t min_height = std::min<uint32_t>(256, max_height);
        const uint32_t wanted_width = std::clamp<uint32_t>(
            static_cast<uint32_t>(std::ceil((x1 - x0) * kPrefetchMargin)), min_width,
            max_width);
        const uint32_t wanted_height = std::clamp<uint32_t>(
            static_cast<uint32_t>(std::ceil((y1 - y0) * kPrefetchMargin)), min_height,
            max_height);
        if (wanted_width == 0 || wanted_height == 0)
        {
            return std::nullopt;
        }

        const double center_x = (x0 + x1) * 0.5;
        const double center_y = (y0 + y1) * 0.5;
        auto align = [](double value) {
            return static_cast<uint32_t>(std::max(0.0, std::floor(value / 64.0) * 64.0));
        };
        uint32_t rx = align(center_x - wanted_width * 0.5);
        uint32_t ry = align(center_y - wanted_height * 0.5);
        rx = std::min(rx, image_width - wanted_width);
        ry = std::min(ry, image_height - wanted_height);
        return voilut::Rect{
            .x = static_cast<double>(rx),
            .y = static_cast<double>(ry),
            .width = static_cast<double>(wanted_width),
            .height = static_cast<double>(wanted_height),
        };
    }

    /// @brief 规划一批未覆盖的细节瓦片（大视口并行读取用）。
    /// @param cache 当前缓存。
    /// @param image_width 原图宽。
    /// @param image_height 原图高。
    /// @param x0 可见区域左上 x（原图坐标）。
    /// @param y0 可见区域左上 y。
    /// @param x1 可见区域右下 x。
    /// @param y1 可见区域右下 y。
    /// @param frame 当前帧。
    /// @param max_tiles 最多返回的瓦片数（通常为缓存容量）。
    /// @param layer_size 细节纹理层边长（默认 2048）。
    /// @return 未覆盖瓦片列表（按网格顺序，最多 max_tiles 个）。
    [[nodiscard]] inline std::vector<voilut::Rect> plan_detail_tiles(
        const DetailCache &cache, uint32_t image_width, uint32_t image_height, double x0,
        double y0, double x1, double y1, uint32_t frame, uint32_t max_tiles,
        uint32_t layer_size = 2048)
    {
        std::vector<voilut::Rect> tiles;
        if (image_width == 0 || image_height == 0 || layer_size == 0 || max_tiles == 0)
        {
            return tiles;
        }
        x0 = std::clamp(x0, 0.0, static_cast<double>(image_width));
        x1 = std::clamp(x1, 0.0, static_cast<double>(image_width));
        y0 = std::clamp(y0, 0.0, static_cast<double>(image_height));
        y1 = std::clamp(y1, 0.0, static_cast<double>(image_height));
        if (x1 - x0 < 1.0 || y1 - y0 < 1.0)
        {
            return tiles;
        }

        const uint32_t tile = layer_size;
        const uint32_t start_x = static_cast<uint32_t>(std::floor(x0 / tile)) * tile;
        const uint32_t start_y = static_cast<uint32_t>(std::floor(y0 / tile)) * tile;
        for (uint32_t ty = start_y; static_cast<double>(ty) < y1; ty += tile)
        {
            const uint32_t tile_height = std::min(tile, image_height - ty);
            if (tile_height == 0)
            {
                break;
            }
            for (uint32_t tx = start_x; static_cast<double>(tx) < x1; tx += tile)
            {
                const uint32_t tile_width = std::min(tile, image_width - tx);
                if (tile_width == 0)
                {
                    break;
                }
                if (!cache.covers(static_cast<double>(tx), static_cast<double>(ty),
                                  static_cast<double>(tx + tile_width),
                                  static_cast<double>(ty + tile_height), frame))
                {
                    tiles.push_back(voilut::Rect{
                        .x = static_cast<double>(tx),
                        .y = static_cast<double>(ty),
                        .width = static_cast<double>(tile_width),
                        .height = static_cast<double>(tile_height),
                    });
                    if (tiles.size() >= max_tiles)
                    {
                        return tiles;
                    }
                }
            }
        }
        return tiles;
    }

    /// @brief 为大视口规划下一块未覆盖的细节区域（按 layer_size 网格切分）。
    /// @param cache 当前缓存。
    /// @param image_width 原图宽。
    /// @param image_height 原图高。
    /// @param x0 可见区域左上 x（原图坐标）。
    /// @param y0 可见区域左上 y。
    /// @param x1 可见区域右下 x。
    /// @param y1 可见区域右下 y。
    /// @param frame 当前帧。
    /// @param layer_size 细节纹理层边长（默认 2048）。
    /// @return 下一块未覆盖区域；全部覆盖或区域非法时返回 `std::nullopt`。
    [[nodiscard]] inline std::optional<voilut::Rect> plan_detail_tile_request(
        const DetailCache &cache, uint32_t image_width, uint32_t image_height, double x0,
        double y0, double x1, double y1, uint32_t frame, uint32_t layer_size = 2048)
    {
        if (image_width == 0 || image_height == 0 || layer_size == 0)
        {
            return std::nullopt;
        }
        x0 = std::clamp(x0, 0.0, static_cast<double>(image_width));
        x1 = std::clamp(x1, 0.0, static_cast<double>(image_width));
        y0 = std::clamp(y0, 0.0, static_cast<double>(image_height));
        y1 = std::clamp(y1, 0.0, static_cast<double>(image_height));
        if (x1 - x0 < 1.0 || y1 - y0 < 1.0)
        {
            return std::nullopt;
        }

        const uint32_t tile = layer_size;
        const uint32_t start_x = static_cast<uint32_t>(std::floor(x0 / tile)) * tile;
        const uint32_t start_y = static_cast<uint32_t>(std::floor(y0 / tile)) * tile;
        for (uint32_t ty = start_y; static_cast<double>(ty) < y1; ty += tile)
        {
            const uint32_t tile_height = std::min(tile, image_height - ty);
            if (tile_height == 0)
            {
                break;
            }
            for (uint32_t tx = start_x; static_cast<double>(tx) < x1; tx += tile)
            {
                const uint32_t tile_width = std::min(tile, image_width - tx);
                if (tile_width == 0)
                {
                    break;
                }
                if (!cache.covers(static_cast<double>(tx), static_cast<double>(ty),
                                  static_cast<double>(tx + tile_width),
                                  static_cast<double>(ty + tile_height), frame))
                {
                    return voilut::Rect{
                        .x = static_cast<double>(tx),
                        .y = static_cast<double>(ty),
                        .width = static_cast<double>(tile_width),
                        .height = static_cast<double>(tile_height),
                    };
                }
            }
        }
        return std::nullopt;
    }
} // namespace voilut::app
