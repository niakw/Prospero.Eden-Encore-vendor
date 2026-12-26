// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>
#include <vector>
#ifdef PS5_NATIVE
#include <memory>
#endif

#include "video_core/texture_cache/texture_cache_base.h"

#include "shader_recompiler/shader_info.h"
#include "video_core/renderer_vulkan/vk_compute_pass.h"
#include "video_core/renderer_vulkan/vk_render_pass_cache.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image_view_base.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Settings {
struct ResolutionScalingInfo;
}

namespace Vulkan {

using Common::SlotVector;
using VideoCommon::ImageId;
using VideoCommon::NUM_RT;
using VideoCommon::Region2D;
using VideoCore::Surface::PixelFormat;

class BlitImageHelper;
class DescriptorPool;
class Device;
class Image;
class ImageView;
class Framebuffer;
class RenderPassCache;
class StagingBufferPool;
class Scheduler;

class TextureCacheRuntime {
public:
    explicit TextureCacheRuntime(const Device& device_, Scheduler& scheduler_,
                                 MemoryAllocator& memory_allocator_,
                                 StagingBufferPool& staging_buffer_pool_,
                                 BlitImageHelper& blit_image_helper_,
                                 RenderPassCache& render_pass_cache_,
                                 DescriptorPool& descriptor_pool,
                                 ComputePassDescriptorQueue& compute_pass_descriptor_queue);

    void Finish();
#ifdef PS5_NATIVE
    ~TextureCacheRuntime();
    // Retire shared Vulkan cache ownership only after actual GPU completion.
    // Image views must retire before their backing images.
    void RetireGpuImage(Image&& image);
    void RetireGpuImageView(ImageView&& view);
#endif
#ifdef EDEN_NS2_SPARSE_CACHE_PROBE
    // N73: native cache-side Vulkan sparse admission/bind/retire probe.
    // Never replaces the dense guest texture or samples an unbound image.
    [[nodiscard]] bool ProbeSparseImage(const VideoCommon::ImageInfo& info);
#endif


    StagingBufferRef UploadStagingBuffer(size_t size, bool deferred = false);

    StagingBufferRef DownloadStagingBuffer(size_t size, bool deferred = false);

    void FreeDeferredStagingBuffer(StagingBufferRef& ref);

    void TickFrame();

    void FlushDeferredClear();

    u64 GetDeviceLocalMemory() const;

    u64 GetDeviceMemoryUsage() const;

    bool CanReportMemoryUsage() const;

    bool CanDownloadMsaa(const VideoCommon::ImageInfo& info) const;

    [[nodiscard]] VkImage AcquireMsaaScratchImage(const VkImageCreateInfo& image_ci);

    void ReleaseMsaaScratchImage(VkImage image);

    void BlitImage(Framebuffer* dst_framebuffer, ImageView& dst, ImageView& src,
                   const Region2D& dst_region, const Region2D& src_region,
                   Tegra::Engines::Fermi2D::Filter filter,
                   Tegra::Engines::Fermi2D::Operation operation);

    void CopyImage(Image& dst, Image& src, std::span<const VideoCommon::ImageCopy> copies);

    void CopyImageMSAA(Image& dst, Image& src, std::span<const VideoCommon::ImageCopy> copies);

    bool ShouldReinterpret(Image& dst, Image& src);

    void ReinterpretImage(Image& dst, Image& src, std::span<const VideoCommon::ImageCopy> copies);

    void ConvertImage(Framebuffer* dst, ImageView& dst_view, ImageView& src_view);

    bool CanAccelerateImageUpload(Image&) const noexcept {
        return false;
    }

    bool CanAccelerateBcn3D() const noexcept {
        return bl3d_unswizzle_pass.has_value();
    }

    bool CanUploadMSAA() const noexcept {
        return true;
    }

    void AccelerateImageUpload(Image&, const StagingBufferRef&,
                               std::span<const VideoCommon::SwizzleParameters>,
                               u32 z_start, u32 z_count, bool native_tiling = false);

#ifdef EDEN_NS2_ASTC_LAYER_DECODE
    void AccelerateImageUploadLayers(Image&, const StagingBufferRef&,
                                     std::span<const VideoCommon::SwizzleParameters>,
                                     std::span<const u32> layers, bool native_tiling);
#endif

