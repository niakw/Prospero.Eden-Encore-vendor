// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "common/scratch_buffer.h"
#include "video_core/engines/sw_blitter/blitter.h"
#include "video_core/engines/sw_blitter/converter.h"
#include "video_core/guest_memory.h"
#include "video_core/memory_manager.h"
#include "video_core/surface.h"
#include "video_core/textures/decoders.h"

namespace Tegra {
class MemoryManager;
}

using VideoCore::Surface::BytesPerBlock;
using VideoCore::Surface::PixelFormatFromRenderTargetFormat;

namespace Tegra::Engines::Blitter {

using namespace Texture;

namespace {

constexpr size_t ir_components = 4;

template <typename T>
void NearestNeighborRows(std::span<const T> input, std::span<T> output, u32 src_width,
                         u32 src_height, u32 dst_width, u32 dst_height, size_t components) {
    // Quantize each coordinate independently. Combining fractional Y with X
    // before flooring can select a different column (or even the next row).
    const u32 x_step = src_width / dst_width;
    const u32 x_remainder = src_width % dst_width;
    for (u32 y = 0; y < dst_height; ++y) {
        const size_t src_row = (static_cast<u64>(y) * src_height / dst_height) * src_width;
        const size_t dst_row = static_cast<size_t>(y) * dst_width;
        u32 src_x = 0;
        u64 x_error = 0;
        for (u32 x = 0; x < dst_width; ++x) {
            const size_t read_from = (src_row + src_x) * components;
            const size_t write_to = (dst_row + x) * components;
            std::memcpy(&output[write_to], &input[read_from], sizeof(T) * components);
            src_x += x_step;
            x_error += x_remainder;
            if (x_error >= dst_width) {
                x_error -= dst_width;
                ++src_x;
            }
        }
    }
}

void NearestNeighbor(std::span<const u8> input, std::span<u8> output, u32 src_width, u32 src_height,
                     u32 dst_width, u32 dst_height, size_t bpp) {
    NearestNeighborRows(input, output, src_width, src_height, dst_width, dst_height, bpp);
}

void NearestNeighborFast(std::span<const f32> input, std::span<f32> output, u32 src_width,
                         u32 src_height, u32 dst_width, u32 dst_height) {
    NearestNeighborRows(input, output, src_width, src_height, dst_width, dst_height, ir_components);
}

void Bilinear(std::span<const f32> input, std::span<f32> output, size_t src_width,
              size_t src_height, size_t dst_width, size_t dst_height) {
    const auto bilinear_sample = [](std::span<const f32> x0_y0, std::span<const f32> x1_y0,
                                    std::span<const f32> x0_y1, std::span<const f32> x1_y1,
                                    f32 weight_x, f32 weight_y) {
        std::array<f32, ir_components> result{};
        for (size_t i = 0; i < ir_components; i++) {
            const f32 a = std::lerp(x0_y0[i], x1_y0[i], weight_x);
            const f32 b = std::lerp(x0_y1[i], x1_y1[i], weight_x);
            result[i] = std::lerp(a, b, weight_y);
        }
        return result;
    };
    const f32 dx_du =
        dst_width > 1 ? static_cast<f32>(src_width - 1) / static_cast<f32>(dst_width - 1) : 0.f;
    const f32 dy_dv =
        dst_height > 1 ? static_cast<f32>(src_height - 1) / static_cast<f32>(dst_height - 1) : 0.f;
    for (u32 y = 0; y < dst_height; y++) {
        for (u32 x = 0; x < dst_width; x++) {
            const f32 x_low = std::floor(static_cast<f32>(x) * dx_du);
            const f32 y_low = std::floor(static_cast<f32>(y) * dy_dv);
            const f32 x_high = std::ceil(static_cast<f32>(x) * dx_du);
            const f32 y_high = std::ceil(static_cast<f32>(y) * dy_dv);
            const f32 weight_x = (static_cast<f32>(x) * dx_du) - x_low;
            const f32 weight_y = (static_cast<f32>(y) * dy_dv) - y_low;

            const auto read_src = [&](f32 in_x, f32 in_y) {
                // floor/ceil yield ordinary pixel coordinates, not fixed 32.32.
                // Interleaved RGBA pixels are row-major (y * width + x).
                const size_t read_from =
                    (static_cast<size_t>(in_y) * src_width + static_cast<size_t>(in_x)) *
                    ir_components;
                return std::span<const f32>(&input[read_from], ir_components);
            };

            auto x0_y0 = read_src(x_low, y_low);
            auto x1_y0 = read_src(x_high, y_low);
            auto x0_y1 = read_src(x_low, y_high);
            auto x1_y1 = read_src(x_high, y_high);

            const auto result = bilinear_sample(x0_y0, x1_y0, x0_y1, x1_y1, weight_x, weight_y);

            const size_t write_to = (y * dst_width + x) * ir_components;

            std::memcpy(&output[write_to], &result, sizeof(f32) * ir_components);
        }
    }
}

template <bool unpack>
void ProcessPitchLinear(std::span<const u8> input, std::span<u8> output, size_t extent_x,
                        size_t extent_y, u32 pitch, u32 x0, u32 y0, size_t bpp) {
    const size_t base_offset = x0 * bpp;
    const size_t copy_size = extent_x * bpp;
    for (size_t y = 0; y < extent_y; y++) {
        const size_t first_offset = (y + y0) * pitch + base_offset;
        const size_t second_offset = y * extent_x * bpp;
        u8* write_to = unpack ? &output[first_offset] : &output[second_offset];
        const u8* read_from = unpack ? &input[second_offset] : &input[first_offset];
        std::memcpy(write_to, read_from, copy_size);
    }
}

} // namespace

struct SoftwareBlitEngine::BlitEngineImpl {
    Common::ScratchBuffer<u8> tmp_buffer;
    Common::ScratchBuffer<u8> src_buffer;
    Common::ScratchBuffer<u8> dst_buffer;
    Common::ScratchBuffer<f32> intermediate_src;
    Common::ScratchBuffer<f32> intermediate_dst;
    ConverterFactory converter_factory;
};

SoftwareBlitEngine::SoftwareBlitEngine(MemoryManager& memory_manager_)
    : memory_manager{memory_manager_} {
    impl = std::make_unique<BlitEngineImpl>();
}

SoftwareBlitEngine::~SoftwareBlitEngine() = default;

bool SoftwareBlitEngine::Blit(Fermi2D::Surface& src, Fermi2D::Surface& dst,
                              Fermi2D::Config& config) {

    // The Maxwell 2D guest can supply signed rectangles and arbitrary
    // pitches. Never turn an empty/reversed region into a giant unsigned
    // allocation or let a software fallback index outside the image.
    // Keep this at the actual PS5 shipping blitter, not a generated variant.
    if (config.src_x0 < 0 || config.src_y0 < 0 ||
        config.dst_x0 < 0 || config.dst_y0 < 0 ||
        config.src_x1 <= config.src_x0 || config.src_y1 <= config.src_y0 ||
        config.dst_x1 <= config.dst_x0 || config.dst_y1 <= config.dst_y0 ||
        static_cast<u64>(config.src_x1) > src.width ||
        static_cast<u64>(config.src_y1) > src.height ||
        static_cast<u64>(config.dst_x1) > dst.width ||
        static_cast<u64>(config.dst_y1) > dst.height) {
        return false;
    }

    constexpr u64 MAX_SOFTWARE_BLIT_BYTES = 256ULL << 20;
    const u64 source_bpp = BytesPerBlock(PixelFormatFromRenderTargetFormat(src.format));
    const u64 target_bpp = BytesPerBlock(PixelFormatFromRenderTargetFormat(dst.format));
    const auto bounded_bytes = [](u64 width, u64 height, u64 bpp) {
        return width != 0 && height != 0 && bpp != 0 &&
               bpp <= MAX_SOFTWARE_BLIT_BYTES &&
               width <= MAX_SOFTWARE_BLIT_BYTES / bpp &&
               height <= MAX_SOFTWARE_BLIT_BYTES / (width * bpp);
    };
    const u64 source_width = static_cast<u64>(config.src_x1 - config.src_x0);
    const u64 source_height = static_cast<u64>(config.src_y1 - config.src_y0);
    const u64 target_width = static_cast<u64>(config.dst_x1 - config.dst_x0);
    const u64 target_height = static_cast<u64>(config.dst_y1 - config.dst_y0);
    if (!bounded_bytes(source_width, source_height, source_bpp) ||
        !bounded_bytes(target_width, target_height, target_bpp)) {
        return false;
    }
    // The conversion stage uses four f32 values per pixel, independent of
    // the source format's packed byte size.
    if ((src.format != dst.format || config.filter == Fermi2D::Filter::Bilinear) &&
        (!bounded_bytes(source_width, source_height, 4 * sizeof(f32)) ||
         !bounded_bytes(target_width, target_height, 4 * sizeof(f32)))) {
        return false;
    }
    const auto bounded_surface = [&](const Fermi2D::Surface& surface, u64 bpp) {
        if (!bounded_bytes(surface.width, surface.height, bpp) ||
            surface.depth == 0 ||
            surface.depth > MAX_SOFTWARE_BLIT_BYTES /
                (static_cast<u64>(surface.width) * surface.height * bpp)) {
            return false;
        }
        return surface.linear != Fermi2D::MemoryLayout::Pitch ||
               bounded_bytes(surface.pitch, surface.height, 1);
    };
    if (!bounded_surface(src, source_bpp) || !bounded_surface(dst, target_bpp) ||
        // A nonzero block-linear source layer needs source-origin Z semantics,
        // which NV50's depth-tiled source path does not expose here.
        (src.linear == Fermi2D::MemoryLayout::BlockLinear && src.layer != 0) ||
        // DST_LAYER is meaningful only for depth-tiled 3D destinations.
        (dst.linear == Fermi2D::MemoryLayout::BlockLinear && dst.layer != 0 &&
         (dst.block_depth == 0 || dst.layer >= dst.depth)) ||
        (src.linear == Fermi2D::MemoryLayout::Pitch &&
         static_cast<u64>(config.src_x1) * source_bpp > src.pitch) ||
        (dst.linear == Fermi2D::MemoryLayout::Pitch &&
         static_cast<u64>(config.dst_x1) * target_bpp > dst.pitch)) {
        return false;
    }

    // CalculateSize() aligns block-linear dimensions using u32 and then
    // multiplies them in u32. Checking only the unpadded image pixels above
    // does not prevent that product from wrapping (even to zero). Admit the
    // *full padded GOB backing* in u64 before calling the existing decoder.
    const auto checked_surface_size = [](const Fermi2D::Surface& surface,
                                         u32 bytes_per_pixel) -> std::optional<size_t> {
        constexpr u64 MAX_BYTES = 256ULL << 20;
        if (surface.linear == Fermi2D::MemoryLayout::Pitch) {
            const u64 bytes = static_cast<u64>(surface.pitch) * surface.height;
            if (bytes == 0 || bytes > MAX_BYTES) {
                return std::nullopt;
            }
            return static_cast<size_t>(bytes);
        }
        // The GOB decoder shifts by 9 + block_height + block_depth and
        // addresses the backing through 32-bit offsets. Unsupported block
        // geometry must never reach its unchecked shift/index arithmetic.
        if (surface.linear != Fermi2D::MemoryLayout::BlockLinear ||
            bytes_per_pixel == 0 || surface.width == 0 || surface.height == 0 ||
            surface.depth == 0 || surface.block_height > 5 || surface.block_depth > 5) {
            return std::nullopt;
        }
        const u64 width_bytes = static_cast<u64>(surface.width) * bytes_per_pixel;
        const u64 padded_width = (width_bytes + 63) & ~u64{63};
        const u64 gob_height = u64{8} << surface.block_height;
        const u64 gob_depth = u64{1} << surface.block_depth;
        const u64 padded_height =
            (static_cast<u64>(surface.height) + gob_height - 1) & ~(gob_height - 1);
        const u64 padded_depth =
            (static_cast<u64>(surface.depth) + gob_depth - 1) & ~(gob_depth - 1);
        if (padded_width == 0 || padded_height == 0 || padded_depth == 0 ||
            padded_width > MAX_BYTES / padded_height) {
            return std::nullopt;
        }
        const u64 slice_bytes = padded_width * padded_height;
        if (slice_bytes > MAX_BYTES / padded_depth) {
            return std::nullopt;
        }
        const auto checked_bytes = static_cast<size_t>(slice_bytes * padded_depth);
        // Protect the caller if the decoder's layout assumptions ever change:
        // a smaller wrapped return must never be used as a backing span.
        if (CalculateSize(true, bytes_per_pixel, surface.width, surface.height,
                          surface.depth, surface.block_height, surface.block_depth) !=
            checked_bytes) {
            return std::nullopt;
        }
        return checked_bytes;
    };

    const u32 src_extent_x = config.src_x1 - config.src_x0;
    const u32 src_extent_y = config.src_y1 - config.src_y0;

    const u32 dst_extent_x = config.dst_x1 - config.dst_x0;
    const u32 dst_extent_y = config.dst_y1 - config.dst_y0;
    if (src_extent_x == 0 || src_extent_y == 0 || dst_extent_x == 0 || dst_extent_y == 0) {
        // Nothing to blit; the resamplers below would also divide by a zero extent.
        return true;
    }
    // The extents come from guest registers; a wrapped subtraction (x1 < x0) yields a huge
    // unsigned extent whose staging allocation would not fit in memory. Real blits clip to the
    // surfaces, so refuse one that exceeds them.
    if (src_extent_x > src.width || src_extent_y > src.height || dst_extent_x > dst.width ||
        dst_extent_y > dst.height) {
        return false;
    }
    const auto src_bytes_per_pixel = BytesPerBlock(PixelFormatFromRenderTargetFormat(src.format));
    const auto dst_bytes_per_pixel = BytesPerBlock(PixelFormatFromRenderTargetFormat(dst.format));
    const auto src_size = checked_surface_size(src, src_bytes_per_pixel);
    const auto dst_size = checked_surface_size(dst, dst_bytes_per_pixel);
    if (!src_size || !dst_size) {
        return false;
    }
    // Preserve guest-address arithmetic before constructing either mapped
    // memory span. The destination remains untouched on rejected geometry.
    if (src.Address() > ~u64{0} - *src_size ||
        dst.Address() > ~u64{0} - *dst_size) {
        return false;
    }

    Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead> tmp_buffer(
        memory_manager, src.Address(), *src_size, &impl->tmp_buffer);

    const size_t src_copy_size = static_cast<size_t>(src_extent_x) * src_extent_y * src_bytes_per_pixel;
    const size_t dst_copy_size = static_cast<size_t>(dst_extent_x) * dst_extent_y * dst_bytes_per_pixel;

    impl->src_buffer.resize_destructive(src_copy_size);

    const bool no_passthrough =
        src.format != dst.format || src_extent_x != dst_extent_x || src_extent_y != dst_extent_y;

    const auto conversion_phase_same_format = [&]() {
        NearestNeighbor(impl->src_buffer, impl->dst_buffer, src_extent_x, src_extent_y,
                        dst_extent_x, dst_extent_y, dst_bytes_per_pixel);
    };

    const auto conversion_phase_ir = [&]() {
        auto* input_converter = impl->converter_factory.GetFormatConverter(src.format);
        impl->intermediate_src.resize_destructive((src_copy_size / src_bytes_per_pixel) *
                                                  ir_components);
        impl->intermediate_dst.resize_destructive((dst_copy_size / dst_bytes_per_pixel) *
                                                  ir_components);
        input_converter->ConvertTo(impl->src_buffer, impl->intermediate_src);

        if (config.filter != Fermi2D::Filter::Bilinear) {
            NearestNeighborFast(impl->intermediate_src, impl->intermediate_dst, src_extent_x,
                                src_extent_y, dst_extent_x, dst_extent_y);
        } else {
            Bilinear(impl->intermediate_src, impl->intermediate_dst, src_extent_x, src_extent_y,
                     dst_extent_x, dst_extent_y);
        }

        auto* output_converter = impl->converter_factory.GetFormatConverter(dst.format);
        output_converter->ConvertFrom(impl->intermediate_dst, impl->dst_buffer);
    };

    // Do actual Blit

    impl->dst_buffer.resize_destructive(dst_copy_size);
    if (src.linear == Fermi2D::MemoryLayout::BlockLinear) {
        UnswizzleSubrect(impl->src_buffer, tmp_buffer, src_bytes_per_pixel, src.width, src.height,
                         src.depth, config.src_x0, config.src_y0, src_extent_x, src_extent_y,
                         src.block_height, src.block_depth, src_extent_x * src_bytes_per_pixel,
                         memory_manager.UsesNativeTiling());
    } else {
        ProcessPitchLinear<false>(tmp_buffer, impl->src_buffer, src_extent_x, src_extent_y,
                                  src.pitch, config.src_x0, config.src_y0, src_bytes_per_pixel);
    }

    // Conversion Phase
    if (no_passthrough) {
        if (src.format != dst.format || config.filter == Fermi2D::Filter::Bilinear) {
            conversion_phase_ir();
        } else {
            conversion_phase_same_format();
        }
    } else {
        impl->dst_buffer.swap(impl->src_buffer);
    }

    Tegra::Memory::GpuGuestMemoryScoped<u8, Tegra::Memory::GuestMemoryFlags::SafeReadWrite>
        tmp_buffer2(memory_manager, dst.Address(), *dst_size, &impl->tmp_buffer);

    if (dst.linear == Fermi2D::MemoryLayout::BlockLinear) {
        SwizzleSubrect(tmp_buffer2, impl->dst_buffer, dst_bytes_per_pixel, dst.width, dst.height,
                       dst.depth, config.dst_x0, config.dst_y0, dst_extent_x, dst_extent_y,
                       dst.block_height, dst.block_depth, dst_extent_x * dst_bytes_per_pixel,
                       memory_manager.UsesNativeTiling(), dst.layer);
    } else {
        ProcessPitchLinear<true>(impl->dst_buffer, tmp_buffer2, dst_extent_x, dst_extent_y,
                                 dst.pitch, config.dst_x0, config.dst_y0,
                                 static_cast<size_t>(dst_bytes_per_pixel));
    }
    return true;
}

} // namespace Tegra::Engines::Blitter
