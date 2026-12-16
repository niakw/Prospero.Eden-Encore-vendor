"""Exact inverse of the native rasterizer changes after the frozen mesh receipt.

Never normalizes arbitrary source: both full Git blob identities and every hunk
are checked. This is test-only; the current GPU runtime stays untouched.
"""
import hashlib

PREDECESSOR = "cbe36bc408dce12a5a860f3ad619a804818f108f"
SUCCESSOR = "78e948a8ce9b73772f59bf7770d8993ee0a3f6d3"
# [successor 0-based line, predecessor lines, successor lines]; reverse in
# descending line order. Diff derived from the two exact Git blobs.
HUNKS = [
  [
    231,
    [
      "    // 6 triangle vertices per quad, base vertex is part of the index",
      "    // See BindQuadIndexBuffer for more details",
      "    if (draw_state.topology == Maxwell::PrimitiveTopology::Quads) {",
      "        params.num_vertices = (params.num_vertices / 4) * 6;",
      "        params.base_vertex = 0;"
    ],
    [
      "    if (draw_state.topology == Maxwell::PrimitiveTopology::Quads ||",
      "        draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {",
      "        const u64 expanded = QuadTriangleIndexCount(params.num_vertices,",
      "            draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip);",
      "        const bool array_overflow = !is_indexed &&",
      "            u64{draw_state.vertex_buffer.first} + draw_state.vertex_buffer.count > ~u32{0};",
      "        params.num_vertices = expanded <= ~u32{0} && !array_overflow ?",
      "            static_cast<u32>(expanded) : 0;",
      "        // The converted indexed stream starts at zero. Its values remain",
      "        // guest indices; Vulkan applies the guest baseVertex exactly once.",
      "        // Array LUTs still contain absolute vertex indices.",
      "        params.first_index = 0;",
      "        if (!is_indexed) params.base_vertex = 0;"
    ]
  ],
  [
    245,
    [
      "    } else if (draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {",
      "        params.num_vertices = params.num_vertices >= 2 ? (params.num_vertices - 2) / 2 * 6 : 0;",
      "        params.base_vertex = 0;",
      "        params.is_indexed = true;"
    ],
    []
  ],
  [
    922,
    [],
    [
      "    // Indirect quads need per-command topology expansion, not a direct LUT.",
      "    // Never submit an unconverted guest command against a triangle pipeline.",
      "    const auto topology = maxwell3d->draw_manager.draw_state.topology;",
      "    if (topology == Maxwell::PrimitiveTopology::Quads ||",
      "        topology == Maxwell::PrimitiveTopology::QuadStrip) {",
      "        return;",
      "    }"
    ]
  ],
  [
    930,
    [],
    [
      "    // Reject invalid driver-owned indirect arguments before any guest cache",
      "    // acquisition or GPU submission. Preserve OpenGL's separate contract.",
      "    // Unlike vkCmdDrawIndirect with drawCount <= 1, the Count variants",
      "    // always require a complete, aligned command stride (Vulkan 03110/03142).",
      "    // Do not change the separate OpenGL convention for a zero stride.",
      "    const size_t count_stride_min = params.is_indexed ?",
      "        sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);",
      "    if ((params.include_count && !device.CanDrawIndirectCount()) ||",
      "        (!params.is_byte_count && !params.include_count &&",
      "         !device.CanDrawIndirectMulti(params.max_draw_counts)) ||",
      "        (params.is_byte_count && !device.CanDrawIndirectByteCount(params.stride)) ||",
      "        (params.include_count &&",
      "         (params.stride < count_stride_min || (params.stride % sizeof(u32)) != 0)) ||",
      "        (!params.is_byte_count &&",
      "         params.max_draw_counts > device.GetPhysical().GetProperties().limits.maxDrawIndirectCount)) {",
      "        return;",
      "    }"
    ]
  ],
  [
    958,
    [
      "        const auto indirect_buffer = buffer_cache.GetDrawIndirectBuffer();",
      "        const auto& buffer = indirect_buffer.first;",
      "        const auto& offset = indirect_buffer.second;",
      "        // UpdateDrawIndirect can deliberately reject an unmapped/overflowing",
      "        // guest command span. Never record a Vulkan draw with a null buffer.",
      "        if (!buffer) {"
    ],
    [
      "        // Fragmented guest command pages are gathered using GPU-owned buffers;",
      "        // no CPU snapshot may override newer commands produced by the GPU.",
      "        const auto [buffer_obj, offset] = buffer_cache.GetDrawIndirectGpuBuffer();",
      "        if (buffer_obj == VK_NULL_HANDLE) {"
    ]
  ],
  [
    965,
    [
      "            scheduler.Record([buffer_obj = buffer->Handle(), offset,"
    ],
    [
      "            scheduler.Record([buffer_obj, offset,"
    ]
  ],
  [
    986,
    [
      "                              buffer_obj = buffer->Handle(), offset_base, offset,"
    ],
    [
      "                              buffer_obj, offset_base, offset,"
    ]
  ],
  [
    1005,
    [
      "        scheduler.Record([buffer_obj = buffer->Handle(), offset, params,"
    ],
    [
      "        scheduler.Record([buffer_obj, offset, params,"
    ]
  ],
  [
    2222,
    [],
    [
      "        std::vector<NativeComputeBufferBinding> staged_native_buffers;"
    ]
  ],
  [
    2231,
    [
      "                    bindings, native_texels))"
    ],
    [
      "                    bindings, native_texels, staged_native_buffers))"
    ]
  ],
  [
    2337,
    [],
    [
      "        std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};"
    ]
  ],
  [
    2339,
    [
      "            std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};"
    ],
    []
  ],
  [
    2418,
    [
      "            // Validate every writable VkBuffer BEFORE marking any guest",
      "            // page GPU-dirty. A null handle discovered on the Nth binding",
      "            // must not taint earlier buffers when no vkCmdDispatch exists.",
      "            for (const auto& storage : resources->storage_buffers) {",
      "                if (!storage.is_written) continue;",
      "                const auto [buffer, offset] = buffer_cache.ObtainBuffer(",
      "                    storage.gpu_address, storage.bytes,",
      "                    VideoCommon::ObtainBufferSynchronize::NoSynchronize,",
      "                    VideoCommon::ObtainBufferOperation::DoNothing);",
      "                if (!buffer || buffer->Handle() == VK_NULL_HANDLE)"
    ],
    [
      "            // Compare every descriptor (including read-only CBUF/SSBO/texels)",
      "            // to the actual VkBuffer selected during ConfigureNative. A",
      "            // physically identical GMMU mapping can now have a new owner",
      "            // after a cache merge or eviction during the intervening reads.",
      "            if (staged_native_buffers.size() != resources->uniform_buffers.size() +",
      "                    resources->storage_buffers.size() + native_texels.size())",
      "                return false;",
      "            for (const auto& binding : staged_native_buffers) {",
      "                const auto cpu = gpu_memory->GpuToCpuAddress(binding.gpu);",
      "                if (!cpu || *cpu != binding.physical ||",
      "                    !Shader::Ampere::NativeQmdContiguousGpuSpan(",
      "                        binding.gpu, binding.bytes, [this](u64 page) {",
      "                            return gpu_memory->GpuToCpuAddress(page);",
      "                        }))"
    ]
  ],
  [
    2433,
    [
      "                static_cast<void>(offset);",
      "            }",
      "            // Validate all writable texel views as well, before any",
      "            // CBUF/SSBO/image-buffer page is marked GPU-dirty.",
      "            for (const auto& texel : native_texels) {",
      "                if (!texel.is_written) continue;",
      "                const auto [buffer, offset] = buffer_cache.ObtainBuffer(",
      "                    texel.guest_gpu_address, texel.guest_bytes,",
      "                    VideoCommon::ObtainBufferSynchronize::NoSynchronize,",
      "                    VideoCommon::ObtainBufferOperation::DoNothing);",
      "                if (!buffer || buffer->Handle() == VK_NULL_HANDLE)"
    ],
    [
      "                const auto [buffer, offset] =",
      "                    buffer_cache.LookupCPUBuffer(binding.physical, binding.bytes);",
      "                if (!buffer || buffer->IsFallback() || buffer->Handle() != binding.handle ||",
      "                    buffer->DeviceAddress() != binding.address || offset != binding.offset)"
    ]
  ],
  [
    2438,
    [
      "                static_cast<void>(offset);"
    ],
    [
      "                buffer->MarkUsage(offset, binding.bytes);"
    ]
  ],
  [
    2440,
    [
      "            for (const auto& storage : resources->storage_buffers) {",
      "                if (!storage.is_written) continue;",
      "                static_cast<void>(buffer_cache.ObtainBuffer(",
      "                    storage.gpu_address, storage.bytes,",
      "                    VideoCommon::ObtainBufferSynchronize::NoSynchronize,",
      "                    VideoCommon::ObtainBufferOperation::MarkAsWritten));",
      "            }",
      "            for (const auto& texel : native_texels) {",
      "                if (!texel.is_written) continue;",
      "                static_cast<void>(buffer_cache.ObtainBuffer(",
      "                    texel.guest_gpu_address, texel.guest_bytes,",
      "                    VideoCommon::ObtainBufferSynchronize::NoSynchronize,",
      "                    VideoCommon::ObtainBufferOperation::MarkAsWritten));",
      "            }"
    ],
    []
  ],
  [
    2456,
    [
      "        // Publish only after the actual dispatch closure was accepted. CPU",
      "        // readback/invalidation cannot observe the queue without its dirty",
      "        // image ownership while texture_commit_lock remains held."
    ],
    [
      "        // Publish only after the actual dispatch closure was accepted. Both",
      "        // cache locks remain held: rejected submission never dirties RAM,",
      "        // and no lookup may allocate or change the validated VkBuffer.",
      "        for (const auto& binding : staged_native_buffers) {",
      "            if (binding.is_written)",
      "                buffer_cache.CommitRegisteredBufferWrite(binding.physical, binding.bytes);",
      "        }"
    ]
  ],
  [
    2467,
    [],
    [
      "        buffer_commit_lock.unlock();"
    ]
  ],
  [
    2498,
    [],
    [
      "    const auto& qmd{kepler_compute->launch_description};",
      "    auto indirect_address = kepler_compute->GetIndirectComputeAddress();",
      "    std::array<u32, 3> dim{qmd.grid_dim_x, qmd.grid_dim_y, qmd.grid_dim_z};",
      "    // An indirect command spans three guest words, not necessarily one",
      "    // physical allocation. Gather fragmented mappings before cache locks:",
      "    // ReadBlock flushes GPU owners and may acquire the same cache mutexes.",
      "    if (indirect_address.has_value()) {",
      "        const auto address = *indirect_address;",
      "        constexpr size_t bytes = 3 * sizeof(u32);",
      "        if (address % sizeof(u32) != 0) {",
      "            return;",
      "        }",
      "        if (!gpu_memory->IsGranularRange(address, bytes) &&",
      "            !gpu_memory->IsContinuousRange(address, bytes)) {",
      "            if (!gpu_memory->IsFullyMappedRange(address, bytes)) {",
      "                return;",
      "            }",
      "            gpu_memory->ReadBlock(address, dim.data(), bytes);",
      "            indirect_address.reset();",
      "        }",
      "    }",
      "    // A direct dispatch with an empty axis launches no workgroups. Do not",
      "    // publish storage/image writes for a command that cannot execute a shader.",
      "    if (!indirect_address && (dim[0] == 0 || dim[1] == 0 || dim[2] == 0)) {",
      "        return;",
      "    }",
      "    // Reject invalid direct (including gathered) dimensions before configuring",
      "    // descriptors or marking guest storage as GPU-written.",
      "    if (!indirect_address) {",
      "        const std::array<u32, 3> max_dim{device.GetMaxComputeWorkGroupCount()};",
      "        if (dim[0] > max_dim[0] || dim[1] > max_dim[1] || dim[2] > max_dim[2]) {",
      "            return;",
      "        }",
      "    }"
    ]
  ],
  [
    2623,
    [
      "    const auto& qmd{kepler_compute->launch_description};",
      "    auto indirect_address = kepler_compute->GetIndirectComputeAddress();"
    ],
    []
  ],
  [
    2630,
    [
      "#ifdef PS5_NATIVE",
      "        // A guest indirect-command address can become unmapped after a",
      "        // shader/descriptor remap. Reject the missing binding before Vulkan",
      "        // barriers or a worker lambda captures buffer->Handle().",
      "        if (!buffer || buffer->Handle() == VK_NULL_HANDLE) {"
    ],
    [
      "        // A fallback VkBuffer can have a handle but no guest storage.",
      "        if (!buffer || buffer->SizeBytes() < 12 || offset % 4 != 0 ||",
      "            offset > buffer->SizeBytes() - 12 || buffer->Handle() == VK_NULL_HANDLE) {"
    ]
  ],
  [
    2635,
    [
      "#endif"
    ],
    []
  ],
  [
    2641,
    [
      "            if (::Eden::DevVulkan::compute_barriers) {",
      "                cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
      "                                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |",
      "                                           VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,",
      "                                       0, COMPUTE_INPUT_BARRIER);",
      "            }"
    ],
    [
      "            // Indirect arguments are an API read dependency, not an optional",
      "            // development compute-write barrier.",
      "            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
      "                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |",
      "                                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,",
      "                                   0, COMPUTE_INPUT_BARRIER);"
    ]
  ],
  [
    2657,
    [
      "    const std::array<u32, 3> dim{qmd.grid_dim_x, qmd.grid_dim_y, qmd.grid_dim_z};",
      "    const std::array<u32, 3> max_dim{device.GetMaxComputeWorkGroupCount()};",
      "    if (dim[0] > max_dim[0] || dim[1] > max_dim[1] || dim[2] > max_dim[2]) {",
      "        return;",
      "    }"
    ],
    []
  ],
  [
    3206,
    [],
    [
      "        // Deferred BCn guest reads can flush GPU-owned texture pages. The",
      "        // frame already owns texture_cache.mutex; retain the readback without",
      "        // attempting to acquire that non-recursive mutex again.",
      "        NativeTextureReadLockScope frame_texture_read_scope{this};"
    ]
  ],
  [
    3461,
    [
      "    const auto post_op = IS_IMAGE_UPLOAD ? VideoCommon::ObtainBufferOperation::DoNothing",
      "                                         : VideoCommon::ObtainBufferOperation::MarkAsWritten;"
    ],
    [
      "    // Acquisition alone must not publish a GPU write: alignment and the",
      "    // backend handle still need to be accepted.",
      "    static constexpr auto post_op = VideoCommon::ObtainBufferOperation::DoNothing;"
    ]
  ],
  [
    3466,
    [
      "#ifdef PS5_NATIVE",
      "    // Guest size alone does not prove a valid GPU buffer handle.",
      "    if (!buffer || buffer->Handle() == VK_NULL_HANDLE) {"
    ],
    [
      "    // The fallback buffer may have a valid backend handle but no guest storage.",
      "    if (!buffer || buffer_size == 0 || buffer->SizeBytes() < buffer_size ||",
      "        offset > buffer->SizeBytes() - buffer_size || buffer->Handle() == VK_NULL_HANDLE) {"
    ]
  ],
  [
    3471,
    [
      "#endif"
    ],
    []
  ],
  [
    3480,
    [
      "        if (offset % BytesPerBlock(image->info.format)) {"
    ],
    [
      "        const u32 block_bytes = BytesPerBlock(image->info.format);",
      "        if (block_bytes == 0 || offset % block_bytes != 0 ||",
      "            !buffer_cache.MarkObtainedBufferWritten(buffer_operand.address, buffer_size,",
      "                                                   *buffer, offset)) {"
    ]
  ]
]