    void InsertUploadMemoryBarrier() {}

    void TransitionImageLayout(Image& image);

    bool HasBrokenTextureViewFormats() const noexcept {
        // No known Vulkan driver has broken image views
        return false;
    }

    bool HasNativeBgr() const noexcept {
        // All known Vulkan drivers can natively handle BGR textures
        return true;
    }

    [[nodiscard]] VkBuffer GetTemporaryBuffer(size_t needed_size);

    struct ResolveShadow {
        vk::Image image;
        vk::ImageView view;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        u32 layers = 0;
        VkImageAspectFlags aspect_mask = VK_IMAGE_ASPECT_COLOR_BIT;
        bool up_to_date = false;
    };

    [[nodiscard]] VkImageView GetOrCreateResolveShadow(VkImage msaa_image, VkFormat format,
                                                       VkExtent2D extent, u32 layers,
                                                       VkImageAspectFlags aspect_mask);

    [[nodiscard]] const ResolveShadow* GetValidResolveShadow(VkImage msaa_image) const;

    /// Multisampled stand-in for a single-sampled color target rendered with a TIR depth buffer
    [[nodiscard]] VkImageView GetOrCreateTirColorScratch(VkImage color_image, VkFormat format,
                                                         VkExtent2D extent, u32 layers,
                                                         VkSampleCountFlagBits samples);

    void InvalidateResolveShadow(VkImage msaa_image);

    void MarkResolveShadowUpToDate(VkImage msaa_image);

    void EraseResolveShadow(VkImage msaa_image);

    std::span<const VkFormat> ViewFormats(PixelFormat format) {
        return view_formats[static_cast<std::size_t>(format)];
    }

    void BarrierFeedbackLoop();

    bool IsFormatDitherable(VideoCore::Surface::PixelFormat format);
    bool IsFormatScalable(VideoCore::Surface::PixelFormat format);

    VkFormat GetSupportedFormat(VkFormat requested_format, VkFormatFeatureFlags required_features) const;

    const Device& device;
    Scheduler& scheduler;
    MemoryAllocator& memory_allocator;
    StagingBufferPool& staging_buffer_pool;
    BlitImageHelper& blit_image_helper;
    RenderPassCache& render_pass_cache;
    std::optional<ASTCDecoderPass> astc_decoder_pass;

    std::optional<BlockLinearUnswizzle3DPass> bl3d_unswizzle_pass;
    const Settings::ResolutionScalingInfo& resolution;
    std::array<std::vector<VkFormat>, VideoCore::Surface::MaxPixelFormat> view_formats;

    static constexpr size_t indexing_slots = 8 * sizeof(size_t);
    std::array<vk::Buffer, indexing_slots> buffers{};
    struct MsaaScratchKey {
        VkFormat format;
        VkImageType type;
        u32 width;
        u32 height;
        u32 depth;
        u32 levels;
        u32 layers;
        VkImageUsageFlags usage;
        VkImageCreateFlags flags;

        bool operator==(const MsaaScratchKey&) const noexcept = default;
    };

    struct MsaaScratchImage {
        MsaaScratchKey key;
        vk::Image image;
        u64 tick;
        u32 unused_frames;
    };

    std::vector<MsaaScratchImage> msaa_scratch_images;
    ::Common::unordered_map<VkImage, ResolveShadow> resolve_shadows;
    struct TirColorScratch {
        vk::Image image;
        vk::ImageView view;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        u32 layers = 0;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    };
    ::Common::unordered_map<VkImage, TirColorScratch> tir_color_scratch;
    std::vector<std::pair<u64, ResolveShadow>> pending_resolve_shadows;
#ifdef PS5_NATIVE
    template <typename T>
    struct GpuRetireEntry {
        u64 tick;
        u64 frame;
        std::unique_ptr<T> resource;
    };
    // Preserve the old eight-frame framebuffer/view ordering in addition
    // to waiting for the actual GPU timeline; neither condition alone suffices.
    u64 gpu_retire_frame{};
    std::vector<GpuRetireEntry<ImageView>> pending_retired_views;
    std::vector<GpuRetireEntry<Image>> pending_retired_images;
#endif
};

class Framebuffer {
public:
    explicit Framebuffer(TextureCacheRuntime& runtime, std::span<ImageView*, NUM_RT> color_buffers,
                         ImageView* depth_buffer, const VideoCommon::RenderTargets& key);

