// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#endif
#include <variant>
#include "video_core/present.h"
#include "video_core/renderer_vulkan/present/anti_alias_pass.h"
/* X11 defines */
#undef Success
#undef BadValue
#include "video_core/renderer_vulkan/vk_rasterizer.h"

#include "common/settings.h"
#include "video_core/framebuffer_config.h"
#include "video_core/renderer_vulkan/present/fsr.h"
#include "video_core/renderer_vulkan/present/sgsr.h"
#include "video_core/renderer_vulkan/present/fxaa.h"
#include "video_core/renderer_vulkan/present/layer.h"
#include "video_core/renderer_vulkan/present/present_push_constants.h"
#include "video_core/renderer_vulkan/present/smaa.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/vk_blit_screen.h"
#include "video_core/textures/decoders.h"

namespace Vulkan {

namespace {

u32 GetBytesPerPixel(const Tegra::FramebufferConfig& framebuffer) {
    using namespace VideoCore::Surface;
    return BytesPerBlock(PixelFormatFromGPUPixelFormat(framebuffer.pixel_format));
}

std::size_t GetSizeInBytes(const Tegra::FramebufferConfig& framebuffer) {
    return static_cast<std::size_t>(framebuffer.stride) *
           static_cast<std::size_t>(framebuffer.height) * GetBytesPerPixel(framebuffer);
}

VkFormat GetFormat(const Tegra::FramebufferConfig& framebuffer) {
    switch (framebuffer.pixel_format) {
    case Service::android::PixelFormat::Rgba8888:
    case Service::android::PixelFormat::Rgbx8888:
        return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    case Service::android::PixelFormat::Rgb565:
        return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case Service::android::PixelFormat::Bgra8888:
        return VK_FORMAT_B8G8R8A8_UNORM;
    case Service::android::PixelFormat::Rgba1010102:
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case Service::android::PixelFormat::RgbaFp16:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    default:
        UNIMPLEMENTED_MSG("Unknown framebuffer pixel format: {}",
                          static_cast<u32>(framebuffer.pixel_format));
        return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    }
}

} // Anonymous namespace

Layer::Layer(const Device& device, MemoryAllocator& memory_allocator_, Scheduler& scheduler_, Tegra::MaxwellDeviceMemoryManager& device_memory_, size_t image_count_, VkExtent2D output_size, VkDescriptorSetLayout layout, const PresentFilters& filters_)
    : memory_allocator(memory_allocator_)
    , scheduler(scheduler_)
    , device_memory(device_memory_)
    , filters(filters_)
    , image_count(image_count_)
{
    CreateDescriptorPool(device);
    CreateDescriptorSets(device, layout);
    if (filters.get_scaling_filter() == Settings::ScalingFilter::Fsr) {
        sr_filter.emplace<FSR>(device, memory_allocator, image_count, output_size);
    } else if (filters.get_scaling_filter() == Settings::ScalingFilter::Sgsr) {
        sr_filter.emplace<SGSR>(device, memory_allocator, image_count, output_size, false);
    } else if (filters.get_scaling_filter() == Settings::ScalingFilter::SgsrEdge) {
        sr_filter.emplace<SGSR>(device, memory_allocator, image_count, output_size, true);
    }
}

Layer::~Layer() {
    ReleaseRawImages();
}

void Layer::ConfigureDraw(const Device& device, PresentPushConstants* out_push_constants,
                          VkDescriptorSet* out_descriptor_set, RasterizerVulkan& rasterizer,
                          VkSampler sampler, size_t image_index,
                          const Tegra::FramebufferConfig& framebuffer,
                          const Layout::FramebufferLayout& layout) {
    const auto texture_info = rasterizer.AccelerateDisplay(
        framebuffer, framebuffer.address + framebuffer.offset, framebuffer.stride);
    const u32 texture_width = texture_info ? texture_info->width : framebuffer.width;
    const u32 texture_height = texture_info ? texture_info->height : framebuffer.height;
    const u32 scaled_width = texture_info ? texture_info->scaled_width : texture_width;
    const u32 scaled_height = texture_info ? texture_info->scaled_height : texture_height;
    const bool use_accelerated = texture_info.has_value();
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    static std::atomic<unsigned> source_receipts{0};
    if (source_receipts.fetch_add(1, std::memory_order_relaxed) < 8) {
        std::fprintf(stderr,
                     "EDEN_HOST_FRAME stage=renderer_layer_source native=%u accelerated=%u width=%u height=%u stride=%u view_width=%u view_height=%u\n",
                     unsigned(framebuffer.native_tiling), unsigned(use_accelerated),
                     framebuffer.width, framebuffer.height, framebuffer.stride,
                     texture_width, texture_height);
    }
#endif

    RefreshResources(device, framebuffer, !use_accelerated);
    SetAntiAliasPass(device);

    // Finish any pending renderpass
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Wait(resource_ticks[image_index]);
    SCOPE_EXIT {
        resource_ticks[image_index] = scheduler.CurrentTick();
    };

#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    // A real source-image readback, not a CPU GMMU sample or a copy of the
    // FINAL screenshot. This one bounded probe distinguishes translated
    // shaders/guest rasterization from VI2's layer sampling and readback.
    // Probe startup, first post-draw turnover, and a sustained image. A game
    // with only 4-5 compositions never reaches the old 30th-visit probe.
    if (use_accelerated && framebuffer.native_tiling) {
        static std::atomic<u32> source_visits{0};
        const u32 visit = 1 + source_visits.fetch_add(1, std::memory_order_relaxed);
        if (visit == 1 || visit == 4 || visit == 120) {
            const auto format = framebuffer.pixel_format;
            const bool rgba32 =
                format == Service::android::PixelFormat::Rgba8888 ||
                format == Service::android::PixelFormat::Rgbx8888 ||
                format == Service::android::PixelFormat::Bgra8888 ||
                format == Service::android::PixelFormat::Rgba1010102;
            const u32 width = texture_info->scaled_width;
            const u32 height = texture_info->scaled_height;
            const u64 bytes = u64{width} * height * 4;
            if (rgba32 && width && height && bytes <= 12 * 1024 * 1024) {
                try {
                    // Same Vulkan transfer-src layout/barriers as the existing
                    // screenshot DownloadColorImage path. All scheduled guest
                    // draws finish before the source is copied; layout is
                    // restored to GENERAL before VI2's sampler runs.
                    auto readback = CreateWrappedBuffer(
                        memory_allocator, bytes, MemoryUsage::Download);
                    const VkImage source = texture_info->image;
                    const VkBuffer destination = *readback;
                    scheduler.Record([source, destination, width, height](vk::CommandBuffer cmdbuf) {
                        DownloadColorImage(cmdbuf, source, destination,
                                           VkExtent3D{width, height, 1});
                    });
                    scheduler.Finish();
                    readback.Invalidate();
                    const auto mapped = readback.Mapped();
                    if (mapped.size() >= bytes) {
                        const u8* pixels = mapped.data();
                        u64 different_pixels = 0;
                        for (u64 byte = 4; byte < bytes; byte += 4) {
                            if (std::memcmp(pixels, pixels + byte, 4) != 0)
                                ++different_pixels;
                        }
                        // A varying RGBA source can still contain only black
                        // RGB pixels with different alpha values. Do not call
                        // that a colored NS2 frame or blame VI2 for hiding it.
                        // RGBA1010102 is packed: its bytes cannot be treated
                        // as independent RGB8/A8 channels.
                        const bool rgb8 = format != Service::android::PixelFormat::Rgba1010102;
                        const bool alpha8 =
                            format == Service::android::PixelFormat::Rgba8888 ||
                            format == Service::android::PixelFormat::Bgra8888;
                        u64 rgb_different = 0;
                        u64 alpha_different = 0;
                        u64 rgb_nonzero = 0;
                        u64 alpha_nonzero = 0;
                        if (rgb8) {
                            for (u64 byte = 0; byte < bytes; byte += 4) {
                                const u8* pixel = pixels + byte;
                                rgb_different += std::memcmp(pixels, pixel, 3) != 0;
                                rgb_nonzero += (pixel[0] | pixel[1] | pixel[2]) != 0;
                                if (alpha8) {
                                    alpha_different += pixel[3] != pixels[3];
                                    alpha_nonzero += pixel[3] != 0;
                                }
                            }
                        }
                        std::fprintf(stderr,
                            "EDEN_HOST_GPU_SOURCE stage=pre_vi2_readback visit=%u"
                            " width=%u height=%u pixels=%llu different=%llu"
                            " first=%02x:%02x:%02x:%02x"
                            " format=%u rgb_valid=%u alpha_valid=%u"
                            " rgb_diff=%llu alpha_diff=%llu"
                            " rgb_nonzero=%llu alpha_nonzero=%llu\n",
                            visit, width, height,
                            static_cast<unsigned long long>(bytes / 4),
                            static_cast<unsigned long long>(different_pixels),
                            unsigned(pixels[0]), unsigned(pixels[1]),
                            unsigned(pixels[2]), unsigned(pixels[3]),
                            unsigned(format), unsigned(rgb8), unsigned(alpha8),
                            static_cast<unsigned long long>(rgb_different),
                            static_cast<unsigned long long>(alpha_different),
                            static_cast<unsigned long long>(rgb_nonzero),
                            static_cast<unsigned long long>(alpha_nonzero));
                    }
                } catch (const std::exception& e) {
                    std::fprintf(stderr,
                        "EDEN_HOST_GPU_SOURCE stage=pre_vi2_error visit=%u reason=%s\n",
                        visit, e.what());
                }
            } else {
                std::fprintf(stderr,
                    "EDEN_HOST_GPU_SOURCE stage=pre_vi2_skipped visit=%u"
                    " format=%u width=%u height=%u\n",
                    visit, static_cast<unsigned>(format), width, height);
            }
        }
    }
#endif

    if (!use_accelerated) {
        UpdateRawImage(rasterizer, framebuffer, image_index);
    }

    VkImage source_image = texture_info ? texture_info->image : *raw_images[image_index];
    VkImageView source_image_view =
        texture_info ? texture_info->image_view : *raw_image_views[image_index];

    if (auto* fxaa = std::get_if<FXAA>(&anti_alias)) {
        fxaa->Draw(device, scheduler, image_index, &source_image, &source_image_view);
    } else if (auto* smaa = std::get_if<SMAA>(&anti_alias)) {
        smaa->Draw(device, scheduler, image_index, &source_image, &source_image_view);
    }

    auto crop_rect = Tegra::NormalizeCrop(framebuffer, texture_width, texture_height);
    const VkExtent2D render_extent{
        .width = scaled_width,
        .height = scaled_height,
    };

    if (auto* fsr = std::get_if<FSR>(&sr_filter)) {
        source_image_view = fsr->Draw(device, scheduler, image_index, source_image, source_image_view, render_extent, crop_rect);
        crop_rect = {0, 0, 1, 1};
    } else if (auto* sgsr = std::get_if<SGSR>(&sr_filter)) {
        source_image_view = sgsr->Draw(device, scheduler, image_index, source_image, source_image_view, render_extent, crop_rect);
        crop_rect = {0, 0, 1, 1};
    }

    SetMatrixData(device, *out_push_constants, layout);
    SetVertexData(device, *out_push_constants, layout, crop_rect);

    UpdateDescriptorSet(device, source_image_view, sampler, image_index);
    *out_descriptor_set = descriptor_sets[image_index];
}

void Layer::CreateDescriptorPool(const Device& device) {
    descriptor_pool = CreateWrappedDescriptorPool(device, image_count, image_count);
}

void Layer::CreateDescriptorSets(const Device& device, VkDescriptorSetLayout layout) {
    const std::vector layouts(image_count, layout);
    descriptor_sets = CreateWrappedDescriptorSets(descriptor_pool, layouts);
}

void Layer::CreateStagingBuffer(const Device& device, const Tegra::FramebufferConfig& framebuffer) {
    const VkBufferCreateInfo ci{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = CalculateBufferSize(framebuffer),
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };

    buffer = memory_allocator.CreateBuffer(ci, MemoryUsage::Upload);
}

void Layer::CreateRawImages(const Device& device,
                            const Tegra::FramebufferConfig& framebuffer, bool create_views) {
    // When the source is accelerated, only initialize the presentation slots.
    // Avoid creating raw VkImageViews which are never sampled (Lichii lazy
    // raw images). If raw fallback is required later, keep earlier GPU ticks.
    if (raw_images.empty()) {
        resource_ticks.resize(image_count);
    }
    raw_images.resize(image_count);
    raw_image_views.resize(image_count);
    if (!create_views) {
        return;
    }
    const auto format = GetFormat(framebuffer);
    for (size_t i = 0; i < image_count; ++i) {
        if (!raw_images[i]) {
            raw_images[i] = CreateWrappedImage(
                memory_allocator, {framebuffer.width, framebuffer.height}, format);
        }
        if (!raw_image_views[i]) {
            raw_image_views[i] = CreateWrappedImageView(device, raw_images[i], format);
        }
    }
}

void Layer::RefreshResources(const Device& device,
                             const Tegra::FramebufferConfig& framebuffer, bool need_raw) {
    if (framebuffer.width == raw_width && framebuffer.height == raw_height &&
        framebuffer.pixel_format == pixel_format && !raw_images.empty()) {
        if (buffer.Mapped().size() == CalculateBufferSize(framebuffer)) {
            if (need_raw && !raw_images.front()) {
                CreateRawImages(device, framebuffer, true);
            }
            return;
        }
        // Only the staging pitch changed. Retire its old GPU readers.
        const auto last_tick = std::max_element(resource_ticks.begin(), resource_ticks.end());
        if (last_tick != resource_ticks.end() && *last_tick != 0) {
            scheduler.Wait(*last_tick);
        }
        CreateStagingBuffer(device, framebuffer);
        if (need_raw && !raw_images.front()) {
            CreateRawImages(device, framebuffer, true);
        }
        return;
    }

    raw_width = framebuffer.width;
    raw_height = framebuffer.height;
    pixel_format = framebuffer.pixel_format;
    if (!std::holds_alternative<std::monostate>(anti_alias)) {
        scheduler.Finish();
        device.GetLogical().WaitIdle();
    }
    anti_alias.emplace<std::monostate>();

    ReleaseRawImages();
    CreateStagingBuffer(device, framebuffer);
    CreateRawImages(device, framebuffer, need_raw);
}

void Layer::SetAntiAliasPass(const Device& device) {
    if (!std::holds_alternative<std::monostate>(anti_alias) && anti_alias_setting == filters.get_anti_aliasing())
        return;

    if (!std::holds_alternative<std::monostate>(anti_alias)) {
        scheduler.Finish();
        device.GetLogical().WaitIdle();
    }
    anti_alias_setting = filters.get_anti_aliasing();

    const VkExtent2D render_area{
        .width = Settings::values.resolution_info.ScaleUp(raw_width),
        .height = Settings::values.resolution_info.ScaleUp(raw_height),
    };

    switch (anti_alias_setting) {
    case Settings::AntiAliasing::Fxaa:
        anti_alias.emplace<FXAA>(device, memory_allocator, image_count, render_area);
        break;
    case Settings::AntiAliasing::Smaa:
        anti_alias.emplace<SMAA>(device, memory_allocator, image_count, render_area);
        break;
    default:
        anti_alias.emplace<std::monostate>();
        break;
    }
}

void Layer::ReleaseRawImages() {
    for (const u64 tick : resource_ticks) {
        scheduler.Wait(tick);
    }
    // Match native R331: retire users, then release views before their images.
    raw_image_views.clear();
    raw_images.clear();
    buffer.reset();
}

u64 Layer::CalculateBufferSize(const Tegra::FramebufferConfig& framebuffer) const {
    return GetSizeInBytes(framebuffer) * image_count;
}

u64 Layer::GetRawImageOffset(const Tegra::FramebufferConfig& framebuffer,
                             size_t image_index) const {
    return GetSizeInBytes(framebuffer) * image_index;
}

void Layer::SetMatrixData(const Device& device, PresentPushConstants& data, const Layout::FramebufferLayout& layout) const {
    data.modelview_matrix = MakeOrthographicMatrix(f32(layout.width), static_cast<f32>(layout.height));
}

void Layer::SetVertexData(const Device& device, PresentPushConstants& data, const Layout::FramebufferLayout& layout, const Common::Rectangle<f32>& crop) const {
    // Map the coordinates to the screen.
    const auto& screen = layout.screen;
    const auto x = f32(screen.left);
    const auto y = f32(screen.top);
    const auto w = f32(screen.GetWidth());
    const auto h = f32(screen.GetHeight());

    data.vertices[0] = ScreenRectVertex(x, y, crop.left, crop.top);
    data.vertices[1] = ScreenRectVertex(x + w, y, crop.right, crop.top);
    data.vertices[2] = ScreenRectVertex(x, y + h, crop.left, crop.bottom);
    data.vertices[3] = ScreenRectVertex(x + w, y + h, crop.right, crop.bottom);
}

void Layer::UpdateDescriptorSet(const Device& device, VkImageView image_view, VkSampler sampler, size_t image_index) {
    const VkDescriptorImageInfo image_info{
        .sampler = sampler,
        .imageView = image_view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };

    const VkWriteDescriptorSet sampler_write{
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .pNext = nullptr,
        .dstSet = descriptor_sets[image_index],
        .dstBinding = 0,
        .dstArrayElement = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &image_info,
        .pBufferInfo = nullptr,
        .pTexelBufferView = nullptr,
    };

    device.GetLogical().UpdateDescriptorSets(std::array{sampler_write}, {});
}

void Layer::UpdateRawImage(RasterizerVulkan& rasterizer,
                           const Tegra::FramebufferConfig& framebuffer, size_t image_index) {
    const std::span<u8> mapped_span = buffer.Mapped();

    const u64 image_offset = GetRawImageOffset(framebuffer, image_index);

    const DAddr framebuffer_addr = framebuffer.address + framebuffer.offset;

    // TODO(Rodrigo): Read this from HLE
    constexpr u32 block_height_log2 = 4;
    const u32 bytes_per_pixel = GetBytesPerPixel(framebuffer);
    const u64 linear_size{GetSizeInBytes(framebuffer)};
    // Guest buffer fields size the copy. Never write outside the staging buffer.
    if (image_offset > mapped_span.size() || linear_size > mapped_span.size() - image_offset) {
        return;
    }
    const u64 tiled_size{Tegra::Texture::CalculateSize(
        true, bytes_per_pixel, framebuffer.stride, framebuffer.height, 1, block_height_log2, 0)};
    const auto linear_span = mapped_span.subspan(image_offset, linear_size);
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    bool raw_source_present = false;
#endif
    // Validate the entire device address extent before a fragmented read.
    constexpr u64 address_limit = u64{1} << Tegra::MaxwellDeviceTraits::device_virtual_bits;
    if (framebuffer.address < address_limit &&
        framebuffer.offset < address_limit - framebuffer.address &&
        tiled_size <= address_limit - framebuffer_addr &&
        device_memory.GetSpan(framebuffer_addr, 1)) {
        // The raw fallback must observe GPU-owned bytes before unswizzling.
        // GetPointer only proves the first page, not the complete tiled span.
        std::vector<u8> fragmented_source;
        const u8* source = device_memory.GetSpan(framebuffer_addr, tiled_size);
        if (source) {
            rasterizer.FlushRegion(framebuffer_addr, tiled_size);
            source = device_memory.GetSpan(framebuffer_addr, tiled_size);
        }
        if (!source) {
            // ReadBlock flushes both GPU caches and walks the actual mappings.
            // No extra full-frame CPU copy on the contiguous fast path.
            fragmented_source.resize(tiled_size);
            device_memory.ReadBlock(framebuffer_addr, fragmented_source.data(), tiled_size);
            source = fragmented_source.data();
        }
        Tegra::Texture::UnswizzleTexture(
            linear_span, std::span(source, tiled_size),
            bytes_per_pixel, framebuffer.native_tiling ? framebuffer.stride : framebuffer.width,
            framebuffer.height, 1, block_height_log2, 0, 1,
            framebuffer.native_tiling);
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        raw_source_present = true;
#endif
    } else {
        std::fill(linear_span.begin(), linear_span.end(), u8{0});
    }
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    // Only the first eight raw uploads, excluding padding. No guest
    // pixel content is logged and this code is not compiled on PS5.
    static std::atomic<unsigned> raw_receipts{0};
    if (raw_receipts.fetch_add(1, std::memory_order_relaxed) < 8) {
        const size_t row_pitch = size_t{framebuffer.native_tiling ? framebuffer.stride :
                                       framebuffer.width} * bytes_per_pixel;
        const size_t visible_bytes = size_t{framebuffer.width} * bytes_per_pixel;
        bool varied = false;
        const bool valid = bytes_per_pixel != 0 && visible_bytes >= bytes_per_pixel &&
                           row_pitch >= visible_bytes && framebuffer.height != 0 &&
                           row_pitch <= linear_span.size() / framebuffer.height;
        if (valid) {
            for (u32 y = 0; y < framebuffer.height && !varied; ++y) {
                for (size_t x = 0; x < visible_bytes; x += bytes_per_pixel) {
                    if (std::memcmp(linear_span.data(),
                                    linear_span.data() + y * row_pitch + x,
                                    bytes_per_pixel) != 0) {
                        varied = true;
                        break;
                    }
                }
            }
        }
        std::fprintf(stderr,
                     "EDEN_HOST_FRAME stage=renderer_raw_pixels mapped=%u valid=%u varied=%u\n",
                     unsigned(raw_source_present), unsigned(valid), unsigned(varied));
    }
#endif
    buffer.Flush();  // Make both the upload and missing-memory clear visible.

    const VkBufferImageCopy copy{
        .bufferOffset = image_offset,
        .bufferRowLength = framebuffer.native_tiling ? framebuffer.stride : 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .imageOffset = {.x = 0, .y = 0, .z = 0},
        .imageExtent =
            {
                .width = framebuffer.width,
                .height = framebuffer.height,
                .depth = 1,
            },
    };
    scheduler.Record([this, copy, index = image_index](vk::CommandBuffer cmdbuf) {
        const VkImage image = *raw_images[index];
        const VkImageMemoryBarrier base_barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = 0,
            .dstAccessMask = 0,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        };
        VkImageMemoryBarrier read_barrier = base_barrier;
        read_barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        read_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        read_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

        VkImageMemoryBarrier write_barrier = base_barrier;
        write_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        write_barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        write_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                               read_barrier);
        cmdbuf.CopyBufferToImage(*buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, write_barrier);
    });
}

} // namespace Vulkan