def _git_blob(source: str) -> str:
    raw = source.encode()
    return hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()

POST_2026_12_11_RASTERIZER_INVERSE = [
  [
    677,
    [
      "    UpdateDynamicStates();"
    ],
    [
      "    UpdateDynamicStates(pipeline);"
    ]
  ],
  [
    3094,
    [],
    [
      "size_t RasterizerVulkan::CommitSyncOperations() {",
      "    return fence_manager.CommitSyncOperations();",
      "}",
      ""
    ]
  ],
  [
    3306,
    [
      "#ifdef PS5_NATIVE",
      "    // Present may run after a guest page remap without another draw.",
      "    // Commit queued guest-memory invalidations before reading cached image",
      "    // flags, never while holding texture_cache.mutex (invalidation takes it)."
    ],
    [
      "    // Both Linux and PS5 may present after a guest page remap without another",
      "    // draw. Commit pending GMMU/guest-write invalidations before consulting",
      "    // accelerated image freshness. This must remain outside texture_cache.mutex",
      "    // because InnerInvalidation acquires the cache lock itself."
    ]
  ],
  [
    3311,
    [
      "#endif"
    ],
    []
  ],
  [
    3321,
    [
      "#ifdef PS5_NATIVE",
      "    // A valid guest image-map entry does not guarantee that its Vulkan image",
      "    // and color view survived GPU allocation/recreation. Never send a null",
      "    // attachment into the compositor; use the existing raw guest upload."
    ],
    [
      "    // A valid guest image-map entry does not guarantee a usable Vulkan image",
      "    // and 2D sampled view. The Linux composite path uses the same descriptor",
      "    // contract as PS5: never publish a null sampled view without a valid",
      "    // nullDescriptor feature. Fall back to the real guest-memory upload."
    ]
  ],
  [
    3328,
    [],
    [
      "#ifdef PS5_NATIVE"
    ]
  ],
  [
    3508,
    [
      "void RasterizerVulkan::UpdateDynamicStates() {"
    ],
    [
      "void RasterizerVulkan::UpdateDynamicStates(const GraphicsPipeline* prepared_pipeline) {"
    ]
  ],
  [
    3570,
    [
      "        UpdateAlphaToCoverageEnable(regs);",
      "        UpdateAlphaToOneEnable(regs);"
    ],
    [
      "        UpdateAlphaToCoverageEnable(regs, prepared_pipeline);",
      "        UpdateAlphaToOneEnable(regs, prepared_pipeline);"
    ]
  ],
  [
    4132,
    [
      "void RasterizerVulkan::UpdateAlphaToCoverageEnable(Tegra::Engines::Maxwell3D::Regs& regs) {"
    ],
    [
      "void RasterizerVulkan::UpdateAlphaToCoverageEnable(Tegra::Engines::Maxwell3D::Regs& regs,",
      "                                                   const GraphicsPipeline* prepared_pipeline) {"
    ]
  ],
  [
    4143,
    [
      "    GraphicsPipeline* const pipeline = prepared_pipeline;"
    ],
    [
      "    const GraphicsPipeline* const pipeline = prepared_pipeline;"
    ]
  ],
  [
    4145,
    [
      "    GraphicsPipeline* const pipeline ="
    ],
    [
      "    const GraphicsPipeline* const pipeline ="
    ]
  ],
  [
    4155,
    [
      "void RasterizerVulkan::UpdateAlphaToOneEnable(Tegra::Engines::Maxwell3D::Regs& regs) {"
    ],
    [
      "void RasterizerVulkan::UpdateAlphaToOneEnable(Tegra::Engines::Maxwell3D::Regs& regs,",
      "                                              const GraphicsPipeline* prepared_pipeline) {"
    ]
  ],
  [
    4171,
    [
      "    GraphicsPipeline* const pipeline = prepared_pipeline;"
    ],
    [
      "    const GraphicsPipeline* const pipeline = prepared_pipeline;"
    ]
  ],
  [
    4173,
    [
      "    GraphicsPipeline* const pipeline ="
    ],
    [
      "    const GraphicsPipeline* const pipeline ="
    ]
  ],
  [
    4254,
    [
      "    if (!state_tracker.TouchBlending() && !color_output_changed) {"
    ],
    [
      "    // Render-target format writes dirty the texture-cache attachment owner,",
      "    // not BlendEnable. A format-only switch between integer and normalized",
      "    // targets must still publish the correct Vulkan blend enable state.",
      "    // Keep the eight-target format key identical to the validated NX2",
      "    // upstream rasterizer; this path is shared by NS1 and NS2.",
      "    u64 target_formats{};",
      "    for (size_t index = 0; index < Maxwell::NumRenderTargets; ++index) {",
      "        target_formats |= u64{static_cast<u32>(regs.rt[index].format)} << (index * 8);",
      "    }",
      "    bool integer_targets_changed = false;",
      "    if (target_formats != last_target_formats) {",
      "        last_target_formats = target_formats;",
      "        u32 integer_targets{};",
      "        for (size_t index = 0; index < Maxwell::NumRenderTargets; ++index) {",
      "            if (regs.rt[index].format != Tegra::RenderTargetFormat::NONE &&",
      "                IsPixelFormatInteger(VideoCore::Surface::PixelFormatFromRenderTargetFormat(",
      "                    regs.rt[index].format))) {",
      "                integer_targets |= u32{1} << index;",
      "            }",
      "        }",
      "        integer_targets_changed = integer_targets != last_integer_targets;",
      "        last_integer_targets = integer_targets;",
      "    }",
      "    if (!state_tracker.TouchBlending() && !color_output_changed &&",
      "        !integer_targets_changed) {"
    ]
  ],
  [
    4307,
    [
      "    if (state_tracker.TouchBlendEnable()) {"
    ],
    [
      "    if (state_tracker.TouchBlendEnable() || integer_targets_changed) {"
    ]
  ],
  [
    4310,
    [
      "            bool is_integer = false;",
      "            if (regs.rt[index].format != Tegra::RenderTargetFormat::NONE) {",
      "                const auto format =",
      "                    VideoCore::Surface::PixelFormatFromRenderTargetFormat(regs.rt[index].format);",
      "                is_integer = IsPixelFormatInteger(format);",
      "            }"
    ],
    [
      "            const bool is_integer = (last_integer_targets & (u32{1} << index)) != 0;"
    ]
  ]
]