    explicit Framebuffer(TextureCacheRuntime& runtime, ImageView* color_buffer,
                         ImageView* depth_buffer, VkExtent2D extent, bool is_rescaled);

    ~Framebuffer();

    Framebuffer(const Framebuffer&) = delete;
    Framebuffer& operator=(const Framebuffer&) = delete;

    Framebuffer(Framebuffer&&) = default;
    Framebuffer& operator=(Framebuffer&&) = default;

    void CreateFramebuffer(TextureCacheRuntime& runtime,
                           std::span<ImageView*, NUM_RT> color_buffers, ImageView* depth_buffer,
                           bool is_rescaled = false);

    [[nodiscard]] VkFramebuffer Handle() const noexcept {
        return *framebuffer;
    }

    [[nodiscard]] VkRenderPass RenderPass() const noexcept {
        return renderpass;
    }

    [[nodiscard]] const RenderPassKey& RenderPassKeyBase() const noexcept {
        return render_pass_key;
    }

    [[nodiscard]] VkRenderPass RenderPassVariant(u32 color_clear_mask, bool depth_stencil_clear,
                                                 u32 color_discard_mask,
                                                 bool depth_stencil_discard) const;

    [[nodiscard]] VkExtent2D RenderArea() const noexcept {
        return render_area;
    }

    [[nodiscard]] VkSampleCountFlagBits Samples() const noexcept {
        return samples;
    }

    [[nodiscard]] u32 NumColorBuffers() const noexcept {
        return num_color_buffers;
    }

    [[nodiscard]] u32 NumImages() const noexcept {
        return num_images;
    }

    [[nodiscard]] u32 Layers() const noexcept {
        return layers;
    }

    // The maintained Vulkan framebuffer owner records exact guest attachment
    // handles during CreateFramebuffer. Expose the same bounded, immutable
    // attachment identity here even when the NS2 ASTC overlay is selected.
    [[nodiscard]] VkImage ColorAttachmentImage(u32 rt) const noexcept {
        return rt < NUM_RT ? color_attachment_images[rt] : VK_NULL_HANDLE;
    }
    [[nodiscard]] VkImageView ColorAttachmentView(u32 rt) const noexcept {
        return rt < NUM_RT ? color_attachment_views[rt] : VK_NULL_HANDLE;
    }
    [[nodiscard]] VkImageSubresourceRange ColorAttachmentRange(u32 rt) const noexcept {
        return rt < NUM_RT ? color_attachment_ranges[rt] : VkImageSubresourceRange{};
    }

    [[nodiscard]] const std::array<VkImage, 9>& Images() const noexcept {
        return images;
    }

    [[nodiscard]] const std::array<VkImageSubresourceRange, 9>& ImageRanges() const noexcept {
        return image_ranges;
    }

    [[nodiscard]] bool HasAspectColorBit(size_t index) const noexcept {
        // rt_map is zero-initialized for absent guest RT slots. Reading the
        // packed attachment 0 would falsely accept such a slot whenever a
        // different target is bound. Resolve the real per-slot view and range
        // recorded by CreateFramebuffer instead (Lichii's sparse-RT rule).
        return index < NUM_RT &&
               color_attachment_views[index] != VK_NULL_HANDLE &&
               (color_attachment_ranges[index].aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0;
    }

    [[nodiscard]] bool HasAspectDepthBit() const noexcept {
        return has_depth;
    }

    [[nodiscard]] bool HasAspectStencilBit() const noexcept {
        return has_stencil;
    }

    [[nodiscard]] bool IsRescaled() const noexcept {
        return is_rescaled;
    }

    /// The depth buffer was left out because its sample count is not the color targets'. A
    /// framebuffer of it alone can still be cleared.
    [[nodiscard]] bool LeavesOutDepth() const noexcept {
        return leaves_out_depth;
    }

    [[nodiscard]] bool DiscardsMsaaColor() const noexcept {
        return discard_msaa_color;
    }

    [[nodiscard]] bool DiscardsMsaaDepthStencil() const noexcept {
        return discard_msaa_depth_stencil;
    }

    /// Records that a render pass has begun, so its resolve attachments will hold valid contents
    /// once it ends.
    void MarkResolveShadowsUpToDate() const;

private:
    /// Builds a framebuffer for single-sampled color targets drawn with a multisampled depth
    /// buffer (target-independent rasterization). Color is rendered into multisampled scratch
    /// images that resolve into the real targets at the end of the pass.
    void CreateMixedSamplesFramebuffer(TextureCacheRuntime& runtime,
                                       std::span<ImageView*, NUM_RT> color_buffers,
                                       std::span<const VkImageView> attachments,
                                       RenderPassKey renderpass_key, u32 layers,
                                       VkExtent2D extent);

    /// Fetches the render pass for the key from the cache and remembers it for variants.
    void UseRenderPass(TextureCacheRuntime& runtime, const RenderPassKey& renderpass_key);

    /// Creates the Vulkan framebuffer for the current render pass and render area.
    void CreateVkFramebuffer(TextureCacheRuntime& runtime,
                             std::span<const VkImageView> attachments, u32 layers);

    static constexpr size_t NUM_MEMOIZED_RENDER_PASS_VARIANTS = 8;

    vk::Framebuffer framebuffer;
    VkRenderPass renderpass{};
    VkExtent2D render_area{};
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    u32 num_color_buffers = 0;
    u32 num_images = 0;
    u32 layers = 1;
    std::array<VkImage, 9> images{};
    std::array<VkImageSubresourceRange, 9> image_ranges{};
    std::array<VkImage, NUM_RT> color_attachment_images{};
    std::array<VkImageView, NUM_RT> color_attachment_views{};
    std::array<VkImageSubresourceRange, NUM_RT> color_attachment_ranges{};
    std::array<size_t, NUM_RT> rt_map{};
    bool has_depth{};
    bool has_stencil{};
    bool is_rescaled{};
    bool leaves_out_depth{};
    std::array<VkImage, 9> resolve_shadow_images{};
    u32 num_resolve_shadows = 0;
    TextureCacheRuntime* runtime_ptr{nullptr};
    RenderPassKey render_pass_key{};
    RenderPassCache* render_pass_cache{nullptr};
    bool discard_msaa_color{};
    bool discard_msaa_depth_stencil{};
    mutable std::array<u32, NUM_MEMOIZED_RENDER_PASS_VARIANTS> variant_keys{};
    mutable std::array<VkRenderPass, NUM_MEMOIZED_RENDER_PASS_VARIANTS> variant_render_passes{};
    mutable u32 num_memoized_variants{};
};

class Image : public VideoCommon::ImageBase {
public:
    explicit Image(TextureCacheRuntime&, const VideoCommon::ImageInfo& info, GPUVAddr gpu_addr,
                   VAddr cpu_addr);
    explicit Image(const VideoCommon::NullImageParams&);

    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = default;
    Image& operator=(Image&&) = default;
#ifdef PS5_NATIVE
    // A reference is held by the REAL GPU descriptor owner until its fence.
    // The runtime's retirement queue cannot destroy this Vulkan resource
    // while a native QMD dispatch still pins it.
    [[nodiscard]] std::shared_ptr<u8> PinNativeGpu() {
        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);
        return native_gpu_pin;
    }
    [[nodiscard]] bool MatchesNativeGpuPin(const std::shared_ptr<u8>& pin) const noexcept {
        return pin && native_gpu_pin == pin;
    }
    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {
        return !native_gpu_pin || native_gpu_pin.use_count() == 1;
    }
#endif


    void UploadMemory(VkBuffer buffer, VkDeviceSize offset,
                      std::span<const VideoCommon::BufferImageCopy> copies);

    void UploadMemory(const StagingBufferRef& map,
                      std::span<const VideoCommon::BufferImageCopy> copies);

    void DownloadMemory(VkBuffer buffer, size_t offset,
                        std::span<const VideoCommon::BufferImageCopy> copies);

    void DownloadMemory(std::span<VkBuffer> buffers, std::span<size_t> offsets,
                        std::span<const VideoCommon::BufferImageCopy> copies);