def restore_native_rasterizer_post_mesh(name: str, source: str) -> str:

    # PS5 C797 QueryCache dirty snapshot was repaired in the SELECTED
    # native rasterizer after the historical mesh test was frozen.
    # Reverse only that exact full-file owner in this audit copy.
    if name.split("/")[-1] == "vulkan_rasterizer.cpp" and _git_blob(source) == "d32aff63c789ea5e2bd496db8205f06e2d442476":
        added = "    // The PS5 native Vulkan build selects this rasterizer instead of\n    // vk_rasterizer.cpp. TU104 MME_DMA_READ probes QueryCache-only dirty\n    // reports before retiring their host fences. Query coherence cannot\n    // depend on the texture accuracy preset or BufferCache ownership.\n    if (True(which & VideoCommon::CacheType::QueryCache) &&\n        query_cache.IsRegionGpuModified(addr, size)) {\n        return true;\n    }\n"
        assert source.count(added) == 1, ("native QueryCache historical inverse drift", name)
        source = source.replace(added, "", 1)
        assert _git_blob(source) == "8a2a6b1f56dd015b1de192727b8d56977e236760", (
            "native QueryCache predecessor drift", name)

    # The Dec12 masked-colour-clear fix passes the actual nonzero MRT index
    # to the blitter. Reverse ONLY its byte-pinned one-line successor on this
    # historical audit copy. Never remove this fix from the live rasterizer.
    if name.split("/")[-1] == "vulkan_rasterizer.cpp" and _git_blob(source) == "8a2a6b1f56dd015b1de192727b8d56977e236760":
        current = "            blit_image.ClearColor(framebuffer, regs.clear_surface.RT, color_mask, regs.clear_color, dst_region);"
        previous = "            blit_image.ClearColor(framebuffer, color_mask, regs.clear_color, dst_region);"
        assert source.count(current) == 1, ("masked clear historical inverse drift", name)
        source = source.replace(current, previous, 1)
        assert _git_blob(source) == "9181284337bf81cbf2fb4a6f0eef050bfde6c732", (
            "masked clear predecessor drift", name)

    # A strict whole-file inverse of subsequent source fixes through 11 Dec:
    # dynamic state pipeline lifetime, blending, presentation and sync.
    # Do NOT bypass the original mesh/descriptor assertions below.
    if name.split("/")[-1] == "vulkan_rasterizer.cpp" and _git_blob(source) == "9181284337bf81cbf2fb4a6f0eef050bfde6c732":
        lines = source.split("\n")
        for pos, before, after in reversed(POST_2026_12_11_RASTERIZER_INVERSE):
            assert lines[pos:pos + len(after)] == after, ("post-mesh rasterizer inverse drift", name, pos)
            lines[pos:pos + len(after)] = before
        source = "\n".join(lines)
        assert _git_blob(source) == "5491588f7299f4b15df75983ddd0872a721c2158", ("post-mesh rasterizer predecessor drift", name)
    if name.split("/")[-1] != "vulkan_rasterizer.cpp":
        return source
    digest = _git_blob(source)
    # Later P0 fix: never submit synthetic null VkBuffers as indirect
    # compute commands. Reverse only its exact changed production blob.
    if digest == "5491588f7299f4b15df75983ddd0872a721c2158":
        after = "if (!buffer || buffer->IsFallback() || buffer->SizeBytes() < 12 || offset % 4 != 0 ||"
        before = "if (!buffer || buffer->SizeBytes() < 12 || offset % 4 != 0 ||"
        assert source.count(after) == 1, ("compute fallback owner drift", name)
        source = source.replace(after, before, 1)
        assert _git_blob(source) == SUCCESSOR, ("compute fallback predecessor drift", name)
        digest = SUCCESSOR
    if digest == PREDECESSOR or digest != SUCCESSOR:
        return source
    lines = source.split("\n")
    for pos, before, after in reversed(HUNKS):
        assert lines[pos:pos + len(after)] == after, ("rasterizer successor drift", name, pos)
        lines[pos:pos + len(after)] = before
    result = "\n".join(lines)
    assert _git_blob(result) == PREDECESSOR, ("rasterizer predecessor drift", name)
    return result