    void DownloadMemory(const StagingBufferRef& map,
                        std::span<const VideoCommon::BufferImageCopy> copies);

    void AllocateComputeUnswizzleImage();

    [[nodiscard]] VkImage Handle() const noexcept {
        return *(this->*current_image);
    }

    [[nodiscard]] VkImageAspectFlags AspectMask() const noexcept {
        return aspect_mask;
    }

    [[nodiscard]] VkImageUsageFlags UsageFlags() const noexcept {
        return (this->*current_image).UsageFlags();
    }

    // The base and scaled images are accounted separately by TextureCache.
    [[nodiscard]] u64 OriginalAllocationSize() const noexcept {
        return original_image.AllocationSize();
    }

    /// True once the initial layout transition has been accepted by the scheduler.
    [[nodiscard]] bool IsInitialized() const noexcept { return initialized; }

    /// Returns true when the image is already initialized and mark it as initialized
    [[nodiscard]] bool ExchangeInitialization() noexcept {
        return std::exchange(initialized, true);
    }

    VkImageView StorageImageView(s32 level) noexcept;
    VkImageView StorageImageRangeView(s32 level, u32 base_layer, u32 layer_count);
#ifdef EDEN_NS2_ASTC_LAYER_DECODE
    VkImageView StorageImageLayerView(s32 level, u32 layer);
    [[nodiscard]] bool IsInitializedForLayerUpload() const noexcept { return initialized; }
#endif

    bool IsRescaled() const noexcept;

    bool ScaleUp(bool ignore = false);

    bool ScaleDown(bool ignore = false);

    u64 allocation_tick;

    friend class BlockLinearUnswizzle3DPass;

private:
    bool BlitScaleHelper(bool scale_up);

    bool NeedsScaleHelper() const;

#ifdef PS5_NATIVE
    std::shared_ptr<u8> native_gpu_pin;
#endif
    Scheduler* scheduler{};
    TextureCacheRuntime* runtime{};

    vk::Image original_image;
    vk::Image scaled_image;

    vk::Buffer compute_unswizzle_buffer;
    VkDeviceSize compute_unswizzle_buffer_size = 0;
    bool has_compute_unswizzle_buffer = false;

    void AllocateComputeUnswizzleBuffer(u32 max_slices);

    // Use a pointer to field because it is relative, so that the object can be
    // moved without breaking the reference.
    vk::Image Image::*current_image{};

    std::vector<vk::ImageView> storage_image_views;
    struct AstcStorageRangeView {
        s32 level;
        u32 base_layer;
        u32 layer_count;
        vk::ImageView view;
    };
    // These views refer to the original image and retire with its owner.
    std::vector<AstcStorageRangeView> astc_storage_range_views;
#ifdef EDEN_NS2_ASTC_LAYER_DECODE
    std::vector<vk::ImageView> storage_layer_views;
#endif
    VkImageAspectFlags aspect_mask = 0;
    bool initialized = false;

    std::optional<Framebuffer> scale_framebuffer;
    std::optional<Framebuffer> normal_framebuffer;
    std::unique_ptr<ImageView> scale_view;
    std::unique_ptr<ImageView> normal_view;
};

class ImageView : public VideoCommon::ImageViewBase {
public:
    explicit ImageView(TextureCacheRuntime&, const VideoCommon::ImageViewInfo&, ImageId, Image&);
    explicit ImageView(TextureCacheRuntime&, const VideoCommon::ImageViewInfo&, ImageId, Image&,
                       const SlotVector<Image>&);
    explicit ImageView(TextureCacheRuntime&, const VideoCommon::ImageInfo&,
                       const VideoCommon::ImageViewInfo&, GPUVAddr);
    explicit ImageView(TextureCacheRuntime&, const VideoCommon::NullImageViewParams&);

    ~ImageView();

    ImageView(const ImageView&) = delete;
    ImageView& operator=(const ImageView&) = delete;

    ImageView(ImageView&&) = default;
    ImageView& operator=(ImageView&&) = default;
#ifdef PS5_NATIVE
    // A reference is held by the REAL GPU descriptor owner until its fence.
    // The runtime's retirement queue cannot destroy this Vulkan resource
    // while a native QMD dispatch still pins it.
    [[nodiscard]] std::shared_ptr<u8> PinNativeGpu() {
        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);
        return native_gpu_pin;
    }
    [[nodiscard]] bool MatchesNativeGpuPin(const std::shared_ptr<u8>& pin) const noexcept {
        return pin && native_gpu_pin == pin;
    }
    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {
        return !native_gpu_pin || native_gpu_pin.use_count() == 1;
    }
#endif


    [[nodiscard]] VkImageView DepthView();

    [[nodiscard]] VkImageView StencilView();

    [[nodiscard]] VkImageView ColorView();

    [[nodiscard]] VkImageView StorageView(Shader::TextureType texture_type,
                                          Shader::ImageFormat image_format,
                                          bool is_byte_addressed = false);

    [[nodiscard]] bool IsRescaled() const noexcept;

    [[nodiscard]] VkImageView Handle(Shader::TextureType texture_type) const noexcept {
        // The constructor stores the shared 2D view under Color2D for both
        // normalized and Rect descriptors, and SPIR-V maps both to the same
        // 2D image type. Do not index the always-empty Color2DRect slot.
        const auto slot = texture_type == Shader::TextureType::Color2DRect
                              ? Shader::TextureType::Color2D
                              : texture_type;
        return *image_views[static_cast<size_t>(slot)];
    }

    [[nodiscard]] VkImage ImageHandle() const noexcept {
        return image_handle;
    }
#ifdef PS5_NATIVE
    // Borrow only while TextureCache::mutex protects the validated view slot.
    [[nodiscard]] const Image* NativeBackingImage() const noexcept {
        return slot_images && slot_images->contains(image_id) ? &(*slot_images)[image_id] : nullptr;
    }
#endif

    [[nodiscard]] VkImageView RenderTarget() const noexcept {
        return render_target;
    }

    [[nodiscard]] VkSampleCountFlagBits Samples() const noexcept {
        return samples;
    }

    [[nodiscard]] bool SupportsDepthComparison() const noexcept {
        return supports_depth_comparison;
    }

    [[nodiscard]] bool RequiresBorderColorFormat() const noexcept {
        return requires_border_color_format;
    }

    [[nodiscard]] bool SupportsMinmaxFilter() const noexcept {
        return supports_minmax_filter;
    }

    [[nodiscard]] const VkComponentMapping& Swizzle() const noexcept {
        return swizzle_mapping;
    }

    [[nodiscard]] bool HasIdentitySwizzle() const noexcept {
        return has_identity_swizzle;
    }

    [[nodiscard]] GPUVAddr GpuAddr() const noexcept {
        return gpu_addr;
    }

    [[nodiscard]] u32 BufferSize() const noexcept {
        return static_cast<u32>(buffer_size);
    }

private:
    struct StorageViewEntry {
        VkFormat format;
        Shader::TextureType type;
        vk::ImageView handle;
    };

    [[nodiscard]] vk::ImageView MakeView(VkFormat vk_format, VkImageAspectFlags aspect_mask,
                                         std::optional<Shader::TextureType> texture_type = std::nullopt);

#ifdef PS5_NATIVE
    std::shared_ptr<u8> native_gpu_pin;
#endif
    const Device* device = nullptr;
    const SlotVector<Image>* slot_images = nullptr;

    std::array<vk::ImageView, Shader::NUM_TEXTURE_TYPES> image_views;
    // Host-only bounds for Vulkan views; never rewrite the guest texture range.
    std::optional<VideoCommon::SubresourceRange> host_view_range;
    // Allocate only the format/dimension pairs actually used by storage
    // descriptors, not a full matrix for every texture view on PS5.
    std::vector<StorageViewEntry> storage_views;
    vk::ImageView depth_view;
    vk::ImageView stencil_view;
    vk::ImageView color_view;
    vk::Image null_image;
    VkImage image_handle = VK_NULL_HANDLE;
    VkImageView render_target = VK_NULL_HANDLE;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    u64 buffer_size = 0;

    [[nodiscard]] VkFormat SwapRedBlueStorageFormat(VkFormat vk_format) const;
    VkComponentMapping swizzle_mapping{};

    bool supports_depth_comparison = false;
    bool requires_border_color_format = false;
    bool supports_minmax_filter = false;
    bool has_identity_swizzle = true;
};

class ImageAlloc : public VideoCommon::ImageAllocBase {};

class CustomBorderColorBudget {
public:
    CustomBorderColorBudget() = default;
    ~CustomBorderColorBudget();

    CustomBorderColorBudget(const CustomBorderColorBudget&) = delete;
    CustomBorderColorBudget& operator=(const CustomBorderColorBudget&) = delete;

    CustomBorderColorBudget(CustomBorderColorBudget&& rhs) noexcept;
    CustomBorderColorBudget& operator=(CustomBorderColorBudget&& rhs) noexcept;

    bool TryAcquire(const Device& device, size_t count);

private:
    void Release() noexcept;

    const Device* device_ptr = nullptr;
    size_t held = 0;
};

class Sampler {
public:
    explicit Sampler(TextureCacheRuntime&, const Tegra::Texture::TSCEntry&);


#ifdef PS5_NATIVE
    // A reference is held by the REAL GPU descriptor owner until its fence.
    // The runtime's retirement queue cannot destroy this Vulkan resource
    // while a native QMD dispatch still pins it.
    [[nodiscard]] std::shared_ptr<u8> PinNativeGpu() {
        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);
        return native_gpu_pin;
    }
    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {
        return !native_gpu_pin || native_gpu_pin.use_count() == 1;
    }
#endif

    [[nodiscard]] VkSampler Handle() const noexcept {
        return *variants.front().sampler;
    }

    [[nodiscard]] VkSampler HandleFor(const ImageView& image_view, bool is_depth);

private:
    struct VariantKey {
        bool reduce_anisotropy;
        bool force_nearest;
        bool drop_depth_comparison;
        bool drop_reduction;
        bool drop_custom_border;
        bool srgb_border;
        std::array<VkComponentSwizzle, 4> swizzle;

        bool operator==(const VariantKey&) const noexcept = default;

        [[nodiscard]] bool HasSwizzle() const noexcept {
            return swizzle != std::array<VkComponentSwizzle, 4>{};
        }
    };

    struct Variant {
        VariantKey key;
        vk::Sampler sampler;
    };

    static constexpr size_t MAX_VARIANTS = 32;

    [[nodiscard]] VariantKey MakeKey(const ImageView& image_view, bool is_depth) const noexcept;
    [[nodiscard]] VkSampler Find(const VariantKey& key) const noexcept;
    VkSampler Emplace(VariantKey key);

#ifdef PS5_NATIVE
    std::shared_ptr<u8> native_gpu_pin;
#endif
    CustomBorderColorBudget custom_border_color_budget;
    std::vector<Variant> variants;

    const Device* device_ptr{nullptr};
    VkSamplerCreateInfo base_ci{};
    VkSamplerReductionModeEXT reduction_mode{VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE_EXT};
    std::array<float, 4> border_color{};
    std::array<float, 4> srgb_border_color{};
    f32 default_anisotropy{1.0f};

    bool has_added_anisotropy{};
    bool has_linear_filtering{};
    bool has_depth_comparison{};
    bool has_minmax_reduction{};
    bool has_custom_border_colors{};
    bool has_srgb_border_color{};
    bool needs_swizzle_mapping{};
};

struct TextureCacheParams {
    static constexpr bool ENABLE_VALIDATION = true;
    static constexpr bool FRAMEBUFFER_BLITS = false;
    static constexpr bool HAS_EMULATED_COPIES = false;
    static constexpr bool HAS_DEVICE_MEMORY_INFO = true;
    static constexpr bool IMPLEMENTS_ASYNC_DOWNLOADS = true;
    static constexpr bool HAS_MSAA_DOWNLOADS = true;

    using Runtime = Vulkan::TextureCacheRuntime;
    using Image = Vulkan::Image;
    using ImageAlloc = Vulkan::ImageAlloc;
    using ImageView = Vulkan::ImageView;
    using Sampler = Vulkan::Sampler;
    using Framebuffer = Vulkan::Framebuffer;
    using AsyncBuffer = Vulkan::StagingBufferRef;
    using BufferType = VkBuffer;
};

using TextureCache = VideoCommon::TextureCache<TextureCacheParams>;

} // namespace Vulkan
