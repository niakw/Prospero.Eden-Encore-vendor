"""Exact post-R23 MSAA handle fallback receipt. Historic blob stays immutable."""
import hashlib
OLD="5b04321fa45d6b5e6af1d4b17bcf695348d0dd90"
NEW="efd77028f0710ea9e50cbbe77b04eebf3f306610"
CURRENT_CPU_RACE="1c40cc3b968c76fc505f5cea63218b93e89b4529"
CURRENT_DRAWTEXTURE="aa3ff8baf97f075d1adf44a9d19335c89403c8e1"
DRAW_TEXTURE_BEFORE="void RasterizerVulkan::DrawTexture() {\n    SCOPE_EXIT { SyncProbe(scheduler, \"draw_texture\", nullptr); };\n\n    SCOPE_EXIT {\n        gpu.TickWork();\n    };\n    FlushWork();\n    // Apply queued guest page remaps before reading cache-owned texture views.\n    // InnerInvalidation itself locks texture_cache.mutex.\n    gpu_memory->FlushCaching();\n\n    std::scoped_lock l{texture_cache.mutex};\n    texture_cache.SynchronizeDescriptors(false);\n    texture_cache.UpdateRenderTargets(false);\n\n#ifdef PS5_NATIVE\n    // Raw blit uses its own viewport/scissor and pipeline. The next\n    // guest draw restores dynamic state after Scheduler::InvalidateState.\n    // Avoid wasted state setup while texture_cache.mutex is held.\n#else\n    UpdateDynamicStates();\n#endif\n\n    query_cache.NotifySegment(true);\n    query_cache.CounterEnable(VideoCommon::QueryType::ZPassPixelCount64, maxwell3d->regs.zpass_pixel_count_enable);\n    const auto& draw_texture_state = maxwell3d->draw_manager.draw_texture_state;\n    const auto& sampler = texture_cache.GetSampler(draw_texture_state.src_sampler, false);\n    const auto& texture = texture_cache.GetImageView(draw_texture_state.src_texture);\n    const auto* framebuffer = texture_cache.GetFramebuffer();\n\n    const bool src_rescaling = texture_cache.IsRescaling() && texture.IsRescaled();\n    const bool dst_rescaling = texture_cache.IsRescaling() && framebuffer->IsRescaled();\n\n    const auto ScaleSrc = [&](auto dim_f) -> s32 {\n        auto dim = static_cast<s32>(dim_f);\n        return src_rescaling ? Settings::values.resolution_info.ScaleUp(dim) : dim;\n    };\n\n    const auto ScaleDst = [&](auto dim_f) -> s32 {\n        auto dim = static_cast<s32>(dim_f);\n        return dst_rescaling ? Settings::values.resolution_info.ScaleUp(dim) : dim;\n    };\n\n    Region2D dst_region = {Offset2D{.x = ScaleDst(draw_texture_state.dst_x0),\n                                    .y = ScaleDst(draw_texture_state.dst_y0)},\n                           Offset2D{.x = ScaleDst(draw_texture_state.dst_x1),\n                                    .y = ScaleDst(draw_texture_state.dst_y1)}};\n    Region2D src_region = {Offset2D{.x = ScaleSrc(draw_texture_state.src_x0),\n                                    .y = ScaleSrc(draw_texture_state.src_y0)},\n                           Offset2D{.x = ScaleSrc(draw_texture_state.src_x1),\n                                    .y = ScaleSrc(draw_texture_state.src_y1)}};\n    Extent3D src_size = {static_cast<u32>(ScaleSrc(texture.size.width)),\n                         static_cast<u32>(ScaleSrc(texture.size.height)), texture.size.depth};\n    blit_image.BlitColor(framebuffer, texture.RenderTarget(), texture.ImageHandle(),\n                         sampler->Handle(), dst_region, src_region, src_size);\n#ifdef PS5_NATIVE\n    // Raw-image blit directly binds its own Vulkan graphics pipeline.\n    // It does not invalidate Scheduler's cached guest graphics state.\n    // Ensure the following guest draw rebinds pipeline and descriptors.\n    scheduler.InvalidateState();\n#endif\n}\n"
DRAW_TEXTURE_AFTER="void RasterizerVulkan::DrawTexture() {\n    SCOPE_EXIT { SyncProbe(scheduler, \"draw_texture\", nullptr); };\n\n    SCOPE_EXIT {\n        gpu.TickWork();\n    };\n    FlushWork();\n    // Apply queued guest page remaps before reading cache-owned texture views.\n    // InnerInvalidation itself locks texture_cache.mutex.\n    gpu_memory->FlushCaching();\n\n    std::scoped_lock l{texture_cache.mutex};\n    texture_cache.SynchronizeDescriptors(false);\n    texture_cache.UpdateRenderTargets(false);\n\n#ifdef PS5_NATIVE\n    // Raw blit uses its own viewport/scissor and pipeline. The next\n    // guest draw restores dynamic state after Scheduler::InvalidateState.\n    // Avoid wasted state setup while texture_cache.mutex is held.\n#else\n    UpdateDynamicStates();\n#endif\n\n    query_cache.NotifySegment(true);\n    query_cache.CounterEnable(VideoCommon::QueryType::ZPassPixelCount64, maxwell3d->regs.zpass_pixel_count_enable);\n    const auto& draw_texture_state = maxwell3d->draw_manager.draw_texture_state;\n    const auto& sampler = texture_cache.GetSampler(draw_texture_state.src_sampler, false);\n    const auto& texture = texture_cache.GetImageView(draw_texture_state.src_texture);\n    const auto* framebuffer = texture_cache.GetFramebuffer();\n\n    const bool src_rescaling = texture_cache.IsRescaling() && texture.IsRescaled();\n    const bool dst_rescaling = texture_cache.IsRescaling() && framebuffer->IsRescaled();\n\n    const auto ScaleSrc = [&](auto dim_f) -> s32 {\n        auto dim = static_cast<s32>(dim_f);\n        return src_rescaling ? Settings::values.resolution_info.ScaleUp(dim) : dim;\n    };\n\n    const auto ScaleDst = [&](auto dim_f) -> s32 {\n        auto dim = static_cast<s32>(dim_f);\n        return dst_rescaling ? Settings::values.resolution_info.ScaleUp(dim) : dim;\n    };\n\n    Region2D dst_region = {Offset2D{.x = ScaleDst(draw_texture_state.dst_x0),\n                                    .y = ScaleDst(draw_texture_state.dst_y0)},\n                           Offset2D{.x = ScaleDst(draw_texture_state.dst_x1),\n                                    .y = ScaleDst(draw_texture_state.dst_y1)}};\n    Region2D src_region = {Offset2D{.x = ScaleSrc(draw_texture_state.src_x0),\n                                    .y = ScaleSrc(draw_texture_state.src_y0)},\n                           Offset2D{.x = ScaleSrc(draw_texture_state.src_x1),\n                                    .y = ScaleSrc(draw_texture_state.src_y1)}};\n    Extent3D src_size = {static_cast<u32>(ScaleSrc(texture.size.width)),\n                         static_cast<u32>(ScaleSrc(texture.size.height)), texture.size.depth};\n\n    std::optional<VkRect2D> scissor;\n    if (maxwell3d->regs.scissor_test[0].enable) {\n        u32 up_scale = 1;\n        u32 down_shift = 0;\n        if (dst_rescaling) {\n            up_scale = Settings::values.resolution_info.up_scale;\n            down_shift = Settings::values.resolution_info.down_shift;\n        }\n        scissor = GetScissorState(maxwell3d->regs, 0, up_scale, down_shift);\n    }\n\n    const auto& fb_images = framebuffer->Images();\n    const auto fb_end = fb_images.begin() + framebuffer->NumImages();\n    const bool src_is_target =\n        std::find(fb_images.begin(), fb_end, texture.ImageHandle()) != fb_end;\n    if (src_is_target && src_rescaling == dst_rescaling &&\n        src_region.start.x == dst_region.start.x && src_region.start.y == dst_region.start.y &&\n        src_region.end.x == dst_region.end.x && src_region.end.y == dst_region.end.y &&\n        maxwell3d->regs.blend.enable[0] == 0) {\n        return;\n    }\n\n    blit_image.BlitColor(framebuffer, texture.RenderTarget(), texture.ImageHandle(),\n                         sampler->Handle(), dst_region, src_region, src_size, scissor);\n}\n"
CPU_RACE_CONSTRUCTOR="""    buffer_cache.SetPendingCpuWrites(
        [this](const std::function<void(DAddr, size_t)>& callback) {
            gpu.ForEachPendingCpuWrite(callback);
        });
"""
CPU_RACE_BATCH="""void RasterizerVulkan::OnCacheInvalidations(std::span<const std::pair<DAddr, u64>> ranges) {
    // Remove the complete CPU-write batch from GPU-owned ranges before any
    // individual invalidation can download stale bytes over a later write.
    {
        std::scoped_lock lock{buffer_cache.mutex};
        buffer_cache.ClaimCpuWrites(ranges);
    }
    for (const auto& [addr, size] : ranges) OnCacheInvalidation(addr, size);
}

"""
BEFORE="    // Mesh draw workgroups are not indexed vertices. Only standard vertex\n    // draw calls may be split into handle-homogeneous runs.\n    attribute_handle_pipeline = nullptr;\n    attribute_handle_runs.clear();\n    if (split_attribute_handles && !mesh_draw && pipeline->UsesAttributeHandle()) {\n        CollectAttributeHandleRuns(is_indexed);\n        if (!attribute_handle_runs.empty()) {\n            attribute_handle_pipeline = pipeline;\n            pipeline->SetAttributeHandle(attribute_handle_runs.front().handle);\n        }\n    }\n    bool pipeline_ok = pipeline->Configure(is_indexed);\n    if (!pipeline_ok && pipeline->UsesForcedMsaaShadow()) {\n        // The shader may read/store its destination or the texture cache\n        // may have ended the shadow pass while binding descriptors.\n        // Resolve and RETRY this draw via the unchanged guest 1x pipeline.\n        if (native_msaa_shadow) (void)native_msaa_shadow->EndPrepared();\n        native_msaa_clear.reset();\n        native_samples = VK_SAMPLE_COUNT_1_BIT;\n        pipeline = pipeline_cache.CurrentGraphicsPipeline();\n        if (pipeline) {\n            prepared_pipeline = pipeline;\n            probe_pipeline = pipeline;\n            pipeline->SetEngine(maxwell3d, gpu_memory);\n            pipeline_ok = pipeline->Configure(is_indexed);\n        }\n    }\n"
AFTER="    // Mesh draw workgroups are not indexed vertices. Only standard vertex\n    // draw calls may be split into handle-homogeneous runs.\n    const auto prepare_attribute_handles = [&] {\n        attribute_handle_pipeline = nullptr;\n        attribute_handle_runs.clear();\n        if (split_attribute_handles && !pipeline->IsMeshPipeline() && pipeline->UsesAttributeHandle()) {\n            CollectAttributeHandleRuns(is_indexed);\n            if (!attribute_handle_runs.empty()) {\n                attribute_handle_pipeline = pipeline;\n                pipeline->SetAttributeHandle(attribute_handle_runs.front().handle);\n            }\n        }\n    };\n    prepare_attribute_handles();\n    bool pipeline_ok = pipeline->Configure(is_indexed);\n    if (!pipeline_ok && pipeline->UsesForcedMsaaShadow()) {\n        // The shader may read/store its destination or the texture cache\n        // may have ended the shadow pass while binding descriptors.\n        // Resolve and RETRY this draw via the unchanged guest 1x pipeline.\n        if (native_msaa_shadow) (void)native_msaa_shadow->EndPrepared();\n        native_msaa_clear.reset();\n        native_samples = VK_SAMPLE_COUNT_1_BIT;\n        pipeline = pipeline_cache.CurrentGraphicsPipeline();\n        if (pipeline) {\n            prepared_pipeline = pipeline;\n            probe_pipeline = pipeline;\n            pipeline->SetEngine(maxwell3d, gpu_memory);\n            // The 1x pipeline owns its own descriptor/attribute state. The\n            // rejected shadow is not a valid owner for later split draws.\n            prepare_attribute_handles();\n            pipeline_ok = pipeline->Configure(is_indexed);\n        }\n    }\n"
def blob(raw):
    return hashlib.sha1(b"blob "+str(len(raw)).encode()+b"\0"+raw).hexdigest()
def restore_pre_rebind(source):
    digest=blob(source.encode())
    if digest==CURRENT_DRAWTEXTURE:
        assert source.count("#include <optional>\n")==1
        assert source.count(DRAW_TEXTURE_AFTER)==1 and DRAW_TEXTURE_BEFORE not in source
        source=source.replace("#include <optional>\n","",1).replace(DRAW_TEXTURE_AFTER,DRAW_TEXTURE_BEFORE,1)
        digest=blob(source.encode())
        assert digest==CURRENT_CPU_RACE, ("DrawTexture normalization changed unrelated rasterizer bytes",digest)
    if digest==CURRENT_CPU_RACE:
        assert source.count(CPU_RACE_CONSTRUCTOR)==1
        assert source.count(CPU_RACE_BATCH)==1
        source=source.replace(CPU_RACE_CONSTRUCTOR,"",1).replace(CPU_RACE_BATCH,"",1)
        digest=blob(source.encode())
        assert digest==NEW, ("CPU-write race normalization changed unrelated rasterizer bytes",digest)
    if digest==OLD:
        return source
    assert digest==NEW, ("unreviewed rasterizer change",digest)
    assert source.count(AFTER)==1 and BEFORE not in source
    restored=source.replace(AFTER,BEFORE,1)
    assert blob(restored.encode())==OLD
    return restored

# The selected FC27 texture owner adds one reviewed Vulkan depth-compare type fix.
# Replay its exact one-hunk inverse before accepting the historic R23 receipt.
# Exact audit-only inverse of the post-FC27 texture-owner changes.
# Retain the full original oracle; never compile or ship this normalized copy.
def restore_fc27_texture_snapshot(source):
    if blob(source.encode()) != "ee63c2166eb9135de8be086053b11d4acfc6e17d":
        return source
    lines=source.split("\n")
    for index,current,previous in reversed((
        (16,["#include \"shader_recompiler/byte_addressed_image.h\""],[]),
        (158,["    // A combined image sampler consumes both a sampler and a sampled-image","    // slot. The two limits are independent on Vulkan devices.","    auto const sampler_limit = (std::max)(1U, (std::min)(host_info.max_per_stage_descriptor_samplers,","                                                         host_info.max_descriptor_set_samplers));"],[]),
        (164,["        auto const sampler_static_count = StaticDescriptorCount(info.texture_descriptors);","        auto const sampled_static_count = StaticDescriptorCount(info.texture_buffer_descriptors) + sampler_static_count;"],["        auto const sampled_static_count = StaticDescriptorCount(info.texture_buffer_descriptors) + StaticDescriptorCount(info.texture_descriptors);"]),
        (171,["        auto const sampled_budget = (std::min)(SaturatingSub(sampled_limit, sampled_static_count),","                                               SaturatingSub(sampler_limit, sampler_static_count));"],["        auto const sampled_budget = SaturatingSub(sampled_limit, sampled_static_count);"]),
        (178,["    return (std::min)({DESCRIPTOR_MAX_COUNT, sampled_limit, sampler_limit, resource_limit});"],["    return (std::min)({DESCRIPTOR_MAX_COUNT, sampled_limit, resource_limit});"]),
        (278,["static inline TextureType ReadTextureTypeCached(Environment& env, const ConstBufferAddr& cbuf);","","// Resolve the same type in the budget pass and in descriptor reflection.","// A dimension query carries no reliable texture type until its TIC is read.","TextureType ResolvedTextureType(Environment& env, const TextureInst& texture_inst,","                                IR::Opcode opcode) {","    const auto type = texture_inst.inst->Flags<IR::TextureInstInfo>().type.Value();","    if (opcode == IR::Opcode::ImageQueryDimensions) {","        return ReadTextureTypeCached(env, texture_inst.cbuf);","    }","    if (opcode == IR::Opcode::ImageFetch && type == TextureType::Color1D &&","        ReadTextureTypeCached(env, texture_inst.cbuf) == TextureType::Buffer) {","        return TextureType::Buffer;","    }","    return type;","}","","u32 DynamicSampledTextureArrayCount(Environment& env, const TextureInstVector& to_replace) {"],["u32 DynamicSampledTextureArrayCount(const TextureInstVector& to_replace) {"]),
        (304,["        const auto opcode = IndexedInstruction(*inst.inst);","        if (inst.cbuf.count <= 1 || IsStorageImageOpcode(opcode)) {","            continue;","        }","        auto flags{inst.inst->Flags<IR::TextureInstInfo>()};","        flags.type.Assign(ResolvedTextureType(env, inst, opcode));","        if (flags.type == TextureType::Buffer) {"],["        const auto flags{inst.inst->Flags<IR::TextureInstInfo>()};","        if (inst.cbuf.count <= 1 || IsStorageImageOpcode(IndexedInstruction(*inst.inst)) ||","            flags.type == TextureType::Buffer) {"]),
        (431,[],["static inline bool IsTexturePixelFormatIntegerCached(Environment& env,","                                                        const ConstBufferAddr& cbuf) {","    if (IsAttributeHandle(cbuf)) {","        return false;","    }","    return env.IsTexturePixelFormatInteger(GetTextureHandleCached(env, cbuf));","}"]),
        (432,[],[""]),
        (765,["        image_descriptors[index].is_byte_addressed |= desc.is_byte_addressed;"],[]),
        (791,["    const IR::Value handle(inst.Arg(0).IsEmpty() ? IR::Value{ir.Imm32(0)} : inst.Arg(0));"],["    const IR::Value handle(ir.Imm32(0));"]),
        (876,["    const u32 sampled_dynamic_cap = DynamicSampledTextureCap(program.info, host_info, DynamicSampledTextureArrayCount(env, to_replace));","    // Format classification belongs to the complete resolved TIC handle,","    // not merely its first CBUF word (separate sampler/shift can differ).","    std::optional<u32> last_format_handle;"],["    const u32 sampled_dynamic_cap = DynamicSampledTextureCap(program.info, host_info, DynamicSampledTextureArrayCount(to_replace));","    bool has_last_is_integer{false};","    u32 last_cbuf_index{};","    u32 last_cbuf_offset{};"]),
        (882,["        if (IsAttributeHandle(cbuf_addr)) {","            return false;","        }","        const u32 handle = GetTextureHandleCached(env, cbuf_addr);","        if (!last_format_handle || *last_format_handle != handle) {","            last_is_integer = env.IsTexturePixelFormatInteger(handle);","            last_format_handle = handle;"],["        if (has_last_is_integer && last_cbuf_index == cbuf_addr.index &&","            last_cbuf_offset == cbuf_addr.offset) {","            return last_is_integer;"]),
        (890,[],["        last_is_integer = IsTexturePixelFormatIntegerCached(env, cbuf_addr);","        last_cbuf_index = cbuf_addr.index;","        last_cbuf_offset = cbuf_addr.offset;","        has_last_is_integer = true;"]),
        (900,["        bool is_rect_sample{false};"],[]),
        (903,["            flags.type.Assign(ResolvedTextureType(env, texture_inst, inst->GetOpcode()));"],["            flags.type.Assign(ReadTextureTypeCached(env, cbuf));"]),
        (910,["            is_rect_sample = ReadTextureTypeCached(env, cbuf) == TextureType::Color2DRect;"],["            if (ReadTextureTypeCached(env, cbuf) == TextureType::Color2DRect) {","                PatchImageSampleImplicitLod(*texture_inst.block, *texture_inst.inst);","            }"]),
        (919,["            // Keep the 1D/2D mismatch robustness policy; only a bound buffer changes the type.","            flags.type.Assign(ResolvedTextureType(env, texture_inst, inst->GetOpcode()));"],["            if (flags.type != TextureType::Color1D) {","                break;","            }","            if (ReadTextureTypeCached(env, cbuf) == TextureType::Buffer) {","                // Replace with the bound texture type only when it's a texture buffer","                // If the instruction is 1D and the bound type is 2D, don't change the code and let","                // the rasterizer robustness handle it","                // This happens on Fire Emblem: Three Houses","                flags.type.Assign(TextureType::Buffer);","            }"]),
        (947,["            const bool byte_address{flags.image_byte_address != 0};","            if (byte_address) {","                if (!env.HasNativeInstructions() || env.ShaderStage() != Stage::Compute ||","                    inst->GetOpcode() != IR::Opcode::ImageWrite ||","                    flags.image_format != ImageFormat::R32_UINT ||","                    flags.type != TextureType::Color2D || count != 1 || IsAttributeHandle(cbuf)) {","                    throw NotImplementedException(\"Byte-addressed image store descriptor mode\");","                }","                const auto pixel_format{ReadTexturePixelFormatCached(env, cbuf)};","                const auto texture_type{ReadTextureTypeCached(env, cbuf)};","                if (!IsByteAddressed32BitColorFormat(pixel_format) ||","                    (texture_type != TextureType::Color2D && texture_type != TextureType::Color2DRect)) {","                    throw NotImplementedException(\"Byte-addressed B32 image store format or type\");","                }","                IR::IREmitter ir{*texture_inst.block,","                                 IR::Block::InstructionList::s_iterator_to(*inst)};","                const auto coords{inst->Arg(1)};","                const IR::U32 x{ir.CompositeExtract(coords, 0)};","                const IR::U32 y{ir.CompositeExtract(coords, 1)};","                inst->SetArg(1, ir.CompositeConstruct(ir.ShiftRightArithmetic(x, ir.Imm32(2)), y));","            }","            const bool is_integer{byte_address || is_texture_pixel_format_integer(cbuf)};"],["            const bool is_integer{is_texture_pixel_format_integer(cbuf)};"]),
        (987,["                    .is_byte_addressed = byte_address,"],[]),
        (1045,["        // The size query must use the final descriptor and the same array element.","        if (is_rect_sample) {","            PatchImageSampleImplicitLod(*texture_inst.block, *inst);","        }",""],[]),
        (1060,["namespace {","// Count the final reflected layout, after NVN storage reflection and dual","// vertex merging. Uniform texel buffers cannot be shortened by this pass.","struct SampledBudget {","    u64 samplers{};","    u64 sampled{};","    u64 resources{};","};","","SampledBudget MeasureSampledBudget(const IR::Program& program, u32 cap) {","    const auto& info = program.info;","    SampledBudget result{};","    for (const auto& desc : info.texture_descriptors) {","        result.samplers += (std::min)(desc.count, cap);","    }","    result.sampled = result.samplers + NumDescriptors(info.texture_buffer_descriptors);","    result.resources = result.sampled + NumDescriptors(info.constant_buffer_descriptors) +","                       NumDescriptors(info.storage_buffers_descriptors) +","                       NumDescriptors(info.image_buffer_descriptors) +","                       NumDescriptors(info.image_descriptors);","    return result;","}","","bool IsSampledTextureAccess(IR::Opcode opcode) {","    switch (opcode) {","    case IR::Opcode::ImageSampleImplicitLod:","    case IR::Opcode::ImageSampleExplicitLod:","    case IR::Opcode::ImageSampleDrefImplicitLod:","    case IR::Opcode::ImageSampleDrefExplicitLod:","    case IR::Opcode::ImageGather:","    case IR::Opcode::ImageGatherDref:","    case IR::Opcode::ImageFetch:","    case IR::Opcode::ImageQueryDimensions:","    case IR::Opcode::ImageQueryLod:","    case IR::Opcode::ImageGradient:","        return true;","    default:","        return false;","    }","}","","void ApplySampledArrayCap(IR::Program& program, u32 cap) {","    auto& descs = program.info.texture_descriptors;","    boost::container::small_vector<bool, 16> shrunk(descs.size());","    bool changed{};","    for (size_t i = 0; i < descs.size(); ++i) {","        if (descs[i].count > cap) {","            descs[i].count = cap;","            shrunk[i] = true;","            changed = true;","        }","    }","    if (!changed) return;","    // Keep descriptor identities stable: the rescaling pass and reflection","    // use these indices. Only change the length and its actual IR consumers.","    for (IR::Block* block : program.post_order_blocks) {","        for (IR::Inst& inst : block->Instructions()) {","            if (!IsSampledTextureAccess(inst.GetOpcode())) continue;","            const auto flags = inst.Flags<IR::TextureInstInfo>();","            if (flags.type == TextureType::Buffer) continue;","            const u32 index = flags.descriptor_index.Value();","            if (index >= descs.size())","                throw NotImplementedException(\"Invalid sampled descriptor index\");","            if (!shrunk[index]) continue;","            if (descs[index].count == 1) {","                inst.SetArg(0, IR::Value{});","            } else {","                if (inst.Arg(0).IsEmpty())","                    throw NotImplementedException(\"Missing sampled array element\");","                IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};","                inst.SetArg(0, ir.UMin(IR::U32{inst.Arg(0)}, ir.Imm32(descs[index].count - 1)));","            }","        }","    }","}","} // Anonymous namespace","","void LimitPipelineSampledTextureArrays(std::span<IR::Program* const> programs,","                                      const HostTranslateInfo& host_info) {","    HostTranslateInfo limits{host_info};","    limits.ApplyDescriptorLimitPolicy();","    // Pick the largest uniform cap that fits. Smaller arrays retain their","    // full length; fixed resources and texel/storage arrays are untouched.","    const auto fits = [&](u32 cap) {","        u64 samplers{}, sampled{};","        for (const auto* program : programs) {","            const auto budget = MeasureSampledBudget(*program, cap);","            if (budget.samplers > limits.max_per_stage_descriptor_samplers ||","                budget.sampled > limits.max_per_stage_descriptor_sampled_images ||","                budget.resources > limits.max_per_stage_resources)","                return false;","            samplers += budget.samplers;","            sampled += budget.sampled;","        }","        return samplers <= limits.max_descriptor_set_samplers &&","               sampled <= limits.max_descriptor_set_sampled_images;","    };","    constexpr u32 unlimited = (std::numeric_limits<u32>::max)();","    if (fits(unlimited)) return;","    if (!fits(1))","        throw NotImplementedException(\"Fixed descriptors exceed Vulkan sampler/image/resource limits\");","    u32 low = 1, high = unlimited;","    while (low < high) {","        const u32 mid = low + (high - low) / 2 + 1;","        if (fits(mid)) low = mid;","        else high = mid - 1;","    }","    for (auto* program : programs) ApplySampledArrayCap(*program, low);","}","","void LimitSampledTextureArrays(IR::Program& program, const HostTranslateInfo& host_info) {","    IR::Program* ptr = &program;","    LimitPipelineSampledTextureArrays(std::span<IR::Program* const>{&ptr, 1}, host_info);","}","","JoinedTextureDescriptors JoinTextureInfo(Info& base, Info& source) {"],["void JoinTextureInfo(Info& base, Info& source) {"]),
        (1182,["    JoinedTextureDescriptors joined;","    for (const auto& desc : source.texture_buffer_descriptors) {","        joined.texture_buffers.push_back(descriptors.Add(desc));","    }","    for (const auto& desc : source.image_buffer_descriptors) {","        joined.image_buffers.push_back(descriptors.Add(desc));"],["    for (auto& desc : source.texture_buffer_descriptors) {","        descriptors.Add(desc);"]),
        (1189,["    for (const auto& desc : source.texture_descriptors) {","        joined.textures.push_back(descriptors.Add(desc));"],["    for (auto& desc : source.image_buffer_descriptors) {","        descriptors.Add(desc);"]),
        (1192,["    for (const auto& desc : source.image_descriptors) {","        joined.images.push_back(descriptors.Add(desc));"],["    for (auto& desc : source.texture_descriptors) {","        descriptors.Add(desc);"]),
        (1195,["    return joined;","}","","void RemapTextureDescriptors(IR::Program& program, const JoinedTextureDescriptors& descriptors) {","    const auto remap = [](const std::vector<u32>& indices, u32 index) {","        if (index >= indices.size()) {","            throw NotImplementedException(\"Unresolved dual vertex image binding\");","        }","        return indices[index];","    };","    const auto is_sampled = [](IR::Opcode opcode) {","        switch (opcode) {","        case IR::Opcode::ImageSampleImplicitLod:","        case IR::Opcode::ImageSampleExplicitLod:","        case IR::Opcode::ImageSampleDrefImplicitLod:","        case IR::Opcode::ImageSampleDrefExplicitLod:","        case IR::Opcode::ImageGather:","        case IR::Opcode::ImageGatherDref:","        case IR::Opcode::ImageFetch:","        case IR::Opcode::ImageQueryDimensions:","        case IR::Opcode::ImageQueryLod:","        case IR::Opcode::ImageGradient:","            return true;","        default:","            return false;","        }","    };","    for (IR::Block* const block : program.post_order_blocks) {","        for (IR::Inst& inst : block->Instructions()) {","            const auto opcode = inst.GetOpcode();","            if (opcode == IR::Opcode::IsTextureScaled || opcode == IR::Opcode::IsImageScaled) {","                const auto& indices = opcode == IR::Opcode::IsTextureScaled","                                          ? descriptors.textures : descriptors.images;","                if (!inst.Arg(0).IsImmediate()) {","                    throw NotImplementedException(\"Unresolved dual vertex rescaling binding\");","                }","                inst.SetArg(0, IR::Value{remap(indices, inst.Arg(0).U32())});","                continue;","            }","            const bool image = IsStorageImageOpcode(opcode);","            if (!image && !is_sampled(opcode)) {","                continue;","            }","            auto flags = inst.Flags<IR::TextureInstInfo>();","            const bool buffer = flags.type == TextureType::Buffer;","            const auto& indices = image ? (buffer ? descriptors.image_buffers : descriptors.images)","                                        : (buffer ? descriptors.texture_buffers : descriptors.textures);","            flags.descriptor_index.Assign(remap(indices, flags.descriptor_index));","            inst.SetFlags(flags);","        }"],["    for (auto& desc : source.image_descriptors) {","        descriptors.Add(desc);"]),
    )):
        assert lines[index:index+len(current)]==current, ("FC27 texture predecessor hunk drift",index)
        lines[index:index+len(current)]=previous
    historical="\n".join(lines)
    assert blob(historical.encode())=="4301e9dbc19c4e07e7c24af23177cf5fa2142f1a"
    return historical

def verified_depth_compare_sha(path):
    raw=restore_fc27_texture_snapshot(restore_packed_r16(path.name, path.read_text())).encode()
    actual=hashlib.sha1(b"blob "+str(len(raw)).encode()+bytes([0])+raw).hexdigest()
    if actual != "4301e9dbc19c4e07e7c24af23177cf5fa2142f1a":
        return actual
    newer="                // Depth-compare sampling returns floating-point values in Vulkan even when the\n                // TIC format itself is integer or unknown. Never build an integer sampled image.\n                const bool is_integer{flags.is_depth == 0 && is_texture_pixel_format_integer(cbuf)};"
    prior="                const bool is_integer{is_texture_pixel_format_integer(cbuf)};"
    selected=raw.decode("utf-8")
    assert selected.count(newer)==1 and prior not in selected
    historical=selected.replace(newer,prior,1).encode("utf-8")
    previous=hashlib.sha1(b"blob "+str(len(historical)).encode()+bytes([0])+historical
    ).hexdigest()
    assert previous=="30c9a612a88fa6cd832a40ad0f717b4944db45a1", ("Unexpected depth-compare predecessor drift",previous)
    return previous



# Integrated NS1/NS2 GPU owner: all 16 exact reviewed hunks, including
# DMA aliasing, WFI ordering, buffer-only dirty reads and color masks.
INTEGRATED_RASTERIZER="0633e3cf41c615f46791d3943ff40ac22399b047"
GUEST_CACHE_LOCK_SUCCESSOR="f67815618d25657dcf64a87944b0c0bc5c2d8993"
PRE_INTEGRATED_RASTERIZER="71d097b9a83028dfad9370792c905bb3bfccfd5a"

def restore_guest_cache_lock_successor(source):
    if blob(source.encode("utf-8"))==INTEGRATED_RASTERIZER:
        return source
    digest=blob(source.encode("utf-8"))
    assert digest==GUEST_CACHE_LOCK_SUCCESSOR, ("Unreviewed cache-lock owner",digest)
    start="VideoCore::RasterizerDownloadArea RasterizerVulkan::GetFlushArea("
    end="\nvoid RasterizerVulkan::InvalidateRegion("
    assert source.count(start)==source.count(end)==1
    i=source.index(start)
    j=source.index(end,i)
    body=source[i:j]
    for selected, predecessor in (
        ("::Eden::Performance::GuestCacheLock(texture_cache.mutex, true);",
         "::Eden::Performance::GuestCacheLock texture_wait(texture_cache.mutex, true);"),
        ("::Eden::Performance::GuestCacheLock(buffer_cache.mutex, false);",
         "::Eden::Performance::GuestCacheLock buffer_wait(buffer_cache.mutex, true);"),
    ):
        assert body.count(selected)==1 and predecessor not in body
        body=body.replace(selected, predecessor, 1)
    assert body.count("std::lock_guard lock{texture_cache.mutex, std::adopt_lock};")==1
    assert body.count("std::lock_guard lock{buffer_cache.mutex, std::adopt_lock};")==1
    restored=source[:i]+body+source[j:]
    assert blob(restored.encode("utf-8"))==INTEGRATED_RASTERIZER, (
        "Unexpected GuestCacheLock predecessor",blob(restored.encode("utf-8")))
    return restored
_RASTERIZER_NS1_NS2_REVERSE = (
    (292, ["      accelerate_dma(buffer_cache, texture_cache, scheduler, gpu_memory),","      fence_manager(*this, gpu, texture_cache, buffer_cache, query_cache, device, scheduler) {","    scheduler.SetQueryCache(query_cache);","    buffer_cache.SetPendingCpuWrites(","        [this](const std::function<void(DAddr, size_t)>& callback) {"], ["      accelerate_dma(buffer_cache, texture_cache, scheduler),","      fence_manager(*this, gpu, texture_cache, buffer_cache, query_cache, device, scheduler),","      wfi_event(device.GetLogical().CreateEvent()) {","    scheduler.SetQueryCache(query_cache);","    buffer_cache.SetPendingCpuWrites(","        [this](const std::function<void(DAddr, size_t)>& callback) {"]),
    (1046, ["    const u32 framebuffer_layers = framebuffer->Layers();","    const u32 clear_base_layer = regs.clear_surface.layer;","    if (layer_count == 0 || clear_base_layer >= framebuffer_layers) {","        return;","    }","    const u32 clear_layer_count =","        (std::min)(layer_count, framebuffer_layers - clear_base_layer);","    const bool clear_covers_all_layers =","        clear_base_layer == 0 && clear_layer_count == framebuffer_layers;","","    constexpr bool ENABLE_DEFERRED_CLEAR = true;","    const bool color_full_channels = regs.clear_surface.R && regs.clear_surface.G &&"], ["","    constexpr bool ENABLE_DEFERRED_CLEAR = true;","    const bool color_full_channels = regs.clear_surface.R && regs.clear_surface.G &&"]),
    (1080, ["        .baseArrayLayer = clear_base_layer,","        .layerCount = clear_layer_count,","    };","    const auto clamp_rect_to_render_area = [render_area](VkRect2D& rect) -> bool {","        const auto clamp_axis = [](s32& offset, u32& extent, u32 limit) {"], ["        .baseArrayLayer = regs.clear_surface.layer,","        .layerCount = layer_count,","    };","    const auto clamp_rect_to_render_area = [render_area](VkRect2D& rect) -> bool {","        const auto clamp_axis = [](s32& offset, u32& extent, u32 limit) {"]),
    (1131, ["                                 clear_covers_all_layers &&","                                 !scheduler.IsRenderPassActive() &&","                                 (!use_color || color_full_channels) && ds_deferrable;","    if (!can_defer_clear) {"], ["                                 regs.clear_surface.layer == 0 &&","                                 !scheduler.IsRenderPassActive() &&","                                 (!use_color || color_full_channels) && ds_deferrable;","    if (!can_defer_clear) {"]),
    (1169, ["                can_defer_clear && !ds_used && clear_layer_count == 1 &&","                framebuffer_layers == 1 &&","                color_attachment == 0 && framebuffer->NumColorBuffers() == 1 &&","                framebuffer->NumImages() == 1 &&","                framebuffer->Samples() == VK_SAMPLE_COUNT_1_BIT &&"], ["                can_defer_clear && !ds_used && layer_count == 1 &&","                color_attachment == 0 && framebuffer->NumColorBuffers() == 1 &&","                framebuffer->NumImages() == 1 &&","                framebuffer->Samples() == VK_SAMPLE_COUNT_1_BIT &&"]),
    (2372, ["    const VideoCore::RasterizerDownloadArea clean_area{","        .start_address = Common::AlignDown(addr, Core::DEVICE_PAGESIZE),","        .end_address = Common::AlignUp(addr + size, Core::DEVICE_PAGESIZE),","        .preemtive = true,"], ["    // A guest read cannot overlap a registered image when no page in this","    // range has ever appeared in the image slot map. Skip the GPU-held mutex.","    // Unknown/out-of-range/large ranges retain the original blocking path.","    if (::Eden::ImagePages::NeverHeld(addr, size)) {","        return VideoCore::RasterizerDownloadArea{","            .start_address = Common::AlignDown(addr, Core::DEVICE_PAGESIZE),","            .end_address = Common::AlignUp(addr + size, Core::DEVICE_PAGESIZE),","            .preemtive = true,","        };","    }","    {","        ::Eden::Performance::GuestCacheLock(texture_cache.mutex, true);","        std::lock_guard lock{texture_cache.mutex, std::adopt_lock};","        auto area = texture_cache.GetFlushArea(addr, size);","        if (area) {","            return *area;","        }","    }","    VideoCore::RasterizerDownloadArea new_area{","        .start_address = Common::AlignDown(addr, Core::DEVICE_PAGESIZE),","        .end_address = Common::AlignUp(addr + size, Core::DEVICE_PAGESIZE),","        .preemtive = true,"]),
    (2377, ["    // A clean/never-held texture page does not prove that a GPU-written","    // storage buffer is current in guest memory. Query each cache independently:","    // never-owned pages remain lock-free, and no two cache locks are nested.","    std::optional<VideoCore::RasterizerDownloadArea> texture_area;","    if (!::Eden::ImagePages::NeverHeld(addr, size)) {","        ::Eden::Performance::GuestCacheLock texture_wait(texture_cache.mutex, true);","        std::lock_guard lock{texture_cache.mutex, std::adopt_lock};","        texture_area = texture_cache.GetFlushArea(addr, size);","    }","    if (texture_area && !texture_area->preemtive) {","        // The existing GPU sync flushes both cache domains.","        return *texture_area;","    }","    if (!::Eden::BufferPages::NeverRegistered(addr, size)) {","        ::Eden::Performance::GuestCacheLock buffer_wait(buffer_cache.mutex, true);","        std::lock_guard lock{buffer_cache.mutex, std::adopt_lock};","        if (buffer_cache.IsRegionGpuModified(","                clean_area.start_address, clean_area.end_address - clean_area.start_address)) {","            // GPU::OnCPURead must not return early for buffer-only GPU writes.","            // Keep any texture-covered extent, including its sibling bytes.","            return VideoCore::RasterizerDownloadArea{","                .start_address = texture_area","                    ? (std::min)(texture_area->start_address, clean_area.start_address)","                    : clean_area.start_address,","                .end_address = texture_area","                    ? (std::max)(texture_area->end_address, clean_area.end_address)","                    : clean_area.end_address,","                .preemtive = false,","            };","        }","    }","    return texture_area.value_or(clean_area);","}","","void RasterizerVulkan::InvalidateRegion(DAddr addr, u64 size, VideoCommon::CacheType which) {"], ["    return new_area;","}","","void RasterizerVulkan::InvalidateRegion(DAddr addr, u64 size, VideoCommon::CacheType which) {"]),
    (2685, ["    scheduler.Record([flags](vk::CommandBuffer cmdbuf) {","        // A reusable event that is never reset only orders its first signal and, without a","        // memory barrier, does not make earlier GPU writes visible to subsequent commands.","        // A pipeline barrier expresses both the execution dependency and the guest WFI memory","        // visibility on every invocation. Adapted from Lichii #295 / 73bcdc059d.","        static constexpr VkMemoryBarrier WFI_BARRIER{","            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,","            .pNext = nullptr,","            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,","            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,","        };","        cmdbuf.PipelineBarrier(flags, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, WFI_BARRIER);","    });","    fence_manager.SignalOrdering();","}"], ["    scheduler.Record([event = *wfi_event, flags](vk::CommandBuffer cmdbuf) {","        cmdbuf.SetEvent(event, flags);","        cmdbuf.WaitEvents(event, flags, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, {}, {}, {});","    });","    fence_manager.SignalOrdering();","}"]),
    (2804, ["#ifdef PS5_NATIVE","    // One GPU VA range can cross discontiguous device-memory pages. InlineMemory,","    // texture invalidation and shader/query invalidation accept ONE CPU span:","    // their first translated DAddr must never stand in for later GMMU pages.","    // Single device-page writes keep the existing O(1) hot path. For fragmented","    // but fully mapped spans, WriteBlock invalidates EACH translated physical","    // segment before writing; it owns the same normal cache notifications.","    if (!gpu_memory->IsGranularRange(address, copy_size) &&","        !gpu_memory->IsContinuousRange(address, copy_size)) {","        if (!gpu_memory->IsFullyMappedRange(address, copy_size)) {","            return; // No partial writes into an invalid guest DMA mapping.","        }","        gpu_memory->WriteBlock(address, memory.data(), copy_size);","        return;","    }","#endif","    gpu_memory->WriteBlockUnsafe(address, memory.data(), copy_size);","    // P0.3: an unregistered page has no buffer-backed GPU dirty bytes.","    // Unknown, large and previously owned spans retain the original lock."], ["    gpu_memory->WriteBlockUnsafe(address, memory.data(), copy_size);","    // P0.3: an unregistered page has no buffer-backed GPU dirty bytes.","    // Unknown, large and previously owned spans retain the original lock."]),
    (2912, ["                             Scheduler& scheduler_, Tegra::MemoryManager* const& gpu_memory_)","    : buffer_cache{buffer_cache_}, texture_cache{texture_cache_}, scheduler{scheduler_},","      gpu_memory{gpu_memory_} {}","","bool AccelerateDMA::BufferClear(GPUVAddr src_address, u64 amount, u32 value) {","#ifdef PS5_NATIVE"], ["                             Scheduler& scheduler_)","    : buffer_cache{buffer_cache_}, texture_cache{texture_cache_}, scheduler{scheduler_} {}","","bool AccelerateDMA::BufferClear(GPUVAddr src_address, u64 amount, u32 value) {","#ifdef PS5_NATIVE"]),
    (2942, ["    boost::container::small_vector<std::pair<DAddr, size_t>, 4> gpu_written_dest;","    if (!buffer_cache.DMACopy(src_address, dest_address, amount, &copied_gpu_bytes,","                              &gpu_written_dest)) {","        return false;","    }","    if (gpu_memory && gpu_memory->UsesNativeTiling()) {","        // GPU-50 is an NS1 Maxwell coherency fix. Keep the separately owned","        // native-tiling/NS2 policy byte-for-byte equivalent to its old guard.","        if (!copied_gpu_bytes &&","            !texture_cache.IsGpuMemoryGpuModified(src_address, amount) &&","            !texture_cache.IsGpuMemoryGpuModified(dest_address, amount)) {","            texture_cache.WriteGpuMemory(dest_address, amount);","        }","    } else {","        texture_cache.WriteDmaCopy(src_address, dest_address, static_cast<size_t>(amount),","                                   gpu_written_dest);","    }"], ["    if (!buffer_cache.DMACopy(src_address, dest_address, amount, &copied_gpu_bytes)) {","        return false;","    }","    if (!copied_gpu_bytes &&","        !texture_cache.IsGpuMemoryGpuModified(src_address, amount) &&","        !texture_cache.IsGpuMemoryGpuModified(dest_address, amount)) {","        texture_cache.WriteGpuMemory(dest_address, amount);","    }"]),
    (2976, ["#ifdef PS5_NATIVE","    // ObtainBuffer translates only the first GPU VA into one CPU interval.","    // A buffer spanning noncontiguous GMMU pages would upload/download","    // unrelated physical memory. The normal MaxwellDMA CPU fallback","    // supports a page-aware transfer for both image-copy directions.","    // Test the channel currently bound to this rasterizer; no stale GMMU.","    if (!gpu_memory ||","        (!gpu_memory->IsGranularRange(buffer_operand.address, checked_bytes) &&","         !gpu_memory->IsContinuousRange(buffer_operand.address, checked_bytes))) {","        return false;","    }","#endif","    const auto image_id = texture_cache.DmaImageId(image_operand, IS_IMAGE_UPLOAD);","    if (image_id == VideoCommon::NULL_IMAGE_ID) {","        return false;"], ["    const auto image_id = texture_cache.DmaImageId(image_operand, IS_IMAGE_UPLOAD);","    if (image_id == VideoCommon::NULL_IMAGE_ID) {","        return false;"]),
    (3110, ["        // prepared_pipeline is set only for a real guest draw. DrawTexture leaves it null,","        // so its raw blit keeps the full write mask and avoids a cold pipeline lookup.","        UpdateBlending(regs, prepared_pipeline);","    } else if (device.IsExtColorWriteEnableSupported()) {","        UpdateColorWriteEnable(regs);","    }"], ["        UpdateBlending(regs);","    } else if (device.IsExtColorWriteEnableSupported()) {","        UpdateColorWriteEnable(regs);","    }"]),
    (3783, ["void RasterizerVulkan::UpdateBlending(Tegra::Engines::Maxwell3D::Regs& regs,","                                      const GraphicsPipeline* pipeline) {","    const u32 color_output_mask = pipeline ? pipeline->ColorOutputMask() : ~0U;","    const bool color_output_changed = color_output_mask != last_color_output_mask;","    if (!state_tracker.TouchBlending() && !color_output_changed) {","        return;","    }",""], ["void RasterizerVulkan::UpdateBlending(Tegra::Engines::Maxwell3D::Regs& regs) {","    if (!state_tracker.TouchBlending()) {","        return;","    }",""]),
    (3791, ["    if (state_tracker.TouchColorMask() || color_output_changed) {","        last_color_output_mask = color_output_mask;","        std::array<VkColorComponentFlags, Maxwell::NumRenderTargets> setup_masks{};","        for (size_t index = 0; index < Maxwell::NumRenderTargets; index++) {","            const auto& mask = regs.color_mask[regs.color_mask_common ? 0 : index];"], ["    if (state_tracker.TouchColorMask()) {","        std::array<VkColorComponentFlags, Maxwell::NumRenderTargets> setup_masks{};","        for (size_t index = 0; index < Maxwell::NumRenderTargets; index++) {","            const auto& mask = regs.color_mask[regs.color_mask_common ? 0 : index];"]),
    (3809, ["            current &= (color_output_mask >> (index * 4)) & 0xF;","        }","        scheduler.Record([setup_masks](vk::CommandBuffer cmdbuf) {","            cmdbuf.SetColorWriteMaskEXT(0, setup_masks);"], ["        }","        scheduler.Record([setup_masks](vk::CommandBuffer cmdbuf) {","            cmdbuf.SetColorWriteMaskEXT(0, setup_masks);"]),
)
def restore_integrated_rasterizer(source):
    if blob(source.encode("utf-8"))==GUEST_CACHE_LOCK_SUCCESSOR:
        source=restore_guest_cache_lock_successor(source)
    digest=blob(source.encode("utf-8"))
    if digest==PRE_INTEGRATED_RASTERIZER:
        return source
    assert digest==INTEGRATED_RASTERIZER, ("Unreviewed integrated GPU owner",digest)
    lines=source.split("\n")
    # Descending offsets avoid indexing changed positions on earlier lines.
    for index, successor, predecessor in reversed(_RASTERIZER_NS1_NS2_REVERSE):
        assert lines[index:index+len(successor)]==successor, "Integrated GPU hunk changed"
        lines[index:index+len(successor)]=predecessor
    restored="\n".join(lines)
    assert blob(restored.encode("utf-8"))==PRE_INTEGRATED_RASTERIZER, ("GPU predecessor mismatch")
    return restored



# Keep Lichii's same-image Vulkan layout fix intact while reversing
# exactly the other 12 reviewed NS1/NS2 texture runtime source deltas.
_MERGED_VK_TEXTURE_SHA="e9191238ccddd94aa22570eba501fb05fff5b207"
_MERGED_VK_TEXTURE_NOT_BLIT_REVERSE=(
    (1414, ["    // D32_FLOAT_S8_UINT and D32_FLOAT have the SAME 32-bit depth plane.","    // A whole-image byte ratio would halve/double the width and corrupt","    // Frostbite's depth-only copies. Copy only the depth plane via the","    // existing Vulkan image -> buffer -> image transfer, never raw DS texels.","    const bool mixed_d32_depth_plane =","        (src.info.format == PixelFormat::D32_FLOAT_S8_UINT &&","         dst.info.format == PixelFormat::D32_FLOAT) ||","        (src.info.format == PixelFormat::D32_FLOAT &&","         dst.info.format == PixelFormat::D32_FLOAT_S8_UINT);","    const auto bpp_in = mixed_d32_depth_plane","                            ? u32{4} : BytesPerBlock(src.info.format) / src_block_width;","    const auto bpp_out = mixed_d32_depth_plane","                             ? u32{4} : BytesPerBlock(dst.info.format) / dst_block_width;","    if (bpp_in == 0 || bpp_out == 0) {","        return;","    }"], ["    const auto bpp_in = BytesPerBlock(src.info.format) / src_block_width;","    const auto bpp_out = BytesPerBlock(dst.info.format) / dst_block_width;","    if (bpp_in == 0 || bpp_out == 0) {","        return;","    }"]),
    (1523, ["    if ((src_both || dst_both) && !mixed_d32_depth_plane &&","        (!src_both || !dst_both || src.info.format != dst.info.format)) {","        return;","    }"], ["    if ((src_both || dst_both) &&","        (!src_both || !dst_both || src.info.format != dst.info.format)) {","        return;","    }"]),
    (1572, ["        // Mixed D32S8/D32 transfers stage 32-bit depth only. Padding the","        // plane to the packed 64-bit depth+stencil allocation doubles PS5","        // scratch VRAM for a 1080p depth copy without moving more pixels.","        const size_t plane_bytes = pixels *","                                   (mixed_d32_depth_plane ? size_t{4} : img_bpp);","        const size_t padding = (alignment - scratch_used % alignment) % alignment;","        if (scratch_used > scratch_ceiling - padding) {","            return;"], ["        const size_t plane_bytes = pixels * img_bpp;","        const size_t padding = (alignment - scratch_used % alignment) % alignment;","        if (scratch_used > scratch_ceiling - padding) {","            return;"]),
    (1913, ["        if (src_view.format == PixelFormat::X8_D24_UNORM) {","            return blit_image_helper.ConvertX8D24ToABGR8(dst, src_view);","        }","        if (src_view.format == PixelFormat::S8_UINT_D24_UNORM) {","            return blit_image_helper.ConvertD24S8ToABGR8(dst, src_view);","        }"], ["        if (src_view.format == PixelFormat::S8_UINT_D24_UNORM) {","            return blit_image_helper.ConvertD24S8ToABGR8(dst, src_view);","        }"]),
    (1936, ["    case PixelFormat::X8_D24_UNORM:","        if (src_view.format == PixelFormat::A8B8G8R8_UNORM) {","            return blit_image_helper.ConvertABGR8ToX8D24(dst, src_view);","        }","        break;","    case PixelFormat::S8_UINT_D24_UNORM:","        if (src_view.format == PixelFormat::A8B8G8R8_UNORM ||","            src_view.format == PixelFormat::B8G8R8A8_UNORM) {"], ["    case PixelFormat::S8_UINT_D24_UNORM:","        if (src_view.format == PixelFormat::A8B8G8R8_UNORM ||","            src_view.format == PixelFormat::B8G8R8A8_UNORM) {"]),
    (3731, ["    s32 num_layers = (std::numeric_limits<s32>::max)();","    color_attachment_images.fill(VK_NULL_HANDLE);","    color_attachment_views.fill(VK_NULL_HANDLE);","    color_attachment_ranges.fill(VkImageSubresourceRange{});"], ["    s32 num_layers = 1;","    color_attachment_images.fill(VK_NULL_HANDLE);","    color_attachment_views.fill(VK_NULL_HANDLE);","    color_attachment_ranges.fill(VkImageSubresourceRange{});"]),
    (3756, ["        num_layers = (std::min)(num_layers, color_buffer->range.extent.layers);","        images[num_images] = color_buffer->ImageHandle();","        image_ranges[num_images] = MakeSubresourceRange(color_buffer);","        rt_map[index] = num_images;"], ["        num_layers = (std::max)(num_layers, color_buffer->range.extent.layers);","        images[num_images] = color_buffer->ImageHandle();","        image_ranges[num_images] = MakeSubresourceRange(color_buffer);","        rt_map[index] = num_images;"]),
    (3773, ["        num_layers = (std::min)(num_layers, depth_buffer->range.extent.layers);","        images[num_images] = depth_buffer->ImageHandle();","        const VkImageSubresourceRange subresource_range = MakeSubresourceRange(depth_buffer);","        image_ranges[num_images] = subresource_range;"], ["        num_layers = (std::max)(num_layers, depth_buffer->range.extent.layers);","        images[num_images] = depth_buffer->ImageHandle();","        const VkImageSubresourceRange subresource_range = MakeSubresourceRange(depth_buffer);","        image_ranges[num_images] = subresource_range;"]),
    (3786, ["    if (num_layers == (std::numeric_limits<s32>::max)()) {","        num_layers = 1;","    }","    layers = static_cast<u32>((std::max)(num_layers, 1));","    // Vulkan framebuffer dimensions are device limits, not guest clip limits.","    // Attachment-less draws can retain a 32768x32768 surface clip even when","    // the host only exposes 16384. Clamp every framebuffer before creation.","    const auto clamp_extent = [&runtime](VkExtent2D extent) {","        extent.width =","            (std::max)(1U, (std::min)(extent.width, runtime.device.GetMaxFramebufferWidth()));","        extent.height =","            (std::max)(1U, (std::min)(extent.height, runtime.device.GetMaxFramebufferHeight()));","        return extent;","    };","    layers = (std::max)(1U, (std::min)(layers, runtime.device.GetMaxFramebufferLayers()));","    if (IsMixedSamplesTarget(color_buffers, depth_buffer)) {","        const VkExtent2D extent = clamp_extent(","            {(std::min)(render_area.width, width), (std::min)(render_area.height, height)});","        CreateMixedSamplesFramebuffer(runtime, color_buffers, attachments, renderpass_key,","                                      layers, extent);","        return;"], ["    if (IsMixedSamplesTarget(color_buffers, depth_buffer)) {","        const VkExtent2D extent{(std::min)(render_area.width, width),","                                (std::min)(render_area.height, height)};","        CreateMixedSamplesFramebuffer(runtime, color_buffers, attachments, renderpass_key,","                                      static_cast<u32>((std::max)(num_layers, 1)), extent);","        return;"]),
    (3827, ["    render_area = clamp_extent(render_area);","","    if (do_resolve_color) {","        for (size_t index = 0; index < NUM_RT; ++index) {"], ["","    if (do_resolve_color) {","        const u32 layers = static_cast<u32>((std::max)(num_layers, 1));","        for (size_t index = 0; index < NUM_RT; ++index) {"]),
    (3845, ["        const VkFormat vk_format =","            MaxwellToVK::SurfaceFormat(runtime.device, FormatType::Optimal, true,","                                       renderpass_key.depth_format)"], ["        const u32 layers = static_cast<u32>((std::max)(num_layers, 1));","        const VkFormat vk_format =","            MaxwellToVK::SurfaceFormat(runtime.device, FormatType::Optimal, true,","                                       renderpass_key.depth_format)"]),
    (3855, ["    CreateVkFramebuffer(runtime, attachments, layers);","}","","void Framebuffer::CreateMixedSamplesFramebuffer(TextureCacheRuntime& runtime,"], ["    CreateVkFramebuffer(runtime, attachments, static_cast<u32>((std::max)(num_layers, 1)));","}","","void Framebuffer::CreateMixedSamplesFramebuffer(TextureCacheRuntime& runtime,"]),
)
def restore_integrated_vk_texture_except_blit(source):
    digest=blob(source.encode("utf-8"))
    assert digest==_MERGED_VK_TEXTURE_SHA, ("Unknown selected texture runtime owner",digest)
    lines=source.split("\n")
    for index, newer, earlier in reversed(_MERGED_VK_TEXTURE_NOT_BLIT_REVERSE):
        assert lines[index:index+len(newer)]==newer, "Texture runtime hunk drift"
        lines[index:index+len(newer)]=earlier
    prior="\n".join(lines)
    assert "Lichii #1466: same-image mip blits" in prior
    return prior



# Exact inverse for QMD3 image write publication. Only historical audit copies
# are normalized, never shipping C++; all original predecessor hashes remain.
_NATIVE_QMD_IMAGE_WRITE_RECEIPTS = {
  "slot_vector.h": {
    "before_blob": "f0edf23b2242b677cbc59c2249eaa0a85c11df20",
    "after_blob": "564294415175827b23a4fcf91199bd416d3b9183",
    "hunks": [
      {
        "line": 118,
        "before": [
          "        return values[id.Value()].object;",
          "    }",
          "",
          "    template <typename... Args>",
          "    [[nodiscard]] SlotId insert(Args&&... args) {",
          "        const u32 index = FreeValueIndex();"
        ],
        "after": [
          "        return values[id.Value()].object;",
          "    }",
          "",
          "    // A cached ID can outlive its slot; never dereference it before checking",
          "    // both the allocation bounds and the live bit.",
          "    [[nodiscard]] bool contains(SlotId id) const noexcept {",
          "        return id && id.Value() < values_capacity &&",
          "               ((stored_bitset[id.Value() / 64] >> (id.Value() % 64)) & 1) != 0;",
          "    }",
          "",
          "    template <typename... Args>",
          "    [[nodiscard]] SlotId insert(Args&&... args) {",
          "        const u32 index = FreeValueIndex();"
        ]
      }
    ]
  },
  "vk_rasterizer_deferred.cpp": {
    "before_blob": "edaa82feb71665e4b6fbfd3ff34d80378e3bca73",
    "after_blob": "36fa4425575b599f8e2c9d630bb14f2b498775db",
    "hunks": [
      {
        "line": 1271,
        "before": [
          "                            !item.tic.IsBuffer())",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            kepler_compute, *gpu_memory, item.tic, written);",
          "                        if (id == VideoCommon::NULL_IMAGE_VIEW_ID)",
          "                            return false;",
          "                        const auto& view = texture_cache.GetImageView(id);"
        ],
        "after": [
          "                            !item.tic.IsBuffer())",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            kepler_compute, *gpu_memory, item.tic);",
          "                        if (id == VideoCommon::NULL_IMAGE_VIEW_ID)",
          "                            return false;",
          "                        const auto& view = texture_cache.GetImageView(id);"
        ]
      },
      {
        "line": 1330,
        "before": [
          "                            item.is_written != written)",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            kepler_compute, *gpu_memory, item.tic, written);",
          "                        const auto pinned = texture_cache.PinNativeImageView(id);",
          "                        if (!pinned) return false;",
          "                        auto& view = texture_cache.GetImageView(id);"
        ],
        "after": [
          "                            item.is_written != written)",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            kepler_compute, *gpu_memory, item.tic);",
          "                        const auto pinned = texture_cache.PinNativeImageView(id);",
          "                        if (!pinned) return false;",
          "                        auto& view = texture_cache.GetImageView(id);"
        ]
      },
      {
        "line": 1355,
        "before": [
          "                        NativeComputeImageBinding native{};",
          "                        native.view = handle;",
          "                        native.storage = storage;",
          "                        native.guest_gpu_address = guest_base;",
          "                        native.guest_cpu_address = *guest_cpu_base;",
          "                        native.guest_bytes = guest_bytes;"
        ],
        "after": [
          "                        NativeComputeImageBinding native{};",
          "                        native.view = handle;",
          "                        native.storage = storage;",
          "                        native.is_written = written;",
          "                        native.cache_view = id;",
          "                        native.guest_gpu_address = guest_base;",
          "                        native.guest_cpu_address = *guest_cpu_base;",
          "                        native.guest_bytes = guest_bytes;"
        ]
      },
      {
        "line": 1634,
        "before": [
          "        // could otherwise download stale Vulkan storage over newer CPU data.",
          "        // Keep the existing BufferCache lock and full 49-bit contiguous GMMU",
          "        // checks, but perform the side effect only after final authentication.",
          "        {",
          "            std::scoped_lock lock{buffer_cache.mutex};",
          "            // A VA can stay mapped while a guest remaps its physical pages.",
          "            // Recheck the exact pre-staging backing here, under the commit",
          "            // lock, not merely contiguous coverage. Matches also validates"
        ],
        "after": [
          "        // could otherwise download stale Vulkan storage over newer CPU data.",
          "        // Keep the existing BufferCache lock and full 49-bit contiguous GMMU",
          "        // checks, but perform the side effect only after final authentication.",
          "        std::vector<VideoCommon::ImageId> native_written_images;",
          "        if (pinned_lifetime)",
          "            native_written_images.reserve(pinned_lifetime->images.size());",
          "        std::unique_lock texture_commit_lock{texture_cache.mutex, std::defer_lock};",
          "        {",
          "            std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};",
          "            if (pinned_lifetime)",
          "                std::lock(buffer_commit_lock, texture_commit_lock);",
          "            else",
          "                buffer_commit_lock.lock();",
          "            // A VA can stay mapped while a guest remaps its physical pages.",
          "            // Recheck the exact pre-staging backing here, under the commit",
          "            // lock, not merely contiguous coverage. Matches also validates"
        ]
      },
      {
        "line": 1653,
        "before": [
          "                        return gpu_memory->GpuToCpuAddress(address);",
          "                    }))",
          "                return false;",
          "            // Validate every writable VkBuffer BEFORE marking any guest",
          "            // page GPU-dirty. A null handle discovered on the Nth binding",
          "            // must not taint earlier buffers when no vkCmdDispatch exists."
        ],
        "after": [
          "                        return gpu_memory->GpuToCpuAddress(address);",
          "                    }))",
          "                return false;",
          "            // Validate the live image/view slots under the same cache locks",
          "            // as writable buffers. A fence pin keeps a retired Vulkan object",
          "            // alive but does NOT make a recycled TextureCache slot its owner.",
          "            if (pinned_lifetime) {",
          "                if (!texture_cache.NativeChannelMatches(kepler_compute, *gpu_memory))",
          "                    return false;",
          "                for (const auto& image : pinned_lifetime->images) {",
          "                    const auto id = texture_cache.ResolveNativePinnedImage(",
          "                        image.cache_view, image.image_pin, image.view_pin, image.is_written);",
          "                    const auto cpu = gpu_memory->GpuToCpuAddress(image.guest_gpu_address);",
          "                    if (!id || !cpu || *cpu != image.guest_cpu_address ||",
          "                        !Shader::Ampere::NativeQmdContiguousGpuSpan(",
          "                            image.guest_gpu_address, image.guest_bytes,",
          "                            [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }))",
          "                        return false;",
          "                    if (image.is_written &&",
          "                        std::find(native_written_images.begin(), native_written_images.end(), *id) ==",
          "                            native_written_images.end())",
          "                        native_written_images.push_back(*id);",
          "                }",
          "            }",
          "            // Validate every writable VkBuffer BEFORE marking any guest",
          "            // page GPU-dirty. A null handle discovered on the Nth binding",
          "            // must not taint earlier buffers when no vkCmdDispatch exists."
        ]
      },
      {
        "line": 1727,
        "before": [
          "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);",
          "        });",
          "        // Scheduler::Record is deferred, and Vulkan keeps using the pipeline",
          "        // after vkCmdDispatch. Retain ownership through the GPU fence, not",
          "        // merely until the C++ renderer returns to the QMD scheduler."
        ],
        "after": [
          "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);",
          "        });",
          "        // Publish only after the actual dispatch closure was accepted. CPU",
          "        // readback/invalidation cannot observe the queue without its dirty",
          "        // image ownership while texture_commit_lock remains held.",
          "        for (const auto id : native_written_images)",
          "            texture_cache.MarkModification(id);",
          "        if (texture_commit_lock.owns_lock())",
          "            texture_commit_lock.unlock();",
          "        // Scheduler::Record is deferred, and Vulkan keeps using the pipeline",
          "        // after vkCmdDispatch. Retain ownership through the GPU fence, not",
          "        // merely until the C++ renderer returns to the QMD scheduler."
        ]
      }
    ]
  },
  "vk_texture_cache.h": {
    "before_blob": "e771b38faedd6b1df0b58ba8b30291734d5eb69f",
    "after_blob": "56e0bcec2a3557b3a6d7220ed054cef69f4a57ab",
    "hunks": [
      {
        "line": 412,
        "before": [
          "        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);",
          "        return native_gpu_pin;",
          "    }",
          "    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {",
          "        return !native_gpu_pin || native_gpu_pin.use_count() == 1;",
          "    }"
        ],
        "after": [
          "        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);",
          "        return native_gpu_pin;",
          "    }",
          "    [[nodiscard]] bool MatchesNativeGpuPin(const std::shared_ptr<u8>& pin) const noexcept {",
          "        return pin && native_gpu_pin == pin;",
          "    }",
          "    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {",
          "        return !native_gpu_pin || native_gpu_pin.use_count() == 1;",
          "    }"
        ]
      },
      {
        "line": 532,
        "before": [
          "        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);",
          "        return native_gpu_pin;",
          "    }",
          "    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {",
          "        return !native_gpu_pin || native_gpu_pin.use_count() == 1;",
          "    }"
        ],
        "after": [
          "        if (!native_gpu_pin) native_gpu_pin = std::make_shared<u8>(0);",
          "        return native_gpu_pin;",
          "    }",
          "    [[nodiscard]] bool MatchesNativeGpuPin(const std::shared_ptr<u8>& pin) const noexcept {",
          "        return pin && native_gpu_pin == pin;",
          "    }",
          "    [[nodiscard]] bool CanRetireNativeGpu() const noexcept {",
          "        return !native_gpu_pin || native_gpu_pin.use_count() == 1;",
          "    }"
        ]
      }
    ]
  },
  "vulkan_rasterizer.cpp": {
    "before_blob": "2314c76ebd3c40c9c4b5184e64a013536f6e7c08",
    "after_blob": "e61cd37a2b8d24a170d7d96a2becab1a3eb57c5a",
    "hunks": [
      {
        "line": 1724,
        "before": [
          "                            !item.tic.IsBuffer())",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            *kepler_compute, *gpu_memory, item.tic, written);",
          "                        if (id == VideoCommon::NULL_IMAGE_VIEW_ID)",
          "                            return false;",
          "                        const auto& view = texture_cache.GetImageView(id);"
        ],
        "after": [
          "                            !item.tic.IsBuffer())",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            *kepler_compute, *gpu_memory, item.tic);",
          "                        if (id == VideoCommon::NULL_IMAGE_VIEW_ID)",
          "                            return false;",
          "                        const auto& view = texture_cache.GetImageView(id);"
        ]
      },
      {
        "line": 1784,
        "before": [
          "                            item.is_written != written)",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            *kepler_compute, *gpu_memory, item.tic, written);",
          "                        const auto pinned = texture_cache.PinNativeImageView(id);",
          "                        if (!pinned) return false;",
          "                        auto& view = texture_cache.GetImageView(id);"
        ],
        "after": [
          "                            item.is_written != written)",
          "                            return false;",
          "                        const auto id = texture_cache.AcquireNativeImageView(",
          "                            *kepler_compute, *gpu_memory, item.tic);",
          "                        const auto pinned = texture_cache.PinNativeImageView(id);",
          "                        if (!pinned) return false;",
          "                        auto& view = texture_cache.GetImageView(id);"
        ]
      },
      {
        "line": 1809,
        "before": [
          "                        NativeComputeImageBinding native{};",
          "                        native.view = handle;",
          "                        native.storage = storage;",
          "                        native.guest_gpu_address = guest_base;",
          "                        native.guest_cpu_address = *guest_cpu_base;",
          "                        native.guest_bytes = guest_bytes;"
        ],
        "after": [
          "                        NativeComputeImageBinding native{};",
          "                        native.view = handle;",
          "                        native.storage = storage;",
          "                        native.is_written = written;",
          "                        native.cache_view = id;",
          "                        native.guest_gpu_address = guest_base;",
          "                        native.guest_cpu_address = *guest_cpu_base;",
          "                        native.guest_bytes = guest_bytes;"
        ]
      },
      {
        "line": 2088,
        "before": [
          "        // could otherwise download stale Vulkan storage over newer CPU data.",
          "        // Keep the existing BufferCache lock and full 49-bit contiguous GMMU",
          "        // checks, but perform the side effect only after final authentication.",
          "        {",
          "            std::scoped_lock lock{buffer_cache.mutex};",
          "            // A VA can stay mapped while a guest remaps its physical pages.",
          "            // Recheck the exact pre-staging backing here, under the commit",
          "            // lock, not merely contiguous coverage. Matches also validates"
        ],
        "after": [
          "        // could otherwise download stale Vulkan storage over newer CPU data.",
          "        // Keep the existing BufferCache lock and full 49-bit contiguous GMMU",
          "        // checks, but perform the side effect only after final authentication.",
          "        std::vector<VideoCommon::ImageId> native_written_images;",
          "        if (pinned_lifetime)",
          "            native_written_images.reserve(pinned_lifetime->images.size());",
          "        std::unique_lock texture_commit_lock{texture_cache.mutex, std::defer_lock};",
          "        {",
          "            std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};",
          "            if (pinned_lifetime)",
          "                std::lock(buffer_commit_lock, texture_commit_lock);",
          "            else",
          "                buffer_commit_lock.lock();",
          "            // A VA can stay mapped while a guest remaps its physical pages.",
          "            // Recheck the exact pre-staging backing here, under the commit",
          "            // lock, not merely contiguous coverage. Matches also validates"
        ]
      },
      {
        "line": 2107,
        "before": [
          "                        return gpu_memory->GpuToCpuAddress(address);",
          "                    }))",
          "                return false;",
          "            // Validate every writable VkBuffer BEFORE marking any guest",
          "            // page GPU-dirty. A null handle discovered on the Nth binding",
          "            // must not taint earlier buffers when no vkCmdDispatch exists."
        ],
        "after": [
          "                        return gpu_memory->GpuToCpuAddress(address);",
          "                    }))",
          "                return false;",
          "            // Validate the live image/view slots under the same cache locks",
          "            // as writable buffers. A fence pin keeps a retired Vulkan object",
          "            // alive but does NOT make a recycled TextureCache slot its owner.",
          "            if (pinned_lifetime) {",
          "                if (!texture_cache.NativeChannelMatches(*kepler_compute, *gpu_memory))",
          "                    return false;",
          "                for (const auto& image : pinned_lifetime->images) {",
          "                    const auto id = texture_cache.ResolveNativePinnedImage(",
          "                        image.cache_view, image.image_pin, image.view_pin, image.is_written);",
          "                    const auto cpu = gpu_memory->GpuToCpuAddress(image.guest_gpu_address);",
          "                    if (!id || !cpu || *cpu != image.guest_cpu_address ||",
          "                        !Shader::Ampere::NativeQmdContiguousGpuSpan(",
          "                            image.guest_gpu_address, image.guest_bytes,",
          "                            [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }))",
          "                        return false;",
          "                    if (image.is_written &&",
          "                        std::find(native_written_images.begin(), native_written_images.end(), *id) ==",
          "                            native_written_images.end())",
          "                        native_written_images.push_back(*id);",
          "                }",
          "            }",
          "            // Validate every writable VkBuffer BEFORE marking any guest",
          "            // page GPU-dirty. A null handle discovered on the Nth binding",
          "            // must not taint earlier buffers when no vkCmdDispatch exists."
        ]
      },
      {
        "line": 2181,
        "before": [
          "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);",
          "        });",
          "        // Scheduler::Record is deferred, and Vulkan keeps using the pipeline",
          "        // after vkCmdDispatch. Retain ownership through the GPU fence, not",
          "        // merely until the C++ renderer returns to the QMD scheduler."
        ],
        "after": [
          "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);",
          "        });",
          "        // Publish only after the actual dispatch closure was accepted. CPU",
          "        // readback/invalidation cannot observe the queue without its dirty",
          "        // image ownership while texture_commit_lock remains held.",
          "        for (const auto id : native_written_images)",
          "            texture_cache.MarkModification(id);",
          "        if (texture_commit_lock.owns_lock())",
          "            texture_commit_lock.unlock();",
          "        // Scheduler::Record is deferred, and Vulkan keeps using the pipeline",
          "        // after vkCmdDispatch. Retain ownership through the GPU fence, not",
          "        // merely until the C++ renderer returns to the QMD scheduler."
        ]
      }
    ]
  },
  "texture_cache.h": {
    "before_blob": "d52f6713e1bcfdf873f392a1027e1050345194a7",
    "after_blob": "d41285a9a785337eb2c783787e168fcb15bbc237",
    "hunks": [
      {
        "line": 998,
        "before": [
          "ImageViewId TextureCache<P>::AcquireNativeImageView(",
          "    const Tegra::Engines::KeplerCompute& expected_compute,",
          "    const Tegra::MemoryManager& expected_memory,",
          "    const TICEntry& descriptor, bool is_written) {",
          "    // BindToChannel/EraseChannel use config_mutex, NOT texture_cache.mutex.",
          "    // A standalone NativeChannelMatches() returns with that lock released;",
          "    // the channel may change before image_views is accessed. Hold the same"
        ],
        "after": [
          "ImageViewId TextureCache<P>::AcquireNativeImageView(",
          "    const Tegra::Engines::KeplerCompute& expected_compute,",
          "    const Tegra::MemoryManager& expected_memory,",
          "    const TICEntry& descriptor) {",
          "    // BindToChannel/EraseChannel use config_mutex, NOT texture_cache.mutex.",
          "    // A standalone NativeChannelMatches() returns with that lock released;",
          "    // the channel may change before image_views is accessed. Hold the same"
        ]
      },
      {
        "line": 1032,
        "before": [
          "        pair->second = fresh;",
          "    }",
          "    if (pair->second != NULL_IMAGE_VIEW_ID)",
          "        PrepareImageView(pair->second, is_written, false);",
          "    return pair->second;",
          "}",
          ""
        ],
        "after": [
          "        pair->second = fresh;",
          "    }",
          "    if (pair->second != NULL_IMAGE_VIEW_ID)",
          "        // Acquisition may be followed by a refused QMD or pipeline. Refresh",
          "        // contents/aliases now, but publish shader writes only on enqueue.",
          "        PrepareImageView(pair->second, false, false);",
          "    return pair->second;",
          "}",
          ""
        ]
      },
      {
        "line": 1079,
        "before": [
          "        // checked the live channel under config_mutex. Moving a cache image out",
          "        // of its slot during an eviction transfers its pin into the retirement",
          "        // queue, which waits for all external GPU owners before destroying it.",
          "        if (id == NULL_IMAGE_VIEW_ID || id == ImageViewId{})",
          "            return std::nullopt;",
          "        auto& view = slot_image_views[id];",
          "        if (view.IsBuffer() || view.image_id == NULL_IMAGE_ID ||",
          "            view.image_id == ImageId{})",
          "            return std::nullopt;",
          "        auto& image = slot_images[view.image_id];",
          "        // TIC bytes can remain identical when the GPU remaps the physical"
        ],
        "after": [
          "        // checked the live channel under config_mutex. Moving a cache image out",
          "        // of its slot during an eviction transfers its pin into the retirement",
          "        // queue, which waits for all external GPU owners before destroying it.",
          "        if (id == NULL_IMAGE_VIEW_ID || !slot_image_views.contains(id))",
          "            return std::nullopt;",
          "        auto& view = slot_image_views[id];",
          "        if (view.IsBuffer() || view.image_id == NULL_IMAGE_ID ||",
          "            !slot_images.contains(view.image_id))",
          "            return std::nullopt;",
          "        auto& image = slot_images[view.image_id];",
          "        // TIC bytes can remain identical when the GPU remaps the physical"
        ]
      },
      {
        "line": 1109,
        "before": [
          "",
          "}",
          "",
          "template <class P>",
          "std::shared_ptr<u8> TextureCache<P>::PinNativeSampler(SamplerId id) {",
          "    // Only the Vulkan image/sampler types own native GPU fence pins."
        ],
        "after": [
          "",
          "}",
          "",
          "template <class P>",
          "std::optional<ImageId> TextureCache<P>::ResolveNativePinnedImage(",
          "    ImageViewId id, const std::shared_ptr<u8>& image_pin,",
          "    const std::shared_ptr<u8>& view_pin, bool is_written) noexcept {",
          "    if constexpr (!(requires(const Image& image, const ImageView& view) {",
          "        image.MatchesNativeGpuPin(image_pin);",
          "        view.MatchesNativeGpuPin(view_pin);",
          "    })) {",
          "        return std::nullopt;",
          "    } else {",
          "        if (id == NULL_IMAGE_VIEW_ID || !slot_image_views.contains(id))",
          "            return std::nullopt;",
          "        const auto& view = slot_image_views[id];",
          "        if (view.IsBuffer() || view.image_id == NULL_IMAGE_ID ||",
          "            !slot_images.contains(view.image_id) || !view.MatchesNativeGpuPin(view_pin))",
          "            return std::nullopt;",
          "        const auto& image = slot_images[view.image_id];",
          "        if (!image.MatchesNativeGpuPin(image_pin) ||",
          "            True(image.flags & ImageFlagBits::Remapped) ||",
          "            (is_written && True(image.flags & (ImageFlagBits::CpuModified |",
          "                                              ImageFlagBits::IsDecoding))))",
          "            return std::nullopt;",
          "        return view.image_id;",
          "    }",
          "}",
          "",
          "template <class P>",
          "std::shared_ptr<u8> TextureCache<P>::PinNativeSampler(SamplerId id) {",
          "    // Only the Vulkan image/sampler types own native GPU fence pins."
        ]
      }
    ]
  }
}


# Exact inverse for the reviewed native-only R16 owner; historical NS1 tests
# still check the complete predecessor, while production uses the new files.
_PACKED_R16_RECEIPTS = {
  "host_translate_info.h": {
    "before_blob": "e74b27de78b51e8785f86b76a51088d71de4d620",
    "after_blob": "b29b1341908ea4ac743169885f0e3e5adb7d3c1f",
    "hunks": [
      {
        "line": 44,
        "after": [
          "    bool support_byte_addressed_r16{}; ///< Native compute packed R16 storage owner"
        ],
        "before": []
      }
    ]
  },
  "texture_pass.cpp": {
    "before_blob": "ee63c2166eb9135de8be086053b11d4acfc6e17d",
    "after_blob": "e34a4a56379b596f65e173f977e6030952c6d8b2",
    "hunks": [
      {
        "line": 957,
        "after": [
          "                const bool packed_r16 = host_info.support_byte_addressed_r16 &&",
          "                    pixel_format == TexturePixelFormat::R16_FLOAT;",
          "                if ((!IsByteAddressed32BitColorFormat(pixel_format) && !packed_r16) ||"
        ],
        "before": [
          "                if (!IsByteAddressed32BitColorFormat(pixel_format) ||"
        ]
      }
    ]
  },
  "native_qmd_compute_environment.h": {
    "before_blob": "b7bff08da75d51d9d522879e18b817f390332d80",
    "after_blob": "cf4c8df6ad2fb66f0831f79c5eb2ddb19d93e970",
    "hunks": [
      {
        "line": 842,
        "after": [
          "    const Shader::ImageDescriptor& desc, const Tegra::Texture::TICEntry& tic,",
          "    bool allow_packed_r16 = false) {"
        ],
        "before": [
          "    const Shader::ImageDescriptor& desc, const Tegra::Texture::TICEntry& tic) {"
        ]
      },
      {
        "line": 856,
        "after": [
          "    case TextureFormat::R16:",
          "        return allow_packed_r16 && kind == ComponentType::FLOAT &&",
          "               tic.Width() != 0 && (tic.Width() % 2) == 0 &&",
          "               tic.BaseLayer() == 0 && tic.max_mip_level == 0 &&",
          "               tic.res_min_mip_level == 0 && tic.res_max_mip_level == 0 &&",
          "               !tic.IsPitchLinear();"
        ],
        "before": []
      },
      {
        "line": 881,
        "after": [
          "    const std::vector<NativeQmdTypedTextureRecord>& typed,",
          "    bool allow_packed_r16 = false) {",
          "    if (typed.size() > 256) return false;",
          "    std::size_t pos{};",
          "    bool packed_seen = false;"
        ],
        "before": [
          "    const std::vector<NativeQmdTypedTextureRecord>& typed) {",
          "    if (typed.size() > 256) return false;",
          "    std::size_t pos{};"
        ]
      },
      {
        "line": 910,
        "after": [
          "                    if (byte_addressed) {",
          "                        if (!NativeQmdByteAddressedB32TicMatches(desc, record.tic, allow_packed_r16))",
          "                            return false;",
          "                        if (record.tic.format.Value() == Tegra::Texture::TextureFormat::R16) {",
          "                            if (packed_seen || info.uses_global_memory) return false;",
          "                            packed_seen = true;",
          "                        }",
          "                    }"
        ],
        "before": [
          "                    if (byte_addressed && !NativeQmdByteAddressedB32TicMatches(desc, record.tic))",
          "                        return false;"
        ]
      }
    ]
  },
  "vk_pipeline_cache_cost.cpp": {
    "before_blob": "1175a53de5e0c91c64f0dfde2197a4f01c29a059",
    "after_blob": "11ea44433b6890e40b68068ebe431de7f619d766",
    "hunks": [
      {
        "line": 1150,
        "after": [
          "    auto native_host_info = host_info;",
          "    native_host_info.support_byte_addressed_r16 =",
          "        device.IsFormatSupported(VK_FORMAT_R16_SFLOAT,",
          "            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT,",
          "            FormatType::Optimal) &&",
          "        device.IsFormatSupported(VK_FORMAT_R32_UINT,",
          "            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |",
          "            VK_FORMAT_FEATURE_TRANSFER_DST_BIT, FormatType::Optimal);",
          "    return Shader::Ampere::CompileReviewedNativeComputeSpirv(",
          "        env, native_host_info, profile, Shader::RuntimeInfo{});"
        ],
        "before": [
          "    return Shader::Ampere::CompileReviewedNativeComputeSpirv(",
          "        env, host_info, profile, Shader::RuntimeInfo{});"
        ]
      }
    ]
  },
  "vk_texture_cache.h": {
    "before_blob": "56e0bcec2a3557b3a6d7220ed054cef69f4a57ab",
    "after_blob": "4d700ffbb50bc011d0bc326bfe9d8bde29341105",
    "hunks": [
      {
        "line": 563,
        "after": [
          "#ifdef PS5_NATIVE",
          "    // Borrow only while TextureCache::mutex protects the validated view slot.",
          "    [[nodiscard]] const Image* NativeBackingImage() const noexcept {",
          "        return slot_images && slot_images->contains(image_id) ? &(*slot_images)[image_id] : nullptr;",
          "    }",
          "#endif"
        ],
        "before": []
      }
    ]
  },
  "vulkan_rasterizer.cpp": {
    "before_blob": "e61cd37a2b8d24a170d7d96a2becab1a3eb57c5a",
    "after_blob": "d4160005e4129daaff2b892f884a2a81eb31c078",
    "hunks": [
      {
        "line": 1482,
        "after": [
          "",
          "// Lichii nx2 17bdc83c: reinterpret pairs of R16 texels as one R32ui",
          "// storage texel through a transfer buffer, never a format-incompatible view.",
          "// Encore keeps the temporary allocations with the QMD fence-owned pins.",
          "struct NativePackedR16 {",
          "    VkImage original{};",
          "    vk::Image image;",
          "    vk::ImageView view;",
          "    vk::Buffer bridge;",
          "    VkExtent2D extent{};",
          "    VideoCommon::ImageViewId cache_view{};",
          "    u64 guest_cpu_address{};",
          "    u32 guest_bytes{};",
          "",
          "    [[nodiscard]] bool Overlaps(u64 address, u32 bytes) const {",
          "        if (!bytes) return false;",
          "        return address >= guest_cpu_address ? address - guest_cpu_address < guest_bytes",
          "                                            : guest_cpu_address - address < bytes;",
          "    }",
          "};",
          "",
          "const Image* NativePackedR16Backing(const ImageView& view, const Device& device) {",
          "    using VideoCommon::ImageFlagBits;",
          "    const auto* image = view.NativeBackingImage();",
          "    if (!image || view.format != VideoCore::Surface::PixelFormat::R16_FLOAT ||",
          "        (view.type != VideoCommon::ImageViewType::e2D &&",
          "         view.type != VideoCommon::ImageViewType::Rect) ||",
          "        !view.size.width || (view.size.width % 2) || !view.size.height ||",
          "        view.size.depth != 1 || view.Samples() != VK_SAMPLE_COUNT_1_BIT ||",
          "        view.range.base.level != 0 || view.range.base.layer != 0 ||",
          "        view.range.extent.layers != 1 || view.range.extent.levels != 1 ||",
          "        view.IsRescaled() || image->info.is_sparse ||",
          "        image->info.type != VideoCommon::ImageType::e2D ||",
          "        static_cast<u32>(image->flags & (ImageFlagBits::Sparse | ImageFlagBits::Converted |",
          "            ImageFlagBits::Remapped | ImageFlagBits::CpuModified | ImageFlagBits::IsDecoding)) ||",
          "        image->info.resources.levels != 1 || image->info.resources.layers != 1 ||",
          "        image->info.size.width != view.size.width ||",
          "        image->info.size.height != view.size.height || image->info.size.depth != 1 ||",
          "        image->info.format != VideoCore::Surface::PixelFormat::R16_FLOAT ||",
          "        view.ImageHandle() != image->Handle() ||",
          "        MaxwellToVK::SurfaceFormat(device, FormatType::Optimal, true,",
          "            image->info.format).format != VK_FORMAT_R16_SFLOAT ||",
          "        (image->UsageFlags() & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) !=",
          "            (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||",
          "        !device.IsFormatSupported(VK_FORMAT_R16_SFLOAT,",
          "            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT,",
          "            FormatType::Optimal) ||",
          "        !device.IsFormatSupported(VK_FORMAT_R32_UINT,",
          "            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |",
          "            VK_FORMAT_FEATURE_TRANSFER_DST_BIT, FormatType::Optimal)) {",
          "        return nullptr;",
          "    }",
          "    return image;",
          "}",
          "",
          "std::shared_ptr<NativePackedR16> CreateNativePackedR16(",
          "    const ImageView& view, VideoCommon::ImageViewId id, const Image& original,",
          "    const Device& device, MemoryAllocator& memory_allocator) {",
          "    auto owner = std::make_shared<NativePackedR16>();",
          "    owner->original = original.Handle();",
          "    owner->extent = {view.size.width / 2, view.size.height};",
          "    owner->cache_view = id;",
          "    owner->guest_cpu_address = original.cpu_addr;",
          "    owner->guest_bytes = original.guest_size_bytes;",
          "    owner->image = memory_allocator.CreateImage(VkImageCreateInfo{",
          "        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,",
          "        .imageType = VK_IMAGE_TYPE_2D,",
          "        .format = VK_FORMAT_R32_UINT,",
          "        .extent = {owner->extent.width, owner->extent.height, 1},",
          "        .mipLevels = 1,",
          "        .arrayLayers = 1,",
          "        .samples = VK_SAMPLE_COUNT_1_BIT,",
          "        .tiling = VK_IMAGE_TILING_OPTIMAL,",
          "        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |",
          "                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,",
          "        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,",
          "        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,",
          "    });",
          "    owner->bridge = memory_allocator.CreateBuffer(VkBufferCreateInfo{",
          "        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,",
          "        .size = u64{view.size.width} * view.size.height * 2,",
          "        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,",
          "        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,",
          "    }, MemoryUsage::DeviceLocal);",
          "    owner->view = device.GetLogical().CreateImageView(VkImageViewCreateInfo{",
          "        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,",
          "        .image = *owner->image,",
          "        .viewType = VK_IMAGE_VIEW_TYPE_2D,",
          "        .format = VK_FORMAT_R32_UINT,",
          "        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},",
          "    });",
          "    return owner;",
          "}",
          "",
          "void CopyNativePackedR16(vk::CommandBuffer cmdbuf, const NativePackedR16& shadow, bool unpack) {",
          "    const VkImage src{unpack ? *shadow.image : shadow.original};",
          "    const VkImage dst{unpack ? shadow.original : *shadow.image};",
          "    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};",
          "    const std::array pre{",
          "        VkImageMemoryBarrier{",
          "            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,",
          "            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,",
          "            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,",
          "            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,",
          "            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,",
          "            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .image = src,",
          "            .subresourceRange = range,",
          "        },",
          "        VkImageMemoryBarrier{",
          "            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,",
          "            .srcAccessMask = unpack ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : 0U,",
          "            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,",
          "            .oldLayout = unpack ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,",
          "            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,",
          "            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .image = dst,",
          "            .subresourceRange = range,",
          "        },",
          "    };",
          "    const VkBufferMemoryBarrier bridge_reuse{",
          "        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,",
          "        .srcAccessMask = unpack ? VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT : 0U,",
          "        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,",
          "        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "        .buffer = *shadow.bridge,",
          "        .offset = 0,",
          "        .size = VK_WHOLE_SIZE,",
          "    };",
          "    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,",
          "                           0, {}, bridge_reuse, pre);",
          "    const VkBufferImageCopy src_copy{",
          "        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},",
          "        .imageExtent = {shadow.extent.width * (unpack ? 1U : 2U), shadow.extent.height, 1},",
          "    };",
          "    const VkBufferImageCopy dst_copy{",
          "        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},",
          "        .imageExtent = {shadow.extent.width * (unpack ? 2U : 1U), shadow.extent.height, 1},",
          "    };",
          "    cmdbuf.CopyImageToBuffer(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *shadow.bridge, src_copy);",
          "    const VkMemoryBarrier bridge_barrier{",
          "        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
          "        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,",
          "        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,",
          "    };",
          "    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,",
          "                           0, bridge_barrier);",
          "    cmdbuf.CopyBufferToImage(*shadow.bridge, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, dst_copy);",
          "    const std::array post{",
          "        VkImageMemoryBarrier{",
          "            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,",
          "            .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,",
          "            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,",
          "            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,",
          "            .newLayout = VK_IMAGE_LAYOUT_GENERAL,",
          "            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .image = src,",
          "            .subresourceRange = range,",
          "        },",
          "        VkImageMemoryBarrier{",
          "            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,",
          "            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,",
          "            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,",
          "            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,",
          "            .newLayout = VK_IMAGE_LAYOUT_GENERAL,",
          "            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "            .image = dst,",
          "            .subresourceRange = range,",
          "        },",
          "    };",
          "    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,",
          "                           0, {}, {}, post);",
          "}"
        ],
        "before": []
      },
      {
        "line": 1725,
        "after": [
          "        std::shared_ptr<NativePackedR16> packed_r16;"
        ],
        "before": []
      },
      {
        "line": 1853,
        "after": [
          "                    *compiled.info, *typed_descriptors, true) ||"
        ],
        "before": [
          "                    *compiled.info, *typed_descriptors) ||"
        ]
      },
      {
        "line": 1971,
        "after": [],
        "before": [
          "                        const VkImageView handle = storage",
          "                            ? view.StorageView(type, format, byte_addressed) : view.Handle(type);",
          "                        if (handle == VK_NULL_HANDLE) return false;"
        ]
      },
      {
        "line": 1985,
        "after": [
          "                        VkImageView handle{};",
          "                        if (storage && byte_addressed &&",
          "                            item.tic.format.Value() == Tegra::Texture::TextureFormat::R16) {",
          "                            const auto* original = NativePackedR16Backing(view, device);",
          "                            if (packed_r16 || resources->uses_global_memory || !original ||",
          "                                original->gpu_addr != guest_base ||",
          "                                original->cpu_addr != *guest_cpu_base ||",
          "                                original->guest_size_bytes != guest_bytes)",
          "                                return false;",
          "                            packed_r16 = CreateNativePackedR16(view, id, *original, device,",
          "                                                               memory_allocator);",
          "                            handle = *packed_r16->view;",
          "                        } else {",
          "                            handle = storage ? view.StorageView(type, format, byte_addressed)",
          "                                             : view.Handle(type);",
          "                        }",
          "                        if (handle == VK_NULL_HANDLE) return false;"
        ],
        "before": []
      },
      {
        "line": 2099,
        "after": [
          "            std::shared_ptr<NativePackedR16> packed_r16;"
        ],
        "before": []
      },
      {
        "line": 2106,
        "after": [
          "            pinned_lifetime->packed_r16 = packed_r16;"
        ],
        "before": []
      },
      {
        "line": 2320,
        "after": [
          "                    if (packed_r16) {",
          "                        const auto& live_view = texture_cache.GetImageView(image.cache_view);",
          "                        const auto* backing = live_view.NativeBackingImage();",
          "                        if (!backing) return false;",
          "                        if (image.cache_view == packed_r16->cache_view) {",
          "                            if (!NativePackedR16Backing(live_view, device) ||",
          "                                backing->Handle() != packed_r16->original ||",
          "                                backing->gpu_addr != image.guest_gpu_address ||",
          "                                backing->cpu_addr != packed_r16->guest_cpu_address ||",
          "                                backing->guest_size_bytes != packed_r16->guest_bytes ||",
          "                                live_view.size.width / 2 != packed_r16->extent.width ||",
          "                                live_view.size.height != packed_r16->extent.height)",
          "                                return false;",
          "                        } else {",
          "                            const auto peer_cpu = gpu_memory->GpuToCpuAddress(backing->gpu_addr);",
          "                            if (!peer_cpu || *peer_cpu != backing->cpu_addr ||",
          "                                !Shader::Ampere::NativeQmdContiguousGpuSpan(",
          "                                    backing->gpu_addr, backing->guest_size_bytes,",
          "                                    [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }) ||",
          "                                backing->Handle() == packed_r16->original ||",
          "                                packed_r16->Overlaps(*peer_cpu, backing->guest_size_bytes))",
          "                                return false;",
          "                        }",
          "                    }"
        ],
        "before": []
      },
      {
        "line": 2350,
        "after": [
          "            // A packed surface is copied back in full. No descriptor may access an",
          "            // overlapping physical range through another image or buffer owner.",
          "            if (packed_r16) {",
          "                const auto disjoint = [&](u64 address, u32 bytes) {",
          "                    const auto cpu = gpu_memory->GpuToCpuAddress(address);",
          "                    return cpu && Shader::Ampere::NativeQmdContiguousGpuSpan(",
          "                        address, bytes, [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }) &&",
          "                        !packed_r16->Overlaps(*cpu, bytes);",
          "                };",
          "                for (const auto& uniform : resources->uniform_buffers)",
          "                    if (!disjoint(uniform.gpu_address, uniform.bytes)) return false;",
          "                for (const auto& storage : resources->storage_buffers)",
          "                    if (!disjoint(storage.gpu_address, storage.bytes)) return false;",
          "                for (const auto& texel : native_texels)",
          "                    if (!disjoint(texel.guest_gpu_address, texel.guest_bytes)) return false;",
          "                // Reject a repeated binding of the same view as well as a",
          "                // distinct view of the same backing image.",
          "                if (std::count_if(pinned_lifetime->images.begin(), pinned_lifetime->images.end(),",
          "                        [&](const auto& image) { return image.cache_view == packed_r16->cache_view; }) != 1)",
          "                    return false;",
          "            }"
        ],
        "before": []
      },
      {
        "line": 2418,
        "after": [
          "        scheduler.Record([pipeline, dim, packed_r16](vk::CommandBuffer cmdbuf) {",
          "            if (!pipeline->IsBound()) return;",
          "            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, false);",
          "            cmdbuf.Dispatch(dim[0], dim[1], dim[2]);",
          "            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, true);"
        ],
        "before": [
          "        scheduler.Record([pipeline, dim](vk::CommandBuffer cmdbuf) {",
          "            if (!pipeline->IsBound()) return;",
          "            cmdbuf.Dispatch(dim[0], dim[1], dim[2]);"
        ]
      }
    ]
  }
}

# Exact successor of the live native Mesh draw owner; reverse before older
# R16/FC27 receipts, never change the historical expected SHA.
_MESH_DRAW_LIMIT_RECEIPTS = {
  "vulkan_device.h": {
    "before_blob": "c107b22b698667f8aeed4149de6f16f136c3397e",
    "after_blob": "d821b4786ac9ca737d1fe6eafc98d81284bbcfee",
    "edits": [
      [
        "    /// Returns true if the device supports VK_KHR_image_format_list.",
        "    // The guest supplies a one-dimensional workgroup count. Task and\n    // mesh-only pipelines have different physical-device limits.\n    [[nodiscard]] bool SupportsMeshDrawCount(bool has_task, u32 count) const noexcept {\n        if (!IsExtMeshShaderSupported()) return false;\n        const auto& mesh = properties.mesh_shader;\n        const auto* limits = has_task ? mesh.maxTaskWorkGroupCount : mesh.maxMeshWorkGroupCount;\n        const u32 total = has_task ? mesh.maxTaskWorkGroupTotalCount : mesh.maxMeshWorkGroupTotalCount;\n        return count <= limits[0] && count <= total && limits[1] >= 1 && limits[2] >= 1;\n    }\n\n    /// Returns true if the device supports VK_KHR_image_format_list."
      ],
      [
        "        VkPhysicalDeviceCustomBorderColorPropertiesEXT custom_border_color{};",
        "        VkPhysicalDeviceCustomBorderColorPropertiesEXT custom_border_color{};\n        VkPhysicalDeviceMeshShaderPropertiesEXT mesh_shader{};"
      ]
    ]
  },
  "vulkan_device.cpp": {
    "before_blob": "910493e6289b8816d445a9e5d23abae5a233a07e",
    "after_blob": "8ffa02dfbb5222178652c006600d14ac6bccc1e9",
    "edits": [
      [
        "    // Perform the property fetch.",
        "    if (extensions.mesh_shader) {\n        properties.mesh_shader.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT;\n        SetNext(next, properties.mesh_shader);\n    }\n\n    // Perform the property fetch."
      ]
    ]
  },
  "vk_graphics_pipeline.h": {
    "before_blob": "99f316e69a09426908ba9eeea76bb1f441337526",
    "after_blob": "1b1f58870f8677b988ffe9570512ac34781d1bd7",
    "edits": [
      [
        "    GraphicsPipeline& operator=(GraphicsPipeline&&) noexcept = delete;",
        "    [[nodiscard]] bool HasTaskStage() const noexcept {\n        return stage_infos[0].is_task;\n    }\n    GraphicsPipeline& operator=(GraphicsPipeline&&) noexcept = delete;"
      ]
    ]
  },
  "vk_rasterizer.h": {
    "before_blob": "db4ba2da35d0b6c076e8cc795931bf871d1d8b42",
    "after_blob": "e88af7977b51227135b7e722fede43be4b81ad4c",
    "edits": [
      [
        "    void PrepareDraw(bool is_indexed, Func&&);",
        "    void PrepareDraw(bool is_indexed, std::optional<u32> mesh_group_count, Func&&);"
      ]
    ]
  },
  "vulkan_rasterizer.cpp": {
    "before_blob": "d4160005e4129daaff2b892f884a2a81eb31c078",
    "after_blob": "cbe36bc408dce12a5a860f3ad619a804818f108f",
    "edits": [
      [
        "void RasterizerVulkan::PrepareDraw(bool is_indexed, Func&& draw_func) {",
        "void RasterizerVulkan::PrepareDraw(bool is_indexed, std::optional<u32> mesh_group_count,\n                                    Func&& draw_func) {"
      ],
      [
        "    // Authenticate the final graphics pipeline AFTER descriptor preflight may\n    // have reselected it. Never dispatch mesh work without the host feature.\n    mesh_draw = pipeline->IsMeshPipeline();\n    if (mesh_draw && !device.IsExtMeshShaderSupported()) {\n        ::Eden::Performance::RecordGraphicsDrawDrop(\n            ::Eden::Performance::GraphicsDrawDrop::ConfigureRejected);\n        LOG_ERROR(Render_Vulkan, \"Task/Mesh draw rejected: VK_EXT_mesh_shader unavailable\");\n        return;\n    }",
        "    // Validate the actual selected stage, not the legacy primitive topology.\n    // A workgroup count beyond the host limit cannot simply be split: each\n    // vkCmdDrawMeshTasksEXT resets WorkGroupID, changing guest shader semantics.\n    const auto validate_mesh_pipeline = [&] {\n        mesh_draw = pipeline->IsMeshPipeline();\n        if (!mesh_draw) return true;\n        if (!mesh_group_count) {\n            LOG_ERROR(Render_Vulkan, \"Task/Mesh indirect draw unsupported\");\n        } else if (device.SupportsMeshDrawCount(pipeline->HasTaskStage(), *mesh_group_count)) {\n            return true;\n        } else {\n            LOG_ERROR(Render_Vulkan, \"Task/Mesh draw rejected: unsupported workgroup count {}\",\n                      *mesh_group_count);\n        }\n        ::Eden::Performance::RecordGraphicsDrawDrop(\n            ::Eden::Performance::GraphicsDrawDrop::ConfigureRejected);\n        return false;\n    };\n    if (!validate_mesh_pipeline()) return;"
      ],
      [
        "    prepared_pipeline = pipeline;\n    probe_pipeline = pipeline;\n    SCOPE_EXIT {",
        "    // Shadow validation may have reselected a pipeline under the cache locks.\n    if (!validate_mesh_pipeline()) return;\n    prepared_pipeline = pipeline;\n    probe_pipeline = pipeline;\n    SCOPE_EXIT {"
      ],
      [
        "        pipeline = pipeline_cache.CurrentGraphicsPipeline();\n        if (pipeline) {\n            prepared_pipeline = pipeline;",
        "        pipeline = pipeline_cache.CurrentGraphicsPipeline();\n        if (pipeline && !validate_mesh_pipeline()) return;\n        if (pipeline) {\n            prepared_pipeline = pipeline;"
      ],
      [
        "    PrepareDraw(is_indexed, [this, is_indexed, instance_count] {\n        const auto& draw_state = maxwell3d->draw_manager.draw_state;\n        const u32 num_instances{instance_count};\n        const DrawParams draw_params{MakeDrawParams(draw_state, num_instances, is_indexed)};",
        "    const auto& state = maxwell3d->draw_manager.draw_state;\n    const u32 mesh_group_count = is_indexed ? state.index_buffer.count : state.vertex_buffer.count;\n    PrepareDraw(is_indexed, mesh_group_count, [this, is_indexed, instance_count, mesh_group_count] {\n        const auto& draw_state = maxwell3d->draw_manager.draw_state;\n        const u32 num_instances{instance_count};\n        // Quads/QuadStrip expansion applies to legacy vertices, never to\n        // Task/Mesh workgroups. Preserve the exact guest count in the FIFO.\n        const DrawParams draw_params = prepared_pipeline->IsMeshPipeline()\n            ? DrawParams{0, 1, 0, mesh_group_count, 0, false}\n            : MakeDrawParams(draw_state, num_instances, is_indexed);"
      ],
      [
        "    PrepareDraw(params.is_indexed, [this, &params] {",
        "    PrepareDraw(params.is_indexed, std::nullopt, [this, &params] {"
      ]
    ]
  }
}

# Reconcile only the two exact successors introduced by the Vulkan 1.2+
# QuadControlKHR dependency correction. Preserve every frozen mesh/descriptor
# receipt: verify a complete new owner blob, reverse this independent edit,
# and prove the historical predecessor byte for byte before checking it.
def restore_shader_quad_control_dependency(name, source):
    owner = name.split('/')[-1]
    inverse = {
        'vulkan_device.h': (
            '94417ee05a615c510700a996a3af77af27c84d6f',
            '4e5e92011b87296075ee9caeead8ab686bb1501a',
            "    FEATURE(KHR, ShaderMaximalReconvergence, SHADER_MAXIMAL_RECONVERGENCE,                          \\\n            shader_maximal_reconvergence)                                                          \\\n",
            '',
        ),
        'vulkan_device.cpp': (
            '6b20fde2daf8026a07e81fd71003b6b732a412f4',
            '8ffa02dfbb5222178652c006600d14ac6bccc1e9',
            "    // VK_KHR_shader_quad_control requires maximal reconvergence on Vulkan 1.2+.\n    // Negotiate and enable the dependency before exposing QuadControlKHR shaders.\n    extensions.shader_maximal_reconvergence =\n        features.shader_maximal_reconvergence.shaderMaximalReconvergence;\n    RemoveExtensionFeatureIfUnsuitable(extensions.shader_maximal_reconvergence,\n                                       features.shader_maximal_reconvergence,\n                                       VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME);\n    extensions.shader_quad_control = features.shader_quad_control.shaderQuadControl &&\n                                     extensions.shader_maximal_reconvergence;\n    RemoveExtensionFeatureIfUnsuitable(extensions.shader_quad_control, features.shader_quad_control,\n                                       VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME);",
            "    // VK_KHR_shader_quad_control\n    extensions.shader_quad_control = features.shader_quad_control.shaderQuadControl;\n    RemoveExtensionFeatureIfUnsuitable(extensions.shader_quad_control, features.shader_quad_control,\n                                       VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME);",
        ),
    }
    receipt = inverse.get(owner)
    if receipt is None or blob(source.encode()) != receipt[0]:
        return source
    after_hash, before_hash, after, before = receipt
    assert source.count(after) == 1, ('quad-control inverse drift', name)
    source = source.replace(after, before, 1)
    assert blob(source.encode()) == before_hash, ('quad-control predecessor drift', name)
    return source

def restore_mesh_draw_limits(name, source):
    source = restore_masked_mrt_successor(name, source)
    from ns1_rasterizer_post_mesh_successor import restore_native_rasterizer_post_mesh
    source = restore_shader_quad_control_dependency(name, source)
    source = restore_native_rasterizer_post_mesh(name, source)
    # Review-only inverse of a native shader-worker callback lifetime guard.
    # Preserve the live UAF fix; the frozen mesh receipt compares its parent.
    if name.split('/')[-1] == 'vk_graphics_pipeline.h' and blob(source.encode()) == '099ad7be5f51f4d5ac623afccc84f0a43a87ef1d':
        addition = "#ifdef PS5_NATIVE\n    // A FIFO GPU callback can finish the initial build before the queued\n    // shader-worker ticket runs. Keep its cancellation test alive after the\n    // owning pipeline is destroyed; never dereference a stale 'this'.\n    struct BuildQueueLifetime {\n        std::mutex mutex;\n        bool destroyed{};\n    };\n    std::shared_ptr<BuildQueueLifetime> build_queue_lifetime =\n        std::make_shared<BuildQueueLifetime>();\n#endif\n"
        assert source.count(addition) == 1, (
            'native pipeline lifetime header inverse drift', name)
        source = source.replace(addition, '', 1)
        assert blob(source.encode()) == '1b1f58870f8677b988ffe9570512ac34781d1bd7', (
            'native pipeline lifetime predecessor drift', name)
    # Exact current Vulkan header successor: GPU SyncOperation retirement and
    # integer-target blend-cache keys. Reconstruct the frozen mesh receipt
    # ONLY from the reviewed whole-file blob; unknown changes still fail.
    if name.split('/')[-1] == 'vk_rasterizer.h' and blob(source.encode()) == '5f416fd10bcbb27a04e7c06d251b27876fa1b40e':
        additions = (
            '    size_t CommitSyncOperations() override;\n',
            '    // Integer RTs cannot blend. Rebind the effective enables when the\n'
            '    // render-target format class changes without a new blend register write.\n'
            '    u64 last_target_formats{~u64{0}};\n'
            '    u32 last_integer_targets{};\n',
        )
        for addition in additions:
            assert source.count(addition) == 1, ('post-mesh header inverse drift', name)
            source = source.replace(addition, '', 1)
        assert blob(source.encode()) == 'e88af7977b51227135b7e722fede43be4b81ad4c', (
            'post-mesh header predecessor drift', name)
    # Reverse the enabled indirect-device feature admission before the
    # already authenticated historical mesh and descriptor-limit receipts.
    if name.split('/')[-1] == 'vulkan_device.h' and blob(source.encode()) == '4e5e92011b87296075ee9caeead8ab686bb1501a':
        addition = "    // vkCmdDrawIndirectByteCountEXT has separate Vulkan VUIDs for the\n    // transform-feedback feature, 4-byte vertex stride and device limit.\n    // Vulkan core VUID 02718: the non-count draw commands require this\n    // *enabled* device feature when drawCount is greater than one.\n    // The enabled KHR extension is the authenticated Count route. Vulkan\n    // 1.2's optional drawIndirectCount bit is not part of this device's\n    // enabled core-feature chain; do not infer it from apiVersion alone.\n    [[nodiscard]] bool CanDrawIndirectCount() const noexcept {\n        return extensions.draw_indirect_count;\n    }\n\n    [[nodiscard]] bool CanDrawIndirectMulti(u64 draw_count) const noexcept {\n        return draw_count <= 1 || features.features.multiDrawIndirect == VK_TRUE;\n    }\n\n    [[nodiscard]] bool CanDrawIndirectByteCount(u64 vertex_stride) const noexcept {\n        return IsTransformFeedbackDrawSupported() && vertex_stride != 0 &&\n               vertex_stride % sizeof(u32) == 0 &&\n               vertex_stride <= properties.transform_feedback.maxTransformFeedbackBufferDataStride;\n    }\n\n"
        assert source.count(addition) == 1, ('device indirect admission inverse drift', name)
        source = source.replace(addition, '', 1)
        assert blob(source.encode()) == '057a276d1088535ec728825dacb1df6d38189d3f', ('device admission predecessor drift', name)
    # 8cbe8f02 added the real per-stage UBO/storage-image limit getters.
    # Normalize only the exact successor before the frozen mesh receipt.
    if name.split('/')[-1] == 'vulkan_device.h' and blob(source.encode()) == '057a276d1088535ec728825dacb1df6d38189d3f':
        additions = "    FN_MAX_LIMIT_ELEM(PerStageDescriptorUniformBuffers) \\\n    FN_MAX_LIMIT_ELEM(PerStageDescriptorStorageImages) \\\n"
        assert source.count(additions) == 1, ('descriptor limit getter inverse', name)
        source = source.replace(additions, '', 1)
        assert blob(source.encode()) == 'd821b4786ac9ca737d1fe6eafc98d81284bbcfee', ('descriptor limit getter predecessor', name)
    record = _MESH_DRAW_LIMIT_RECEIPTS.get(name.split('/')[-1])
    if record is None:
        return source
    digest = blob(source.encode())
    # Some callers normalize R16 before invoking the older QMD receipt.
    # Accept only that exact already-verified predecessor as well.
    packed = _PACKED_R16_RECEIPTS.get(name)
    if digest == record['before_blob'] or (packed and digest == packed['before_blob']):
        return source
    assert digest == record['after_blob'], ('mesh draw owner drift', name, digest)
    for before, after in reversed(record['edits']):
        assert source.count(after) == 1, ('mesh draw reverse drift', name)
        source = source.replace(after, before, 1)
    assert blob(source.encode()) == record['before_blob'], ('mesh draw predecessor drift', name)
    return source

# Exact shared-index handle successor. Preserve every historical FC27 SHA.
_DYNAMIC_PAIR_RECEIPTS = {
  "environment.h": {
    "before_blob": "ac27fc0dbecf6cf4645a1e044d22e0404af0bc3c",
    "after_blob": "8cfb4ed24cc65ac9ca3649e8ef9f6344eeb1d3b2",
    "hunks": [
      {
        "line": 65,
        "before": [
          "    IR::U32 dynamic_offset;",
          "    u32 count;",
          "    bool has_secondary;",
          "};",
          "",
          "class Environment {"
        ],
        "after": [
          "    IR::U32 dynamic_offset;",
          "    u32 count;",
          "    bool has_secondary;",
          "    // Both tables use one proved, identical shader-side element index.",
          "    bool secondary_is_dynamic{};",
          "};",
          "",
          "class Environment {"
        ]
      }
    ]
  },
  "native_qmd_compute_environment.h": {
    "before_blob": "cf4c8df6ad2fb66f0831f79c5eb2ddb19d93e970",
    "after_blob": "34ea71a09c21fa48ebd5ac9883475f36bdcf578e",
    "hunks": [
      {
        "line": 1405,
        "before": [
          "                bool separate = false;",
          "                if constexpr (has_pair) {",
          "                    separate = desc.has_secondary;",
          "                    if (desc.shift_left >= 32 ||",
          "                        (separate && (desc.secondary_shift_left >= 32 ||",
          "                                      (desc.secondary_cbuf_offset & 3U))))",
          "                        return false;"
        ],
        "after": [
          "                bool separate = false;",
          "                if constexpr (has_pair) {",
          "                    separate = desc.has_secondary;",
          "                    if ((desc.secondary_is_dynamic && !separate) || desc.shift_left >= 32 ||",
          "                        (separate && (desc.secondary_shift_left >= 32 ||",
          "                                      (desc.secondary_cbuf_offset & 3U))))",
          "                        return false;"
        ]
      },
      {
        "line": 1423,
        "before": [
          "                        record.primary_shift = desc.shift_left;",
          "                        record.has_secondary = separate;",
          "                        if (separate) {",
          "                            // The reviewed texture pass combines a",
          "                            // dynamically indexed PRIMARY TIC table with",
          "                            // one STATIC secondary sampler (count == 1).",
          "                            // The second CBUF word is not an array element:",
          "                            // advancing it with the primary stride can",
          "                            // silently bind a different sampler for every",
          "                            // texture and eventually read past the QMD CBUF.",
          "                            // No secondary-dynamic-array ABI is admitted.",
          "                            const u64 second = desc.secondary_cbuf_offset;",
          "                            if (second > 0x10000U - sizeof(u32))",
          "                                return false;",
          "                            record.secondary_word = ReadCbufValue("
        ],
        "after": [
          "                        record.primary_shift = desc.shift_left;",
          "                        record.has_secondary = separate;",
          "                        if (separate) {",
          "                            // Keep the FC27 fixed sampler fixed. Only an",
          "                            // authenticated shared-index pair advances both.",
          "                            // Use the full 64-bit stride before CBUF bounds.",
          "                            const u64 second = Shader::SecondaryTextureHandleOffset(desc, stride);",
          "                            if (second > 0x10000U - sizeof(u32))",
          "                                return false;",
          "                            record.secondary_word = ReadCbufValue("
        ]
      }
    ]
  },
  "texture_pass.cpp": {
    "before_blob": "e34a4a56379b596f65e173f977e6030952c6d8b2",
    "after_blob": "0891650d2748ca6d221ca8716b9c4140e1dc98c8",
    "hunks": [
      {
        "line": 298,
        "before": [
          "    // array. Counting each instruction used to divide the descriptor budget by",
          "    // the number of samples, then clamp valid dynamic indices to a wrong slot.",
          "    // Mirror that descriptor identity, excluding the flags Add combines with OR.",
          "    using ArrayKey = std::array<u32, 11>;",
          "    boost::container::small_vector<ArrayKey, 16> arrays;",
          "    for (const TextureInst& inst : to_replace) {",
          "        const auto opcode = IndexedInstruction(*inst.inst);"
        ],
        "after": [
          "    // array. Counting each instruction used to divide the descriptor budget by",
          "    // the number of samples, then clamp valid dynamic indices to a wrong slot.",
          "    // Mirror that descriptor identity, excluding the flags Add combines with OR.",
          "    using ArrayKey = std::array<u32, 12>;",
          "    boost::container::small_vector<ArrayKey, 16> arrays;",
          "    for (const TextureInst& inst : to_replace) {",
          "        const auto opcode = IndexedInstruction(*inst.inst);"
        ]
      },
      {
        "line": 316,
        "before": [
          "            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,",
          "            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,",
          "            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),",
          "        };",
          "        if (std::ranges::find(arrays, key) == arrays.end()) {",
          "            arrays.push_back(key);"
        ],
        "after": [
          "            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,",
          "            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,",
          "            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),",
          "            cbuf.secondary_is_dynamic ? 1U : 0U,",
          "        };",
          "        if (std::ranges::find(arrays, key) == arrays.end()) {",
          "            arrays.push_back(key);"
        ]
      },
      {
        "line": 470,
        "before": [
          "    return ReadCbufCached(env, index_number, offset_number);",
          "}",
          "",
          "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    switch (inst->GetOpcode()) {",
          "    default:"
        ],
        "after": [
          "    return ReadCbufCached(env, index_number, offset_number);",
          "}",
          "",
          "// A single descriptor-array index can represent two CBUF tables only when",
          "// both use the same SSA element and an explicit, identical byte stride.",
          "// Do not infer this relation from equal descriptor counts.",
          "bool SameDynamicTextureIndex(const IR::U32& lhs, const IR::U32& rhs) {",
          "    const auto* a = lhs.TryInstRecursive();",
          "    const auto* b = rhs.TryInstRecursive();",
          "    if (!a || !b || a->GetOpcode() != IR::Opcode::ShiftLeftLogical32 ||",
          "        b->GetOpcode() != IR::Opcode::ShiftLeftLogical32) {",
          "        return false;",
          "    }",
          "    const auto shift = a->Arg(1).Resolve();",
          "    const auto other_shift = b->Arg(1).Resolve();",
          "    return shift.IsImmediate() && other_shift.IsImmediate() &&",
          "           shift.U32() >= DESCRIPTOR_SIZE_SHIFT && shift.U32() < 31 &&",
          "           shift.U32() == other_shift.U32() &&",
          "           a->Arg(0).Resolve() == b->Arg(0).Resolve();",
          "}",
          "",
          "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    switch (inst->GetOpcode()) {",
          "    default:"
        ]
      },
      {
        "line": 501,
        "before": [
          "        if (lhs->has_secondary || rhs->has_secondary) {",
          "            return std::nullopt;",
          "        }",
          "        // A dynamic texture table may be ORed with one fixed sampler word.",
          "        // Keep the table as the primary operand so its shader-side index and",
          "        // descriptor count survive. Two dynamic tables still cannot be",
          "        // represented by the current descriptor ABI.",
          "        if (lhs->count > 1 && rhs->count > 1) {",
          "            return std::nullopt;",
          "        }",
          "        if (rhs->count > 1 ||",
          "            (lhs->count == 1 &&",
          "             (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))) {",
          "            std::swap(lhs, rhs);",
          "        }"
        ],
        "after": [
          "        if (lhs->has_secondary || rhs->has_secondary) {",
          "            return std::nullopt;",
          "        }",
          "        // Count may already be clamped to one. The IR offset, not count,",
          "        // determines whether a source is dynamic.",
          "        const bool lhs_dynamic = !lhs->dynamic_offset.IsEmpty();",
          "        const bool rhs_dynamic = !rhs->dynamic_offset.IsEmpty();",
          "        const bool both_dynamic = lhs_dynamic && rhs_dynamic;",
          "        if (both_dynamic && !SameDynamicTextureIndex(lhs->dynamic_offset, rhs->dynamic_offset)) {",
          "            // BFS must not discard one of two independently indexed words.",
          "            throw NotImplementedException(\"Independent dynamic texture handle tables\");",
          "        }",
          "        // Commutative OR of two shared-index tables must have a stable",
          "        // descriptor identity even if the guest swaps its operands.",
          "        if ((!lhs_dynamic && rhs_dynamic) ||",
          "            (both_dynamic && std::tie(lhs->index, lhs->offset, lhs->shift_left) >",
          "                                 std::tie(rhs->index, rhs->offset, rhs->shift_left)) ||",
          "            (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&",
          "             (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))) {",
          "            std::swap(lhs, rhs);",
          "        }"
        ]
      },
      {
        "line": 527,
        "before": [
          "            .secondary_offset = rhs->offset,",
          "            .secondary_shift_left = rhs->shift_left,",
          "            .dynamic_offset = lhs->dynamic_offset,",
          "            .count = lhs->count,",
          "            .has_secondary = true,",
          "        };",
          "    }",
          "    case IR::Opcode::ShiftLeftLogical32: {"
        ],
        "after": [
          "            .secondary_offset = rhs->offset,",
          "            .secondary_shift_left = rhs->shift_left,",
          "            .dynamic_offset = lhs->dynamic_offset,",
          "            .count = both_dynamic ? (std::min)(lhs->count, rhs->count) : lhs->count,",
          "            .has_secondary = true,",
          "            .secondary_is_dynamic = both_dynamic,",
          "        };",
          "    }",
          "    case IR::Opcode::ShiftLeftLogical32: {"
        ]
      },
      {
        "line": 667,
        "before": [
          "                                          : std::nullopt;",
          "        if (track_addr) {",
          "            addr = *track_addr;",
          "        } else if (attribute_source) {",
          "            addr = ConstBufferAddr{",
          "                .index = ATTRIBUTE_HANDLE_CBUF_INDEX,"
        ],
        "after": [
          "                                          : std::nullopt;",
          "        if (track_addr) {",
          "            addr = *track_addr;",
          "            if (addr.secondary_is_dynamic && IsStorageImageOpcode(IndexedInstruction(inst))) {",
          "                throw NotImplementedException(\"Paired dynamic storage image handle\");",
          "            }",
          "        } else if (attribute_source) {",
          "            addr = ConstBufferAddr{",
          "                .index = ATTRIBUTE_HANDLE_CBUF_INDEX,"
        ]
      },
      {
        "line": 746,
        "before": [
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&",
          "                   desc.count == existing.count && desc.size_shift == existing.size_shift &&",
          "                   desc.has_secondary == existing.has_secondary;",
          "        });"
        ],
        "after": [
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&",
          "                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&",
          "                   desc.count == existing.count && desc.size_shift == existing.size_shift &&",
          "                   desc.has_secondary == existing.has_secondary;",
          "        });"
        ]
      },
      {
        "line": 774,
        "before": [
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&",
          "                   desc.count == existing.count && desc.size_shift == existing.size_shift;",
          "        })};",
          "        // TODO: Read this from TIC"
        ],
        "after": [
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&",
          "                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&",
          "                   desc.count == existing.count && desc.size_shift == existing.size_shift;",
          "        })};",
          "        // TODO: Read this from TIC"
        ]
      },
      {
        "line": 1038,
        "before": [
          "                    .secondary_shift_left = cbuf.secondary_shift_left,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                });",
          "            } else {",
          "                count = std::min(count, sampled_dynamic_cap);"
        ],
        "after": [
          "                    .secondary_shift_left = cbuf.secondary_shift_left,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                });",
          "            } else {",
          "                count = std::min(count, sampled_dynamic_cap);"
        ]
      },
      {
        "line": 1059,
        "before": [
          "                    .secondary_shift_left = cbuf.secondary_shift_left,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                });",
          "                flags.is_integer.Assign(is_integer ? 1 : 0);",
          "            }"
        ],
        "after": [
          "                    .secondary_shift_left = cbuf.secondary_shift_left,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                });",
          "                flags.is_integer.Assign(is_integer ? 1 : 0);",
          "            }"
        ]
      }
    ]
  },
  "shader_info.h": {
    "before_blob": "6ea195c1a85c0ffdc0d36884c1fcc6af81418861",
    "after_blob": "9a5044ed45f7f000fba8e92703382d544ae81114",
    "hunks": [
      {
        "line": 189,
        "before": [
          "    u32 secondary_shift_left;",
          "    u32 count;",
          "    u32 size_shift;",
          "",
          "    auto operator<=>(const TextureBufferDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    u32 secondary_shift_left;",
          "    u32 count;",
          "    u32 size_shift;",
          "    bool secondary_is_dynamic{};",
          "",
          "    auto operator<=>(const TextureBufferDescriptor&) const = default;",
          "};"
        ]
      },
      {
        "line": 223,
        "before": [
          "    u32 secondary_shift_left;",
          "    u32 count;",
          "    u32 size_shift;",
          "",
          "    auto operator<=>(const TextureDescriptor&) const = default;",
          "};",
          "using TextureDescriptors = boost::container::small_vector<TextureDescriptor, 12>;",
          "",
          "struct ImageDescriptor {",
          "    TextureType type;",
          "    ImageFormat format;"
        ],
        "after": [
          "    u32 secondary_shift_left;",
          "    u32 count;",
          "    u32 size_shift;",
          "    bool secondary_is_dynamic{};",
          "",
          "    auto operator<=>(const TextureDescriptor&) const = default;",
          "};",
          "using TextureDescriptors = boost::container::small_vector<TextureDescriptor, 12>;",
          "",
          "// A separate sampler word is fixed unless the compiler proved that both",
          "// CBUF tables share the same index and stride. Use the same rule for all",
          "// renderers and for the 64-bit, bounds-checked native QMD capture.",
          "template <typename Descriptor, typename Offset>",
          "[[nodiscard]] constexpr Offset SecondaryTextureHandleOffset(const Descriptor& desc,",
          "                                                            Offset index_offset) noexcept {",
          "    return static_cast<Offset>(desc.secondary_cbuf_offset) +",
          "           (desc.secondary_is_dynamic ? index_offset : Offset{});",
          "}",
          "",
          "struct ImageDescriptor {",
          "    TextureType type;",
          "    ImageFormat format;"
        ]
      }
    ]
  },
  "gl_compute_pipeline.cpp": {
    "before_blob": "f0a7baf9aa8537b1fca6432a14665bcdfbf94bf0",
    "after_blob": "02ca434e648dfde93459d10e8ee17b49a1c80159",
    "hunks": [
      {
        "line": 112,
        "before": [
          "                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "            if (desc.has_secondary) {",
          "                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);",
          "                const u32 secondary_offset{desc.secondary_cbuf_offset + index_offset};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ],
        "after": [
          "                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "            if (desc.has_secondary) {",
          "                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);",
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ]
      }
    ]
  },
  "gl_graphics_pipeline.cpp": {
    "before_blob": "83545463acce9a8cad386aba4cf34fc7f7a0aef2",
    "after_blob": "0283be352c8313c213ce904ad0dc9cdb92637414",
    "hunks": [
      {
        "line": 313,
        "before": [
          "                          std::is_same_v<decltype(desc), const TextureBufferDescriptor&>) {",
          "                if (desc.has_secondary) {",
          "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);",
          "                    const u32 second_offset{desc.secondary_cbuf_offset + index_offset};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ],
        "after": [
          "                          std::is_same_v<decltype(desc), const TextureBufferDescriptor&>) {",
          "                if (desc.has_secondary) {",
          "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);",
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ]
      }
    ]
  },
  "vk_compute_pipeline.cpp": {
    "before_blob": "2b974ae571b2759df949ff3a264a9d59bbbb46cc",
    "after_blob": "0f78ef2e9890c6a612228f63c152fed8483ca4a2",
    "hunks": [
      {
        "line": 195,
        "before": [
          "                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "            if (desc.has_secondary) {",
          "                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);",
          "                // The secondary sampler word is fixed; only the primary table is indexed.",
          "                const u32 secondary_offset{desc.secondary_cbuf_offset};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory.Read<u32>(addr) << desc.shift_left};"
        ],
        "after": [
          "                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "            if (desc.has_secondary) {",
          "                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);",
          "                // Advance the secondary only for a proved shared-index table.",
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory.Read<u32>(addr) << desc.shift_left};"
        ]
      }
    ]
  },
  "vk_compute_pipeline_cost.cpp": {
    "before_blob": "3085237bf06ebae2c4694339f8fbba8d85e26612",
    "after_blob": "f9ccb8ccd0d68d4adc5ed06f6e795b01aa1149e9",
    "hunks": [
      {
        "line": 389,
        "before": [
          "                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "            if (desc.has_secondary) {",
          "                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);",
          "                const u32 secondary_offset{desc.secondary_cbuf_offset};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory.Read<u32>(addr) << desc.shift_left};"
        ],
        "after": [
          "                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "            if (desc.has_secondary) {",
          "                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);",
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory.Read<u32>(addr) << desc.shift_left};"
        ]
      }
    ]
  },
  "vk_graphics_pipeline.cpp": {
    "before_blob": "7ba955b0bc15691ad0a60c5f245ac8e3ed29761a",
    "after_blob": "f8d25d411e2f3e245e5598ac9e8dabe230f5d682",
    "hunks": [
      {
        "line": 400,
        "before": [
          "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "                if (desc.has_secondary) {",
          "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);",
          "                    // The secondary sampler word is fixed; only the primary table is indexed.",
          "                    const u32 second_offset{desc.secondary_cbuf_offset};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ],
        "after": [
          "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "                if (desc.has_secondary) {",
          "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);",
          "                    // Advance the secondary only for a proved shared-index table.",
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ]
      }
    ]
  },
  "vk_graphics_pipeline_cost.cpp": {
    "before_blob": "f1e0e201abed42b58914c35621b42aadeb1dd053",
    "after_blob": "9a4c7d7d472c12ca0805415a565435ada1e97cbc",
    "hunks": [
      {
        "line": 697,
        "before": [
          "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "                if (desc.has_secondary) {",
          "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);",
          "                    const u32 second_offset{desc.secondary_cbuf_offset};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ],
        "after": [
          "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {",
          "                if (desc.has_secondary) {",
          "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);",
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};"
        ]
      }
    ]
  }
}

# Folded bindless handles use the existing descriptor identity. Reverse
# their exact source delta before replaying the dynamic pair and FC27 receipts.
_IMMEDIATE_HANDLE_RECEIPTS = {
  "native_qmd_compute_environment.h": {
    "before_blob": "34ea71a09c21fa48ebd5ac9883475f36bdcf578e",
    "after_blob": "9dd1ecddf71f8f77f8fe1b6867159221e29db440",
    "hunks": [
      {
        "line": 1393,
        "before": [
          "                                        NativeQmdImageKind kind) -> bool {",
          "            for (const auto& desc : descriptors) {",
          "                constexpr u32 max_handles = 256; // preflight resource budget",
          "                if (!desc.count ||",
          "                    result.image_handles.size() > max_handles ||",
          "                    desc.count > max_handles - result.image_handles.size() ||",
          "                    desc.size_shift >= 32 || (desc.cbuf_offset & 3U))",
          "                    return false;",
          "                using Descriptor = std::decay_t<decltype(desc)>;",
          "                constexpr bool has_pair ="
        ],
        "after": [
          "                                        NativeQmdImageKind kind) -> bool {",
          "            for (const auto& desc : descriptors) {",
          "                constexpr u32 max_handles = 256; // preflight resource budget",
          "                const bool immediate = desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX;",
          "                if (!desc.count ||",
          "                    result.image_handles.size() > max_handles ||",
          "                    desc.count > max_handles - result.image_handles.size() ||",
          "                    desc.size_shift >= 32 ||",
          "                    (immediate ? desc.count != 1 : (desc.cbuf_offset & 3U) != 0))",
          "                    return false;",
          "                using Descriptor = std::decay_t<decltype(desc)>;",
          "                constexpr bool has_pair ="
        ]
      },
      {
        "line": 1407,
        "before": [
          "                bool separate = false;",
          "                if constexpr (has_pair) {",
          "                    separate = desc.has_secondary;",
          "                    if ((desc.secondary_is_dynamic && !separate) || desc.shift_left >= 32 ||",
          "                        (separate && (desc.secondary_shift_left >= 32 ||",
          "                                      (desc.secondary_cbuf_offset & 3U))))",
          "                        return false;",
          "                }",
          "                for (u32 index = 0; index < desc.count; ++index) {",
          "                    const u64 stride = u64{index} << desc.size_shift;",
          "                    const u64 first = u64{desc.cbuf_offset} + stride;",
          "                    if (first > 0x10000U - sizeof(u32))",
          "                        return false;",
          "                    NativeQmdImageHandle record{};",
          "                    record.kind = kind;",
          "                    record.primary_word = ReadCbufValue(desc.cbuf_index,",
          "                                                         static_cast<u32>(first));",
          "                    if constexpr (has_pair) {",
          "                        record.primary_shift = desc.shift_left;",
          "                        record.has_secondary = separate;"
        ],
        "after": [
          "                bool separate = false;",
          "                if constexpr (has_pair) {",
          "                    separate = desc.has_secondary;",
          "                    if ((immediate && (separate || desc.secondary_is_dynamic || desc.shift_left)) ||",
          "                        (desc.secondary_is_dynamic && !separate) || desc.shift_left >= 32 ||",
          "                        (separate && (desc.secondary_shift_left >= 32 ||",
          "                                      (desc.secondary_cbuf_offset & 3U))))",
          "                        return false;",
          "                }",
          "                for (u32 index = 0; index < desc.count; ++index) {",
          "                    const u64 stride = u64{index} << desc.size_shift;",
          "                    const u64 first = u64{desc.cbuf_offset} + stride;",
          "                    if (!immediate && first > 0x10000U - sizeof(u32))",
          "                        return false;",
          "                    NativeQmdImageHandle record{};",
          "                    record.kind = kind;",
          "                    // The raw literal is not a GPU address. It still enters",
          "                    // the exact same TIC/TSC table and lifetime validation.",
          "                    record.primary_word = immediate ? desc.cbuf_offset",
          "                        : ReadCbufValue(desc.cbuf_index, static_cast<u32>(first));",
          "                    if constexpr (has_pair) {",
          "                        record.primary_shift = desc.shift_left;",
          "                        record.has_secondary = separate;"
        ]
      }
    ]
  },
  "texture_pass.cpp": {
    "before_blob": "0891650d2748ca6d221ca8716b9c4140e1dc98c8",
    "after_blob": "99f6a4f55cac8ae7db099055d955c0a02ff5bbdd",
    "hunks": [
      {
        "line": 399,
        "before": [
          "}",
          "",
          "static inline u32 GetTextureHandleCached(Environment& env, const ConstBufferAddr& cbuf) {",
          "    // Must all be uniquely different variables",
          "    // If has secondary, then it will be cbuf.secondary_{index|offset}, else its 0.",
          "    // So we can just hand it out the raw variable without using sec_idx or sec_off"
        ],
        "after": [
          "}",
          "",
          "static inline u32 GetTextureHandleCached(Environment& env, const ConstBufferAddr& cbuf) {",
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    // Must all be uniquely different variables",
          "    // If has secondary, then it will be cbuf.secondary_{index|offset}, else its 0.",
          "    // So we can just hand it out the raw variable without using sec_idx or sec_off"
        ]
      },
      {
        "line": 584,
        "before": [
          "        // but not supported here at the moment",
          "        return std::nullopt;",
          "    }",
          "    if (offset.IsImmediate()) {",
          "        return ConstBufferAddr{",
          "            .index = index.U32(),"
        ],
        "after": [
          "        // but not supported here at the moment",
          "        return std::nullopt;",
          "    }",
          "    // A guest CBUF number can never name an internal handle sentinel.",
          "    if (index.U32() >= Info::MAX_CBUFS) return std::nullopt;",
          "    if (offset.IsImmediate()) {",
          "        return ConstBufferAddr{",
          "            .index = index.U32(),"
        ]
      },
      {
        "line": 663,
        "before": [
          "TextureInst MakeInst(Environment& env, IR::Block* block, IR::Inst& inst, const HostTranslateInfo& host_info) {",
          "    ConstBufferAddr addr;",
          "    if (IsBindless(inst)) {",
          "        const std::optional<ConstBufferAddr> track_addr{TrackCached(inst.Arg(0), env, host_info, block)};",
          "",
          "        const auto attribute_source = host_info.support_attribute_texture_handle"
        ],
        "after": [
          "TextureInst MakeInst(Environment& env, IR::Block* block, IR::Inst& inst, const HostTranslateInfo& host_info) {",
          "    ConstBufferAddr addr;",
          "    if (IsBindless(inst)) {",
          "        const IR::Value handle{ResolveConditionalPhi(inst.Arg(0), block).Resolve()};",
          "        if (handle.IsImmediate() && handle.Type() == IR::Type::U32) {",
          "            // Constant propagation (including a proved conditional Phi) can",
          "            // produce the full raw handle. No CBUF read or address alignment",
          "            // is required; zero is a valid raw handle too.",
          "            return TextureInst{",
          "                .cbuf = ConstBufferAddr{",
          "                    .index = IMMEDIATE_HANDLE_CBUF_INDEX,",
          "                    .offset = handle.U32(),",
          "                    .shift_left = 0,",
          "                    .secondary_index = 0,",
          "                    .secondary_offset = 0,",
          "                    .secondary_shift_left = 0,",
          "                    .dynamic_offset = {},",
          "                    .count = 1,",
          "                    .has_secondary = false,",
          "                },",
          "                .inst = &inst,",
          "                .block = block,",
          "            };",
          "        }",
          "        const std::optional<ConstBufferAddr> track_addr{TrackCached(inst.Arg(0), env, host_info, block)};",
          "",
          "        const auto attribute_source = host_info.support_attribute_texture_handle"
        ]
      },
      {
        "line": 732,
        "before": [
          "}",
          "",
          "u32 GetTextureHandle(Environment& env, const ConstBufferAddr& cbuf) {",
          "    const u32 secondary_index{cbuf.has_secondary ? cbuf.secondary_index : cbuf.index};",
          "    const u32 secondary_offset{cbuf.has_secondary ? cbuf.secondary_offset : cbuf.offset};",
          "    const u32 lhs_raw{env.ReadCbufValue(cbuf.index, cbuf.offset) << cbuf.shift_left};"
        ],
        "after": [
          "}",
          "",
          "u32 GetTextureHandle(Environment& env, const ConstBufferAddr& cbuf) {",
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    const u32 secondary_index{cbuf.has_secondary ? cbuf.secondary_index : cbuf.index};",
          "    const u32 secondary_offset{cbuf.has_secondary ? cbuf.secondary_offset : cbuf.offset};",
          "    const u32 lhs_raw{env.ReadCbufValue(cbuf.index, cbuf.offset) << cbuf.shift_left};"
        ]
      }
    ]
  },
  "shader_info.h": {
    "before_blob": "9a5044ed45f7f000fba8e92703382d544ae81114",
    "after_blob": "ea459f12eb8004fddee10a1aeaab825564e1b57f",
    "hunks": [
      {
        "line": 40,
        "before": [
          "/// Constant buffer index marking a texture handle that the shader receives as a vertex attribute",
          "/// instead of reading it from a constant buffer. The host supplies the handle of each draw run.",
          "constexpr u32 ATTRIBUTE_HANDLE_CBUF_INDEX = 0xFFFF;",
          "",
          "enum class TexturePixelFormat {",
          "    A8B8G8R8_UNORM,"
        ],
        "after": [
          "/// Constant buffer index marking a texture handle that the shader receives as a vertex attribute",
          "/// instead of reading it from a constant buffer. The host supplies the handle of each draw run.",
          "constexpr u32 ATTRIBUTE_HANDLE_CBUF_INDEX = 0xFFFF;",
          "// A bindless handle fully folded in guest IR is a raw TIC/TSC word, not",
          "// a byte address. Reuse the existing descriptor identity without adding an ABI field.",
          "constexpr u32 IMMEDIATE_HANDLE_CBUF_INDEX = 0xFFFE;",
          "",
          "enum class TexturePixelFormat {",
          "    A8B8G8R8_UNORM,"
        ]
      }
    ]
  },
  "gl_compute_pipeline.cpp": {
    "before_blob": "02ca434e648dfde93459d10e8ee17b49a1c80159",
    "after_blob": "6383d3dc81af8142a2b3094be04789bd909662af",
    "hunks": [
      {
        "line": 104,
        "before": [
          "    const auto& cbufs{qmd.const_buffer_config};",
          "    const bool via_header_index{qmd.linked_tsc != 0};",
          "    const auto read_handle{[&](const auto& desc, u32 index) {",
          "        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);",
          "        const u32 index_offset{index << desc.size_shift};",
          "        const u32 offset{desc.cbuf_offset + index_offset};"
        ],
        "after": [
          "    const auto& cbufs{qmd.const_buffer_config};",
          "    const bool via_header_index{qmd.linked_tsc != 0};",
          "    const auto read_handle{[&](const auto& desc, u32 index) {",
          "        if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "            ASSERT(desc.count == 1);",
          "            return TexturePair(desc.cbuf_offset, via_header_index);",
          "        }",
          "        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);",
          "        const u32 index_offset{index << desc.size_shift};",
          "        const u32 offset{desc.cbuf_offset + index_offset};"
        ]
      }
    ]
  },
  "gl_graphics_pipeline.cpp": {
    "before_blob": "0283be352c8313c213ce904ad0dc9cdb92637414",
    "after_blob": "8f46b3671ce70e3751639b2ac1ae6a6ff3e9c1f3",
    "hunks": [
      {
        "line": 305,
        "before": [
          "        }",
          "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};",
          "        const auto read_handle{[&](const auto& desc, u32 index) {",
          "            ASSERT(cbufs[desc.cbuf_index].enabled);",
          "            const u32 index_offset{index << desc.size_shift};",
          "            const u32 offset{desc.cbuf_offset + index_offset};"
        ],
        "after": [
          "        }",
          "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};",
          "        const auto read_handle{[&](const auto& desc, u32 index) {",
          "            if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "                ASSERT(desc.count == 1);",
          "                return TexturePair(desc.cbuf_offset, via_header_index);",
          "            }",
          "            ASSERT(cbufs[desc.cbuf_index].enabled);",
          "            const u32 index_offset{index << desc.size_shift};",
          "            const u32 offset{desc.cbuf_offset + index_offset};"
        ]
      }
    ]
  },
  "vk_compute_pipeline.cpp": {
    "before_blob": "0f78ef2e9890c6a612228f63c152fed8483ca4a2",
    "after_blob": "dda41e7c2bd830b6ce26cbec4a487d408d207ed5",
    "hunks": [
      {
        "line": 187,
        "before": [
          "    const auto& cbufs{qmd.const_buffer_config};",
          "    const bool via_header_index{qmd.linked_tsc != 0};",
          "    const auto read_handle{[&](const auto& desc, u32 index) {",
          "        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);",
          "        const u32 index_offset{index << desc.size_shift};",
          "        const u32 offset{desc.cbuf_offset + index_offset};"
        ],
        "after": [
          "    const auto& cbufs{qmd.const_buffer_config};",
          "    const bool via_header_index{qmd.linked_tsc != 0};",
          "    const auto read_handle{[&](const auto& desc, u32 index) {",
          "        if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "            ASSERT(desc.count == 1);",
          "            return TexturePair(desc.cbuf_offset, via_header_index);",
          "        }",
          "        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);",
          "        const u32 index_offset{index << desc.size_shift};",
          "        const u32 offset{desc.cbuf_offset + index_offset};"
        ]
      }
    ]
  },
  "vk_compute_pipeline_cost.cpp": {
    "before_blob": "f9ccb8ccd0d68d4adc5ed06f6e795b01aa1149e9",
    "after_blob": "b6d6a2678ea96bb176932e8eaea21067b32b1efb",
    "hunks": [
      {
        "line": 381,
        "before": [
          "    }};",
          "#endif",
          "    const auto read_handle{[&](const auto& desc, u32 index) {",
          "        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);",
          "        const u32 index_offset{index << desc.size_shift};",
          "        const u32 offset{desc.cbuf_offset + index_offset};"
        ],
        "after": [
          "    }};",
          "#endif",
          "    const auto read_handle{[&](const auto& desc, u32 index) {",
          "        if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "            ASSERT(desc.count == 1);",
          "            return TexturePair(desc.cbuf_offset, via_header_index);",
          "        }",
          "        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);",
          "        const u32 index_offset{index << desc.size_shift};",
          "        const u32 offset{desc.cbuf_offset + index_offset};"
        ]
      }
    ]
  },
  "vk_graphics_pipeline.cpp": {
    "before_blob": "f8d25d411e2f3e245e5598ac9e8dabe230f5d682",
    "after_blob": "5c41d26ed02b2936918b6d680348aeb065821f93",
    "hunks": [
      {
        "line": 392,
        "before": [
          "        }",
          "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};",
          "        const auto read_handle{[&](const auto& desc, u32 index) {",
          "            ASSERT(cbufs[desc.cbuf_index].enabled);",
          "            const u32 index_offset{index << desc.size_shift};",
          "            const u32 offset{desc.cbuf_offset + index_offset};"
        ],
        "after": [
          "        }",
          "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};",
          "        const auto read_handle{[&](const auto& desc, u32 index) {",
          "            if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "                ASSERT(desc.count == 1);",
          "                return TexturePair(desc.cbuf_offset, via_header_index);",
          "            }",
          "            ASSERT(cbufs[desc.cbuf_index].enabled);",
          "            const u32 index_offset{index << desc.size_shift};",
          "            const u32 offset{desc.cbuf_offset + index_offset};"
        ]
      }
    ]
  },
  "vk_graphics_pipeline_cost.cpp": {
    "before_blob": "9a4c7d7d472c12ca0805415a565435ada1e97cbc",
    "after_blob": "b44d473a0ddd55b7a5bd131a7f8be8fe511bb6ea",
    "hunks": [
      {
        "line": 686,
        "before": [
          "        }",
          "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};",
          "        const auto read_handle{[&](const auto& desc, u32 index) {",
          "            if (desc.cbuf_index == Shader::ATTRIBUTE_HANDLE_CBUF_INDEX) {",
          "                return TexturePair(attribute_handle, via_header_index);",
          "            }"
        ],
        "after": [
          "        }",
          "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};",
          "        const auto read_handle{[&](const auto& desc, u32 index) {",
          "            if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "                ASSERT(desc.count == 1);",
          "                return TexturePair(desc.cbuf_offset, via_header_index);",
          "            }",
          "            if (desc.cbuf_index == Shader::ATTRIBUTE_HANDLE_CBUF_INDEX) {",
          "                return TexturePair(attribute_handle, via_header_index);",
          "            }"
        ]
      }
    ]
  }
}

# Exact affine handle delta; keep the older FC27 and native QMD oracles.
_AFFINE_HANDLE_RECEIPTS = {
  "environment.h": {
    "before_blob": "8cfb4ed24cc65ac9ca3649e8ef9f6344eeb1d3b2",
    "after_blob": "edf3796f5c52a2dcc044293de1d38267b57b2b9a",
    "hunks": [
      {
        "line": 39,
        "before": [
          "    u32 sec_index, sec_offset, sec_shift_left;",
          "    u32 count;",
          "    bool has_secondary;",
          "    constexpr bool operator==(const HandleKey& o) const noexcept {",
          "        return std::tie(index, offset, shift_left, sec_index, sec_offset, sec_shift_left, count, has_secondary)",
          "            == std::tie(o.index, o.offset, o.shift_left, o.sec_index, o.sec_offset, o.sec_shift_left, o.count, o.has_secondary);",
          "    }",
          "};",
          "struct HandleKeyHash {"
        ],
        "after": [
          "    u32 sec_index, sec_offset, sec_shift_left;",
          "    u32 count;",
          "    bool has_secondary;",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "    constexpr bool operator==(const HandleKey& o) const noexcept {",
          "        return std::tie(index, offset, shift_left, sec_index, sec_offset, sec_shift_left, count, has_secondary, primary_mask, secondary_mask)",
          "            == std::tie(o.index, o.offset, o.shift_left, o.sec_index, o.sec_offset, o.sec_shift_left, o.count, o.has_secondary, o.primary_mask, o.secondary_mask);",
          "    }",
          "};",
          "struct HandleKeyHash {"
        ]
      },
      {
        "line": 53,
        "before": [
          "        h ^= (size_t(k.sec_index) << 33) ^ (size_t(k.sec_offset) << 2);",
          "        h ^= (size_t(k.sec_shift_left) << 3);",
          "        h ^= (size_t(k.count) << 7);",
          "        return h ^ (k.has_secondary ? 0x9e3779b97f4a7c15ULL : 0ULL);",
          "    }",
          "};"
        ],
        "after": [
          "        h ^= (size_t(k.sec_index) << 33) ^ (size_t(k.sec_offset) << 2);",
          "        h ^= (size_t(k.sec_shift_left) << 3);",
          "        h ^= (size_t(k.count) << 7);",
          "        h ^= (size_t(k.primary_mask) << 16) ^ size_t(k.secondary_mask);",
          "        return h ^ (k.has_secondary ? 0x9e3779b97f4a7c15ULL : 0ULL);",
          "    }",
          "};"
        ]
      },
      {
        "line": 70,
        "before": [
          "    bool has_secondary;",
          "    // Both tables use one proved, identical shader-side element index.",
          "    bool secondary_is_dynamic{};",
          "};",
          "",
          "class Environment {"
        ],
        "after": [
          "    bool has_secondary;",
          "    // Both tables use one proved, identical shader-side element index.",
          "    bool secondary_is_dynamic{};",
          "    // Input masks precede the corresponding logical left shift.",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "};",
          "",
          "class Environment {"
        ]
      }
    ]
  },
  "native_qmd_compute_environment.h": {
    "before_blob": "9dd1ecddf71f8f77f8fe1b6867159221e29db440",
    "after_blob": "05f523d46650a11ff010991dfd4354d9ab2bb216",
    "hunks": [
      {
        "line": 1397,
        "before": [
          "                if (!desc.count ||",
          "                    result.image_handles.size() > max_handles ||",
          "                    desc.count > max_handles - result.image_handles.size() ||",
          "                    desc.size_shift >= 32 ||",
          "                    (immediate ? desc.count != 1 : (desc.cbuf_offset & 3U) != 0))",
          "                    return false;",
          "                using Descriptor = std::decay_t<decltype(desc)>;",
          "                constexpr bool has_pair ="
        ],
        "after": [
          "                if (!desc.count ||",
          "                    result.image_handles.size() > max_handles ||",
          "                    desc.count > max_handles - result.image_handles.size() ||",
          "                    desc.size_shift >= 32 || desc.shift_left >= 32 ||",
          "                    (immediate ? (desc.count != 1 || desc.shift_left != 0 || desc.primary_mask != ~0U)",
          "                               : (desc.cbuf_offset & 3U) != 0))",
          "                    return false;",
          "                using Descriptor = std::decay_t<decltype(desc)>;",
          "                constexpr bool has_pair ="
        ]
      },
      {
        "line": 1408,
        "before": [
          "                bool separate = false;",
          "                if constexpr (has_pair) {",
          "                    separate = desc.has_secondary;",
          "                    if ((immediate && (separate || desc.secondary_is_dynamic || desc.shift_left)) ||",
          "                        (desc.secondary_is_dynamic && !separate) || desc.shift_left >= 32 ||",
          "                        (separate && (desc.secondary_shift_left >= 32 ||",
          "                                      (desc.secondary_cbuf_offset & 3U))))",
          "                        return false;"
        ],
        "after": [
          "                bool separate = false;",
          "                if constexpr (has_pair) {",
          "                    separate = desc.has_secondary;",
          "                    if ((immediate && (separate || desc.secondary_is_dynamic)) ||",
          "                        (desc.secondary_is_dynamic && !separate) ||",
          "                        (separate && (desc.secondary_shift_left >= 32 ||",
          "                                      (desc.secondary_cbuf_offset & 3U))))",
          "                        return false;"
        ]
      },
      {
        "line": 1424,
        "before": [
          "                    // The raw literal is not a GPU address. It still enters",
          "                    // the exact same TIC/TSC table and lifetime validation.",
          "                    record.primary_word = immediate ? desc.cbuf_offset",
          "                        : ReadCbufValue(desc.cbuf_index, static_cast<u32>(first));",
          "                    if constexpr (has_pair) {",
          "                        record.primary_shift = desc.shift_left;",
          "                        record.has_secondary = separate;",
          "                        if (separate) {",
          "                            // Keep the FC27 fixed sampler fixed. Only an"
        ],
        "after": [
          "                    // The raw literal is not a GPU address. It still enters",
          "                    // the exact same TIC/TSC table and lifetime validation.",
          "                    record.primary_word = immediate ? desc.cbuf_offset",
          "                        : ReadCbufValue(desc.cbuf_index, static_cast<u32>(first)) & desc.primary_mask;",
          "                    record.primary_shift = desc.shift_left;",
          "                    if constexpr (has_pair) {",
          "                        record.has_secondary = separate;",
          "                        if (separate) {",
          "                            // Keep the FC27 fixed sampler fixed. Only an"
        ]
      },
      {
        "line": 1436,
        "before": [
          "                            if (second > 0x10000U - sizeof(u32))",
          "                                return false;",
          "                            record.secondary_word = ReadCbufValue(",
          "                                desc.secondary_cbuf_index, static_cast<u32>(second));",
          "                            record.secondary_shift = desc.secondary_shift_left;",
          "                        }",
          "                    }"
        ],
        "after": [
          "                            if (second > 0x10000U - sizeof(u32))",
          "                                return false;",
          "                            record.secondary_word = ReadCbufValue(",
          "                                desc.secondary_cbuf_index, static_cast<u32>(second)) & desc.secondary_mask;",
          "                            record.secondary_shift = desc.secondary_shift_left;",
          "                        }",
          "                    }"
        ]
      }
    ]
  },
  "texture_pass.cpp": {
    "before_blob": "99f6a4f55cac8ae7db099055d955c0a02ff5bbdd",
    "after_blob": "1bfffd84015048afa50998f913bb395b5bd07151",
    "hunks": [
      {
        "line": 298,
        "before": [
          "    // array. Counting each instruction used to divide the descriptor budget by",
          "    // the number of samples, then clamp valid dynamic indices to a wrong slot.",
          "    // Mirror that descriptor identity, excluding the flags Add combines with OR.",
          "    using ArrayKey = std::array<u32, 12>;",
          "    boost::container::small_vector<ArrayKey, 16> arrays;",
          "    for (const TextureInst& inst : to_replace) {",
          "        const auto opcode = IndexedInstruction(*inst.inst);"
        ],
        "after": [
          "    // array. Counting each instruction used to divide the descriptor budget by",
          "    // the number of samples, then clamp valid dynamic indices to a wrong slot.",
          "    // Mirror that descriptor identity, excluding the flags Add combines with OR.",
          "    using ArrayKey = std::array<u32, 14>;",
          "    boost::container::small_vector<ArrayKey, 16> arrays;",
          "    for (const TextureInst& inst : to_replace) {",
          "        const auto opcode = IndexedInstruction(*inst.inst);"
        ]
      },
      {
        "line": 316,
        "before": [
          "            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,",
          "            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,",
          "            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),",
          "            cbuf.secondary_is_dynamic ? 1U : 0U,",
          "        };",
          "        if (std::ranges::find(arrays, key) == arrays.end()) {",
          "            arrays.push_back(key);"
        ],
        "after": [
          "            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,",
          "            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,",
          "            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),",
          "            cbuf.secondary_is_dynamic ? 1U : 0U, cbuf.primary_mask, cbuf.secondary_mask,",
          "        };",
          "        if (std::ranges::find(arrays, key) == arrays.end()) {",
          "            arrays.push_back(key);"
        ]
      },
      {
        "line": 400,
        "before": [
          "",
          "static inline u32 GetTextureHandleCached(Environment& env, const ConstBufferAddr& cbuf) {",
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    // Must all be uniquely different variables",
          "    // If has secondary, then it will be cbuf.secondary_{index|offset}, else its 0.",
          "    // So we can just hand it out the raw variable without using sec_idx or sec_off",
          "    // because comparing 0 against 0 will yield true.",
          "    const HandleKey hk{cbuf.index, cbuf.offset, cbuf.shift_left, cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left, cbuf.count, cbuf.has_secondary};",
          "    if (auto it = env.handle_cache.find(hk); it != env.handle_cache.end())",
          "        return it->second;",
          "    const u32 sec_idx = cbuf.has_secondary ? cbuf.secondary_index  : cbuf.index;",
          "    const u32 sec_off = cbuf.has_secondary ? cbuf.secondary_offset : cbuf.offset;",
          "    const u32 lhs = ReadCbufCached(env, cbuf.index, cbuf.offset) << cbuf.shift_left;",
          "    const u32 rhs = ReadCbufCached(env, sec_idx, sec_off) << cbuf.secondary_shift_left;",
          "    const u32 handle = lhs | rhs;",
          "    env.handle_cache.emplace(hk, handle);",
          "    return handle;"
        ],
        "after": [
          "",
          "static inline u32 GetTextureHandleCached(Environment& env, const ConstBufferAddr& cbuf) {",
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    const HandleKey hk{cbuf.index, cbuf.offset, cbuf.shift_left, cbuf.secondary_index,",
          "                       cbuf.secondary_offset, cbuf.secondary_shift_left, cbuf.count,",
          "                       cbuf.has_secondary, cbuf.primary_mask, cbuf.secondary_mask};",
          "    if (auto it = env.handle_cache.find(hk); it != env.handle_cache.end())",
          "        return it->second;",
          "    const u32 lhs = TransformTextureHandleWord(ReadCbufCached(env, cbuf.index, cbuf.offset),",
          "                                               cbuf.primary_mask, cbuf.shift_left);",
          "    const u32 rhs = cbuf.has_secondary",
          "        ? TransformTextureHandleWord(ReadCbufCached(env, cbuf.secondary_index, cbuf.secondary_offset),",
          "                                     cbuf.secondary_mask, cbuf.secondary_shift_left)",
          "        : 0U;",
          "    const u32 handle = lhs | rhs;",
          "    env.handle_cache.emplace(hk, handle);",
          "    return handle;"
        ]
      },
      {
        "line": 514,
        "before": [
          "        // Commutative OR of two shared-index tables must have a stable",
          "        // descriptor identity even if the guest swaps its operands.",
          "        if ((!lhs_dynamic && rhs_dynamic) ||",
          "            (both_dynamic && std::tie(lhs->index, lhs->offset, lhs->shift_left) >",
          "                                 std::tie(rhs->index, rhs->offset, rhs->shift_left)) ||",
          "            (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&",
          "             (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))) {",
          "            std::swap(lhs, rhs);"
        ],
        "after": [
          "        // Commutative OR of two shared-index tables must have a stable",
          "        // descriptor identity even if the guest swaps its operands.",
          "        if ((!lhs_dynamic && rhs_dynamic) ||",
          "            (both_dynamic && std::tie(lhs->index, lhs->offset, lhs->shift_left, lhs->primary_mask) >",
          "                                 std::tie(rhs->index, rhs->offset, rhs->shift_left, rhs->primary_mask)) ||",
          "            (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&",
          "             (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))) {",
          "            std::swap(lhs, rhs);"
        ]
      },
      {
        "line": 531,
        "before": [
          "            .count = both_dynamic ? (std::min)(lhs->count, rhs->count) : lhs->count,",
          "            .has_secondary = true,",
          "            .secondary_is_dynamic = both_dynamic,",
          "        };",
          "    }",
          "    case IR::Opcode::ShiftLeftLogical32: {"
        ],
        "after": [
          "            .count = both_dynamic ? (std::min)(lhs->count, rhs->count) : lhs->count,",
          "            .has_secondary = true,",
          "            .secondary_is_dynamic = both_dynamic,",
          "            .primary_mask = lhs->primary_mask,",
          "            .secondary_mask = rhs->primary_mask,",
          "        };",
          "    }",
          "    case IR::Opcode::ShiftLeftLogical32: {"
        ]
      },
      {
        "line": 542,
        "before": [
          "        }",
          "        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};",
          "        if (lhs) {",
          "            lhs->shift_left = shift.U32();",
          "        }",
          "        return lhs;",
          "    }"
        ],
        "after": [
          "        }",
          "        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};",
          "        if (lhs) {",
          "            AppendTextureHandleShift(lhs->primary_mask, lhs->shift_left, shift.U32());",
          "            if (lhs->has_secondary) {",
          "                AppendTextureHandleShift(lhs->secondary_mask, lhs->secondary_shift_left, shift.U32());",
          "            }",
          "        }",
          "        return lhs;",
          "    }"
        ]
      },
      {
        "line": 573,
        "before": [
          "        }",
          "        std::optional lhs{TrackCached(op1, env, host_info, block)};",
          "        if (lhs) {",
          "            lhs->shift_left = static_cast<u32>(std::countr_zero(op2.U32()));",
          "        }",
          "        return lhs;",
          "        break;"
        ],
        "after": [
          "        }",
          "        std::optional lhs{TrackCached(op1, env, host_info, block)};",
          "        if (lhs) {",
          "            // A mask is not a shift: preserve every bit of the actual AND.",
          "            AppendTextureHandleMask(lhs->primary_mask, lhs->shift_left, op2.U32());",
          "            if (lhs->has_secondary) {",
          "                AppendTextureHandleMask(lhs->secondary_mask, lhs->secondary_shift_left, op2.U32());",
          "            }",
          "        }",
          "        return lhs;",
          "        break;"
        ]
      },
      {
        "line": 742,
        "before": [
          "",
          "u32 GetTextureHandle(Environment& env, const ConstBufferAddr& cbuf) {",
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    const u32 secondary_index{cbuf.has_secondary ? cbuf.secondary_index : cbuf.index};",
          "    const u32 secondary_offset{cbuf.has_secondary ? cbuf.secondary_offset : cbuf.offset};",
          "    const u32 lhs_raw{env.ReadCbufValue(cbuf.index, cbuf.offset) << cbuf.shift_left};",
          "    const u32 rhs_raw{env.ReadCbufValue(secondary_index, secondary_offset)",
          "                      << cbuf.secondary_shift_left};",
          "    return lhs_raw | rhs_raw;",
          "}",
          ""
        ],
        "after": [
          "",
          "u32 GetTextureHandle(Environment& env, const ConstBufferAddr& cbuf) {",
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    const u32 lhs_raw = TransformTextureHandleWord(env.ReadCbufValue(cbuf.index, cbuf.offset),",
          "                                                   cbuf.primary_mask, cbuf.shift_left);",
          "    const u32 rhs_raw = cbuf.has_secondary",
          "        ? TransformTextureHandleWord(env.ReadCbufValue(cbuf.secondary_index, cbuf.secondary_offset),",
          "                                     cbuf.secondary_mask, cbuf.secondary_shift_left)",
          "        : 0U;",
          "    return lhs_raw | rhs_raw;",
          "}",
          ""
        ]
      },
      {
        "line": 778,
        "before": [
          "            return desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&"
        ],
        "after": [
          "            return desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.secondary_mask == existing.secondary_mask &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&"
        ]
      },
      {
        "line": 793,
        "before": [
          "        const u32 index{Add(image_buffer_descriptors, desc, [&desc](const auto& existing) {",
          "            return desc.format == existing.format && desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_buffer_descriptors[index].is_written |= desc.is_written;"
        ],
        "after": [
          "        const u32 index{Add(image_buffer_descriptors, desc, [&desc](const auto& existing) {",
          "            return desc.format == existing.format && desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_buffer_descriptors[index].is_written |= desc.is_written;"
        ]
      },
      {
        "line": 810,
        "before": [
          "                   desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&"
        ],
        "after": [
          "                   desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.secondary_mask == existing.secondary_mask &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&",
          "                   desc.secondary_shift_left == existing.secondary_shift_left &&"
        ]
      },
      {
        "line": 829,
        "before": [
          "            return desc.type == existing.type && desc.format == existing.format &&",
          "                   desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_descriptors[index].is_written |= desc.is_written;"
        ],
        "after": [
          "            return desc.type == existing.type && desc.format == existing.format &&",
          "                   desc.cbuf_index == existing.cbuf_index &&",
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_descriptors[index].is_written |= desc.is_written;"
        ]
      },
      {
        "line": 1052,
        "before": [
          "                    .cbuf_offset = cbuf.offset,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                });",
          "            } else {",
          "                index = descriptors.Add(ImageDescriptor{"
        ],
        "after": [
          "                    .cbuf_offset = cbuf.offset,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .shift_left = cbuf.shift_left,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                });",
          "            } else {",
          "                index = descriptors.Add(ImageDescriptor{"
        ]
      },
      {
        "line": 1067,
        "before": [
          "                    .cbuf_offset = cbuf.offset,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                });",
          "            }",
          "            break;"
        ],
        "after": [
          "                    .cbuf_offset = cbuf.offset,",
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .shift_left = cbuf.shift_left,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                });",
          "            }",
          "            break;"
        ]
      },
      {
        "line": 1086,
        "before": [
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                });",
          "            } else {",
          "                count = std::min(count, sampled_dynamic_cap);"
        ],
        "after": [
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .secondary_mask = cbuf.secondary_mask,",
          "                });",
          "            } else {",
          "                count = std::min(count, sampled_dynamic_cap);"
        ]
      },
      {
        "line": 1109,
        "before": [
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                });",
          "                flags.is_integer.Assign(is_integer ? 1 : 0);",
          "            }"
        ],
        "after": [
          "                    .count = count,",
          "                    .size_shift = size_shift,",
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .secondary_mask = cbuf.secondary_mask,",
          "                });",
          "                flags.is_integer.Assign(is_integer ? 1 : 0);",
          "            }"
        ]
      }
    ]
  },
  "shader_info.h": {
    "before_blob": "ea459f12eb8004fddee10a1aeaab825564e1b57f",
    "after_blob": "74e32006685ab763b64f7997a157f7643ca3c9fb",
    "hunks": [
      {
        "line": 193,
        "before": [
          "    u32 count;",
          "    u32 size_shift;",
          "    bool secondary_is_dynamic{};",
          "",
          "    auto operator<=>(const TextureBufferDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    u32 count;",
          "    u32 size_shift;",
          "    bool secondary_is_dynamic{};",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "",
          "    auto operator<=>(const TextureBufferDescriptor&) const = default;",
          "};"
        ]
      },
      {
        "line": 209,
        "before": [
          "    u32 cbuf_offset;",
          "    u32 count;",
          "    u32 size_shift;",
          "",
          "    auto operator<=>(const ImageBufferDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    u32 cbuf_offset;",
          "    u32 count;",
          "    u32 size_shift;",
          "    u32 shift_left{};",
          "    u32 primary_mask{~0U};",
          "",
          "    auto operator<=>(const ImageBufferDescriptor&) const = default;",
          "};"
        ]
      },
      {
        "line": 231,
        "before": [
          "    u32 count;",
          "    u32 size_shift;",
          "    bool secondary_is_dynamic{};",
          "",
          "    auto operator<=>(const TextureDescriptor&) const = default;",
          "};",
          "using TextureDescriptors = boost::container::small_vector<TextureDescriptor, 12>;",
          "",
          "// A separate sampler word is fixed unless the compiler proved that both",
          "// CBUF tables share the same index and stride. Use the same rule for all",
          "// renderers and for the 64-bit, bounds-checked native QMD capture."
        ],
        "after": [
          "    u32 count;",
          "    u32 size_shift;",
          "    bool secondary_is_dynamic{};",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "",
          "    auto operator<=>(const TextureDescriptor&) const = default;",
          "};",
          "using TextureDescriptors = boost::container::small_vector<TextureDescriptor, 12>;",
          "",
          "// Exact guest 32-bit handle algebra. Masks operate on the input word;",
          "// shifts operate on the masked word. Never issue an undefined host shift.",
          "[[nodiscard]] constexpr u32 TransformTextureHandleWord(u32 word, u32 mask,",
          "                                                        u32 shift) noexcept {",
          "    return shift < 32 ? (word & mask) << shift : 0U;",
          "}",
          "",
          "// Compose another logical left shift without losing earlier masks or",
          "// retaining high bits which the guest shift discards. Keeping the masked",
          "// input representable also preserves QMD's checked raw-word decoder.",
          "constexpr void AppendTextureHandleShift(u32& mask, u32& shift, u32 extra) noexcept {",
          "    if (shift >= 32 || extra >= 32 || extra >= 32 - shift) {",
          "        mask = 0;",
          "        shift = 0;",
          "        return;",
          "    }",
          "    shift += extra;",
          "    mask &= ~0U >> shift;",
          "}",
          "",
          "constexpr void AppendTextureHandleMask(u32& mask, u32 shift, u32 output_mask) noexcept {",
          "    mask &= shift < 32 ? output_mask >> shift : 0U;",
          "}",
          "",
          "// A separate sampler word is fixed unless the compiler proved that both",
          "// CBUF tables share the same index and stride. Use the same rule for all",
          "// renderers and for the 64-bit, bounds-checked native QMD capture."
        ]
      },
      {
        "line": 283,
        "before": [
          "    u32 cbuf_offset;",
          "    u32 count;",
          "    u32 size_shift;",
          "",
          "    auto operator<=>(const ImageDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    u32 cbuf_offset;",
          "    u32 count;",
          "    u32 size_shift;",
          "    u32 shift_left{};",
          "    u32 primary_mask{~0U};",
          "",
          "    auto operator<=>(const ImageDescriptor&) const = default;",
          "};"
        ]
      }
    ]
  },
  "gl_compute_pipeline.cpp": {
    "before_blob": "6383d3dc81af8142a2b3094be04789bd909662af",
    "after_blob": "e6e19105a8bc8e66a290b5f340d3901cc88086cb",
    "hunks": [
      {
        "line": 119,
        "before": [
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};",
          "                const u32 rhs_raw{gpu_memory->Read<u32>(separate_addr)",
          "                                  << desc.secondary_shift_left};",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(gpu_memory->Read<u32>(addr), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "gl_graphics_pipeline.cpp": {
    "before_blob": "8f46b3671ce70e3751639b2ac1ae6a6ff3e9c1f3",
    "after_blob": "3c3d27162e53cd6ecb37485000d73ea331289606",
    "hunks": [
      {
        "line": 320,
        "before": [
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};",
          "                    const u32 rhs_raw{gpu_memory->Read<u32>(separate_addr)",
          "                                      << desc.secondary_shift_left};",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(gpu_memory->Read<u32>(addr), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_compute_pipeline.cpp": {
    "before_blob": "dda41e7c2bd830b6ce26cbec4a487d408d207ed5",
    "after_blob": "7e9114c18f2c471c5c81ca9f48973bae20201451",
    "hunks": [
      {
        "line": 203,
        "before": [
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory.Read<u32>(addr) << desc.shift_left};",
          "                const u32 rhs_raw{gpu_memory.Read<u32>(separate_addr) << desc.secondary_shift_left};",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(gpu_memory.Read<u32>(addr), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_compute_pipeline_cost.cpp": {
    "before_blob": "b6d6a2678ea96bb176932e8eaea21067b32b1efb",
    "after_blob": "396c98daa3cf3e6a1fc7afd0f0fa8345fae7e5d8",
    "hunks": [
      {
        "line": 396,
        "before": [
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw{gpu_memory.Read<u32>(addr) << desc.shift_left};",
          "                const u32 rhs_raw{gpu_memory.Read<u32>(separate_addr) << desc.secondary_shift_left};",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(gpu_memory.Read<u32>(addr), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +",
          "                                             secondary_offset};",
          "                const u32 lhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_graphics_pipeline.cpp": {
    "before_blob": "5c41d26ed02b2936918b6d680348aeb065821f93",
    "after_blob": "6359d1b6294eae6e50c7acafccfe1d665634c03c",
    "hunks": [
      {
        "line": 408,
        "before": [
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};",
          "                    const u32 rhs_raw{gpu_memory->Read<u32>(separate_addr)",
          "                                      << desc.secondary_shift_left};",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(gpu_memory->Read<u32>(addr), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_graphics_pipeline_cost.cpp": {
    "before_blob": "b44d473a0ddd55b7a5bd131a7f8be8fe511bb6ea",
    "after_blob": "59c14f9609243d8a435686068cfa6c468c2ae442",
    "hunks": [
      {
        "line": 704,
        "before": [
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw{gpu_memory->Read<u32>(addr) << desc.shift_left};",
          "                    const u32 rhs_raw{gpu_memory->Read<u32>(separate_addr)",
          "                                      << desc.secondary_shift_left};",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(gpu_memory->Read<u32>(addr), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};",
          "                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +",
          "                                                 second_offset};",
          "                    const u32 lhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  }
}

# Exact scalar/vector selection and literal OR delta. Historical FC27
# receipts still reconstruct the identical original compiler/binder bytes.
_LITERAL_BITS_RECEIPTS = {
  "environment.h": {
    "before_blob": "edf3796f5c52a2dcc044293de1d38267b57b2b9a",
    "after_blob": "95c5b806d49f632d246477a8305ed052ef608ff6",
    "hunks": [
      {
        "line": 41,
        "before": [
          "    bool has_secondary;",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "    constexpr bool operator==(const HandleKey& o) const noexcept {",
          "        return std::tie(index, offset, shift_left, sec_index, sec_offset, sec_shift_left, count, has_secondary, primary_mask, secondary_mask)",
          "            == std::tie(o.index, o.offset, o.shift_left, o.sec_index, o.sec_offset, o.sec_shift_left, o.count, o.has_secondary, o.primary_mask, o.secondary_mask);",
          "    }",
          "};",
          "struct HandleKeyHash {"
        ],
        "after": [
          "    bool has_secondary;",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "    u32 literal_bits{};",
          "    constexpr bool operator==(const HandleKey& o) const noexcept {",
          "        return std::tie(index, offset, shift_left, sec_index, sec_offset, sec_shift_left, count, has_secondary, primary_mask, secondary_mask, literal_bits)",
          "            == std::tie(o.index, o.offset, o.shift_left, o.sec_index, o.sec_offset, o.sec_shift_left, o.count, o.has_secondary, o.primary_mask, o.secondary_mask, o.literal_bits);",
          "    }",
          "};",
          "struct HandleKeyHash {"
        ]
      },
      {
        "line": 55,
        "before": [
          "        h ^= (size_t(k.sec_shift_left) << 3);",
          "        h ^= (size_t(k.count) << 7);",
          "        h ^= (size_t(k.primary_mask) << 16) ^ size_t(k.secondary_mask);",
          "        return h ^ (k.has_secondary ? 0x9e3779b97f4a7c15ULL : 0ULL);",
          "    }",
          "};"
        ],
        "after": [
          "        h ^= (size_t(k.sec_shift_left) << 3);",
          "        h ^= (size_t(k.count) << 7);",
          "        h ^= (size_t(k.primary_mask) << 16) ^ size_t(k.secondary_mask);",
          "        h ^= size_t(k.literal_bits) * 0x9e3779b9U;",
          "        return h ^ (k.has_secondary ? 0x9e3779b97f4a7c15ULL : 0ULL);",
          "    }",
          "};"
        ]
      },
      {
        "line": 75,
        "before": [
          "    // Input masks precede the corresponding logical left shift.",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "};",
          "",
          "class Environment {"
        ],
        "after": [
          "    // Input masks precede the corresponding logical left shift.",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "    u32 literal_bits{};",
          "};",
          "",
          "class Environment {"
        ]
      }
    ]
  },
  "native_qmd_compute_environment.h": {
    "before_blob": "05f523d46650a11ff010991dfd4354d9ab2bb216",
    "after_blob": "fed0bfb7ef81cf5d1a0d59fc57c41e6df32d3a0d",
    "hunks": [
      {
        "line": 55,
        "before": [
          "    u32 secondary_shift{};",
          "    bool has_secondary{};",
          "    bool is_written{};",
          "};",
          "inline constexpr std::size_t kNativeQmdStorageSlots = Shader::Info::MAX_SSBOS;",
          ""
        ],
        "after": [
          "    u32 secondary_shift{};",
          "    bool has_secondary{};",
          "    bool is_written{};",
          "    u32 literal_bits{};",
          "};",
          "inline constexpr std::size_t kNativeQmdStorageSlots = Shader::Info::MAX_SSBOS;",
          ""
        ]
      },
      {
        "line": 113,
        "before": [
          "                a.primary_shift != b.primary_shift ||",
          "                a.secondary_shift != b.secondary_shift ||",
          "                a.has_secondary != b.has_secondary ||",
          "                a.is_written != b.is_written)",
          "                return false;",
          "        }",
          "        return true;"
        ],
        "after": [
          "                a.primary_shift != b.primary_shift ||",
          "                a.secondary_shift != b.secondary_shift ||",
          "                a.has_secondary != b.has_secondary ||",
          "                a.is_written != b.is_written || a.literal_bits != b.literal_bits)",
          "                return false;",
          "        }",
          "        return true;"
        ]
      },
      {
        "line": 1021,
        "before": [
          "            const u64 primary = u64{handle.primary_word} << handle.primary_shift;",
          "            const u64 secondary = handle.has_secondary",
          "                ? u64{handle.secondary_word} << handle.secondary_shift : 0;",
          "            const u64 raw64 = primary | secondary;",
          "            if (raw64 > 0xffffffffU) return false;",
          "            const u32 raw = static_cast<u32>(raw64);",
          "            const u32 tic = linked_tsc ? raw : (raw & 0xfffffU);"
        ],
        "after": [
          "            const u64 primary = u64{handle.primary_word} << handle.primary_shift;",
          "            const u64 secondary = handle.has_secondary",
          "                ? u64{handle.secondary_word} << handle.secondary_shift : 0;",
          "            const u64 raw64 = primary | secondary | handle.literal_bits;",
          "            if (raw64 > 0xffffffffU) return false;",
          "            const u32 raw = static_cast<u32>(raw64);",
          "            const u32 tic = linked_tsc ? raw : (raw & 0xfffffU);"
        ]
      },
      {
        "line": 1129,
        "before": [
          "            const u64 primary = u64{wanted.primary_word} << wanted.primary_shift;",
          "            const u64 secondary = wanted.has_secondary",
          "                ? u64{wanted.secondary_word} << wanted.secondary_shift : 0;",
          "            const u64 raw64 = primary | secondary;",
          "            if (raw64 > 0xffffffffU) return std::nullopt;",
          "            const u32 raw = static_cast<u32>(raw64);",
          "            if (src.raw_handle != raw ||"
        ],
        "after": [
          "            const u64 primary = u64{wanted.primary_word} << wanted.primary_shift;",
          "            const u64 secondary = wanted.has_secondary",
          "                ? u64{wanted.secondary_word} << wanted.secondary_shift : 0;",
          "            const u64 raw64 = primary | secondary | wanted.literal_bits;",
          "            if (raw64 > 0xffffffffU) return std::nullopt;",
          "            const u32 raw = static_cast<u32>(raw64);",
          "            if (src.raw_handle != raw ||"
        ]
      },
      {
        "line": 1399,
        "before": [
          "                    result.image_handles.size() > max_handles ||",
          "                    desc.count > max_handles - result.image_handles.size() ||",
          "                    desc.size_shift >= 32 || desc.shift_left >= 32 ||",
          "                    (immediate ? (desc.count != 1 || desc.shift_left != 0 || desc.primary_mask != ~0U)",
          "                               : (desc.cbuf_offset & 3U) != 0))",
          "                    return false;",
          "                using Descriptor = std::decay_t<decltype(desc)>;"
        ],
        "after": [
          "                    result.image_handles.size() > max_handles ||",
          "                    desc.count > max_handles - result.image_handles.size() ||",
          "                    desc.size_shift >= 32 || desc.shift_left >= 32 ||",
          "                    (immediate ? (desc.count != 1 || desc.shift_left != 0 || desc.primary_mask != ~0U || desc.literal_bits != 0)",
          "                               : (desc.cbuf_offset & 3U) != 0))",
          "                    return false;",
          "                using Descriptor = std::decay_t<decltype(desc)>;"
        ]
      },
      {
        "line": 1427,
        "before": [
          "                    record.primary_word = immediate ? desc.cbuf_offset",
          "                        : ReadCbufValue(desc.cbuf_index, static_cast<u32>(first)) & desc.primary_mask;",
          "                    record.primary_shift = desc.shift_left;",
          "                    if constexpr (has_pair) {",
          "                        record.has_secondary = separate;",
          "                        if (separate) {"
        ],
        "after": [
          "                    record.primary_word = immediate ? desc.cbuf_offset",
          "                        : ReadCbufValue(desc.cbuf_index, static_cast<u32>(first)) & desc.primary_mask;",
          "                    record.primary_shift = desc.shift_left;",
          "                    record.literal_bits = desc.literal_bits;",
          "                    if constexpr (has_pair) {",
          "                        record.has_secondary = separate;",
          "                        if (separate) {"
        ]
      }
    ]
  },
  "texture_pass.cpp": {
    "before_blob": "1bfffd84015048afa50998f913bb395b5bd07151",
    "after_blob": "a666c5600fab232e262823f050becd12f2f8a562",
    "hunks": [
      {
        "line": 86,
        "before": [
          "    return value;",
          "}",
          "",
          "constexpr u32 DESCRIPTOR_SIZE = 8;",
          "constexpr u32 DESCRIPTOR_SIZE_SHIFT = u32(std::countr_zero(DESCRIPTOR_SIZE));",
          "constexpr u32 DESCRIPTOR_MAX_COUNT = 1024;"
        ],
        "after": [
          "    return value;",
          "}",
          "",
          "// Resolve the exact scalar selected from an explicitly constructed or",
          "// modified vector. Do not let a generic dependency search pick another",
          "// lane's CBUF (or a CompositeInsert's index) as the texture handle.",
          "IR::Value ResolveTextureHandleValue(IR::Value value, const IR::Block* block) {",
          "    for (u32 depth = 0; depth < 64; ++depth) {",
          "        value = ResolveConditionalPhi(value, block).Resolve();",
          "        const IR::Inst* inst = value.TryInstRecursive();",
          "        if (!inst) return value;",
          "        if (inst->GetOpcode() == IR::Opcode::SelectU32) {",
          "            const auto condition = inst->Arg(0).Resolve();",
          "            if (condition.IsImmediate()) {",
          "                value = inst->Arg(condition.U1() ? 1 : 2);",
          "                continue;",
          "            }",
          "            if (inst->Arg(1).Resolve() == inst->Arg(2).Resolve()) {",
          "                value = inst->Arg(1);",
          "                continue;",
          "            }",
          "            return value;",
          "        }",
          "        u32 lanes{};",
          "        IR::Opcode construct{}, insert{};",
          "        switch (inst->GetOpcode()) {",
          "        case IR::Opcode::CompositeExtractU32x2:",
          "            lanes = 2; construct = IR::Opcode::CompositeConstructU32x2;",
          "            insert = IR::Opcode::CompositeInsertU32x2; break;",
          "        case IR::Opcode::CompositeExtractU32x3:",
          "            lanes = 3; construct = IR::Opcode::CompositeConstructU32x3;",
          "            insert = IR::Opcode::CompositeInsertU32x3; break;",
          "        case IR::Opcode::CompositeExtractU32x4:",
          "            lanes = 4; construct = IR::Opcode::CompositeConstructU32x4;",
          "            insert = IR::Opcode::CompositeInsertU32x4; break;",
          "        default: return value;",
          "        }",
          "        const IR::Value element = inst->Arg(1).Resolve();",
          "        if (!element.IsImmediate() || element.U32() >= lanes)",
          "            throw NotImplementedException(\"Invalid bindless handle vector component\");",
          "        const u32 lane = element.U32();",
          "        IR::Value vector = inst->Arg(0);",
          "        bool selected = false;",
          "        for (u32 step = 0; step < 64; ++step) {",
          "            vector = ResolveConditionalPhi(vector, block).Resolve();",
          "            const auto* source = vector.TryInstRecursive();",
          "            if (!source) return value;",
          "            if (source->GetOpcode() == construct) {",
          "                value = source->Arg(lane);",
          "                selected = true;",
          "                break;",
          "            }",
          "            if (source->GetOpcode() != insert) return value;",
          "            // CompositeInsert arguments: original vector, scalar, lane.",
          "            const auto replaced = source->Arg(2).Resolve();",
          "            if (!replaced.IsImmediate() || replaced.U32() >= lanes)",
          "                throw NotImplementedException(\"Invalid bindless handle vector insertion\");",
          "            if (replaced.U32() == lane) {",
          "                value = source->Arg(1);",
          "                selected = true;",
          "                break;",
          "            }",
          "            vector = source->Arg(0);",
          "        }",
          "        if (!selected)",
          "            throw NotImplementedException(\"Bindless handle vector insertion depth\");",
          "    }",
          "    throw NotImplementedException(\"Bindless handle scalar resolution depth\");",
          "}",
          "",
          "constexpr u32 DESCRIPTOR_SIZE = 8;",
          "constexpr u32 DESCRIPTOR_SIZE_SHIFT = u32(std::countr_zero(DESCRIPTOR_SIZE));",
          "constexpr u32 DESCRIPTOR_MAX_COUNT = 1024;"
        ]
      },
      {
        "line": 365,
        "before": [
          "    // array. Counting each instruction used to divide the descriptor budget by",
          "    // the number of samples, then clamp valid dynamic indices to a wrong slot.",
          "    // Mirror that descriptor identity, excluding the flags Add combines with OR.",
          "    using ArrayKey = std::array<u32, 14>;",
          "    boost::container::small_vector<ArrayKey, 16> arrays;",
          "    for (const TextureInst& inst : to_replace) {",
          "        const auto opcode = IndexedInstruction(*inst.inst);"
        ],
        "after": [
          "    // array. Counting each instruction used to divide the descriptor budget by",
          "    // the number of samples, then clamp valid dynamic indices to a wrong slot.",
          "    // Mirror that descriptor identity, excluding the flags Add combines with OR.",
          "    using ArrayKey = std::array<u32, 15>;",
          "    boost::container::small_vector<ArrayKey, 16> arrays;",
          "    for (const TextureInst& inst : to_replace) {",
          "        const auto opcode = IndexedInstruction(*inst.inst);"
        ]
      },
      {
        "line": 383,
        "before": [
          "            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,",
          "            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,",
          "            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),",
          "            cbuf.secondary_is_dynamic ? 1U : 0U, cbuf.primary_mask, cbuf.secondary_mask,",
          "        };",
          "        if (std::ranges::find(arrays, key) == arrays.end()) {",
          "            arrays.push_back(key);"
        ],
        "after": [
          "            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,",
          "            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,",
          "            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),",
          "            cbuf.secondary_is_dynamic ? 1U : 0U, cbuf.primary_mask, cbuf.secondary_mask, cbuf.literal_bits,",
          "        };",
          "        if (std::ranges::find(arrays, key) == arrays.end()) {",
          "            arrays.push_back(key);"
        ]
      },
      {
        "line": 469,
        "before": [
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    const HandleKey hk{cbuf.index, cbuf.offset, cbuf.shift_left, cbuf.secondary_index,",
          "                       cbuf.secondary_offset, cbuf.secondary_shift_left, cbuf.count,",
          "                       cbuf.has_secondary, cbuf.primary_mask, cbuf.secondary_mask};",
          "    if (auto it = env.handle_cache.find(hk); it != env.handle_cache.end())",
          "        return it->second;",
          "    const u32 lhs = TransformTextureHandleWord(ReadCbufCached(env, cbuf.index, cbuf.offset),"
        ],
        "after": [
          "    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;",
          "    const HandleKey hk{cbuf.index, cbuf.offset, cbuf.shift_left, cbuf.secondary_index,",
          "                       cbuf.secondary_offset, cbuf.secondary_shift_left, cbuf.count,",
          "                       cbuf.has_secondary, cbuf.primary_mask, cbuf.secondary_mask, cbuf.literal_bits};",
          "    if (auto it = env.handle_cache.find(hk); it != env.handle_cache.end())",
          "        return it->second;",
          "    const u32 lhs = TransformTextureHandleWord(ReadCbufCached(env, cbuf.index, cbuf.offset),"
        ]
      },
      {
        "line": 478,
        "before": [
          "        ? TransformTextureHandleWord(ReadCbufCached(env, cbuf.secondary_index, cbuf.secondary_offset),",
          "                                     cbuf.secondary_mask, cbuf.secondary_shift_left)",
          "        : 0U;",
          "    const u32 handle = lhs | rhs;",
          "    env.handle_cache.emplace(hk, handle);",
          "    return handle;",
          "}"
        ],
        "after": [
          "        ? TransformTextureHandleWord(ReadCbufCached(env, cbuf.secondary_index, cbuf.secondary_offset),",
          "                                     cbuf.secondary_mask, cbuf.secondary_shift_left)",
          "        : 0U;",
          "    const u32 handle = lhs | rhs | cbuf.literal_bits;",
          "    env.handle_cache.emplace(hk, handle);",
          "    return handle;",
          "}"
        ]
      },
      {
        "line": 500,
        "before": [
          "",
          "std::optional<ConstBufferAddr> Track(const IR::Value& value, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block);",
          "static inline std::optional<ConstBufferAddr> TrackCached(const IR::Value& v, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    if (const IR::Inst* key = v.TryInstRecursive()) {",
          "        if (auto it = env.track_cache.find(key); it != env.track_cache.end()) return it->second;",
          "        auto found = Track(v, env, host_info, block);",
          "        if (found) env.track_cache.emplace(key, *found);",
          "        return found;",
          "    }",
          "    return Track(v, env, host_info, block);",
          "}",
          "",
          "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block);",
          "",
          "std::optional<ConstBufferAddr> Track(const IR::Value& value, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    return IR::BreadthFirstSearch(value, [&env, &host_info, block](const IR::Inst* inst) {",
          "        return TryGetConstBuffer(inst, env, host_info, block);",
          "    }, [&](IR::Value operand) { return ResolveConditionalPhi(operand, block); });",
          "}",
          "",
          "std::optional<u32> TryGetConstant(IR::Value& value, Environment& env) {"
        ],
        "after": [
          "",
          "std::optional<ConstBufferAddr> Track(const IR::Value& value, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block);",
          "static inline std::optional<ConstBufferAddr> TrackCached(const IR::Value& v, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    const IR::Value resolved = ResolveTextureHandleValue(v, block);",
          "    if (const IR::Inst* key = resolved.TryInstRecursive()) {",
          "        if (auto it = env.track_cache.find(key); it != env.track_cache.end()) return it->second;",
          "        auto found = Track(resolved, env, host_info, block);",
          "        if (found) env.track_cache.emplace(key, *found);",
          "        return found;",
          "    }",
          "    return Track(resolved, env, host_info, block);",
          "}",
          "",
          "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block);",
          "",
          "ConstBufferAddr LiteralHandle(u32 raw) {",
          "    return ConstBufferAddr{",
          "        .index = IMMEDIATE_HANDLE_CBUF_INDEX,",
          "        .offset = raw,",
          "        .shift_left = 0,",
          "        .secondary_index = 0,",
          "        .secondary_offset = 0,",
          "        .secondary_shift_left = 0,",
          "        .dynamic_offset = {},",
          "        .count = 1,",
          "        .has_secondary = false,",
          "    };",
          "}",
          "",
          "std::optional<ConstBufferAddr> Track(const IR::Value& value, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    const auto resolved = ResolveTextureHandleValue(value, block);",
          "    if (resolved.IsImmediate() && resolved.Type() == IR::Type::U32)",
          "        return LiteralHandle(resolved.U32());",
          "    return IR::BreadthFirstSearch(resolved, [&env, &host_info, block](const IR::Inst* inst) {",
          "        return TryGetConstBuffer(inst, env, host_info, block);",
          "    }, [&](IR::Value operand) { return ResolveTextureHandleValue(operand, block); });",
          "}",
          "",
          "std::optional<u32> TryGetConstant(IR::Value& value, Environment& env) {"
        ]
      },
      {
        "line": 584,
        "before": [
          "        if (!lhs || !rhs) {",
          "            return std::nullopt;",
          "        }",
          "        if (lhs->has_secondary || rhs->has_secondary) {",
          "            return std::nullopt;",
          "        }"
        ],
        "after": [
          "        if (!lhs || !rhs) {",
          "            return std::nullopt;",
          "        }",
          "        // A literal OR is not a second CBUF or a sampler read. Preserve",
          "        // the constant bits even when the other operand is a full pair.",
          "        if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "            if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)",
          "                return LiteralHandle(lhs->offset | rhs->offset);",
          "            rhs->literal_bits |= lhs->offset;",
          "            return rhs;",
          "        }",
          "        if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {",
          "            lhs->literal_bits |= rhs->offset;",
          "            return lhs;",
          "        }",
          "        if (lhs->has_secondary || rhs->has_secondary) {",
          "            return std::nullopt;",
          "        }"
        ]
      },
      {
        "line": 630,
        "before": [
          "            .secondary_is_dynamic = both_dynamic,",
          "            .primary_mask = lhs->primary_mask,",
          "            .secondary_mask = rhs->primary_mask,",
          "        };",
          "    }",
          "    case IR::Opcode::ShiftLeftLogical32: {",
          "        const IR::Value shift{inst->Arg(1)};",
          "        if (!shift.IsImmediate()) {",
          "            return std::nullopt;",
          "        }",
          "        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};",
          "        if (lhs) {",
          "            AppendTextureHandleShift(lhs->primary_mask, lhs->shift_left, shift.U32());",
          "            if (lhs->has_secondary) {",
          "                AppendTextureHandleShift(lhs->secondary_mask, lhs->secondary_shift_left, shift.U32());"
        ],
        "after": [
          "            .secondary_is_dynamic = both_dynamic,",
          "            .primary_mask = lhs->primary_mask,",
          "            .secondary_mask = rhs->primary_mask,",
          "            .literal_bits = lhs->literal_bits | rhs->literal_bits,",
          "        };",
          "    }",
          "    case IR::Opcode::ShiftLeftLogical32: {",
          "        const IR::Value shift{ResolveTextureHandleValue(inst->Arg(1), block)};",
          "        if (!shift.IsImmediate()) {",
          "            return std::nullopt;",
          "        }",
          "        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};",
          "        if (lhs) {",
          "            if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)",
          "                return LiteralHandle(TransformTextureHandleWord(lhs->offset, ~0U, shift.U32()));",
          "            lhs->literal_bits = TransformTextureHandleWord(lhs->literal_bits, ~0U, shift.U32());",
          "            AppendTextureHandleShift(lhs->primary_mask, lhs->shift_left, shift.U32());",
          "            if (lhs->has_secondary) {",
          "                AppendTextureHandleShift(lhs->secondary_mask, lhs->secondary_shift_left, shift.U32());"
        ]
      },
      {
        "line": 651,
        "before": [
          "        return lhs;",
          "    }",
          "    case IR::Opcode::BitwiseAnd32: {",
          "        IR::Value op1{inst->Arg(0)};",
          "        IR::Value op2{inst->Arg(1)};",
          "        if (op1.IsImmediate()) {",
          "            std::swap(op1, op2);",
          "        }"
        ],
        "after": [
          "        return lhs;",
          "    }",
          "    case IR::Opcode::BitwiseAnd32: {",
          "        IR::Value op1{ResolveTextureHandleValue(inst->Arg(0), block)};",
          "        IR::Value op2{ResolveTextureHandleValue(inst->Arg(1), block)};",
          "        if (op1.IsImmediate()) {",
          "            std::swap(op1, op2);",
          "        }"
        ]
      },
      {
        "line": 674,
        "before": [
          "        }",
          "        std::optional lhs{TrackCached(op1, env, host_info, block)};",
          "        if (lhs) {",
          "            // A mask is not a shift: preserve every bit of the actual AND.",
          "            AppendTextureHandleMask(lhs->primary_mask, lhs->shift_left, op2.U32());",
          "            if (lhs->has_secondary) {"
        ],
        "after": [
          "        }",
          "        std::optional lhs{TrackCached(op1, env, host_info, block)};",
          "        if (lhs) {",
          "            if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)",
          "                return LiteralHandle(lhs->offset & op2.U32());",
          "            lhs->literal_bits &= op2.U32();",
          "            // A mask is not a shift: preserve every bit of the actual AND.",
          "            AppendTextureHandleMask(lhs->primary_mask, lhs->shift_left, op2.U32());",
          "            if (lhs->has_secondary) {"
        ]
      },
      {
        "line": 686,
        "before": [
          "        return lhs;",
          "        break;",
          "    }",
          "    case IR::Opcode::GetCbufU32x2:",
          "    case IR::Opcode::GetCbufU32:",
          "        break;"
        ],
        "after": [
          "        return lhs;",
          "        break;",
          "    }",
          "    case IR::Opcode::CompositeExtractU32x2: {",
          "        // A wide CBUF load needs its original eight-byte span and lane.",
          "        // Preserve the historical low lane only for the exact direct load;",
          "        // never fall through to a different word for lane one.",
          "        const auto element = inst->Arg(1).Resolve();",
          "        const auto* source = inst->Arg(0).TryInstRecursive();",
          "        if (element.IsImmediate() && element.U32() == 0 && source &&",
          "            source->GetOpcode() == IR::Opcode::GetCbufU32x2) {",
          "            return TryGetConstBuffer(source, env, host_info, block);",
          "        }",
          "        throw NotImplementedException(\"Bindless handle from unresolved wide load\");",
          "    }",
          "    case IR::Opcode::CompositeExtractU32x3:",
          "    case IR::Opcode::CompositeExtractU32x4:",
          "        throw NotImplementedException(\"Bindless handle from unresolved wide load\");",
          "    case IR::Opcode::GetCbufU32x2:",
          "    case IR::Opcode::GetCbufU32:",
          "        break;"
        ]
      },
      {
        "line": 791,
        "before": [
          "TextureInst MakeInst(Environment& env, IR::Block* block, IR::Inst& inst, const HostTranslateInfo& host_info) {",
          "    ConstBufferAddr addr;",
          "    if (IsBindless(inst)) {",
          "        const IR::Value handle{ResolveConditionalPhi(inst.Arg(0), block).Resolve()};",
          "        if (handle.IsImmediate() && handle.Type() == IR::Type::U32) {",
          "            // Constant propagation (including a proved conditional Phi) can",
          "            // produce the full raw handle. No CBUF read or address alignment",
          "            // is required; zero is a valid raw handle too.",
          "            return TextureInst{",
          "                .cbuf = ConstBufferAddr{",
          "                    .index = IMMEDIATE_HANDLE_CBUF_INDEX,",
          "                    .offset = handle.U32(),",
          "                    .shift_left = 0,",
          "                    .secondary_index = 0,",
          "                    .secondary_offset = 0,",
          "                    .secondary_shift_left = 0,",
          "                    .dynamic_offset = {},",
          "                    .count = 1,",
          "                    .has_secondary = false,",
          "                },",
          "                .inst = &inst,",
          "                .block = block,",
          "            };",
          "        }",
          "        const std::optional<ConstBufferAddr> track_addr{TrackCached(inst.Arg(0), env, host_info, block)};",
          "",
          "        const auto attribute_source = host_info.support_attribute_texture_handle",
          "                                          ? IsAttributeSourcedHandle(inst.Arg(0))",
          "                                          : std::nullopt;",
          "        if (track_addr) {",
          "            addr = *track_addr;"
        ],
        "after": [
          "TextureInst MakeInst(Environment& env, IR::Block* block, IR::Inst& inst, const HostTranslateInfo& host_info) {",
          "    ConstBufferAddr addr;",
          "    if (IsBindless(inst)) {",
          "        const IR::Value handle{ResolveTextureHandleValue(inst.Arg(0), block)};",
          "        if (handle.IsImmediate() && handle.Type() == IR::Type::U32) {",
          "            // Constant propagation (including a proved conditional Phi) can",
          "            // produce the full raw handle. No CBUF read or address alignment",
          "            // is required; zero is a valid raw handle too.",
          "            return TextureInst{",
          "                .cbuf = LiteralHandle(handle.U32()),",
          "                .inst = &inst,",
          "                .block = block,",
          "            };",
          "        }",
          "        const std::optional<ConstBufferAddr> track_addr{TrackCached(handle, env, host_info, block)};",
          "",
          "        const auto attribute_source = host_info.support_attribute_texture_handle",
          "                                          ? IsAttributeSourcedHandle(handle)",
          "                                          : std::nullopt;",
          "        if (track_addr) {",
          "            addr = *track_addr;"
        ]
      },
      {
        "line": 857,
        "before": [
          "        ? TransformTextureHandleWord(env.ReadCbufValue(cbuf.secondary_index, cbuf.secondary_offset),",
          "                                     cbuf.secondary_mask, cbuf.secondary_shift_left)",
          "        : 0U;",
          "    return lhs_raw | rhs_raw;",
          "}",
          "",
          "[[maybe_unused]] TextureType ReadTextureType(Environment& env, const ConstBufferAddr& cbuf) {"
        ],
        "after": [
          "        ? TransformTextureHandleWord(env.ReadCbufValue(cbuf.secondary_index, cbuf.secondary_offset),",
          "                                     cbuf.secondary_mask, cbuf.secondary_shift_left)",
          "        : 0U;",
          "    return lhs_raw | rhs_raw | cbuf.literal_bits;",
          "}",
          "",
          "[[maybe_unused]] TextureType ReadTextureType(Environment& env, const ConstBufferAddr& cbuf) {"
        ]
      },
      {
        "line": 888,
        "before": [
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.secondary_mask == existing.secondary_mask &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&"
        ],
        "after": [
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.literal_bits == existing.literal_bits &&",
          "                   desc.secondary_mask == existing.secondary_mask &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&"
        ]
      },
      {
        "line": 905,
        "before": [
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_buffer_descriptors[index].is_written |= desc.is_written;"
        ],
        "after": [
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.literal_bits == existing.literal_bits &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_buffer_descriptors[index].is_written |= desc.is_written;"
        ]
      },
      {
        "line": 922,
        "before": [
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.secondary_mask == existing.secondary_mask &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&"
        ],
        "after": [
          "                   desc.cbuf_offset == existing.cbuf_offset &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.literal_bits == existing.literal_bits &&",
          "                   desc.secondary_mask == existing.secondary_mask &&",
          "                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&",
          "                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&"
        ]
      },
      {
        "line": 943,
        "before": [
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_descriptors[index].is_written |= desc.is_written;"
        ],
        "after": [
          "                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&",
          "                   desc.shift_left == existing.shift_left &&",
          "                   desc.primary_mask == existing.primary_mask &&",
          "                   desc.literal_bits == existing.literal_bits &&",
          "                   desc.size_shift == existing.size_shift;",
          "        })};",
          "        image_descriptors[index].is_written |= desc.is_written;"
        ]
      },
      {
        "line": 1167,
        "before": [
          "                    .size_shift = size_shift,",
          "                    .shift_left = cbuf.shift_left,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                });",
          "            } else {",
          "                index = descriptors.Add(ImageDescriptor{"
        ],
        "after": [
          "                    .size_shift = size_shift,",
          "                    .shift_left = cbuf.shift_left,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .literal_bits = cbuf.literal_bits,",
          "                });",
          "            } else {",
          "                index = descriptors.Add(ImageDescriptor{"
        ]
      },
      {
        "line": 1183,
        "before": [
          "                    .size_shift = size_shift,",
          "                    .shift_left = cbuf.shift_left,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                });",
          "            }",
          "            break;"
        ],
        "after": [
          "                    .size_shift = size_shift,",
          "                    .shift_left = cbuf.shift_left,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .literal_bits = cbuf.literal_bits,",
          "                });",
          "            }",
          "            break;"
        ]
      },
      {
        "line": 1203,
        "before": [
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .secondary_mask = cbuf.secondary_mask,",
          "                });",
          "            } else {",
          "                count = std::min(count, sampled_dynamic_cap);"
        ],
        "after": [
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .secondary_mask = cbuf.secondary_mask,",
          "                    .literal_bits = cbuf.literal_bits,",
          "                });",
          "            } else {",
          "                count = std::min(count, sampled_dynamic_cap);"
        ]
      },
      {
        "line": 1227,
        "before": [
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .secondary_mask = cbuf.secondary_mask,",
          "                });",
          "                flags.is_integer.Assign(is_integer ? 1 : 0);",
          "            }"
        ],
        "after": [
          "                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,",
          "                    .primary_mask = cbuf.primary_mask,",
          "                    .secondary_mask = cbuf.secondary_mask,",
          "                    .literal_bits = cbuf.literal_bits,",
          "                });",
          "                flags.is_integer.Assign(is_integer ? 1 : 0);",
          "            }"
        ]
      }
    ]
  },
  "shader_info.h": {
    "before_blob": "74e32006685ab763b64f7997a157f7643ca3c9fb",
    "after_blob": "9f7c41e7e1638e56a57c5f27685230b0229b817c",
    "hunks": [
      {
        "line": 195,
        "before": [
          "    bool secondary_is_dynamic{};",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "",
          "    auto operator<=>(const TextureBufferDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    bool secondary_is_dynamic{};",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "    u32 literal_bits{};",
          "",
          "    auto operator<=>(const TextureBufferDescriptor&) const = default;",
          "};"
        ]
      },
      {
        "line": 212,
        "before": [
          "    u32 size_shift;",
          "    u32 shift_left{};",
          "    u32 primary_mask{~0U};",
          "",
          "    auto operator<=>(const ImageBufferDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    u32 size_shift;",
          "    u32 shift_left{};",
          "    u32 primary_mask{~0U};",
          "    u32 literal_bits{};",
          "",
          "    auto operator<=>(const ImageBufferDescriptor&) const = default;",
          "};"
        ]
      },
      {
        "line": 235,
        "before": [
          "    bool secondary_is_dynamic{};",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "",
          "    auto operator<=>(const TextureDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    bool secondary_is_dynamic{};",
          "    u32 primary_mask{~0U};",
          "    u32 secondary_mask{~0U};",
          "    u32 literal_bits{};",
          "",
          "    auto operator<=>(const TextureDescriptor&) const = default;",
          "};"
        ]
      },
      {
        "line": 288,
        "before": [
          "    u32 size_shift;",
          "    u32 shift_left{};",
          "    u32 primary_mask{~0U};",
          "",
          "    auto operator<=>(const ImageDescriptor&) const = default;",
          "};"
        ],
        "after": [
          "    u32 size_shift;",
          "    u32 shift_left{};",
          "    u32 primary_mask{~0U};",
          "    u32 literal_bits{};",
          "",
          "    auto operator<=>(const ImageDescriptor&) const = default;",
          "};"
        ]
      }
    ]
  },
  "gl_compute_pipeline.cpp": {
    "before_blob": "e6e19105a8bc8e66a290b5f340d3901cc88086cb",
    "after_blob": "40fe91107a71e8cdeed119776b36ca70cfdfc567",
    "hunks": [
      {
        "line": 123,
        "before": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw | desc.literal_bits, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "gl_graphics_pipeline.cpp": {
    "before_blob": "3c3d27162e53cd6ecb37485000d73ea331289606",
    "after_blob": "ab53f992648d8a36c50c22edc6463b2bb448e7f3",
    "hunks": [
      {
        "line": 324,
        "before": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw | desc.literal_bits};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_compute_pipeline.cpp": {
    "before_blob": "7e9114c18f2c471c5c81ca9f48973bae20201451",
    "after_blob": "ec47f47a1b11a2728dc0f6e02d439047e555fb5d",
    "hunks": [
      {
        "line": 207,
        "before": [
          "                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw | desc.literal_bits, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_compute_pipeline_cost.cpp": {
    "before_blob": "396c98daa3cf3e6a1fc7afd0f0fa8345fae7e5d8",
    "after_blob": "430e3724bc30e7f9b5f10f601a88bebbc148edfe",
    "hunks": [
      {
        "line": 400,
        "before": [
          "                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                return TexturePair(lhs_raw | rhs_raw | desc.literal_bits, via_header_index);",
          "            }",
          "        }",
          "        return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);",
          "    }};",
          "    const auto add_image{[&](const auto& desc, bool blacklist) {",
          "        for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_graphics_pipeline.cpp": {
    "before_blob": "6359d1b6294eae6e50c7acafccfe1d665634c03c",
    "after_blob": "dc11abf1f86e61b0b61fd8d34ad6eb74c5e17394",
    "hunks": [
      {
        "line": 412,
        "before": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw | desc.literal_bits};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  },
  "vk_graphics_pipeline_cost.cpp": {
    "before_blob": "59c14f9609243d8a435686068cfa6c468c2ae442",
    "after_blob": "1945921f49327d68735fbed3a0a7c9d5008b40d2",
    "hunks": [
      {
        "line": 708,
        "before": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left), via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ],
        "after": [
          "                        gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left);",
          "                    const u32 rhs_raw = Shader::TransformTextureHandleWord(",
          "                        gpu_memory->Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);",
          "                    const u32 raw{lhs_raw | rhs_raw | desc.literal_bits};",
          "                    return TexturePair(raw, via_header_index);",
          "                }",
          "            }",
          "            return TexturePair(Shader::TransformTextureHandleWord(",
          "            gpu_memory->Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);",
          "        }};",
          "        const auto add_image{[&](const auto& desc, bool blacklist) LAMBDA_FORCEINLINE {",
          "            for (u32 index = 0; index < desc.count; ++index) {"
        ]
      }
    ]
  }
}

# Bound recursive handle reflection without replacing historical FC27 blobs.
_TRACK_DEPTH_RECEIPTS = {
  "environment.h": {
    "before_blob": "95c5b806d49f632d246477a8305ed052ef608ff6",
    "after_blob": "80ed163caf730dc348d3a6fa9be96cba4ed2d803",
    "hunks": [
      {
        "line": 6,
        "before": [
          "#pragma once",
          "",
          "#include <array>",
          "#include \"common/container/unordered_map.h\"",
          "",
          "#include \"common/common_types.h\""
        ],
        "after": [
          "#pragma once",
          "",
          "#include <array>",
          "#include <optional>",
          "#include \"common/container/unordered_map.h\"",
          "",
          "#include \"common/common_types.h\""
        ]
      },
      {
        "line": 161,
        "before": [
          "public:",
          "    ::Common::unordered_map<CbufWordKey, u32, CbufWordKeyHash> cbuf_word_cache;",
          "    ::Common::unordered_map<HandleKey,  u32, HandleKeyHash> handle_cache;",
          "    ::Common::unordered_map<const IR::Inst*, ConstBufferAddr> track_cache;",
          "};",
          "",
          "} // namespace Shader"
        ],
        "after": [
          "public:",
          "    ::Common::unordered_map<CbufWordKey, u32, CbufWordKeyHash> cbuf_word_cache;",
          "    ::Common::unordered_map<HandleKey,  u32, HandleKeyHash> handle_cache;",
          "    // nullopt denotes an active recursive search, never a cached failure.",
          "    ::Common::unordered_map<const IR::Inst*, std::optional<ConstBufferAddr>> track_cache;",
          "    u32 track_depth{};",
          "};",
          "",
          "} // namespace Shader"
        ]
      }
    ]
  },
  "texture_pass.cpp": {
    "before_blob": "a666c5600fab232e262823f050becd12f2f8a562",
    "after_blob": "b0af6cfa72f1ed7cf775d509193381cd95001f0d",
    "hunks": [
      {
        "line": 13,
        "before": [
          "#include <boost/container/small_vector.hpp>",
          "",
          "#include \"common/settings.h\"",
          "#include \"shader_recompiler/byte_addressed_image.h\"",
          "#include \"shader_recompiler/environment.h\"",
          "#include \"shader_recompiler/frontend/ir/basic_block.h\""
        ],
        "after": [
          "#include <boost/container/small_vector.hpp>",
          "",
          "#include \"common/settings.h\"",
          "#include \"common/scope_exit.h\"",
          "#include \"shader_recompiler/byte_addressed_image.h\"",
          "#include \"shader_recompiler/environment.h\"",
          "#include \"shader_recompiler/frontend/ir/basic_block.h\""
        ]
      },
      {
        "line": 503,
        "before": [
          "static inline std::optional<ConstBufferAddr> TrackCached(const IR::Value& v, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    const IR::Value resolved = ResolveTextureHandleValue(v, block);",
          "    if (const IR::Inst* key = resolved.TryInstRecursive()) {",
          "        if (auto it = env.track_cache.find(key); it != env.track_cache.end()) return it->second;",
          "        auto found = Track(resolved, env, host_info, block);",
          "        if (found) env.track_cache.emplace(key, *found);",
          "        return found;",
          "    }",
          "    return Track(resolved, env, host_info, block);"
        ],
        "after": [
          "static inline std::optional<ConstBufferAddr> TrackCached(const IR::Value& v, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {",
          "    const IR::Value resolved = ResolveTextureHandleValue(v, block);",
          "    if (const IR::Inst* key = resolved.TryInstRecursive()) {",
          "        if (auto it = env.track_cache.find(key); it != env.track_cache.end()) {",
          "            if (!it->second)",
          "                throw NotImplementedException(\"Cyclic bindless handle expression\");",
          "            return it->second;",
          "        }",
          "        // Each BFS has its own visited set, but the mask/OR/shift visitors",
          "        // recursively start new searches. A shared active-path marker is",
          "        // necessary for loop-carried Phi values. Limit acyclic nesting too.",
          "        constexpr u32 max_tracking_depth = 128;",
          "        if (env.track_depth >= max_tracking_depth)",
          "            throw NotImplementedException(\"Bindless handle tracking depth\");",
          "        env.track_cache.emplace(key, std::nullopt);",
          "        ++env.track_depth;",
          "        SCOPE_EXIT {",
          "            --env.track_depth;",
          "            // Do not cache failures or keep in-progress markers after an",
          "            // exception. A recursive insertion can rehash the map.",
          "            const auto it = env.track_cache.find(key);",
          "            if (it != env.track_cache.end() && !it->second)",
          "                env.track_cache.erase(key);",
          "        };",
          "        auto found = Track(resolved, env, host_info, block);",
          "        if (found) env.track_cache.find(key)->second = *found;",
          "        return found;",
          "    }",
          "    return Track(resolved, env, host_info, block);"
        ]
      }
    ]
  }
}

# Reversible successor: exact right-shift handle algebra.
_RIGHT_SHIFT_RECEIPTS = {
  "shader_info.h": {
    "before": "9f7c41e7e1638e56a57c5f27685230b0229b817c",
    "after": "3d242372be0172657c8aba19c087b7114d9fd24a",
    "edits": [
      [
        "// Exact guest 32-bit handle algebra. Masks operate on the input word;\n// shifts operate on the masked word. Never issue an undefined host shift.\n[[nodiscard]] constexpr u32 TransformTextureHandleWord(u32 word, u32 mask,\n                                                        u32 shift) noexcept {\n    return shift < 32 ? (word & mask) << shift : 0U;\n}\n\n// Compose another logical left shift without losing earlier masks or\n// retaining high bits which the guest shift discards. Keeping the masked\n// input representable also preserves QMD's checked raw-word decoder.\nconstexpr void AppendTextureHandleShift(u32& mask, u32& shift, u32 extra) noexcept {\n    if (shift >= 32 || extra >= 32 || extra >= 32 - shift) {\n        mask = 0;\n        shift = 0;\n        return;\n    }\n    shift += extra;\n    mask &= ~0U >> shift;\n}\n\nconstexpr void AppendTextureHandleMask(u32& mask, u32 shift, u32 output_mask) noexcept {\n    mask &= shift < 32 ? output_mask >> shift : 0U;\n}",
        "// Exact guest 32-bit handle algebra. The existing shift fields encode\n// left shifts as 0..31, and right shifts as the high bit plus 1..31.\n// Zero has a single encoding. Existing descriptor layouts are unchanged.\nconstexpr u32 TEXTURE_HANDLE_RIGHT_SHIFT = 0x80000000U;\n\n[[nodiscard]] constexpr bool ValidTextureHandleShift(u32 shift) noexcept {\n    return shift < 32 ||\n           (shift > TEXTURE_HANDLE_RIGHT_SHIFT && shift <= TEXTURE_HANDLE_RIGHT_SHIFT + 31);\n}\n\n[[nodiscard]] constexpr int TextureHandleShiftDelta(u32 shift) noexcept {\n    return shift < 32 ? static_cast<int>(shift)\n                      : -static_cast<int>(shift & 31U);\n}\n\n// Keep the wide result for QMD's existing overflow rejection. Other\n// renderers consume the same transform truncated to the guest word size.\n[[nodiscard]] constexpr u64 TransformTextureHandleWordWide(u32 word, u32 mask,\n                                                            u32 shift) noexcept {\n    if (!ValidTextureHandleShift(shift)) return 0;\n    const int delta = TextureHandleShiftDelta(shift);\n    return delta < 0 ? u64{(word & mask) >> -delta} : u64{word & mask} << delta;\n}\n\n[[nodiscard]] constexpr u32 TransformTextureHandleWord(u32 word, u32 mask,\n                                                        u32 shift) noexcept {\n    return static_cast<u32>(TransformTextureHandleWordWide(word, mask, shift));\n}\n\n// A logical shift can discard bits even if another shift later restores\n// the original displacement. Preserve that loss in the input mask.\nconstexpr void AppendTextureHandleShift(u32& mask, u32& shift, u32 extra,\n                                         bool right = false) noexcept {\n    if (!ValidTextureHandleShift(shift) || extra >= 32) {\n        mask = 0;\n        shift = 0;\n        return;\n    }\n    const int delta = TextureHandleShiftDelta(shift) +\n                      (right ? -static_cast<int>(extra) : static_cast<int>(extra));\n    if (delta <= -32 || delta >= 32) {\n        mask = 0;\n        shift = 0;\n        return;\n    }\n    if (delta < 0) {\n        shift = TEXTURE_HANDLE_RIGHT_SHIFT | static_cast<u32>(-delta);\n        mask &= ~0U << -delta;\n    } else {\n        shift = static_cast<u32>(delta);\n        mask &= ~0U >> delta;\n    }\n}\n\nconstexpr void AppendTextureHandleMask(u32& mask, u32 shift, u32 output_mask) noexcept {\n    if (!ValidTextureHandleShift(shift)) {\n        mask = 0;\n        return;\n    }\n    const int delta = TextureHandleShiftDelta(shift);\n    mask &= delta < 0 ? output_mask << -delta : output_mask >> delta;\n}"
      ]
    ]
  },
  "texture_pass.cpp": {
    "before": "cf7a61e510839a648006d462dd278af7ff27fddb",
    "after": "8920417e08f8df92270545107d3782d356211646",
    "edits": [
      [
        "    case IR::Opcode::ShiftLeftLogical32: {\n        const IR::Value shift{ResolveTextureHandleValue(inst->Arg(1), block)};\n        if (!shift.IsImmediate()) {\n            return std::nullopt;\n        }\n        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};\n        if (lhs) {\n            if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)\n                return LiteralHandle(TransformTextureHandleWord(lhs->offset, ~0U, shift.U32()));\n            lhs->literal_bits = TransformTextureHandleWord(lhs->literal_bits, ~0U, shift.U32());\n            AppendTextureHandleShift(lhs->primary_mask, lhs->shift_left, shift.U32());\n            if (lhs->has_secondary) {\n                AppendTextureHandleShift(lhs->secondary_mask, lhs->secondary_shift_left, shift.U32());\n            }\n        }\n        return lhs;\n    }",
        "    case IR::Opcode::ShiftLeftLogical32:\n    case IR::Opcode::ShiftRightLogical32: {\n        const bool right = inst->GetOpcode() == IR::Opcode::ShiftRightLogical32;\n        const IR::Value shift{ResolveTextureHandleValue(inst->Arg(1), block)};\n        if (!shift.IsImmediate()) {\n            throw NotImplementedException(\"Variable bindless handle shift\");\n        }\n        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};\n        if (!lhs) throw NotImplementedException(\"Unresolved bindless handle shift operand\");\n        const u32 extra = shift.U32();\n        const auto shift_word = [&](u32 word) {\n            if (extra >= 32) return 0U;\n            return right ? word >> extra : word << extra;\n        };\n        if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)\n            return LiteralHandle(shift_word(lhs->offset));\n        lhs->literal_bits = shift_word(lhs->literal_bits);\n        AppendTextureHandleShift(lhs->primary_mask, lhs->shift_left, extra, right);\n        if (lhs->has_secondary) {\n            AppendTextureHandleShift(lhs->secondary_mask, lhs->secondary_shift_left, extra, right);\n        }\n        return lhs;\n    }"
      ]
    ]
  },
  "native_qmd_compute_environment.h": {
    "before": "fed0bfb7ef81cf5d1a0d59fc57c41e6df32d3a0d",
    "after": "77458ef1f7773ed0f64f5c59f5b49b085c3eaee2",
    "edits": [
      [
        "(separate && (desc.secondary_shift_left >= 32 ||",
        "(separate && (!Shader::ValidTextureHandleShift(desc.secondary_shift_left) ||"
      ],
      [
        "desc.size_shift >= 32 || desc.shift_left >= 32 ||",
        "desc.size_shift >= 32 || !Shader::ValidTextureHandleShift(desc.shift_left) ||"
      ],
      [
        "            if (wanted.primary_shift >= 32 ||\n                (wanted.has_secondary && wanted.secondary_shift >= 32))\n                return std::nullopt;\n            const u64 primary = u64{wanted.primary_word} << wanted.primary_shift;\n            const u64 secondary = wanted.has_secondary\n                ? u64{wanted.secondary_word} << wanted.secondary_shift : 0;",
        "            if (!Shader::ValidTextureHandleShift(wanted.primary_shift) ||\n                (wanted.has_secondary && !Shader::ValidTextureHandleShift(wanted.secondary_shift)))\n                return std::nullopt;\n            const u64 primary = Shader::TransformTextureHandleWordWide(\n                wanted.primary_word, ~0U, wanted.primary_shift);\n            const u64 secondary = wanted.has_secondary\n                ? Shader::TransformTextureHandleWordWide(wanted.secondary_word, ~0U, wanted.secondary_shift) : 0;"
      ],
      [
        "            if (handle.primary_shift >= 32 ||\n                (handle.has_secondary && handle.secondary_shift >= 32))\n                return false;\n            const u64 primary = u64{handle.primary_word} << handle.primary_shift;\n            const u64 secondary = handle.has_secondary\n                ? u64{handle.secondary_word} << handle.secondary_shift : 0;",
        "            if (!Shader::ValidTextureHandleShift(handle.primary_shift) ||\n                (handle.has_secondary && !Shader::ValidTextureHandleShift(handle.secondary_shift)))\n                return false;\n            const u64 primary = Shader::TransformTextureHandleWordWide(\n                handle.primary_word, ~0U, handle.primary_shift);\n            const u64 secondary = handle.has_secondary\n                ? Shader::TransformTextureHandleWordWide(handle.secondary_word, ~0U, handle.secondary_shift) : 0;"
      ]
    ]
  }
}

def restore_right_shift(name, source):
    # Signed/unsigned min/max can select an existing handle only when its
    # ordering is invariant for all represented CBUF words.
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == '6a64a0c587da3789928efa1a6a3f7452487bd4e7':
        for added in (
            "    case IR::Opcode::UMin32:\n    case IR::Opcode::UMax32:\n    case IR::Opcode::SMin32:\n    case IR::Opcode::SMax32: {\n        const auto lhs = TrackCached(inst->Arg(0), env, host_info, block);\n        const auto rhs = TrackCached(inst->Arg(1), env, host_info, block);\n        if (!lhs || !rhs)\n            throw NotImplementedException(\"Unresolved bindless handle min/max operand\");\n        if (SameHandleExpression(*lhs, *rhs)) return lhs;\n        const auto parts = [](const ConstBufferAddr& addr) {\n            if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n                return std::pair{addr.offset, 0U};\n            return std::pair{addr.literal_bits, VariableHandleBits(addr)};\n        };\n        const auto [lhs_fixed, lhs_variable] = parts(*lhs);\n        const auto [rhs_fixed, rhs_variable] = parts(*rhs);\n        const auto opcode = inst->GetOpcode();\n        const auto choose = ChooseOrderedHandle(\n            lhs_fixed, lhs_variable, rhs_fixed, rhs_variable,\n            opcode == IR::Opcode::UMin32 || opcode == IR::Opcode::SMin32,\n            opcode == IR::Opcode::SMin32 || opcode == IR::Opcode::SMax32);\n        if (choose) return *choose ? lhs : rhs;\n        // An overlapping range may choose a different operand at draw time.\n        // Never let generic provenance search publish just the first word.\n        throw NotImplementedException(\"Bindless handle min/max needs a general program\");\n    }\n",
            "// Exact reflected-handle ranges, ordered as unsigned or signed guest words.\nstd::optional<bool> ChooseOrderedHandle(u32 lhs_fixed, u32 lhs_variable, u32 rhs_fixed,\n                                       u32 rhs_variable, bool minimum, bool signed_order) {\n    const auto bounds = [signed_order](u32 fixed, u32 variable) {\n        variable &= ~fixed;\n        const u32 bias = signed_order ? 0x80000000U : 0U;\n        const u32 low = (fixed ^ bias) & ~variable;\n        return std::pair{low, low | variable};\n    };\n    const auto lhs = bounds(lhs_fixed, lhs_variable);\n    const auto rhs = bounds(rhs_fixed, rhs_variable);\n    if (minimum ? lhs.second <= rhs.first : lhs.first >= rhs.second) return true;\n    if (minimum ? rhs.second <= lhs.first : rhs.first >= lhs.second) return false;\n    return std::nullopt;\n}\n\n",
        ):
            assert source.count(added) == 1, ('ordered handle reverse drift', name)
            source = source.replace(added, '', 1)
        assert blob(source.encode()) == '97d7d325cf8d867ddfa60c6f824d7f9a93ae9846', ('ordered handle predecessor drift', name)
    # Final sampled-array cap deduplicates only exact reflected identities and
    # remaps their IR consumers. Reverse only the reviewed successor for the
    # older algebra witnesses, which retain their exact historical SHA.
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == '97d7d325cf8d867ddfa60c6f824d7f9a93ae9846':
        for newer, earlier in (
            ("    // Pick the largest uniform cap that fits the final deduplicated layout.\n    // Smaller arrays retain their full length; fixed resources and texel/storage arrays are untouched.", "    // Pick the largest uniform cap that fits. Smaller arrays retain their\n    // full length; fixed resources and texel/storage arrays are untouched."),
            ("    }\n\n    JoinedTextureDescriptors indices;\n    auto merged = CappedSampledDescriptors(descs, cap, &indices.textures);\n    if (merged.size() == descs.size()) return;\n    // The existing dual-vertex remapper also updates IsTextureScaled. Keep\n    // texel buffers and storage images on their original binding indices.\n    const auto identity = [](std::vector<u32>& map, size_t count) {\n        map.reserve(count);\n        for (size_t i = 0; i < count; ++i) map.push_back(static_cast<u32>(i));\n    };\n    identity(indices.texture_buffers, program.info.texture_buffer_descriptors.size());\n    identity(indices.image_buffers, program.info.image_buffer_descriptors.size());\n    identity(indices.images, program.info.image_descriptors.size());\n    RemapTextureDescriptors(program, indices);\n    descs = std::move(merged);\n}\n} // Anonymous namespace\n\nvoid LimitPipelineSampledTextureArrays", "    }\n}\n} // Anonymous namespace\n\nvoid LimitPipelineSampledTextureArrays"),
            ("    // Clamp all original bindings before remapping any descriptor indices.\n    // The rescaling pass and reflection must receive the same final layout.", "    // Keep descriptor identities stable: the rescaling pass and reflection\n    // use these indices. Only change the length and its actual IR consumers."),
            ("    const auto& textures = info.texture_descriptors;\n    if (std::ranges::any_of(textures, [cap](const auto& desc) { return desc.count > cap; })) {\n        const auto capped = CappedSampledDescriptors(textures, cap);\n        for (const auto& desc : capped) result.samplers += desc.count;\n    } else {\n        for (const auto& desc : textures) result.samplers += desc.count;\n    }", "    for (const auto& desc : info.texture_descriptors) {\n        result.samplers += (std::min)(desc.count, cap);\n    }"),
            ("// Keep the full reflection identity, including handle algebra and image type.\n// Two distinct arrays can become identical only after applying the host cap.\nTextureDescriptors CappedSampledDescriptors(const TextureDescriptors& input, u32 cap,\n                                           std::vector<u32>* remap = nullptr) {\n    TextureDescriptors result;\n    if (remap) {\n        remap->clear();\n        remap->reserve(input.size());\n    }\n    for (auto desc : input) {\n        desc.count = (std::min)(desc.count, cap);\n        const auto it = std::ranges::find(result, desc);\n        const u32 index = static_cast<u32>(std::distance(result.begin(), it));\n        if (it == result.end()) {\n            result.push_back(desc);\n        }\n        if (remap) {\n            remap->push_back(index);\n        }\n    }\n    return result;\n}\n\nSampledBudget MeasureSampledBudget(const IR::Program& program, u32 cap) {", "SampledBudget MeasureSampledBudget(const IR::Program& program, u32 cap) {"),
        ):
            assert source.count(newer) == 1, ('sampled cap reverse drift', name)
            source = source.replace(newer, earlier, 1)
        assert blob(source.encode()) == '16972afb686d00b8e585bcaae5afc601a6cc5a72', ('sampled cap predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == '16972afb686d00b8e585bcaae5afc601a6cc5a72':
        added = "    case IR::Opcode::BitwiseNot32:\n    case IR::Opcode::INeg32: {\n        const auto operand = TrackCached(inst->Arg(0), env, host_info, block);\n        if (!operand || operand->index != IMMEDIATE_HANDLE_CBUF_INDEX)\n            throw NotImplementedException(\"Variable bindless handle unary arithmetic\");\n        return LiteralHandle(inst->GetOpcode() == IR::Opcode::BitwiseNot32\n                                 ? ~operand->offset : 0U - operand->offset);\n    }\n"
        assert source.count(added) == 1, ('signed handle reverse drift', name)
        source = source.replace(added, '', 1)
        added = "        // Doubling an identical reflected word is exactly a logical shift\n        // in modulo-32-bit arithmetic, even when addition would carry.\n        if (SameHandleExpression(*lhs, *rhs)) return ShiftExactHandle(*lhs, 1, false);\n"
        assert source.count(added) == 1, ('signed handle reverse drift', name)
        source = source.replace(added, '', 1)
        added = "    case IR::Opcode::ShiftRightArithmetic32: {\n        const auto shift = ResolveTextureHandleValue(inst->Arg(1), block);\n        if (!shift.IsImmediate())\n            throw NotImplementedException(\"Variable bindless handle arithmetic shift\");\n        const auto operand = TrackCached(inst->Arg(0), env, host_info, block);\n        if (!operand) throw NotImplementedException(\"Unresolved bindless handle arithmetic shift\");\n        // Match constant propagation: counts >= 31 fill with the sign bit.\n        const u32 amount = (std::min)(shift.U32(), 31U);\n        if (amount == 0) return operand;\n        constexpr u32 sign_bit = 0x80000000U;\n        const u32 extension = ~0U << (32U - amount);\n        if (operand->index == IMMEDIATE_HANDLE_CBUF_INDEX) {\n            const u32 word = operand->offset;\n            return LiteralHandle((word >> amount) | ((word & sign_bit) ? extension : 0U));\n        }\n        // Replicating an unknown sign needs a general handle program.\n        // A forced-one or provably zero sign is representable as-is.\n        const bool negative = (operand->literal_bits & sign_bit) != 0;\n        if (!negative && (VariableHandleBits(*operand) & sign_bit))\n            throw NotImplementedException(\"Variable bindless handle arithmetic shift sign\");\n        auto result = ShiftExactHandle(*operand, amount, true);\n        if (!negative) return result;\n        if (result.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n            return LiteralHandle(result.offset | extension);\n        result.literal_bits |= extension;\n        return result;\n    }\n"
        assert source.count(added) == 1, ('signed handle reverse drift', name)
        source = source.replace(added, '', 1)
        assert blob(source.encode()) == '70bc7363aa64ad4f038f04cbde26f64a2605d09e', ('signed handle predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == '70bc7363aa64ad4f038f04cbde26f64a2605d09e':
        after = "        const auto lhs = offset_inst->Arg(0).Resolve();\n        const auto rhs = offset_inst->Arg(1).Resolve();\n        if (lhs.IsImmediate()) {\n            base_offset = lhs.U32();\n            dynamic_offset = IR::U32{rhs};\n        } else if (rhs.IsImmediate()) {\n            base_offset = rhs.U32();\n            dynamic_offset = IR::U32{lhs};\n        } else {\n            throw NotImplementedException(\"Bindless handle CBUF offset has no fixed base\");\n        }\n    } else if (offset_inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 &&\n               !DecodeScaledTextureIndex(dynamic_offset)) {\n        throw NotImplementedException(\"Unsupported bindless handle CBUF offset\");\n    }\n    // Do not reinterpret a known non-representable multiplier as the\n    // legacy eight-byte stride merely because it sits under a fixed base.\n    const auto* dynamic = dynamic_offset.TryInstRecursive();\n    if (dynamic && dynamic->GetOpcode() == IR::Opcode::IMul32 &&\n        !DecodeScaledTextureIndex(dynamic_offset))\n        throw NotImplementedException(\"Unsupported bindless handle CBUF multiplier\");\n    auto const size_shift = DynamicDescriptorSizeShift(dynamic_offset);"
        before = "        if (offset_inst->Arg(0).IsImmediate()) {\n            base_offset = offset_inst->Arg(0).U32();\n            dynamic_offset = IR::U32{offset_inst->Arg(1)};\n        } else if (offset_inst->Arg(1).IsImmediate()) {\n            base_offset = offset_inst->Arg(1).U32();\n            dynamic_offset = IR::U32{offset_inst->Arg(0)};\n        } else {\n            return std::nullopt;\n        }\n    } else if (offset_inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 &&\n               !DecodeScaledTextureIndex(dynamic_offset)) {\n        return std::nullopt;\n    }\n    auto const size_shift = DynamicDescriptorSizeShift(dynamic_offset);"
        assert source.count(after) == 1, ('handle load boundary reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    const IR::Inst* const offset_inst{offset.TryInstRecursive()};\n    if (!offset_inst) throw NotImplementedException(\"Invalid bindless handle CBUF offset\");\n    u32 base_offset{};"
        before = "    IR::Inst* const offset_inst{offset.InstRecursive()};\n    u32 base_offset{};"
        assert source.count(after) == 1, ('handle load boundary reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    const IR::Value index{inst->Arg(0).Resolve()};\n    const IR::Value offset{inst->Arg(1).Resolve()};\n    if (!index.IsImmediate()) {\n        // The bank selector may itself be a CBUF word; it is not the handle.\n        throw NotImplementedException(\"Variable bindless handle CBUF bank\");\n    }\n    // A guest CBUF number can never name an internal handle sentinel.\n    if (index.U32() >= Info::MAX_CBUFS)\n        throw NotImplementedException(\"Invalid bindless handle CBUF bank\");"
        before = "    const IR::Value index{inst->Arg(0)};\n    const IR::Value offset{inst->Arg(1)};\n    if (!index.IsImmediate()) {\n        // Reading a bindless texture from variable indices is valid\n        // but not supported here at the moment\n        return std::nullopt;\n    }\n    // A guest CBUF number can never name an internal handle sentinel.\n    if (index.U32() >= Info::MAX_CBUFS) return std::nullopt;"
        assert source.count(after) == 1, ('handle load boundary reverse drift', name)
        source = source.replace(after, before, 1)
        after = "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {\n    // As in the upstream handle tracker, a memory load's operands describe\n    // its address, not the value it returned. Encore has no general memory\n    // handle program yet: stop rather than let BFS publish an address word.\n    if (IsTextureInstruction(*inst))\n        throw NotImplementedException(\"Bindless handle from texture result\");\n    switch (inst->GetOpcode()) {\n    case IR::Opcode::GetCbufU8: case IR::Opcode::GetCbufS8:\n    case IR::Opcode::GetCbufU16: case IR::Opcode::GetCbufS16:\n    case IR::Opcode::GetCbufF32:\n    case IR::Opcode::LoadGlobalU8: case IR::Opcode::LoadGlobalS8:\n    case IR::Opcode::LoadGlobalU16: case IR::Opcode::LoadGlobalS16:\n    case IR::Opcode::LoadGlobal32: case IR::Opcode::LoadGlobal64:\n    case IR::Opcode::LoadGlobal128:\n    case IR::Opcode::LoadStorageU8: case IR::Opcode::LoadStorageS8:\n    case IR::Opcode::LoadStorageU16: case IR::Opcode::LoadStorageS16:\n    case IR::Opcode::LoadStorage32: case IR::Opcode::LoadStorage64:\n    case IR::Opcode::LoadStorage128: case IR::Opcode::LoadLocal:\n    case IR::Opcode::LoadSharedU8: case IR::Opcode::LoadSharedS8:\n    case IR::Opcode::LoadSharedU16: case IR::Opcode::LoadSharedS16:\n    case IR::Opcode::LoadSharedU32: case IR::Opcode::LoadSharedU64:\n    case IR::Opcode::LoadSharedU128:\n        throw NotImplementedException(\"Bindless handle from unsupported memory load\");\n    default:\n        return std::nullopt;"
        before = "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {\n    switch (inst->GetOpcode()) {\n    default:\n        return std::nullopt;"
        assert source.count(after) == 1, ('handle load boundary reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '1ab113a21a845f729979b639e5a0f9d619024e6d', ('handle load boundary predecessor drift', name)
    if name.split('/')[-1] == 'vk_graphics_pipeline_cost.cpp' and blob(source.encode()) == 'ae0c24719cffbc7b549bab50d64951c9d2326586':
        after = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
        before = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"
        assert source.count(after) == 1, ('paired storage binder reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '1945921f49327d68735fbed3a0a7c9d5008b40d2', ('paired storage binder predecessor drift', name)
    if name.split('/')[-1] == 'vk_compute_pipeline_cost.cpp' and blob(source.encode()) == '5d760da00e0b3f563b8354ef3c048c71a98d07fe':
        after = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
        before = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"
        assert source.count(after) == 1, ('paired storage binder reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '430e3724bc30e7f9b5f10f601a88bebbc148edfe', ('paired storage binder predecessor drift', name)
    if name.split('/')[-1] == 'vk_graphics_pipeline.cpp' and blob(source.encode()) == 'e11070b81f613e5241de13b0266508ba6bc499af':
        after = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
        before = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"
        assert source.count(after) == 1, ('paired storage binder reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'dc11abf1f86e61b0b61fd8d34ad6eb74c5e17394', ('paired storage binder predecessor drift', name)
    if name.split('/')[-1] == 'vk_compute_pipeline.cpp' and blob(source.encode()) == '55961fc82436e5901e9e532a19e0beef3ffd8832':
        after = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
        before = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"
        assert source.count(after) == 1, ('paired storage binder reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'ec47f47a1b11a2728dc0f6e02d439047e555fb5d', ('paired storage binder predecessor drift', name)
    if name.split('/')[-1] == 'gl_graphics_pipeline.cpp' and blob(source.encode()) == '6bf8477dc7bf8df6cc9b70d0e9851099dec92bcf':
        after = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
        before = "if constexpr (std::is_same_v<decltype(desc), const TextureDescriptor&> ||\n                          std::is_same_v<decltype(desc), const TextureBufferDescriptor&>) {"
        assert source.count(after) == 1, ('paired storage binder reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'ab53f992648d8a36c50c22edc6463b2bb448e7f3', ('paired storage binder predecessor drift', name)
    if name.split('/')[-1] == 'gl_compute_pipeline.cpp' and blob(source.encode()) == '39017ea9eed243b1ffe05147fdcd4fb868662b1a':
        after = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
        before = "if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||\n                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"
        assert source.count(after) == 1, ('paired storage binder reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '40fe91107a71e8cdeed119776b36ca70cfdfc567', ('paired storage binder predecessor drift', name)
    if name.split('/')[-1] == 'shader_info.h' and blob(source.encode()) == '1ae5b9cc3f30d4dd58059f5f90ec1fee3103ea26':
        after = "    u32 literal_bits{};\n    // Storage image handles may be assembled from two CBUF words, just\n    // like sampled handles. No sampler descriptor is allocated for them.\n    bool has_secondary{};\n    u32 secondary_cbuf_index{};\n    u32 secondary_cbuf_offset{};\n    u32 secondary_shift_left{};\n    bool secondary_is_dynamic{};\n    u32 secondary_mask{~0U};\n\n    auto operator<=>(const ImageDescriptor&) const = default;"
        before = "    u32 literal_bits{};\n\n    auto operator<=>(const ImageDescriptor&) const = default;"
        assert source.count(after) == 1, ('paired storage reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    u32 literal_bits{};\n    // Storage image handles may be assembled from two CBUF words, just\n    // like sampled handles. No sampler descriptor is allocated for them.\n    bool has_secondary{};\n    u32 secondary_cbuf_index{};\n    u32 secondary_cbuf_offset{};\n    u32 secondary_shift_left{};\n    bool secondary_is_dynamic{};\n    u32 secondary_mask{~0U};\n\n    auto operator<=>(const ImageBufferDescriptor&) const = default;"
        before = "    u32 literal_bits{};\n\n    auto operator<=>(const ImageBufferDescriptor&) const = default;"
        assert source.count(after) == 1, ('paired storage reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '3d242372be0172657c8aba19c087b7114d9fd24a', ('paired storage predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == '1ab113a21a845f729979b639e5a0f9d619024e6d':
        after = "                    .shift_left = cbuf.shift_left,\n                    .primary_mask = cbuf.primary_mask,\n                    .literal_bits = cbuf.literal_bits,\n                    .has_secondary = cbuf.has_secondary,\n                    .secondary_cbuf_index = cbuf.secondary_index,\n                    .secondary_cbuf_offset = cbuf.secondary_offset,\n                    .secondary_shift_left = cbuf.secondary_shift_left,\n                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,\n                    .secondary_mask = cbuf.secondary_mask,\n                });"
        before = "                    .shift_left = cbuf.shift_left,\n                    .primary_mask = cbuf.primary_mask,\n                    .literal_bits = cbuf.literal_bits,\n                });"
        assert source.count(after) == 2, ('paired storage reverse drift', name)
        source = source.replace(after, before, 2)
        after = "                   desc.literal_bits == existing.literal_bits &&\n                   desc.has_secondary == existing.has_secondary &&\n                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&\n                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&\n                   desc.secondary_shift_left == existing.secondary_shift_left &&\n                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&\n                   desc.secondary_mask == existing.secondary_mask &&\n                   desc.size_shift == existing.size_shift;"
        before = "                   desc.literal_bits == existing.literal_bits &&\n                   desc.size_shift == existing.size_shift;"
        assert source.count(after) == 2, ('paired storage reverse drift', name)
        source = source.replace(after, before, 2)
        after = "        case IR::Opcode::ImageWrite: {\n            const bool is_written"
        before = "        case IR::Opcode::ImageWrite: {\n            if (cbuf.has_secondary) {\n                throw NotImplementedException(\"Unexpected separate sampler\");\n            }\n            const bool is_written"
        assert source.count(after) == 1, ('paired storage reverse drift', name)
        source = source.replace(after, before, 1)
        after = "            addr = PruneDeadHandlePair(*track_addr);\n        } else if (attribute_source) {"
        before = "            addr = PruneDeadHandlePair(*track_addr);\n            if (addr.secondary_is_dynamic && IsStorageImageOpcode(IndexedInstruction(inst))) {\n                throw NotImplementedException(\"Paired dynamic storage image handle\");\n            }\n        } else if (attribute_source) {"
        assert source.count(after) == 1, ('paired storage reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'd3788fe0422893c8ff83e29a9a47d30452128688', ('paired storage predecessor drift', name)
    if name.split('/')[-1] == 'native_qmd_compute_environment.h' and blob(source.encode()) == '6830f13c9e8f29a52a6d71703413235707891c16':
        after = "                constexpr bool has_pair =\n                    std::is_same_v<Descriptor, Shader::TextureDescriptor> ||\n                    std::is_same_v<Descriptor, Shader::TextureBufferDescriptor> ||\n                    std::is_same_v<Descriptor, Shader::ImageDescriptor> ||\n                    std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>;"
        before = "                constexpr bool has_pair =\n                    std::is_same_v<Descriptor, Shader::TextureDescriptor> ||\n                    std::is_same_v<Descriptor, Shader::TextureBufferDescriptor>;"
        assert source.count(after) == 1, ('paired storage reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '77458ef1f7773ed0f64f5c59f5b49b085c3eaee2', ('paired storage predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == 'd3788fe0422893c8ff83e29a9a47d30452128688':
        after = "    } else if (offset_inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 &&\n               !DecodeScaledTextureIndex(dynamic_offset)) {\n        return std::nullopt;\n    }\n    auto const size_shift = DynamicDescriptorSizeShift(dynamic_offset);"
        before = "    } else if (offset_inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32) {\n        return std::nullopt;\n    }\n    auto const size_shift = DynamicDescriptorSizeShift(dynamic_offset);"
        assert source.count(after) == 1, ('scaled index reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    const auto a = DecodeScaledTextureIndex(lhs);\n    const auto b = DecodeScaledTextureIndex(rhs);\n    return a && b && a->shift == b->shift && a->index == b->index;"
        before = "    const auto* a = lhs.TryInstRecursive();\n    const auto* b = rhs.TryInstRecursive();\n    if (!a || !b || a->GetOpcode() != IR::Opcode::ShiftLeftLogical32 ||\n        b->GetOpcode() != IR::Opcode::ShiftLeftLogical32) {\n        return false;\n    }\n    const auto shift = a->Arg(1).Resolve();\n    const auto other_shift = b->Arg(1).Resolve();\n    return shift.IsImmediate() && other_shift.IsImmediate() &&\n           shift.U32() >= DESCRIPTOR_SIZE_SHIFT && shift.U32() < 31 &&\n           shift.U32() == other_shift.U32() &&\n           a->Arg(0).Resolve() == b->Arg(0).Resolve();"
        assert source.count(after) == 1, ('scaled index reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    const IR::Value index = offset->index;\n    const IR::Inst* const select = index.IsImmediate() ? nullptr : index.InstRecursive();"
        before = "    const IR::Value index = offset->Arg(0);\n    const IR::Inst* const select = index.IsImmediate() ? nullptr : index.InstRecursive();"
        assert source.count(after) == 1, ('scaled index reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    const auto offset = DecodeScaledTextureIndex(dynamic_offset);\n    if (!offset || offset->shift != size_shift) return ~0U;"
        before = "    const IR::Inst* const offset = dynamic_offset.InstRecursive();\n    if (!offset || offset->GetOpcode() != IR::Opcode::ShiftLeftLogical32 ||\n        !offset->Arg(1).IsImmediate() || offset->Arg(1).U32() != size_shift) {\n        return ~0U;\n    }"
        assert source.count(after) == 1, ('scaled index reverse drift', name)
        source = source.replace(after, before, 1)
        after = "struct ScaledTextureIndex {\n    IR::Value index;\n    u32 shift;\n};\n\n// Both SHL and multiplication by a power of two have the same guest\n// modulo-32-bit byte-address semantics. Keep the actual byte expression\n// for shader indexing, but use one proved stride and SSA index identity\n// for reflection, bounds and paired-table admission.\nstd::optional<ScaledTextureIndex> DecodeScaledTextureIndex(const IR::U32& offset) {\n    const auto* inst = offset.TryInstRecursive();\n    if (!inst || (inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 &&\n                  inst->GetOpcode() != IR::Opcode::IMul32)) return std::nullopt;\n    IR::Value index = inst->Arg(0).Resolve();\n    if (inst->GetOpcode() == IR::Opcode::ShiftLeftLogical32) {\n        const auto shift = inst->Arg(1).Resolve();\n        if (!shift.IsImmediate() || shift.U32() < DESCRIPTOR_SIZE_SHIFT || shift.U32() >= 31)\n            return std::nullopt;\n        return ScaledTextureIndex{index, shift.U32()};\n    }\n    if (inst->GetOpcode() != IR::Opcode::IMul32) return std::nullopt;\n    auto factor = inst->Arg(1).Resolve();\n    if (index.IsImmediate()) std::swap(index, factor);\n    if (!factor.IsImmediate() || !std::has_single_bit(factor.U32()))\n        return std::nullopt;\n    const u32 shift = static_cast<u32>(std::countr_zero(factor.U32()));\n    if (shift < DESCRIPTOR_SIZE_SHIFT || shift >= 31) return std::nullopt;\n    return ScaledTextureIndex{index, shift};\n}\n\nu32 DynamicDescriptorSizeShift(const IR::U32& dynamic_offset) {\n    const auto scaled = DecodeScaledTextureIndex(dynamic_offset);\n    return scaled ? scaled->shift : DESCRIPTOR_SIZE_SHIFT;\n}"
        before = "u32 DynamicDescriptorSizeShift(const IR::U32& dynamic_offset) {\n    const IR::Inst* const inst = dynamic_offset.InstRecursive();\n    if (!inst || inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32)\n        return DESCRIPTOR_SIZE_SHIFT;\n    const IR::Value shift = inst->Arg(1);\n    if (!shift.IsImmediate())\n        return DESCRIPTOR_SIZE_SHIFT;\n    const u32 size_shift = shift.U32();\n    return size_shift >= DESCRIPTOR_SIZE_SHIFT && size_shift < 31 ? size_shift : DESCRIPTOR_SIZE_SHIFT;\n}"
        assert source.count(after) == 1, ('scaled index reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '63babcc5ba19da8fea95200217b8ab06346b4fc9', ('scaled index predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == '63babcc5ba19da8fea95200217b8ab06346b4fc9':
        after = "        std::optional lhs{TrackCached(op1, env, host_info, block)};\n        if (!lhs) throw NotImplementedException(\"Unresolved bindless handle mask operand\");\n        if (lhs) {"
        before = "        std::optional lhs{TrackCached(op1, env, host_info, block)};\n        if (lhs) {"
        assert source.count(after) == 1, ('intersection/phi reverse drift', name)
        source = source.replace(after, before, 1)
        after = "        if (!op2.IsImmediate() && !op1.IsImmediate()) {\n            // Prefer a descriptor expression valid for every CBUF value.\n            // If that is not representable, retain the established\n            // bank-1 specialized mask path and its environment read.\n            const auto lhs = TrackCached(op1, env, host_info, block);\n            const auto rhs = TrackCached(op2, env, host_info, block);\n            if (lhs && rhs) {\n                if (auto exact = IntersectHandleExpressions(*lhs, *rhs)) return exact;\n            }\n            if (const auto mask = TryGetConstant(op1, env)) {\n                op1 = op2;\n                op2 = IR::Value{*mask};\n            } else if (const auto mask = TryGetConstant(op2, env)) {\n                op2 = IR::Value{*mask};\n            } else {\n                throw NotImplementedException(\"Distinct variable bindless handle AND terms\");\n            }\n        }"
        before = "        if (!op2.IsImmediate() && !op1.IsImmediate()) {\n            do {\n                auto try_index = TryGetConstant(op1, env);\n                if (try_index) {\n                    op1 = op2;\n                    op2 = IR::Value{*try_index};\n                    break;\n                }\n                auto try_index_2 = TryGetConstant(op2, env);\n                if (try_index_2) {\n                    op2 = IR::Value{*try_index_2};\n                    break;\n                }\n                return std::nullopt;\n            } while (false);\n        }"
        assert source.count(after) == 1, ('intersection/phi reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    case IR::Opcode::Phi: {\n        // ResolveConditionalPhi already handles a proved control-flow arm.\n        // For an unresolved join, undefined incoming values impose no\n        // constraint; every defined arm must reflect the same expression.\n        std::optional<ConstBufferAddr> chosen;\n        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {\n            const auto incoming = ResolveTextureHandleValue(inst->Arg(arg), block);\n            const auto* source = incoming.TryInstRecursive();\n            if (source && source->GetOpcode() == IR::Opcode::UndefU32) continue;\n            const auto value = TrackCached(incoming, env, host_info, block);\n            if (!value || (chosen && !SameHandleExpression(*chosen, *value)))\n                throw NotImplementedException(\"Distinct bindless handle phi arms\");\n            chosen = value;\n        }\n        if (!chosen) throw NotImplementedException(\"Undefined bindless handle phi\");\n        return chosen;\n    }\n    case IR::Opcode::SelectU32: {\n        // The resolver already folds literal conditions and identical SSA"
        before = "    case IR::Opcode::SelectU32: {\n        // The resolver already folds literal conditions and identical SSA"
        assert source.count(after) == 1, ('intersection/phi reverse drift', name)
        source = source.replace(after, before, 1)
        after = "// Decompose an OR-pair into its actual variable words. A fixed secondary\n// must not inherit the primary's dynamic index when used alone.\nConstBufferAddr SingleHandleTerm(ConstBufferAddr addr, bool secondary) {\n    addr.literal_bits = 0;\n    if (secondary) {\n        addr.index = addr.secondary_index;\n        addr.offset = addr.secondary_offset;\n        addr.shift_left = addr.secondary_shift_left;\n        addr.primary_mask = addr.secondary_mask;\n        if (!addr.secondary_is_dynamic) {\n            addr.dynamic_offset = {};\n            addr.count = 1;\n        }\n    }\n    addr.has_secondary = false;\n    addr.secondary_is_dynamic = false;\n    addr.secondary_index = 0;\n    addr.secondary_offset = 0;\n    addr.secondary_shift_left = 0;\n    addr.secondary_mask = ~0U;\n    return addr;\n}\n\n// Distribute AND over both reflected OR expressions. At an overlapping\n// variable position only an identical source bit can be represented as\n// one masked word (x & x == x). Distinct variable bits need a program.\n// Keep literal intersections and the variable/constant cross-terms too.\nstd::optional<ConstBufferAddr> IntersectHandleExpressions(ConstBufferAddr lhs,\n                                                          ConstBufferAddr rhs) {\n    if (lhs.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n        return MaskExactHandle(rhs, lhs.offset);\n    if (rhs.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n        return MaskExactHandle(lhs, rhs.offset);\n    if (SameHandleExpression(lhs, rhs)) return lhs;\n    RemoveForcedHandleBits(lhs);\n    RemoveForcedHandleBits(rhs);\n    std::array<ConstBufferAddr, 2> left{SingleHandleTerm(lhs, false), SingleHandleTerm(lhs, true)};\n    std::array<ConstBufferAddr, 2> right{SingleHandleTerm(rhs, false), SingleHandleTerm(rhs, true)};\n    // Prove all variable intersections before combining any terms. The\n    // legacy specialized CBUF mask may still handle an unproved pair.\n    for (u32 a = 0; a < (lhs.has_secondary ? 2U : 1U); ++a) {\n        for (u32 b = 0; b < (rhs.has_secondary ? 2U : 1U); ++b) {\n            if (!(VariableHandleBits(left[a]) & VariableHandleBits(right[b]))) continue;\n            if (!SameHandlePrimarySource(left[a], right[b]) || left[a].count != right[b].count)\n                return std::nullopt;\n        }\n    }\n    auto result = CombineHandleOr(MaskExactHandle(lhs, rhs.literal_bits),\n                                  MaskExactHandle(rhs, lhs.literal_bits));\n    for (u32 a = 0; a < (lhs.has_secondary ? 2U : 1U); ++a) {\n        for (u32 b = 0; b < (rhs.has_secondary ? 2U : 1U); ++b) {\n            const u32 overlap = VariableHandleBits(left[a]) & VariableHandleBits(right[b]);\n            if (overlap)\n                result = CombineHandleOr(result, MaskExactHandle(left[a], overlap));\n        }\n    }\n    return result;\n}\n\nconstexpr u32 HandleFieldMask(u32 width) {"
        before = "constexpr u32 HandleFieldMask(u32 width) {"
        assert source.count(after) == 1, ('intersection/phi reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'a1f56edcb9443efd1e81c74a4f592ce2c2205ccf', ('intersection/phi predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == 'a1f56edcb9443efd1e81c74a4f592ce2c2205ccf':
        after = "            addr = PruneDeadHandlePair(*track_addr);\n            if (addr.secondary_is_dynamic && IsStorageImageOpcode(IndexedInstruction(inst))) {"
        before = "            addr = *track_addr;\n            if (addr.secondary_is_dynamic && IsStorageImageOpcode(IndexedInstruction(inst))) {"
        assert source.count(after) == 1, ('arithmetic reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    case IR::Opcode::IAdd32:\n    case IR::Opcode::ISub32:\n    case IR::Opcode::IMul32: {\n        auto lhs = TrackCached(inst->Arg(0), env, host_info, block);\n        auto rhs = TrackCached(inst->Arg(1), env, host_info, block);\n        if (!lhs || !rhs)\n            throw NotImplementedException(\"Unresolved bindless handle arithmetic operand\");\n        const auto opcode = inst->GetOpcode();\n        const auto literal = [](const ConstBufferAddr& addr) {\n            return addr.index == IMMEDIATE_HANDLE_CBUF_INDEX;\n        };\n        if (literal(*lhs) && literal(*rhs)) {\n            const u32 a = lhs->offset, b = rhs->offset;\n            return LiteralHandle(opcode == IR::Opcode::IAdd32 ? a + b :\n                                 opcode == IR::Opcode::ISub32 ? a - b : a * b);\n        }\n        if (opcode == IR::Opcode::ISub32) {\n            if (literal(*rhs) && rhs->offset == 0) return lhs;\n            if (SameHandleExpression(*lhs, *rhs)) return LiteralHandle(0);\n            throw NotImplementedException(\"Bindless handle subtraction needs a general program\");\n        }\n        if (opcode == IR::Opcode::IMul32) {\n            if (literal(*lhs)) std::swap(lhs, rhs);\n            if (literal(*rhs)) {\n                if (rhs->offset == 0) return LiteralHandle(0);\n                if (std::has_single_bit(rhs->offset))\n                    return ShiftExactHandle(*lhs, static_cast<u32>(std::countr_zero(rhs->offset)),\n                                            false);\n            }\n            throw NotImplementedException(\"Bindless handle multiplication needs a general program\");\n        }\n        // Addition is exactly OR only if the possible one-bits cannot\n        // overlap. This is a proof over all source words, not today's CBUF.\n        const auto possible = [&](const ConstBufferAddr& addr) {\n            return literal(addr) ? addr.offset : VariableHandleBits(addr) | addr.literal_bits;\n        };\n        if (possible(*lhs) & possible(*rhs))\n            throw NotImplementedException(\"Bindless handle addition can carry\");\n        return CombineHandleOr(lhs, rhs);\n    }\n    case IR::Opcode::BitFieldUExtract:\n    case IR::Opcode::BitFieldSExtract: {"
        before = "    case IR::Opcode::BitFieldUExtract:\n    case IR::Opcode::BitFieldSExtract: {"
        assert source.count(after) == 1, ('arithmetic reverse drift', name)
        source = source.replace(after, before, 1)
        after = "    if (VariableHandleBits(addr) == 0)\n        return LiteralHandle(addr.literal_bits);\n    return PruneDeadHandlePair(addr);"
        before = "    if (VariableHandleBits(addr) == 0)\n        return LiteralHandle(addr.literal_bits);\n    return addr;"
        assert source.count(after) == 2, ('arithmetic reverse drift', name)
        source = source.replace(after, before, 2)
        after = "    lhs = PruneDeadHandlePair(*lhs);\n    rhs = PruneDeadHandlePair(*rhs);\n    // A literal OR is not a second CBUF or a sampler read. Preserve\n    // the constant bits even when the other operand is a full pair."
        before = "    // A literal OR is not a second CBUF or a sampler read. Preserve\n    // the constant bits even when the other operand is a full pair."
        assert source.count(after) == 1, ('arithmetic reverse drift', name)
        source = source.replace(after, before, 1)
        after = "// If a masked/shifted pair no longer contributes one of its words, it\n// must not require that word's CBUF or a separate sampler binding.\n// Keep the original index/stride only when the surviving term uses it.\nConstBufferAddr PruneDeadHandlePair(ConstBufferAddr addr) {\n    if (!addr.has_secondary) return addr;\n    const u32 primary = TransformTextureHandleWord(~0U, addr.primary_mask, addr.shift_left)\n                      & ~addr.literal_bits;\n    const u32 secondary = TransformTextureHandleWord(~0U, addr.secondary_mask,\n                                                     addr.secondary_shift_left)\n                        & ~addr.literal_bits;\n    if (primary && secondary) return addr;\n    if (!primary && !secondary) return LiteralHandle(addr.literal_bits);\n    if (!primary) {\n        addr.index = addr.secondary_index;\n        addr.offset = addr.secondary_offset;\n        addr.shift_left = addr.secondary_shift_left;\n        addr.primary_mask = addr.secondary_mask;\n        if (!addr.secondary_is_dynamic) {\n            addr.dynamic_offset = {};\n            addr.count = 1;\n        }\n    }\n    addr.has_secondary = false;\n    addr.secondary_is_dynamic = false;\n    addr.secondary_index = 0;\n    addr.secondary_offset = 0;\n    addr.secondary_shift_left = 0;\n    addr.secondary_mask = ~0U;\n    return addr;\n}\n\n// Repeated reads of the same word with the same shift can share one"
        before = "// Repeated reads of the same word with the same shift can share one"
        assert source.count(after) == 1, ('arithmetic reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'd43d39bc270e8976c65d4828ae3b353a0ae1016a', ('arithmetic predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == 'd43d39bc270e8976c65d4828ae3b353a0ae1016a':
        after = "// Keep the same descriptor algebra for OR, XOR's disjoint terms and\n// constant-position bit-field insertion. Callers must resolve both inputs.\nstd::optional<ConstBufferAddr> CombineHandleOr(std::optional<ConstBufferAddr> lhs,\n                                               std::optional<ConstBufferAddr> rhs) {\n    if (!lhs || !rhs)\n        throw NotImplementedException(\"Unresolved bindless handle binary operand\");\n    // A literal OR is not a second CBUF or a sampler read. Preserve\n    // the constant bits even when the other operand is a full pair.\n    if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {\n        if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)\n            return LiteralHandle(lhs->offset | rhs->offset);\n        rhs->literal_bits |= lhs->offset;\n        return rhs;\n    }\n    if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {\n        lhs->literal_bits |= rhs->offset;\n        return lhs;\n    }\n    if (auto merged = MergeRepeatedHandleWords(*lhs, *rhs)) return merged;\n    if (lhs->has_secondary || rhs->has_secondary) {\n        // The legacy descriptor has exactly two source words. A BFS\n        // fallback would silently keep only part of this expression.\n        throw NotImplementedException(\"More than two distinct bindless handle terms\");\n    }\n    // Count may already be clamped to one. The IR offset, not count,\n    // determines whether a source is dynamic.\n    const bool lhs_dynamic = !lhs->dynamic_offset.IsEmpty();\n    const bool rhs_dynamic = !rhs->dynamic_offset.IsEmpty();\n    const bool both_dynamic = lhs_dynamic && rhs_dynamic;\n    if (both_dynamic && !SameDynamicTextureIndex(lhs->dynamic_offset, rhs->dynamic_offset)) {\n        // BFS must not discard one of two independently indexed words.\n        throw NotImplementedException(\"Independent dynamic texture handle tables\");\n    }\n    // Commutative OR of two shared-index tables must have a stable\n    // descriptor identity even if the guest swaps its operands.\n    if ((!lhs_dynamic && rhs_dynamic) ||\n        (both_dynamic && std::tie(lhs->index, lhs->offset, lhs->shift_left, lhs->primary_mask) >\n                             std::tie(rhs->index, rhs->offset, rhs->shift_left, rhs->primary_mask)) ||\n        (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&\n         (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))) {\n        std::swap(lhs, rhs);\n    }\n    return ConstBufferAddr{\n        .index = lhs->index,\n        .offset = lhs->offset,\n        .shift_left = lhs->shift_left,\n        .secondary_index = rhs->index,\n        .secondary_offset = rhs->offset,\n        .secondary_shift_left = rhs->shift_left,\n        .dynamic_offset = lhs->dynamic_offset,\n        .count = both_dynamic ? (std::min)(lhs->count, rhs->count) : lhs->count,\n        .has_secondary = true,\n        .secondary_is_dynamic = both_dynamic,\n        .primary_mask = lhs->primary_mask,\n        .secondary_mask = rhs->primary_mask,\n        .literal_bits = lhs->literal_bits | rhs->literal_bits,\n    };\n}\n\nConstBufferAddr MaskExactHandle(ConstBufferAddr addr, u32 mask) {\n    if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n        return LiteralHandle(addr.offset & mask);\n    addr.literal_bits &= mask;\n    AppendTextureHandleMask(addr.primary_mask, addr.shift_left, mask);\n    if (addr.has_secondary)\n        AppendTextureHandleMask(addr.secondary_mask, addr.secondary_shift_left, mask);\n    if (VariableHandleBits(addr) == 0)\n        return LiteralHandle(addr.literal_bits);\n    return addr;\n}\n\nConstBufferAddr ShiftExactHandle(ConstBufferAddr addr, u32 amount, bool right) {\n    if (amount >= 32) return LiteralHandle(0);\n    const auto shift = [&](u32 word) { return right ? word >> amount : word << amount; };\n    if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n        return LiteralHandle(shift(addr.offset));\n    addr.literal_bits = shift(addr.literal_bits);\n    AppendTextureHandleShift(addr.primary_mask, addr.shift_left, amount, right);\n    if (addr.has_secondary)\n        AppendTextureHandleShift(addr.secondary_mask, addr.secondary_shift_left, amount, right);\n    if (VariableHandleBits(addr) == 0)\n        return LiteralHandle(addr.literal_bits);\n    return addr;\n}\n\nconstexpr u32 HandleFieldMask(u32 width) {\n    return width >= 32 ? ~0U : (1U << width) - 1U;\n}\n\nstd::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {\n"
        before = "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {\n"
        assert source.count(after) == 1, ('bitfield reverse drift', name)
        source = source.replace(after, before, 1)
        after = "        return CombineHandleOr(lhs, rhs);\n    }\n    case IR::Opcode::BitFieldUExtract:\n    case IR::Opcode::BitFieldSExtract: {\n        const auto offset = ResolveTextureHandleValue(inst->Arg(1), block);\n        const auto count = ResolveTextureHandleValue(inst->Arg(2), block);\n        if (!offset.IsImmediate() || !count.IsImmediate())\n            throw NotImplementedException(\"Variable bindless handle extraction field\");\n        const bool sign = inst->GetOpcode() == IR::Opcode::BitFieldSExtract;\n        if (count.U32() == 0 || (!sign && offset.U32() >= 32))\n            return LiteralHandle(0);\n        // Match constant propagation and the bounded guest BFE lowering.\n        const u32 first = (std::min)(offset.U32(), 31U);\n        const u32 width = (std::min)(count.U32(), 32U - first);\n        auto base = TrackCached(inst->Arg(0), env, host_info, block);\n        if (!base) throw NotImplementedException(\"Unresolved bindless handle extraction\");\n        auto field = MaskExactHandle(ShiftExactHandle(*base, first, true), HandleFieldMask(width));\n        if (!sign || width == 32) return field;\n        const u32 sign_bit = 1U << (width - 1);\n        const u32 extension = ~HandleFieldMask(width);\n        if (field.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n            return LiteralHandle(field.offset | ((field.offset & sign_bit) ? extension : 0U));\n        // A replicated variable sign would need a more general descriptor\n        // program. Constant signs can be represented exactly by this ABI.\n        if (field.literal_bits & sign_bit) {\n            field.literal_bits |= extension;\n        } else if (VariableHandleBits(field) & sign_bit) {\n            throw NotImplementedException(\"Variable bindless handle sign extension\");\n        }\n        return field;\n    }\n    case IR::Opcode::BitFieldInsert: {\n        const auto offset = ResolveTextureHandleValue(inst->Arg(2), block);\n        const auto count = ResolveTextureHandleValue(inst->Arg(3), block);\n        if (!offset.IsImmediate() || !count.IsImmediate())\n            throw NotImplementedException(\"Variable bindless handle insertion field\");\n        const u32 first = offset.U32();\n        const u32 bits = count.U32();\n        const auto track_operand = [&](size_t arg) {\n            auto result = TrackCached(inst->Arg(arg), env, host_info, block);\n            if (!result) throw NotImplementedException(\"Unresolved bindless handle insertion\");\n            return *result;\n        };\n        if (bits == 0 || first >= 32) return track_operand(0);\n        const u32 width = (std::min)(bits, 32U - first);\n        if (width == 32) return track_operand(1);\n        const u32 mask = HandleFieldMask(width) << first;\n        const auto base = MaskExactHandle(track_operand(0), ~mask);\n        const auto insert = MaskExactHandle(ShiftExactHandle(track_operand(1), first, false), mask);\n        return CombineHandleOr(base, insert);\n    }\n    case IR::Opcode::ShiftLeftLogical32:"
        before = "        // A literal OR is not a second CBUF or a sampler read. Preserve\n        // the constant bits even when the other operand is a full pair.\n        if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {\n            if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)\n                return LiteralHandle(lhs->offset | rhs->offset);\n            rhs->literal_bits |= lhs->offset;\n            return rhs;\n        }\n        if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {\n            lhs->literal_bits |= rhs->offset;\n            return lhs;\n        }\n        if (auto merged = MergeRepeatedHandleWords(*lhs, *rhs)) return merged;\n        if (lhs->has_secondary || rhs->has_secondary) {\n            // The legacy descriptor has exactly two source words. A BFS\n            // fallback would silently keep only part of this expression.\n            throw NotImplementedException(\"More than two distinct bindless handle terms\");\n        }\n        // Count may already be clamped to one. The IR offset, not count,\n        // determines whether a source is dynamic.\n        const bool lhs_dynamic = !lhs->dynamic_offset.IsEmpty();\n        const bool rhs_dynamic = !rhs->dynamic_offset.IsEmpty();\n        const bool both_dynamic = lhs_dynamic && rhs_dynamic;\n        if (both_dynamic && !SameDynamicTextureIndex(lhs->dynamic_offset, rhs->dynamic_offset)) {\n            // BFS must not discard one of two independently indexed words.\n            throw NotImplementedException(\"Independent dynamic texture handle tables\");\n        }\n        // Commutative OR of two shared-index tables must have a stable\n        // descriptor identity even if the guest swaps its operands.\n        if ((!lhs_dynamic && rhs_dynamic) ||\n            (both_dynamic && std::tie(lhs->index, lhs->offset, lhs->shift_left, lhs->primary_mask) >\n                                 std::tie(rhs->index, rhs->offset, rhs->shift_left, rhs->primary_mask)) ||\n            (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&\n             (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))) {\n            std::swap(lhs, rhs);\n        }\n        return ConstBufferAddr{\n            .index = lhs->index,\n            .offset = lhs->offset,\n            .shift_left = lhs->shift_left,\n            .secondary_index = rhs->index,\n            .secondary_offset = rhs->offset,\n            .secondary_shift_left = rhs->shift_left,\n            .dynamic_offset = lhs->dynamic_offset,\n            .count = both_dynamic ? (std::min)(lhs->count, rhs->count) : lhs->count,\n            .has_secondary = true,\n            .secondary_is_dynamic = both_dynamic,\n            .primary_mask = lhs->primary_mask,\n            .secondary_mask = rhs->primary_mask,\n            .literal_bits = lhs->literal_bits | rhs->literal_bits,\n        };\n    }\n    case IR::Opcode::ShiftLeftLogical32:"
        assert source.count(after) == 1, ('bitfield reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'd849102e6f68d22f541bb3a0714d518557202003', ('bitfield predecessor drift', name)
    if name.split('/')[-1] == 'texture_pass.cpp' and blob(source.encode()) == 'd849102e6f68d22f541bb3a0714d518557202003':
        before = "    case IR::Opcode::BitwiseOr32: {\n        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};\n        std::optional rhs{TrackCached(inst->Arg(1), env, host_info, block)};\n        if (!lhs || !rhs) {\n            return std::nullopt;\n        }\n        // A literal OR is not a second CBUF or a sampler read. Preserve\n        // the constant bits even when the other operand is a full pair."
        after = "    case IR::Opcode::SelectU32: {\n        // The resolver already folds literal conditions and identical SSA\n        // arms. A different SSA read can still describe the exact same\n        // handle. Otherwise a generic BFS must not pick just one arm.\n        auto lhs = TrackCached(inst->Arg(1), env, host_info, block);\n        auto rhs = TrackCached(inst->Arg(2), env, host_info, block);\n        if (!lhs || !rhs || !SameHandleExpression(*lhs, *rhs))\n            throw NotImplementedException(\"Distinct bindless handle select arms\");\n        return lhs;\n    }\n    case IR::Opcode::BitwiseXor32:\n    case IR::Opcode::BitwiseOr32: {\n        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};\n        std::optional rhs{TrackCached(inst->Arg(1), env, host_info, block)};\n        if (!lhs || !rhs) {\n            throw NotImplementedException(\"Unresolved bindless handle binary operand\");\n        }\n        if (inst->GetOpcode() == IR::Opcode::BitwiseXor32) {\n            if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) std::swap(lhs, rhs);\n            if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {\n                if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)\n                    return LiteralHandle(lhs->offset ^ rhs->offset);\n                RemoveForcedHandleBits(*lhs);\n                if (VariableHandleBits(*lhs) & rhs->offset)\n                    throw NotImplementedException(\"Bindless handle XOR inverts variable bits\");\n                lhs->literal_bits ^= rhs->offset;\n                return lhs;\n            }\n            RemoveForcedHandleBits(*lhs);\n            RemoveForcedHandleBits(*rhs);\n            const u32 lhs_bits = VariableHandleBits(*lhs);\n            const u32 rhs_bits = VariableHandleBits(*rhs);\n            if ((lhs_bits & rhs->literal_bits) || (rhs_bits & lhs->literal_bits))\n                throw NotImplementedException(\"Bindless handle XOR inverts variable bits\");\n            const u32 literal = lhs->literal_bits ^ rhs->literal_bits;\n            if (!lhs->has_secondary && !rhs->has_secondary &&\n                SameHandlePrimarySource(*lhs, *rhs) && lhs->count == rhs->count) {\n                lhs->primary_mask ^= rhs->primary_mask;\n                lhs->literal_bits = literal;\n                return lhs;\n            }\n            if (lhs_bits & rhs_bits)\n                throw NotImplementedException(\"Overlapping variable bindless handle XOR terms\");\n            // Disjoint variable bits can be combined by OR; constants\n            // still need XOR, not OR, including equal forced-one bits.\n            lhs->literal_bits = literal;\n            rhs->literal_bits = 0;\n        }\n        // A literal OR is not a second CBUF or a sampler read. Preserve\n        // the constant bits even when the other operand is a full pair."
        assert source.count(after) == 1, ('xor/select reverse drift', name)
        source = source.replace(after, before, 1)
        before = "            same_offset(lhs.secondary_is_dynamic ? lhs.dynamic_offset : IR::U32{}, dynamic_offset)) {"
        after = "            SameHandleDynamicOffset(lhs.secondary_is_dynamic ? lhs.dynamic_offset : IR::U32{}, dynamic_offset)) {"
        assert source.count(after) == 1, ('xor/select reverse drift', name)
        source = source.replace(after, before, 1)
        before = "            same_offset(lhs.dynamic_offset, dynamic_offset)) {"
        after = "            SameHandleDynamicOffset(lhs.dynamic_offset, dynamic_offset)) {"
        assert source.count(after) == 1, ('xor/select reverse drift', name)
        source = source.replace(after, before, 1)
        before = "// Repeated reads of the same word with the same shift can share one\n// reflected term: (word & a) | (word & b) == word & (a | b).\n// Keep the original table/stride and merge only identical source words.\nstd::optional<ConstBufferAddr> MergeRepeatedHandleWords(ConstBufferAddr lhs, ConstBufferAddr rhs) {\n    if (!lhs.has_secondary && rhs.has_secondary) std::swap(lhs, rhs);\n    const auto same_offset = [](const IR::U32& a, const IR::U32& b) {\n        if (a.IsEmpty() || b.IsEmpty()) return a.IsEmpty() && b.IsEmpty();\n        return a.Resolve() == b.Resolve() || SameDynamicTextureIndex(a, b);\n    };"
        after = "bool SameHandleDynamicOffset(const IR::U32& a, const IR::U32& b) {\n    if (a.IsEmpty() || b.IsEmpty()) return a.IsEmpty() && b.IsEmpty();\n    return a.Resolve() == b.Resolve() || SameDynamicTextureIndex(a, b);\n}\n\nbool SameHandlePrimarySource(const ConstBufferAddr& a, const ConstBufferAddr& b) {\n    return a.index == b.index && a.offset == b.offset && a.shift_left == b.shift_left &&\n           SameHandleDynamicOffset(a.dynamic_offset, b.dynamic_offset);\n}\n\nbool SameHandleExpression(const ConstBufferAddr& a, const ConstBufferAddr& b) {\n    return SameHandlePrimarySource(a, b) && a.count == b.count &&\n           a.primary_mask == b.primary_mask && a.literal_bits == b.literal_bits &&\n           a.has_secondary == b.has_secondary &&\n           (!a.has_secondary ||\n            (a.secondary_index == b.secondary_index && a.secondary_offset == b.secondary_offset &&\n             a.secondary_shift_left == b.secondary_shift_left && a.secondary_mask == b.secondary_mask &&\n             a.secondary_is_dynamic == b.secondary_is_dynamic));\n}\n\n// Remove the variable contribution of positions already forced to one.\n// XOR can then be reduced exactly when it does not invert a variable bit.\nvoid RemoveForcedHandleBits(ConstBufferAddr& addr) {\n    AppendTextureHandleMask(addr.primary_mask, addr.shift_left, ~addr.literal_bits);\n    if (addr.has_secondary) {\n        AppendTextureHandleMask(addr.secondary_mask, addr.secondary_shift_left, ~addr.literal_bits);\n    }\n}\n\nu32 VariableHandleBits(const ConstBufferAddr& addr) {\n    const u32 primary = TransformTextureHandleWord(~0U, addr.primary_mask, addr.shift_left);\n    const u32 secondary = addr.has_secondary\n        ? TransformTextureHandleWord(~0U, addr.secondary_mask, addr.secondary_shift_left) : 0U;\n    return primary | secondary;\n}\n\n// Repeated reads of the same word with the same shift can share one\n// reflected term: (word & a) | (word & b) == word & (a | b).\n// Keep the original table/stride and merge only identical source words.\nstd::optional<ConstBufferAddr> MergeRepeatedHandleWords(ConstBufferAddr lhs, ConstBufferAddr rhs) {\n    if (!lhs.has_secondary && rhs.has_secondary) std::swap(lhs, rhs);"
        assert source.count(after) == 1, ('xor/select reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '8920417e08f8df92270545107d3782d356211646', ('xor/select predecessor drift', name)
    record = _RIGHT_SHIFT_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record['after']:
        return source
    for before, after in record['edits']:
        assert source.count(after) == 1, ('right shift reverse drift', name)
        source = source.replace(after, before, 1)
    assert blob(source.encode()) == record['before'], ('right shift predecessor drift', name)
    return source

def restore_track_depth(name, source):
    name = name.split('/')[-1]
    # FC27 Dec12 neutral-loop Phi reasoning is a reviewed ADDITION after
    # the frozen dynamic-handle receipts. Invert only the exact current
    # source blob on the historical audit copy, never the active renderer.
    # This recovers the full previous blob before replaying older receipts.
    if name == 'texture_pass.cpp' and blob(source.encode()) == '7c81c867921e61848252dc1b44ace012a9e0e8d5':
        helper_start = source.index('// A loop Phi can preserve a texture handle through SSA aliases')
        helper_end = source.index('std::optional<ConstBufferAddr> TryGetConstBuffer(', helper_start)
        helper = source[helper_start:helper_end]
        assert helper.count('bool IsUnchangedPhiBackedge(') == 1
        assert 'case IR::Opcode::ISub32:' in helper
        assert 'case IR::Opcode::ShiftRightLogical32:' in helper
        assert 'case IR::Opcode::ShiftRightArithmetic32:' in helper
        source = source[:helper_start] + source[helper_end:]
        phi_guard = (
            '            // A direct/identity loop backedge cannot change the SSA value.\n'
            '            // Skip only that proven invariant; every other incoming arm is\n'
            '            // tracked and compared before publishing a descriptor.\n'
            '            if (IsUnchangedPhiBackedge(inst->Arg(arg), inst)) continue;\n'
        )
        assert source.count(phi_guard) == 1, 'FC27 reviewed Phi guard drift'
        source = source.replace(phi_guard, '', 1)
        assert blob(source.encode()) == 'fdc7dff37143507eb71814e61168f0cc5b580f36', (
            'FC27 pre-neutral-phi source receipt drift', blob(source.encode()))
    # Dec 7 storage-budget successor is older than the frozen track-depth
    # receipt. Replay its independently sealed inverse, then the existing
    # right-shift and recursive-tracking predecessors, all on the audit copy.
    if name == 'texture_pass.cpp' and blob(source.encode()) == 'fdc7dff37143507eb71814e61168f0cc5b580f36':
        source = restore_stage_storage_budget(name, source)
        assert blob(source.encode()) == '6a64a0c587da3789928efa1a6a3f7452487bd4e7', (
            'FC27 stage storage budget predecessor drift', blob(source.encode()))
    source = restore_right_shift(name, source)
    if name == 'texture_pass.cpp' and blob(source.encode()) == 'cf7a61e510839a648006d462dd278af7ff27fddb':
        before = "        if (lhs->has_secondary || rhs->has_secondary) {\n            return std::nullopt;\n        }\n        // Count may already be clamped to one."
        after = "        if (auto merged = MergeRepeatedHandleWords(*lhs, *rhs)) return merged;\n        if (lhs->has_secondary || rhs->has_secondary) {\n            // The legacy descriptor has exactly two source words. A BFS\n            // fallback would silently keep only part of this expression.\n            throw NotImplementedException(\"More than two distinct bindless handle terms\");\n        }\n        // Count may already be clamped to one."
        assert source.count(after) == 1, ('repeated handle reverse drift', name)
        source = source.replace(after, before, 1)
        before = "std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {\n    switch (inst->GetOpcode()) {"
        after = "// Repeated reads of the same word with the same shift can share one\n// reflected term: (word & a) | (word & b) == word & (a | b).\n// Keep the original table/stride and merge only identical source words.\nstd::optional<ConstBufferAddr> MergeRepeatedHandleWords(ConstBufferAddr lhs, ConstBufferAddr rhs) {\n    if (!lhs.has_secondary && rhs.has_secondary) std::swap(lhs, rhs);\n    const auto same_offset = [](const IR::U32& a, const IR::U32& b) {\n        if (a.IsEmpty() || b.IsEmpty()) return a.IsEmpty() && b.IsEmpty();\n        return a.Resolve() == b.Resolve() || SameDynamicTextureIndex(a, b);\n    };\n    const auto merge = [&](u32 index, u32 offset, u32 shift, u32 mask,\n                           const IR::U32& dynamic_offset, u32 count) {\n        if (lhs.index == index && lhs.offset == offset && lhs.shift_left == shift &&\n            same_offset(lhs.dynamic_offset, dynamic_offset)) {\n            lhs.primary_mask |= mask;\n            if (!dynamic_offset.IsEmpty()) lhs.count = (std::min)(lhs.count, count);\n            return true;\n        }\n        if (lhs.has_secondary && lhs.secondary_index == index &&\n            lhs.secondary_offset == offset && lhs.secondary_shift_left == shift &&\n            same_offset(lhs.secondary_is_dynamic ? lhs.dynamic_offset : IR::U32{}, dynamic_offset)) {\n            lhs.secondary_mask |= mask;\n            if (!dynamic_offset.IsEmpty()) lhs.count = (std::min)(lhs.count, count);\n            return true;\n        }\n        return false;\n    };\n    if (!merge(rhs.index, rhs.offset, rhs.shift_left, rhs.primary_mask,\n               rhs.dynamic_offset, rhs.count)) return std::nullopt;\n    if (rhs.has_secondary &&\n        !merge(rhs.secondary_index, rhs.secondary_offset, rhs.secondary_shift_left,\n               rhs.secondary_mask, rhs.secondary_is_dynamic ? rhs.dynamic_offset : IR::U32{},\n               rhs.count)) return std::nullopt;\n    lhs.literal_bits |= rhs.literal_bits;\n    return lhs;\n}\n\nstd::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {\n    switch (inst->GetOpcode()) {"
        assert source.count(after) == 1, ('repeated handle reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == 'b0af6cfa72f1ed7cf775d509193381cd95001f0d', ('repeated handle predecessor drift', name)
    record = _TRACK_DEPTH_RECEIPTS.get(name)
    if record is None:
        return source
    digest = blob(source.encode())
    predecessors = [table.get(name) for table in (
        _LITERAL_BITS_RECEIPTS, _AFFINE_HANDLE_RECEIPTS, _IMMEDIATE_HANDLE_RECEIPTS,
        _DYNAMIC_PAIR_RECEIPTS, _PACKED_R16_RECEIPTS)]
    if digest == record['before_blob'] or any(p and digest == p['before_blob'] for p in predecessors):
        return source
    assert digest == record['after_blob'], ('tracking owner drift', name, digest)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('tracking reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('tracking predecessor drift', name)
    return source

def restore_fragment_attachment_successor(name, source):
    if name.split('/')[-1] != 'vk_graphics_pipeline_cost.cpp' or blob(source.encode()) != 'f44c2c08fe03d8922bbbc18da9a754666411b7fb':
        return source
    edits = (
        ("DescriptorLayoutBuilder MakeBuilder(const Device& device, std::span<const Shader::Info> infos,\n                                    u32 color_attachments) {", "DescriptorLayoutBuilder MakeBuilder(const Device& device, std::span<const Shader::Info> infos) {"),
        ("builder.Add(infos[index], StageFlag(infos[index], stages.at(index)), color_attachments);", "builder.Add(infos[index], StageFlag(infos[index], stages.at(index)));"),
        ("DescriptorLayoutBuilder builder{MakeBuilder(\n        device, stage_infos, MakeRenderPassKey(key.state, device).ColorAttachmentCount())};", "DescriptorLayoutBuilder builder{MakeBuilder(device, stage_infos)};"),
        ("                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||\n                          std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {", "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"),
    )
    original = source
    for after, before in edits:
        assert source.count(after) == 1, 'fragment attachment successor drift'
        source = source.replace(after, before, 1)
    assert blob(source.encode()) == '1945921f49327d68735fbed3a0a7c9d5008b40d2', 'fragment attachment predecessor drift'
    forward = source
    for after, before in reversed(edits):
        assert forward.count(before) == 1, 'fragment attachment forward drift'
        forward = forward.replace(before, after, 1)
    assert forward == original
    return source

# Exact owner-span admission successor; reverse only historical audit copies.
_OWNER_SPAN_ADMISSION_RECEIPTS = {
  "vk_graphics_pipeline.cpp": [
    "89996fc74906a82bd45d008ba408f794247177b0",
    "3ae467086c3b9edb3b7cd4be0dcb585a63c72adf",
    [
      [
        "    if (!buffer_cache.UpdateGraphicsBuffers(is_indexed)) {\n        return false;\n    }",
        "    buffer_cache.UpdateGraphicsBuffers(is_indexed);"
      ]
    ]
  ],
  "vk_graphics_pipeline_cost.cpp": [
    "f44c2c08fe03d8922bbbc18da9a754666411b7fb",
    "46feafcd8634ad575d97fd4438e3016bf6f48f8b",
    [
      [
        "        if (!buffer_cache.UpdateGraphicsBuffers(is_indexed)) {\n            return false;\n        }",
        "        buffer_cache.UpdateGraphicsBuffers(is_indexed);"
      ]
    ]
  ],
  "vk_compute_pipeline.cpp": [
    "cd784dae0b2f5623b39d7ed9f3a56e309d1f17bb",
    "ae71556cb463478ce2d0da8aabf3b704a65055f6",
    [
      [
        "    if (!buffer_cache.UpdateComputeBuffers()) {\n        return false;\n    }",
        "    buffer_cache.UpdateComputeBuffers();"
      ]
    ]
  ],
  "vk_compute_pipeline_cost.cpp": [
    "5d760da00e0b3f563b8354ef3c048c71a98d07fe",
    "c3f8b8653d4348454650a1e04c6b54a1cd64465f",
    [
      [
        "    if (!buffer_cache.UpdateComputeBuffers()) {\n        return false;\n    }",
        "    buffer_cache.UpdateComputeBuffers();"
      ]
    ]
  ],
  "gl_graphics_pipeline.cpp": [
    "6bf8477dc7bf8df6cc9b70d0e9851099dec92bcf",
    "579edebc98f787acdf6a5824ec4b5be90862a01c",
    [
      [
        "    if (!buffer_cache.UpdateGraphicsBuffers(is_indexed)) {\n        return false;\n    }",
        "    buffer_cache.UpdateGraphicsBuffers(is_indexed);"
      ]
    ]
  ],
  "gl_compute_pipeline.cpp": [
    "f932ce61e21d05998fb67de8831e72db5ed574cb",
    "a73ce66b8a5ede6d98ffc410bc3ceef235b9f2dd",
    [
      [
        "    if (!buffer_cache.UpdateComputeBuffers()) {\n        return false;\n    }",
        "    buffer_cache.UpdateComputeBuffers();"
      ],
      [
        "bool ComputePipeline::Configure() {",
        "void ComputePipeline::Configure() {"
      ],
      [
        "    }\n    return true;\n}\n\nvoid ComputePipeline::WaitForBuild()",
        "    }\n}\n\nvoid ComputePipeline::WaitForBuild()"
      ]
    ]
  ],
  "gl_compute_pipeline.h": [
    "c26b4fa5e2c326a8b535c8df2d50d6275c8fe2f7",
    "33ec052a5185d5b5db8a1a772ff9ccad5febc81c",
    [
      [
        "    [[nodiscard]] bool Configure();",
        "    void Configure();"
      ]
    ]
  ],
  "gl_rasterizer.cpp": [
    "763c73800690b5f221b343072166d1b58b1c2247",
    "6b2a21bd3de27d7f70171443101e269ba9681a47",
    [
      [
        "    if (!pipeline->Configure()) {\n        return;\n    }",
        "    pipeline->Configure();"
      ]
    ]
  ],
  "gl_rasterizer_dev.cpp": [
    "f1936ead53f6368767d5bfe3899e8f3280025ea0",
    "484ca908808e90a30e28412dcceb03178b134ce2",
    [
      [
        "    if (!pipeline->Configure()) {\n        return;\n    }",
        "    pipeline->Configure();"
      ]
    ]
  ]
}

def restore_owner_span_admission(name, source):
    receipt = _OWNER_SPAN_ADMISSION_RECEIPTS.get(name.split('/')[-1])
    if receipt is None:
        return source
    previous, current, edits = receipt
    if blob(source.encode()) != current:
        return source
    original = source
    for newer, older in edits:
        assert source.count(newer) == 1, (name, 'owner admission reverse drift')
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == previous, (name, 'owner admission predecessor drift')
    forward = source
    for newer, older in reversed(edits):
        assert forward.count(older) == 1, (name, 'owner admission forward drift')
        forward = forward.replace(older, newer, 1)
    assert forward == original
    return source

_MULTIRANGE_ADMISSION_RECEIPTS = {
    "vk_graphics_pipeline.cpp": [
        "3ae467086c3b9edb3b7cd4be0dcb585a63c72adf",
        "b8e7e23adfa5c13b1a4024bf5afbca5b98442881",
        3
    ],
    "vk_graphics_pipeline_cost.cpp": [
        "46feafcd8634ad575d97fd4438e3016bf6f48f8b",
        "20a2338791b343b1c3f105d81a142f51b4078c84",
        3
    ],
    "vk_compute_pipeline.cpp": [
        "ae71556cb463478ce2d0da8aabf3b704a65055f6",
        "6c67fa58a57b9d506b3c9cd1dc88dce75c6e2fab",
        1
    ],
    "vk_compute_pipeline_cost.cpp": [
        "9ec4059a344ab176fddf757b740c78af00014736",
        "e51dd189c6eaa93c722d5d0c7836ce7734893323",
        1
    ]
}

def restore_multirange_admission(name, source):
    import re
    receipt = _MULTIRANGE_ADMISSION_RECEIPTS.get(name.split('/')[-1])
    if receipt is None:
        return source
    previous, current, expected_count = receipt
    if blob(source.encode()) != current:
        return source
    source, count = re.subn(r'^[ \t]*if \(buffer_cache\.HasBufferAdmissionFailure\(\)\) return(?: false)?;\n', '', source, flags=re.M)
    assert count == expected_count, (name, 'multi-range admission receipt count')
    assert blob(source.encode()) == previous, (name, 'multi-range admission predecessor drift')
    return source

_EARLY_COMPUTE_ADMISSION_RECEIPTS = {
    "vulkan_rasterizer.cpp": [
        "1adc4acddd633b4415da1a7bc96af94842809c8d",
        "53606e55c25ab36b5dc1775667d7b43cc3bbb965"
    ],
    "vk_rasterizer.cpp": [
        "dc709f8662c1de74a4fef1e1d24671ae71255f7a",
        "95d6d67c0c84aa657e339a200a7178914073c9bd"
    ]
}


# Exact inverse of a4665194; retain the historical audited hashes.
_INDEXED_QUAD_RECEIPTS = {
  "vk_compute_pass.cpp": {
    "before_blob": "a8317e50fbd9cef567aae101936e2a8a323196bf",
    "after_blob": "2c21c98fc0722640350101100ae1652a492862b2",
    "hunks": [
      {
        "start": 334,
        "before": [
          "QuadIndexedPass::~QuadIndexedPass() = default;",
          "",
          "std::pair<VkBuffer, VkDeviceSize> QuadIndexedPass::Assemble(",
          "    Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices, u32 base_vertex,",
          "    VkBuffer src_buffer, VkDeviceSize src_offset, bool is_strip) {",
          "    const u32 index_shift = [index_format] {",
          "        switch (index_format) {",
          "        case Tegra::Engines::Maxwell3D::Regs::IndexFormat::UnsignedByte:",
          "            return 0;",
          "        case Tegra::Engines::Maxwell3D::Regs::IndexFormat::UnsignedShort:",
          "            return 1;",
          "        case Tegra::Engines::Maxwell3D::Regs::IndexFormat::UnsignedInt:",
          "            return 2;",
          "        }",
          "        ASSERT(false);",
          "        return 2;",
          "    }();",
          "    const u32 input_size = num_vertices << index_shift;",
          "    const u32 num_tri_vertices = (is_strip ? (num_vertices - 2) / 2 : num_vertices / 4) * 6;",
          "",
          "    const std::size_t staging_size = num_tri_vertices * sizeof(u32);",
          "    const auto staging = staging_buffer_pool.Request(staging_size, MemoryUsage::DeviceLocal);",
          "",
          "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "    compute_pass_descriptor_queue.AddBuffer(src_buffer, src_offset, input_size);",
          "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, staging_size);",
          "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          "",
          "    scheduler.RequestOutsideRenderPassOperationContext();",
          "    scheduler.Record([this, descriptor_data, num_tri_vertices, base_vertex, index_shift,",
          "                      is_strip](vk::CommandBuffer cmdbuf) {",
          "        static constexpr u32 DISPATCH_SIZE = 1024;",
          "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
          "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
          "            .pNext = nullptr,",
          "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
          "            .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,",
          "        };",
          "        const std::array<u32, 3> push_constants{base_vertex, index_shift, is_strip ? 1u : 0u};",
          "        const VkDescriptorSet set = descriptor_allocator.Commit();",
          "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_constants),",
          "                             &push_constants);",
          "        cmdbuf.Dispatch(Common::DivCeil(num_tri_vertices, DISPATCH_SIZE), 1, 1);",
          "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
          "    });"
        ],
        "after": [
          "QuadIndexedPass::~QuadIndexedPass() = default;",
          "",
          "std::pair<VkBuffer, VkDeviceSize> QuadIndexedPass::Assemble(",
          "    const QuadIndexConversionPlan& plan, VkBuffer src_buffer, bool is_strip) {",
          "    const auto staging = staging_buffer_pool.Request(plan.output_size, MemoryUsage::DeviceLocal);",
          "",
          "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "    compute_pass_descriptor_queue.AddBuffer(src_buffer, plan.input_offset, plan.input_size);",
          "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, plan.output_size);",
          "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          "",
          "    scheduler.RequestOutsideRenderPassOperationContext();",
          "    scheduler.Record([this, descriptor_data, plan, is_strip](vk::CommandBuffer cmdbuf) {",
          "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
          "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
          "            .pNext = nullptr,",
          "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
          "            .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,",
          "        };",
          "        const std::array<u32, 3> push_constants{plan.input_bias, plan.index_shift, is_strip ? 1u : 0u};",
          "        const VkDescriptorSet set = descriptor_allocator.Commit();",
          "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_constants),",
          "                             &push_constants);",
          "        cmdbuf.Dispatch(plan.groups, 1, 1);",
          "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
          "    });"
        ]
      }
    ]
  },
  "vk_compute_pass.h": {
    "before_blob": "e028b495bb7a134d2684ac6ccaae8fea32455030",
    "after_blob": "c546e92977103a3a218099bce2b8c1469fb08924",
    "hunks": [
      {
        "start": 101,
        "before": [
          "    ComputePassDescriptorQueue& compute_pass_descriptor_queue;",
          "};",
          "",
          "class QuadIndexedPass final : public ComputePass {",
          "public:",
          "    explicit QuadIndexedPass(const Device& device_, Scheduler& scheduler_,"
        ],
        "after": [
          "    ComputePassDescriptorQueue& compute_pass_descriptor_queue;",
          "};",
          "",
          "struct QuadIndexConversionPlan {",
          "    VkDeviceSize input_offset{};",
          "    VkDeviceSize input_size{};",
          "    VkDeviceSize output_size{};",
          "    u32 input_bias{};",
          "    u32 index_shift{};",
          "    u32 groups{};",
          "};",
          "",
          "[[nodiscard]] inline u64 QuadTriangleIndexCount(u32 count, bool strip) {",
          "    if (count < 4) return 0;",
          "    return (strip ? (u64{count} - 2) / 2 : u64{count} / 4) * 6;",
          "}",
          "",
          "// SSBOs read packed u32 words. Align the descriptor down, move firstIndex",
          "// into the input element bias, and cover the last complete packed word.",
          "[[nodiscard]] inline std::optional<QuadIndexConversionPlan> PlanQuadIndexConversion(",
          "    Tegra::Engines::Maxwell3D::Regs::IndexFormat format, VkDeviceSize offset, u32 size,",
          "    u32 first, u32 count, bool strip, VkDeviceSize alignment, VkDeviceSize max_range,",
          "    u32 max_groups) {",
          "    using Format = Tegra::Engines::Maxwell3D::Regs::IndexFormat;",
          "    u32 shift;",
          "    switch (format) {",
          "    case Format::UnsignedByte: shift = 0; break;",
          "    case Format::UnsignedShort: shift = 1; break;",
          "    case Format::UnsignedInt: shift = 2; break;",
          "    default: return std::nullopt;",
          "    }",
          "    const u64 element = u64{1} << shift;",
          "    const u64 first_bytes = u64{first} * element;",
          "    const u64 triangles = QuadTriangleIndexCount(count, strip);",
          "    if (!alignment || !triangles || offset % element != 0 ||",
          "        first_bytes > size || u64{count} * element > size - first_bytes ||",
          "        offset > ~u64{0} - first_bytes) return std::nullopt;",
          "    // Vulkan storage alignment is a power of two; uint[] also needs 4 bytes.",
          "    const u64 aligned = alignment < 4 ? 4 : alignment;",
          "    const u64 start = offset + first_bytes;",
          "    const u64 bias = start % aligned;",
          "    const u64 used = u64{count} * element;",
          "    if (bias > max_range || used > max_range - bias ||",
          "        bias > ~u64{0} - used - 3) return std::nullopt;",
          "    const u64 input_size = (bias + used + 3) & ~u64{3};",
          "    const u64 output_size = triangles * sizeof(u32);",
          "    const u64 groups = (triangles / 6 + 1023) / 1024;",
          "    if (input_size > max_range || input_size > ~u32{0} ||",
          "        output_size > max_range || output_size > ~u32{0} || groups > max_groups ||",
          "        start - bias > ~u64{0} - input_size) return std::nullopt;",
          "    return QuadIndexConversionPlan{start - bias, input_size, output_size,",
          "                                   static_cast<u32>(bias / element), shift,",
          "                                   static_cast<u32>(groups)};",
          "}",
          "",
          "class QuadIndexedPass final : public ComputePass {",
          "public:",
          "    explicit QuadIndexedPass(const Device& device_, Scheduler& scheduler_,"
        ]
      },
      {
        "start": 162,
        "before": [
          "    ~QuadIndexedPass();",
          "",
          "    std::pair<VkBuffer, VkDeviceSize> Assemble(",
          "        Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices,",
          "        u32 base_vertex, VkBuffer src_buffer, VkDeviceSize src_offset, bool is_strip);",
          "",
          "private:",
          "    Scheduler& scheduler;"
        ],
        "after": [
          "    ~QuadIndexedPass();",
          "",
          "    std::pair<VkBuffer, VkDeviceSize> Assemble(",
          "        const QuadIndexConversionPlan& plan, VkBuffer src_buffer, bool is_strip);",
          "",
          "private:",
          "    Scheduler& scheduler;"
        ]
      }
    ]
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "7e6b95d8cd80c51cdbcaa8bec5ea8f30ee329c92",
    "after_blob": "f7f3767e61135cf427f848f6090d5e6539648b06",
    "hunks": [
      {
        "start": 340,
        "before": [
          "QuadIndexedPass::~QuadIndexedPass() = default;",
          "",
          "std::pair<VkBuffer, VkDeviceSize> QuadIndexedPass::Assemble(",
          "    Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices, u32 base_vertex,",
          "    VkBuffer src_buffer, VkDeviceSize src_offset, bool is_strip) {",
          "    const u32 index_shift = [index_format] {",
          "        switch (index_format) {",
          "        case Tegra::Engines::Maxwell3D::Regs::IndexFormat::UnsignedByte:",
          "            return 0;",
          "        case Tegra::Engines::Maxwell3D::Regs::IndexFormat::UnsignedShort:",
          "            return 1;",
          "        case Tegra::Engines::Maxwell3D::Regs::IndexFormat::UnsignedInt:",
          "            return 2;",
          "        }",
          "        ASSERT(false);",
          "        return 2;",
          "    }();",
          "    const u32 input_size = num_vertices << index_shift;",
          "    const u32 num_tri_vertices = (is_strip ? (num_vertices - 2) / 2 : num_vertices / 4) * 6;",
          "",
          "    const std::size_t staging_size = num_tri_vertices * sizeof(u32);",
          "    const auto staging = staging_buffer_pool.Request(staging_size, MemoryUsage::DeviceLocal);",
          "",
          "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "    compute_pass_descriptor_queue.AddBuffer(src_buffer, src_offset, input_size);",
          "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, staging_size);",
          "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          "",
          "    scheduler.RequestOutsideRenderPassOperationContext();",
          "    scheduler.Record([this, descriptor_data, num_tri_vertices, base_vertex, index_shift,",
          "                      is_strip](vk::CommandBuffer cmdbuf) {",
          "        static constexpr u32 DISPATCH_SIZE = 1024;",
          "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
          "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
          "            .pNext = nullptr,",
          "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
          "            .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,",
          "        };",
          "        const std::array<u32, 3> push_constants{base_vertex, index_shift, is_strip ? 1u : 0u};",
          "        const VkDescriptorSet set = descriptor_allocator.Commit();",
          "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_constants),",
          "                             &push_constants);",
          "        cmdbuf.Dispatch(Common::DivCeil(num_tri_vertices, DISPATCH_SIZE), 1, 1);",
          "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
          "    });"
        ],
        "after": [
          "QuadIndexedPass::~QuadIndexedPass() = default;",
          "",
          "std::pair<VkBuffer, VkDeviceSize> QuadIndexedPass::Assemble(",
          "    const QuadIndexConversionPlan& plan, VkBuffer src_buffer, bool is_strip) {",
          "    const auto staging = staging_buffer_pool.Request(plan.output_size, MemoryUsage::DeviceLocal);",
          "",
          "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "    compute_pass_descriptor_queue.AddBuffer(src_buffer, plan.input_offset, plan.input_size);",
          "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, plan.output_size);",
          "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          "",
          "    scheduler.RequestOutsideRenderPassOperationContext();",
          "    scheduler.Record([this, descriptor_data, plan, is_strip](vk::CommandBuffer cmdbuf) {",
          "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
          "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
          "            .pNext = nullptr,",
          "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
          "            .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,",
          "        };",
          "        const std::array<u32, 3> push_constants{plan.input_bias, plan.index_shift, is_strip ? 1u : 0u};",
          "        const VkDescriptorSet set = descriptor_allocator.Commit();",
          "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_constants),",
          "                             &push_constants);",
          "        cmdbuf.Dispatch(plan.groups, 1, 1);",
          "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
          "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
          "    });"
        ]
      }
    ]
  },
  "vk_rasterizer.cpp": {
    "before_blob": "4f54aba72ab4bfa1f6d1345626d0eedd879f477c",
    "after_blob": "dc709f8662c1de74a4fef1e1d24671ae71255f7a",
    "hunks": [
      {
        "start": 159,
        "before": [
          "        .first_index = is_indexed ? draw_state.index_buffer.first : 0,",
          "        .is_indexed = is_indexed,",
          "    };",
          "    // 6 triangle vertices per quad, base vertex is part of the index",
          "    // See BindQuadIndexBuffer for more details",
          "    if (draw_state.topology == Maxwell::PrimitiveTopology::Quads) {",
          "        params.num_vertices = (params.num_vertices / 4) * 6;",
          "        params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    } else if (draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {",
          "        params.num_vertices = (params.num_vertices - 2) / 2 * 6;",
          "        params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    }",
          "    return params;"
        ],
        "after": [
          "        .first_index = is_indexed ? draw_state.index_buffer.first : 0,",
          "        .is_indexed = is_indexed,",
          "    };",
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
          "        if (!is_indexed) params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    }",
          "    return params;"
        ]
      },
      {
        "start": 310,
        "before": [
          "}",
          "",
          "void RasterizerVulkan::DrawIndirect() {",
          "    const auto& params = maxwell3d->draw_manager.indirect_state;",
          "    buffer_cache.SetDrawIndirect(&params);",
          "    PrepareDraw(params.is_indexed, std::nullopt, [this, &params](GraphicsPipeline* pipeline) {"
        ],
        "after": [
          "}",
          "",
          "void RasterizerVulkan::DrawIndirect() {",
          "    // Indirect quads need per-command topology expansion, not a direct LUT.",
          "    // Never submit an unconverted guest command against a triangle pipeline.",
          "    const auto topology = maxwell3d->draw_manager.draw_state.topology;",
          "    if (topology == Maxwell::PrimitiveTopology::Quads ||",
          "        topology == Maxwell::PrimitiveTopology::QuadStrip) {",
          "        return;",
          "    }",
          "    const auto& params = maxwell3d->draw_manager.indirect_state;",
          "    buffer_cache.SetDrawIndirect(&params);",
          "    PrepareDraw(params.is_indexed, std::nullopt, [this, &params](GraphicsPipeline* pipeline) {"
        ]
      }
    ]
  },
  "vk_rasterizer_deferred.cpp": {
    "before_blob": "ec2c5342c13aa00374f85c14b58b4778b338a76c",
    "after_blob": "5575a4e6a5211ee52c7e623c9c09240e42f3b854",
    "hunks": [
      {
        "start": 228,
        "before": [
          "        .first_index = is_indexed ? draw_state.index_buffer.first : 0,",
          "        .is_indexed = is_indexed,",
          "    };",
          "    // 6 triangle vertices per quad, base vertex is part of the index",
          "    // See BindQuadIndexBuffer for more details",
          "    if (draw_state.topology == Maxwell::PrimitiveTopology::Quads) {",
          "        params.num_vertices = (params.num_vertices / 4) * 6;",
          "        params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    } else if (draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {",
          "        params.num_vertices = params.num_vertices >= 2 ? (params.num_vertices - 2) / 2 * 6 : 0;",
          "        params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    }",
          "    return params;"
        ],
        "after": [
          "        .first_index = is_indexed ? draw_state.index_buffer.first : 0,",
          "        .is_indexed = is_indexed,",
          "    };",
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
          "        if (!is_indexed) params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    }",
          "    return params;"
        ]
      },
      {
        "start": 536,
        "before": [
          "}",
          "",
          "void RasterizerVulkan::DrawIndirect() {",
          "    const auto& params = maxwell3d->draw_manager.indirect_state;",
          "    buffer_cache.SetDrawIndirect(&params);",
          "    PrepareDraw(params.is_indexed, [this, &params] {"
        ],
        "after": [
          "}",
          "",
          "void RasterizerVulkan::DrawIndirect() {",
          "    // Indirect quads need per-command topology expansion, not a direct LUT.",
          "    // Never submit an unconverted guest command against a triangle pipeline.",
          "    const auto topology = maxwell3d->draw_manager.draw_state.topology;",
          "    if (topology == Maxwell::PrimitiveTopology::Quads ||",
          "        topology == Maxwell::PrimitiveTopology::QuadStrip) {",
          "        return;",
          "    }",
          "    const auto& params = maxwell3d->draw_manager.indirect_state;",
          "    buffer_cache.SetDrawIndirect(&params);",
          "    PrepareDraw(params.is_indexed, [this, &params] {"
        ]
      }
    ]
  },
  "vulkan_rasterizer.cpp": {
    "before_blob": "0273b7c4299ccb257b5734ac0deaf1ca8f0caaea",
    "after_blob": "1adc4acddd633b4415da1a7bc96af94842809c8d",
    "hunks": [
      {
        "start": 228,
        "before": [
          "        .first_index = is_indexed ? draw_state.index_buffer.first : 0,",
          "        .is_indexed = is_indexed,",
          "    };",
          "    // 6 triangle vertices per quad, base vertex is part of the index",
          "    // See BindQuadIndexBuffer for more details",
          "    if (draw_state.topology == Maxwell::PrimitiveTopology::Quads) {",
          "        params.num_vertices = (params.num_vertices / 4) * 6;",
          "        params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    } else if (draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {",
          "        params.num_vertices = params.num_vertices >= 2 ? (params.num_vertices - 2) / 2 * 6 : 0;",
          "        params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    }",
          "    return params;"
        ],
        "after": [
          "        .first_index = is_indexed ? draw_state.index_buffer.first : 0,",
          "        .is_indexed = is_indexed,",
          "    };",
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
          "        if (!is_indexed) params.base_vertex = 0;",
          "        params.is_indexed = true;",
          "    }",
          "    return params;"
        ]
      },
      {
        "start": 919,
        "before": [
          "}",
          "",
          "void RasterizerVulkan::DrawIndirect() {",
          "    const auto& params = maxwell3d->draw_manager.indirect_state;",
          "    buffer_cache.SetDrawIndirect(&params);",
          "    PrepareDraw(params.is_indexed, std::nullopt, [this, &params] {"
        ],
        "after": [
          "}",
          "",
          "void RasterizerVulkan::DrawIndirect() {",
          "    // Indirect quads need per-command topology expansion, not a direct LUT.",
          "    // Never submit an unconverted guest command against a triangle pipeline.",
          "    const auto topology = maxwell3d->draw_manager.draw_state.topology;",
          "    if (topology == Maxwell::PrimitiveTopology::Quads ||",
          "        topology == Maxwell::PrimitiveTopology::QuadStrip) {",
          "        return;",
          "    }",
          "    const auto& params = maxwell3d->draw_manager.indirect_state;",
          "    buffer_cache.SetDrawIndirect(&params);",
          "    PrepareDraw(params.is_indexed, std::nullopt, [this, &params] {"
        ]
      }
    ]
  }
}


def restore_indexed_quad_receipt(name, source):
    record = _INDEXED_QUAD_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    lines = source.split("\n")
    for hunk in reversed(record["hunks"]):
        start = hunk["start"]
        before, after = hunk["before"], hunk["after"]
        assert lines[start:start+len(after)] == after, name
        lines[start:start+len(after)] = before
    previous = "\n".join(lines)
    assert blob(previous.encode()) == record["before_blob"], name
    return previous


def restore_early_compute_admission(name, source):
    record = _EARLY_COMPUTE_ADMISSION_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record[1]:
        return source
    early = "    // Reject invalid direct (including gathered) dimensions before configuring\n    // descriptors or marking guest storage as GPU-written.\n    if (!indirect_address) {\n        const std::array<u32, 3> max_dim{device.GetMaxComputeWorkGroupCount()};\n        if (dim[0] > max_dim[0] || dim[1] > max_dim[1] || dim[2] > max_dim[2]) {\n            return;\n        }\n    }\n"
    late = "    const std::array<u32, 3> max_dim{device.GetMaxComputeWorkGroupCount()};\n    if (dim[0] > max_dim[0] || dim[1] > max_dim[1] || dim[2] > max_dim[2]) {\n        return;\n    }\n"
    assert source.count(early) == 1, name
    anchor = "        });\n        return;\n    }\n    scheduler.RequestOutsideRenderPassOperationContext();"
    begin = source.index("void RasterizerVulkan::DispatchCompute() {")
    end = source.index("\n}\n", begin)
    method = source[begin:end]
    assert method.count(anchor) == 1, name
    restored = method.replace(early, "").replace(anchor, anchor.replace("    scheduler.", late + "    scheduler."))
    previous = source[:begin] + restored + source[end:]
    assert blob(previous.encode()) == record[0], name
    return previous

_EMPTY_COMPUTE_RECEIPTS = {
    "vulkan_rasterizer.cpp": [
        "53606e55c25ab36b5dc1775667d7b43cc3bbb965",
        "c7b37c255e2476a9e442e232f658d42901dd4a93"
    ],
    "vk_rasterizer.cpp": [
        "95d6d67c0c84aa657e339a200a7178914073c9bd",
        "912fabcb6617c1784c3c1cf38cd2ae17f435609a"
    ],
    "gl_rasterizer.cpp": [
        "6b2a21bd3de27d7f70171443101e269ba9681a47",
        "9948b53159265895227a1f9f173b09b70bfc8cd6"
    ]
}


def restore_empty_compute(name, source):
    record = _EMPTY_COMPUTE_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record[1]:
        return source
    guard = "    // A direct dispatch with an empty axis launches no workgroups. Do not\n    // publish storage/image writes for a command that cannot execute a shader.\n    if (!indirect_address && (dim[0] == 0 || dim[1] == 0 || dim[2] == 0)) {\n        return;\n    }\n"
    assert source.count(guard) == 1, name
    previous = source.replace(guard, "")
    assert blob(previous.encode()) == record[0], name
    return previous


# Exact hash-checked inverse of the additional last-element CBUF extent
# admission. It is intentionally applied before the older owner receipt;
# source which does NOT have the exact reviewed successor blob is untouched.
_CBUF_HANDLE_EXTENT_RECEIPTS = {
    "vk_graphics_pipeline_cost.cpp": (
        "c360ba4a353058c8dde782042e0233aa8842d00a",
        "0344dab545e85672ac3bb422d77ec3e7f7d735cf",
        "graphics",
    ),
    "vk_graphics_pipeline.cpp": (
        "de6ce013974320c4b8a1149fa69691414a380a83",
        "52d298810e8cdddc8338cb020f8a4df92eb5db85",
        "graphics",
    ),
    "vk_compute_pipeline_cost.cpp": (
        "6a84a12c0e4a5a10c6358b0b81f99a9fc9bec42f",
        "6550e13c4ef38ec70e4221f28c79e5aec9e2910b",
        "compute",
    ),
    "vk_compute_pipeline.cpp": (
        "cd2149bde5edf239ccb353bdcad5d4b588d73aaf",
        "eae718a0e1d18ab2e6b6a16ca5708cb9a541e96f",
        "compute",
    ),
}


def restore_cbuf_handle_extent(name, source):
    filename = name.split('/')[-1]
    receipt = _CBUF_HANDLE_EXTENT_RECEIPTS.get(filename)
    if receipt is None:
        return source
    before_hash, after_hash, owner = receipt
    if blob(source.encode()) != after_hash:
        return source
    if owner == "graphics":
        marker = "\n                // The GPU handle walker computes index << size_shift"
        close = "\n                }\n"
    else:
        marker = "\n            // The Kepler handle walker uses a u32 index shift/CBUF sum."
        close = "\n            }\n"
    assert source.count(marker) == 1, ("CBUF extent owner drift", filename)
    start = source.index(marker)
    index_offset = source.index("const u64 last_index_offset =", start)
    end = source.index(close, index_offset) + len(close) - 1
    source = source[:start] + source[end:]
    assert blob(source.encode()) == before_hash, ("CBUF extent predecessor drift", filename)
    return source


# Strict inverse of the active graphics/Kepler CBUF admissions, for historical
# FC27 and NS1 receipt reconstruction ONLY. Never normalize a changing runtime
# source unless its complete reviewed Git blob hash matches. The old receipts
# below retain their exact predecessor hashes and their full hunk checks.
_CBUF_HANDLE_ADMISSION_RECEIPTS = {
    "vk_graphics_pipeline_cost.cpp": (
        "20a2338791b343b1c3f105d81a142f51b4078c84",
        "c360ba4a353058c8dde782042e0233aa8842d00a",
        "graphics",
    ),
    "vk_graphics_pipeline.cpp": (
        "b8e7e23adfa5c13b1a4024bf5afbca5b98442881",
        "de6ce013974320c4b8a1149fa69691414a380a83",
        "graphics",
    ),
    "vk_compute_pipeline_cost.cpp": (
        "e51dd189c6eaa93c722d5d0c7836ce7734893323",
        "6a84a12c0e4a5a10c6358b0b81f99a9fc9bec42f",
        "compute",
    ),
    "vk_compute_pipeline.cpp": (
        "6c67fa58a57b9d506b3c9cd1dc88dce75c6e2fab",
        "cd2149bde5edf239ccb353bdcad5d4b588d73aaf",
        "compute",
    ),
}


def restore_cbuf_handle_admission(name, source):
    filename = name.split('/')[-1]
    receipt = _CBUF_HANDLE_ADMISSION_RECEIPTS.get(filename)
    if receipt is None:
        return source
    before_hash, after_hash, owner = receipt
    if blob(source.encode()) != after_hash:
        return source
    if owner == "graphics":
        marker = "        // Every texture/image handle read indexes the Maxwell CBUF bank."
        assert source.count(marker) == 1, ("graphics CBUF admission drift", filename)
        start = source.index(marker)
        end = source.index("        const auto read_handle{", start)
        source = source[:start] + source[end:]
    else:
        marker = "    // QMD and shader reflection both originate in guest input."
        assert source.count(marker) == 1, ("compute CBUF admission drift", filename)
        start = source.index(marker)
        end = source.index(
            "    }\n",
            source.index("    if (!valid_handles(info.texture_buffer_descriptors)", start),
        ) + len("    }\n")
        source = source[:start] + source[end:]
        anchor = "    const bool via_header_index{qmd.linked_tsc != 0};"
        assert source.count(anchor) == 1, ("compute QMD owner drift", filename)
        source = source.replace(
            anchor,
            "    const auto& qmd{kepler_compute.launch_description};\n"
            "    const auto& cbufs{qmd.const_buffer_config};\n" + anchor,
            1,
        )
    assert blob(source.encode()) == before_hash, ("CBUF predecessor drift", filename)
    return source

# Exact, reversible successors on the live Vulkan graphics owner. The
# FC27 shader audit still verifies its historical C++ predecessor byte-for-byte;
# only these two independently reviewed indirect submission hunks are removed
# from the in-memory audit copy (never from the shipping runtime).
def restore_indirect_graphics_successor(name, source):
    if name.split('/')[-1] != "vk_graphics_pipeline_cost.cpp":
        return source
    live_blob = "f6f47e31304a456e1bf1c430b198f75fef96a143"
    prior_blob = "cc5eddac8ae4e92bba6a29a513aaa9d77cb08cf6"
    if blob(source.encode()) != live_blob:
        return source
    barrier_hunk = (
        "    // Earlier graphics/compute/transfer writes are not implicitly visible\n"
        "    // to the indirect command-fetch stage. Only insert a dependency when\n"
        "    // the guest cache tracks modified command or count bytes.\n"
        "    if (buffer_cache.HasGpuWrittenIndirectInput()) {\n"
        "        buffer_cache.runtime.BarrierBeforeIndirectRead();\n"
        "    }\n"
    )
    gather_hunk = (
        "        // GPU gather uses transfer commands and ends an active render pass.\n"
        "    // Prepare it before ConfigureDraw requests the guest render pass; the\n"
        "    // eventual DrawIndirect callback reuses the saved GPU handle only.\n"
        "    if (!buffer_cache.PrepareDrawIndirectGpuBuffer()) {\n"
        "        return false;\n"
        "    }\n"
        "    return ConfigureDraw(rescaling, render_area);"
    )
    assert source.count(barrier_hunk) == 1, "indirect barrier owner drift"
    assert source.count(gather_hunk) == 1, "indirect gather owner drift"
    source = source.replace(barrier_hunk, "", 1)
    source = source.replace(gather_hunk,
                            "        return ConfigureDraw(rescaling, render_area);", 1)
    assert blob(source.encode()) == prior_blob, "indirect owner predecessor drift"
    return source

# Exact, whole-file successor from the reviewed graphics descriptor / NVN
# integration to the frozen literal-bits FC27 receipt. The 11 hunks are
# authenticated against BOTH full Git blob SHAs. No live C++ is rewritten.
_GRAPHICS_DESCRIPTOR_SUCCESSOR_HUNKS = [
  {
    "line": 132,
    "before": [
      "DescriptorLayoutBuilder MakeBuilder(const Device& device, std::span<const Shader::Info> infos) {"
    ],
    "after": [
      "DescriptorLayoutBuilder MakeBuilder(const Device& device, std::span<const Shader::Info> infos,",
      "                                    u32 color_attachments) {"
    ]
  },
  {
    "line": 143,
    "before": [
      "        builder.Add(infos[index], StageFlag(infos[index], stages.at(index)));"
    ],
    "after": [
      "        builder.Add(infos[index], StageFlag(infos[index], stages.at(index)), color_attachments);"
    ]
  },
  {
    "line": 422,
    "before": [
      "    DescriptorLayoutBuilder builder{MakeBuilder(device, stage_infos)};"
    ],
    "after": [
      "    DescriptorLayoutBuilder builder{MakeBuilder(",
      "        device, stage_infos, MakeRenderPassKey(key.state, device).ColorAttachmentCount())};"
    ]
  },
  {
    "line": 683,
    "before": [],
    "after": [
      "                    // Native NVN slot metadata belongs to shader reflection, not",
      "                    // the physical slot order of the flattened descriptor list.",
      "                    // Preserve NS1 behavior for ordinary Maxwell records.",
      "                    const bool nvn_sized = info.nvn_buffer_used.any() &&",
      "                        std::ranges::any_of(info.storage_buffers_descriptors,",
      "                            [&](const auto& desc) {",
      "                                return desc.cbuf_index == bank &&",
      "                                       desc.cbuf_offset == offset &&",
      "                                       Shader::IsNvnStorageBufferUsed(info, desc);",
      "                            });"
    ]
  },
  {
    "line": 694,
    "before": [
      "                    buffer_cache.BindGraphicsStorageBuffer(stage, index, bank, offset, writable);"
    ],
    "after": [
      "                    buffer_cache.BindGraphicsStorageBuffer(stage, index, bank, offset, writable,",
      "                                                          nvn_sized);"
    ]
  },
  {
    "line": 701,
    "before": [],
    "after": [
      "        // Every texture/image handle read indexes the Maxwell CBUF bank.",
      "        // Shader reflection is guest-derived; ASSERT-enabled is not a",
      "        // release-mode range check. Validate the entire active descriptor",
      "        // set before the first handle lookup or descriptor publication.",
      "        const auto valid_handles{[&](const auto& descriptors) {",
      "            for (const auto& desc : descriptors) {",
      "                if (desc.count == 0) continue;",
      "                if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {",
      "                    if (desc.count != 1) return false;",
      "                    continue;",
      "                }",
      "                if (desc.cbuf_index == Shader::ATTRIBUTE_HANDLE_CBUF_INDEX) {",
      "                    // The native cost owner resolves the current per-draw attribute handle.",
      "                    continue;",
      "                }",
      "                if (desc.cbuf_index >= cbufs.size() ||",
      "                    !cbufs[desc.cbuf_index].enabled || desc.size_shift >= 32) {",
      "                    return false;",
      "                }",
      "                if (desc.has_secondary &&",
      "                    (desc.secondary_cbuf_index >= cbufs.size() ||",
      "                     !cbufs[desc.secondary_cbuf_index].enabled)) {",
      "                    return false;",
      "                }",
      "                // The GPU handle walker computes index << size_shift and",
      "                // then adds the CBUF word offset as u32. Reject a wrapping",
      "                // final array element instead of reading an earlier CBUF",
      "                // word or pairing two unrelated texture handles.",
      "                const u64 last_index_offset = u64{desc.count - 1} << desc.size_shift;",
      "                if (last_index_offset > u64{~u32{0}} - desc.cbuf_offset ||",
      "                    (desc.has_secondary && desc.secondary_is_dynamic &&",
      "                     last_index_offset > u64{~u32{0}} - desc.secondary_cbuf_offset)) {",
      "                    return false;",
      "                }",
      "            }",
      "            return true;",
      "        }};",
      "        if ((Spec::has_texture_buffers &&",
      "             !valid_handles(info.texture_buffer_descriptors)) ||",
      "            (Spec::has_image_buffers &&",
      "             !valid_handles(info.image_buffer_descriptors)) ||",
      "            !valid_handles(info.texture_descriptors) ||",
      "            (Spec::has_images && !valid_handles(info.image_descriptors))) {",
      "            return false;",
      "        }"
    ]
  },
  {
    "line": 759,
    "before": [
      "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&>) {"
    ],
    "after": [
      "                          std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||",
      "                          std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||",
      "                          std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {"
    ]
  },
  {
    "line": 914,
    "before": [
      "        buffer_cache.UpdateGraphicsBuffers(is_indexed);"
    ],
    "after": [
      "        if (!buffer_cache.UpdateGraphicsBuffers(is_indexed)) {",
      "            return false;",
      "        }"
    ]
  },
  {
    "line": 937,
    "before": [],
    "after": [
      "        if (buffer_cache.HasBufferAdmissionFailure()) return;"
    ]
  },
  {
    "line": 947,
    "before": [],
    "after": [
      "        if (buffer_cache.HasBufferAdmissionFailure()) return;"
    ]
  },
  {
    "line": 987,
    "before": [],
    "after": [
      "    if (buffer_cache.HasBufferAdmissionFailure()) return false;"
    ]
  }
]

def restore_graphics_descriptor_successor(name, source):
    if name.split('/')[-1] != "vk_graphics_pipeline_cost.cpp":
        return source
    from_blob = "cc5eddac8ae4e92bba6a29a513aaa9d77cb08cf6"
    to_blob = "1945921f49327d68735fbed3a0a7c9d5008b40d2"
    if blob(source.encode()) != from_blob:
        return source
    lines = source.split('\n')
    for hunk in reversed(_GRAPHICS_DESCRIPTOR_SUCCESSOR_HUNKS):
        start = hunk["line"]
        end = start + len(hunk["after"])
        assert lines[start:end] == hunk["after"], "graphics descriptor owner drift"
        lines[start:end] = hunk["before"]
    result = '\n'.join(lines)
    assert blob(result.encode()) == to_blob, "graphics historical owner drift"
    return result

# Exact successor proofs for graphics/compute CBUF handle GMMU admission.
# Only reversible, whole-blob authenticated copies are normalized for older
# FC27/NS1 receipts; these guards remain active in production C++.
_GUEST_HANDLE_MAPPING_SUCCESSORS = {
    "vk_graphics_pipeline_cost.cpp": ("f6f47e31304a456e1bf1c430b198f75fef96a143", "21842e576c8fc6ce6f17ec22ebbfd2e1afee5f8c",
        "    // Shader reflection describes a whole handle array, not proof that its\n    // guest CBUF words are mapped. Check the exact first-through-last span\n    // before issuing any 32-bit GMMU read or publishing a descriptor.\n    const auto mapped_handle_span = [&](u32 bank, u32 first, u64 last_word) {\n        const auto& cbuf = cbufs[bank];\n        if (last_word < first ||\n            last_word > u64{~u32{0}} - (sizeof(u32) - 1) ||\n            last_word + sizeof(u32) > cbuf.size) {\n            return false;\n        }\n        const GPUVAddr base = cbuf.address;\n        if (base > (std::numeric_limits<GPUVAddr>::max)() -\n                       (last_word + sizeof(u32))) {\n            return false;\n        }\n        const GPUVAddr begin = base + first;\n        const u64 bytes = last_word + sizeof(u32) - first;\n        return gpu_memory->IsGranularRange(begin, bytes) ||\n               gpu_memory->IsFullyMappedRange(begin, bytes);\n    };\n", "            if (!mapped_handle_span(desc.cbuf_index, desc.cbuf_offset,\n                                    u64{desc.cbuf_offset} + last_index_offset) ||\n                (desc.has_secondary &&\n                 !mapped_handle_span(desc.secondary_cbuf_index,\n                                     desc.secondary_cbuf_offset,\n                                     u64{desc.secondary_cbuf_offset} +\n                                         (desc.secondary_is_dynamic ? last_index_offset : 0)))) {\n                return false;\n            }\n"),
    "vk_compute_pipeline_cost.cpp": ("6550e13c4ef38ec70e4221f28c79e5aec9e2910b", "104e050c9825fa28570fcfd967580ca3820c55f8",
        "    // Shader reflection describes a whole handle array, not proof that its\n    // guest CBUF words are mapped. Check the exact first-through-last span\n    // before issuing any 32-bit GMMU read or publishing a descriptor.\n    const auto mapped_handle_span = [&](u32 bank, u32 first, u64 last_word) {\n        const auto& cbuf = cbufs[bank];\n        if (last_word < first ||\n            last_word > u64{~u32{0}} - (sizeof(u32) - 1) ||\n            last_word + sizeof(u32) > cbuf.size) {\n            return false;\n        }\n        const GPUVAddr base = cbuf.Address();\n        if (base > (std::numeric_limits<GPUVAddr>::max)() -\n                       (last_word + sizeof(u32))) {\n            return false;\n        }\n        const GPUVAddr begin = base + first;\n        const u64 bytes = last_word + sizeof(u32) - first;\n        return gpu_memory.IsGranularRange(begin, bytes) ||\n               gpu_memory.IsFullyMappedRange(begin, bytes);\n    };\n", "            if (!mapped_handle_span(desc.cbuf_index, desc.cbuf_offset,\n                                    u64{desc.cbuf_offset} + last_index_offset) ||\n                (desc.has_secondary &&\n                 !mapped_handle_span(desc.secondary_cbuf_index,\n                                     desc.secondary_cbuf_offset,\n                                     u64{desc.secondary_cbuf_offset} +\n                                         (desc.secondary_is_dynamic ? last_index_offset : 0)))) {\n                return false;\n            }\n"),
}

def restore_guest_handle_mapping_successor(name, source):
    record = _GUEST_HANDLE_MAPPING_SUCCESSORS.get(name.split('/')[-1])
    if record is None:
        return source
    before_sha, after_sha, helper, gate = record
    if blob(source.encode()) != after_sha:
        return source
    assert source.count(helper) == 1, ("handle mapping helper drift", name)
    assert source.count(gate) == 1, ("handle mapping gate drift", name)
    older = source.replace(gate, "", 1).replace(helper, "", 1)
    assert blob(older.encode()) == before_sha, ("handle mapping predecessor drift", name)
    return older

# Reversible provenance receipt for the active graphics CBUF scope repair.
# The historical mapping successor must see its exact predecessor blob.
# This inverse is SHA-guarded: no fixture, owner check, or expected hash is relaxed.
_GRAPHICS_CBUF_SCOPE_MOVES = {
    "vk_graphics_pipeline_cost.cpp": (
        "21842e576c8fc6ce6f17ec22ebbfd2e1afee5f8c",
        "a00ec5e4a350502e0419da6a1fc0d7890fb25ea7"),
    "vk_graphics_pipeline.cpp": (
        "685e2265963332172476839fbe1bcdf51d044b38",
        "a756e2e977e84670dae0aabcda56f92027a5329c"),
}
_GRAPHICS_CBUF_SCOPE_OLD_GATE = "            if (!mapped_handle_span(desc.cbuf_index, desc.cbuf_offset,\n                                    u64{desc.cbuf_offset} + last_index_offset) ||\n                (desc.has_secondary &&\n                 !mapped_handle_span(desc.secondary_cbuf_index,\n                                     desc.secondary_cbuf_offset,\n                                     u64{desc.secondary_cbuf_offset} +\n                                         (desc.secondary_is_dynamic ? last_index_offset : 0)))) {\n                return false;\n            }\n"

def restore_graphics_cbuf_scope_move(name, source):
    receipt = _GRAPHICS_CBUF_SCOPE_MOVES.get(name.split('/')[-1])
    if receipt is None or blob(source.encode()) != receipt[1]:
        return source
    gate = ''.join('    ' + line
                   for line in _GRAPHICS_CBUF_SCOPE_OLD_GATE.splitlines(keepends=True))
    draw = source.index("bool GraphicsPipeline::ConfigureDraw(")
    assert source.count(gate) == 1 and source.index(gate) < draw, (
        "graphics CBUF early gate drift", name)
    source = source.replace(gate, "", 1)
    anchor = "            WriteDescriptorBuffer("
    assert source.count(anchor) == 1 and source.index(anchor) >= draw, (
        "graphics CBUF descriptor write drift", name)
    source = source.replace(anchor, _GRAPHICS_CBUF_SCOPE_OLD_GATE + anchor, 1)
    assert blob(source.encode()) == receipt[0], (
        "graphics CBUF scope predecessor drift", name)
    return source

# Replay only the authenticated direct-indirect CPU upload barrier successor
# before older FC27 graphics receipts. The runtime guards remain intact.
_GRAPHICS_INDIRECT_UPLOAD_RECEIPTS = {
    "vk_graphics_pipeline_cost.cpp": (
        "a00ec5e4a350502e0419da6a1fc0d7890fb25ea7",
        "cb794656d0874c18320fcafa8542233edb0a6faf"),
    "vk_graphics_pipeline.cpp": (
        "a756e2e977e84670dae0aabcda56f92027a5329c",
        "e7ca6961b5e10bcfd04bdabc947a5a6d1a5c42cd"),
}

def restore_graphics_indirect_upload_successor(name, source):
    receipt = _GRAPHICS_INDIRECT_UPLOAD_RECEIPTS.get(name.split('/')[-1])
    if receipt is None or blob(source.encode()) != receipt[1]:
        return source
    block = "    // Buffer uploads may have changed the direct indirect-command/count owner.\n    // Keep the flag through the ordinary shader-stage upload barrier, then\n    // publish those transfer writes to DRAW_INDIRECT before committing a draw.\n    // For gathered commands the post-gather barrier owns that dependency.\n    const bool uploaded_direct_indirect =\n        buffer_cache.any_buffer_uploaded && buffer_cache.HasDirectIndirectInput();\n"
    gate = "    if (uploaded_direct_indirect) {\n        buffer_cache.runtime.BarrierBeforeIndirectRead();\n    }\n"
    assert source.count(block) == 1 and source.count(gate) == 1, (
        "graphics indirect upload hunk drift", name)
    assert source.index(block) < source.index(gate), (
        "graphics indirect upload barrier moved", name)
    source = source.replace(gate, '', 1).replace(block, '', 1)
    assert blob(source.encode()) == receipt[0], (
        "graphics indirect upload predecessor drift", name)
    return source

def restore_masked_mrt_successor(name, source):
    """Undo only the reviewed masked-MRT successor in a historical audit copy.

    No test hash is updated; old historical SHAs must still match verbatim.
    """
    filename = name.split('/')[-1]
    if filename == 'vk_graphics_pipeline.h':
        decl = '    [[nodiscard]] const Framebuffer* DrawFramebuffer() const;\n'
        member = '    u8 color_slots{0xff};\n'
        if decl in source:
            assert source.count(decl) == 1 and source.count(member) == 1, (
                'masked MRT graphics header drift', filename)
            source = source.replace(decl, '', 1).replace(member, '', 1)
    if filename == 'fixed_pipeline_state.cpp':
        include = '#include "video_core/renderer_vulkan/disabled_color_aliases.h"\n'
        after = '    color_formats = DrawColorFormats(regs);'
        before = ('    for (size_t i = 0; i < regs.rt.size(); ++i) {\n'
                  '        color_formats[i] = static_cast<u8>(regs.rt[i].format);\n'
                  '    }')
        if after in source:
            assert source.count(after) == 1 and source.count(include) == 1, (
                'masked MRT pipeline key drift', filename)
            source = source.replace(include, '', 1).replace(after, before, 1)
    if filename == 'texture_cache.h':
        newer = "template <class P>\ntypename P::Framebuffer* TextureCache<P>::GetFramebuffer(u8 color_slots) {\n    if (last_framebuffer_id && last_framebuffer_serial == render_targets_serial &&\n        last_framebuffer_color_slots == color_slots) {\n        return &slot_framebuffers[last_framebuffer_id];\n    }\n    const FramebufferId framebuffer_id =\n        GetFramebufferId(render_targets.WithColorSlots(color_slots));\n    last_framebuffer_id = framebuffer_id;\n    last_framebuffer_serial = render_targets_serial;\n    last_framebuffer_color_slots = color_slots;\n    return &slot_framebuffers[framebuffer_id];\n}\n"
        older = "template <class P>\ntypename P::Framebuffer* TextureCache<P>::GetFramebuffer() {\n    if (last_framebuffer_id && last_framebuffer_serial == render_targets_serial) {\n        return &slot_framebuffers[last_framebuffer_id];\n    }\n    const FramebufferId framebuffer_id = GetFramebufferId(render_targets);\n    last_framebuffer_id = framebuffer_id;\n    last_framebuffer_serial = render_targets_serial;\n    return &slot_framebuffers[framebuffer_id];\n}\n"
        if newer in source:
            assert source.count(newer) == 1 and older not in source, ('masked MRT texture cache drift', filename)
            source = source.replace(newer, older, 1)
    if filename in ('vk_graphics_pipeline.cpp', 'vk_graphics_pipeline_cost.cpp'):
        method = "const Framebuffer* GraphicsPipeline::DrawFramebuffer() const {\n    return texture_cache.GetFramebuffer(color_slots);\n}\n\n"
        ctor = ("    color_slots = 0;\n"
                "    for (size_t i = 0; i < key.state.color_formats.size(); ++i) {\n"
                "        if (key.state.color_formats[i] != static_cast<u8>(Tegra::RenderTargetFormat::NONE)) {\n"
                "            color_slots |= static_cast<u8>(1U << i);\n"
                "        }\n"
                "    }\n")
        after = 'scheduler.RequestRenderpass(DrawFramebuffer());'
        before = 'scheduler.RequestRenderpass(texture_cache.GetFramebuffer());'
        if method in source:
            assert source.count(method) == 1 and source.count(ctor) == 1 and source.count(after) == 1
            assert before not in source, ('masked MRT graphics successor drift', filename)
            source = source.replace(method, '', 1).replace(ctor, '', 1).replace(after, before, 1)
    return source

def restore_native_root_table_handles(name, source):
    filename = name.split('/')[-1]
    source = restore_masked_mrt_successor(name, source)
    # Audit-copy only: undo the 17 Dec stride-owner successor before the
    # original root-table predecessor blob is checked. No live code changes.
    if filename in ('vk_graphics_pipeline.cpp', 'vk_graphics_pipeline_cost.cpp'):
        new_guard = "    // Dynamic vertex input declares strides through vkCmdSetVertexInputEXT,\n    // even with extended dynamic state. BindVertexBuffers2 cannot replace\n    // those declarations. Re-arm before BufferCache consumes VertexBuffers.\n    if (key.state.dynamic_vertex_input &&\n        maxwell3d->dirty.flags[VideoCommon::Dirty::VertexBuffers]) {"
        old_guard = "    // Without EDS, only vkCmdSetVertexInputEXT publishes the stride.\n    // BufferCache consumes VertexBuffers before UpdateVertexInput runs.\n    if (key.state.dynamic_vertex_input && !key.state.extended_dynamic_state &&\n        maxwell3d->dirty.flags[VideoCommon::Dirty::VertexBuffers]) {"
        if new_guard in source:
            assert source.count(new_guard) == 1 and old_guard not in source, (
                'dynamic vertex stride successor drift', filename)
            source = source.replace(new_guard, old_guard, 1)
    prior = {
        "vk_graphics_pipeline.cpp": "21680a2b97cd1039d7fd9d17c1baf75205d383f0",
        "vk_graphics_pipeline_cost.cpp": "be15200eb91579024db34727653df383e0a42232",
    }.get(filename)
    if prior is None or 'VideoCommon::NativeRootTableSpan(root_tables' not in source:
        return source
    for older, newer, count in (
        ("#include \"video_core/renderer_vulkan/vk_graphics_pipeline.h\"\n", "#include \"video_core/renderer_vulkan/vk_graphics_pipeline.h\"\n#include \"video_core/native_graphics_cbuf_bounds.h\"\n", 1),
        ("        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};\n        // Every texture/image", "        const auto& cbufs{maxwell3d->state.shader_stages[stage].const_buffers};\n        const auto& root_tables = maxwell3d->root_tables;\n        // Every texture/image", 1),
        ("    const auto mapped_handle_span = [&](u32 bank, u32 first, u64 last_word) {\n        const auto& cbuf = cbufs[bank];\n        if (last_word < first ||", "    const auto mapped_handle_span = [&](u32 bank, u32 first, u64 last_word,\n                                        bool aligned_stride) {\n        const auto& cbuf = cbufs[bank];\n        if (VideoCommon::NativeRootTableAlias(bank, cbuf.enabled)) {\n            return VideoCommon::NativeRootTableSpan(root_tables, first, last_word,\n                                                    aligned_stride);\n        }\n        if (!cbuf.enabled || last_word < first ||", 1),
        ("                if (desc.cbuf_index >= cbufs.size() ||\n                    !cbufs[desc.cbuf_index].enabled || desc.size_shift >= 32) {", "                if (desc.cbuf_index >= cbufs.size() || desc.size_shift >= 32) {", 1),
        ("                if (desc.has_secondary &&\n                    (desc.secondary_cbuf_index >= cbufs.size() ||\n                     !cbufs[desc.secondary_cbuf_index].enabled)) {", "                if (desc.has_secondary && desc.secondary_cbuf_index >= cbufs.size()) {", 1),
        ("                                        u64{desc.cbuf_offset} + last_index_offset) ||", "                                        u64{desc.cbuf_offset} + last_index_offset,\n                                        desc.count == 1 || desc.size_shift >= 2) ||", 1),
        ("                                             (desc.secondary_is_dynamic ? last_index_offset : 0)))) {", "                                             (desc.secondary_is_dynamic ? last_index_offset : 0),\n                                         !desc.secondary_is_dynamic || desc.count == 1 ||\n                                             desc.size_shift >= 2))) {", 1),
        ("        const auto read_handle{[&](const auto& desc, u32 index) {", "        // All words were admitted above. Read live register-owned root words\n        // on the GPU owner, just as ordinary handles are read each draw.\n        const auto read_cbuf_word = [&](u32 bank, u32 offset) -> u32 {\n            if (VideoCommon::NativeRootTableAlias(bank, cbufs[bank].enabled)) {\n                return VideoCommon::NativeRootTableWord(root_tables, offset).value();\n            }\n            return gpu_memory->Read<u32>(cbufs[bank].address + offset);\n        };\n        const auto read_handle{[&](const auto& desc, u32 index) {", 1),
        ("            ASSERT(cbufs[desc.cbuf_index].enabled);\n", "            ASSERT(cbufs[desc.cbuf_index].enabled ||\n                   VideoCommon::NativeRootTableAlias(desc.cbuf_index, false));\n", 1),
        ("            const GPUVAddr addr{cbufs[desc.cbuf_index].address + offset};\n", "", 1),
        ("                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled);\n", "                    ASSERT(cbufs[desc.secondary_cbuf_index].enabled ||\n                           VideoCommon::NativeRootTableAlias(desc.secondary_cbuf_index, false));\n", 1),
        ("                    const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].address +\n                                                 second_offset};\n", "", 1),
        ("gpu_memory->Read<u32>(addr), desc.primary_mask", "read_cbuf_word(desc.cbuf_index, offset), desc.primary_mask", 2),
        ("gpu_memory->Read<u32>(separate_addr), desc.secondary_mask", "read_cbuf_word(desc.secondary_cbuf_index, second_offset), desc.secondary_mask", 1),
    )[::-1]:
        if newer:
            assert source.count(newer) == count, ("root table inverse drift", filename, newer)
            source = source.replace(newer, older, count)
        elif older.startswith('            const GPUVAddr addr'):
            anchor = '            const u32 offset{desc.cbuf_offset + index_offset};\n'
            assert source.count(anchor) == 1
            source = source.replace(anchor, anchor + older, 1)
        elif older.startswith('                    const GPUVAddr separate_addr'):
            anchor = '                    const u32 second_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};\n'
            assert source.count(anchor) == 1
            source = source.replace(anchor, anchor + older, 1)
        else:
            raise AssertionError(older)
    assert blob(source.encode()) == prior, ("root table predecessor drift", filename)
    return source

def restore_literal_bits(name, source):
    source = restore_native_root_table_handles(name, source)
    # This function is the immediate source-blob seal. Normalize later
    # reviewed queued-builder lifetime edits here, before any old descriptor
    # hunk is checked; the active runtime is never changed.
    source = restore_compute_first_use_lifetime_history(name, source)
    source = restore_graphics_first_use_lease_history(name, source)
    source = restore_graphics_indirect_upload_successor(name, source)
    source = restore_graphics_cbuf_scope_move(name, source)
    source = restore_guest_handle_mapping_successor(name, source)
    source = restore_indirect_graphics_successor(name, source)
    source = restore_graphics_descriptor_successor(name, source)
    source = restore_cbuf_handle_extent(name, source)
    source = restore_cbuf_handle_admission(name, source)
    source = restore_multirange_admission(name, source)
    source = restore_empty_compute(name, source)
    source = restore_early_compute_admission(name, source)
    source = restore_indexed_quad_receipt(name, source)
    source = restore_geometry_offset_receipt(name, source)
    source = restore_dispatch_owner_receipt(name, source)
    source = restore_acquired_owner_receipt(name, source)
    source = restore_owner_span_admission(name, source)
    source = restore_fragment_attachment_successor(name, source)
    source = restore_track_depth(name, source)
    name = name.split('/')[-1]
    record = _LITERAL_BITS_RECEIPTS.get(name)
    if record is None:
        return source
    digest = blob(source.encode())
    predecessors = [table.get(name) for table in (
        _AFFINE_HANDLE_RECEIPTS, _IMMEDIATE_HANDLE_RECEIPTS,
        _DYNAMIC_PAIR_RECEIPTS, _PACKED_R16_RECEIPTS)]
    if digest == record['before_blob'] or any(p and digest == p['before_blob'] for p in predecessors):
        return source
    assert digest == record['after_blob'], ('literal bits owner drift', name, digest)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('literal bits reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('literal bits predecessor drift', name)
    return source

def restore_affine_handle(name, source):
    source = restore_literal_bits(name, source)
    name = name.split('/')[-1]
    record = _AFFINE_HANDLE_RECEIPTS.get(name)
    if record is None:
        return source
    digest = blob(source.encode())
    predecessors = [table.get(name) for table in (
        _IMMEDIATE_HANDLE_RECEIPTS, _DYNAMIC_PAIR_RECEIPTS, _PACKED_R16_RECEIPTS)]
    if digest == record['before_blob'] or any(p and digest == p['before_blob'] for p in predecessors):
        return source
    assert digest == record['after_blob'], ('affine handle owner drift', name, digest)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('affine handle reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('affine handle predecessor drift', name)
    return source

def restore_immediate_handle(name, source):
    source = restore_affine_handle(name, source)
    name = name.split('/')[-1]
    record = _IMMEDIATE_HANDLE_RECEIPTS.get(name)
    if record is None:
        return source
    digest = blob(source.encode())
    pair = _DYNAMIC_PAIR_RECEIPTS.get(name)
    packed = _PACKED_R16_RECEIPTS.get(name)
    if digest == record['before_blob'] or (pair and digest == pair['before_blob']) or (packed and digest == packed['before_blob']):
        return source
    assert digest == record['after_blob'], ('immediate handle owner drift', name, digest)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('immediate handle reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('immediate handle predecessor drift', name)
    return source

def restore_dynamic_pair(name, source):
    source = restore_fc27_handle_program(name, source)
    source = restore_immediate_handle(name, source)
    name = name.split('/')[-1]
    record = _DYNAMIC_PAIR_RECEIPTS.get(name)
    if record is None:
        return source
    digest = blob(source.encode())
    packed = _PACKED_R16_RECEIPTS.get(name)
    if digest == record['before_blob'] or (packed and digest == packed['before_blob']):
        return source
    assert digest == record['after_blob'], ('dynamic pair owner drift', name, digest)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('dynamic pair reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('dynamic pair predecessor drift', name)
    return source

STAGE_STORAGE_BUDGET_RECEIPTS = {
  "host_translate_info.h": [
    "b29b1341908ea4ac743169885f0e3e5adb7d3c1f",
    "78cba88270b85f6b07cd085a9724ebcf032cf3db",
    [
      [
        "    [[nodiscard]] u32 StorageBufferLimit(u32 compiler_limit) const noexcept {\n        if (max_per_stage_descriptor_storage_buffers != 0 &&\n            max_per_stage_descriptor_storage_buffers < compiler_limit) {\n            compiler_limit = max_per_stage_descriptor_storage_buffers;\n        }\n        if (max_descriptor_set_storage_buffers != 0 &&\n            max_descriptor_set_storage_buffers < compiler_limit) {\n            compiler_limit = max_descriptor_set_storage_buffers;\n        }\n        return compiler_limit;\n    }\n\n    void ApplyDescriptorLimitPolicy() noexcept {",
        "    void ApplyDescriptorLimitPolicy() noexcept {"
      ],
      [
        "        ApplyDescriptorLimitFallback(max_per_stage_descriptor_samplers);\n        ApplyDescriptorLimitFallback(max_per_stage_descriptor_storage_buffers);",
        "        ApplyDescriptorLimitFallback(max_per_stage_descriptor_samplers);"
      ],
      [
        "    u32 max_per_stage_descriptor_storage_buffers{};\n    u32 max_per_stage_resources",
        "    u32 max_per_stage_resources"
      ]
    ]
  ],
  "global_memory_to_storage_buffer_pass.cpp": [
    "b9a189b832d81ee8264bd3619b53883bd2b8f3a5",
    "3eaf7c97b6a21afcb3cd890f6fa7a84cef1183a4",
    [
      [
        "    const size_t limit = host_info.StorageBufferLimit(static_cast<u32>(Info::MAX_SSBOS));",
        "    size_t limit = Info::MAX_SSBOS;\n    if (host_info.max_descriptor_set_storage_buffers != 0) {\n        limit = (std::min)(limit, static_cast<size_t>(host_info.max_descriptor_set_storage_buffers));\n    }"
      ]
    ]
  ],
  "translate_program.cpp": [
    "491ad51c72f5219f1a54cc482b6a1251edcc8f12",
    "7dc720b30227148a0474e10a418b1915875f4030",
    [
      [
        "    const size_t limit = host_info.StorageBufferLimit(static_cast<u32>(Info::MAX_SSBOS));",
        "    const auto limit = (std::min)(Info::MAX_SSBOS,\n                                  static_cast<size_t>(host_info.max_descriptor_set_storage_buffers));"
      ]
    ]
  ],
  "texture_pass.cpp": [
    "6a64a0c587da3789928efa1a6a3f7452487bd4e7",
    "fdc7dff37143507eb71814e61168f0cc5b580f36",
    [
      [
        "    // Reject over-budget fixed storage bindings before emitting any stage.\n    // Vertex A/B has already been merged; count flattened array elements.\n    const u32 stage_limit = limits.StorageBufferLimit(static_cast<u32>(Info::MAX_SSBOS));\n    u64 total_storage{};\n    for (const auto* program : programs) {\n        u32 stage_storage{};\n        for (const auto& desc : program->info.storage_buffers_descriptors) {\n            if (desc.count == 0 || desc.count > stage_limit - stage_storage) {\n                throw NotImplementedException(\"Storage descriptors exceed shader stage capacity\");\n            }\n            stage_storage += desc.count;\n        }\n        total_storage += stage_storage;\n        if (total_storage > limits.max_descriptor_set_storage_buffers) {\n            throw NotImplementedException(\"Storage descriptors exceed shader pipeline capacity\");\n        }\n    }\n    // Pick the largest uniform cap that fits the final deduplicated layout.",
        "    // Pick the largest uniform cap that fits the final deduplicated layout."
      ]
    ]
  ],
  "vk_pipeline_cache.cpp": [
    "cda81a18be6f48bc5b80916912d9a53f37ef116a",
    "82969fb41d6e2104d2548847729ae908e93aeb23",
    [
      [
        "        .max_per_stage_descriptor_samplers = device.GetMaxPerStageDescriptorSamplers(),\n        .max_per_stage_descriptor_storage_buffers = device.GetMaxPerStageDescriptorStorageBuffers(),",
        "        .max_per_stage_descriptor_samplers = device.GetMaxPerStageDescriptorSamplers(),"
      ]
    ]
  ],
  "vk_pipeline_cache_cost.cpp": [
    "24da5e7f7a11828c177fff959ea72f3dbe95dd6e",
    "4f6f13318f27436a04964bcb98e8fee3b720db7e",
    [
      [
        "        .max_per_stage_descriptor_samplers = device.GetMaxPerStageDescriptorSamplers(),\n        .max_per_stage_descriptor_storage_buffers = device.GetMaxPerStageDescriptorStorageBuffers(),",
        "        .max_per_stage_descriptor_samplers = device.GetMaxPerStageDescriptorSamplers(),"
      ]
    ]
  ]
}

# Exact inverse for the shared dual-vertex stage capacity owner. Historical
# receipts are checked against the unchanged predecessor, not live input.
DUAL_VERTEX_STORAGE_BUDGET_RECEIPTS = {
  "program.h": [
    "fee5cee721b47cbda7145acd32387077248b331f",
    "417dc178812c8604bd205650f6893ff990aeaf78",
    [
      [
        "    MeshInfo mesh{};\n    // Host limit belongs to this translated IR, not to serialized shader reflection.\n    u32 storage_buffer_limit{static_cast<u32>(Info::MAX_SSBOS)};\n",
        "    MeshInfo mesh{};\n"
      ]
    ]
  ],
  "translate_program.cpp": [
    "7dc720b30227148a0474e10a418b1915875f4030",
    "6ba6f4f0e77d637741ce6a9e05649fa87993bf2e",
    [
      [
        "    // Both vertex programs become one hardware stage, including on Ampere.\n    result.storage_buffer_limit =\n        (std::min)(vertex_a.storage_buffer_limit, vertex_b.storage_buffer_limit);\n    const auto storage_bindings = Optimization::JoinStorageInfo(\n        result.info, vertex_b.info, result.storage_buffer_limit);",
        "    const auto storage_bindings = Optimization::JoinStorageInfo(result.info, vertex_b.info);"
      ],
      [
        "    IR::Program program;\n    program.storage_buffer_limit =\n        normalized_host_info.StorageBufferLimit(static_cast<u32>(Info::MAX_SSBOS));\n    program.syntax_list = BuildASL",
        "    IR::Program program;\n    program.syntax_list = BuildASL"
      ]
    ]
  ],
  "passes.h": [
    "18dc999b174c92a000917b5b9d4493b8c38b4d3a",
    "98cd9dc3e2a8a64e6448daa99e5f53b3e229fc0f",
    [
      [
        "JoinStorageInfo(Info& base, Info& source, u32 limit);",
        "JoinStorageInfo(Info& base, Info& source);"
      ]
    ]
  ],
  "global_memory_to_storage_buffer_pass.cpp": [
    "3eaf7c97b6a21afcb3cd890f6fa7a84cef1183a4",
    "7c711e49399d2193ebab7e123a1026d057ade259",
    [
      [
        "    base.storage_buffers_descriptors = std::move(descriptors);\n    base.requires_coherent_global_memory |= source.requires_coherent_global_memory;\n    return bindings;\n}\n\nvoid RemapStorageBindings",
        "    return bindings;\n}\n\nvoid RemapStorageBindings"
      ],
      [
        "desc.count > limit - count",
        "desc.count > Info::MAX_SSBOS - count"
      ],
      [
        "descriptor.count > limit - count",
        "descriptor.count > Info::MAX_SSBOS - count"
      ],
      [
        "std::vector<u32> JoinStorageInfo(Info& base, Info& source, u32 limit) {\n    limit = (std::min)(limit, static_cast<u32>(Info::MAX_SSBOS));\n    // Validate the complete merged layout before publishing any reflection.\n    auto descriptors = base.storage_buffers_descriptors;\n    const auto checked_count = [limit](const auto& list) {",
        "std::vector<u32> JoinStorageInfo(Info& base, Info& source) {\n    base.requires_coherent_global_memory |= source.requires_coherent_global_memory;\n    auto& descriptors = base.storage_buffers_descriptors;\n    const auto checked_count = [](const auto& list) {"
      ]
    ]
  ]
}

def restore_dual_vertex_storage_budget(name, source):
    receipt = DUAL_VERTEX_STORAGE_BUDGET_RECEIPTS.get(name.split('/')[-1])
    if receipt is None:
        return source
    previous, current, edits = receipt
    if blob(source.encode()) != current:
        return source
    original = source
    for newer, older in edits:
        assert source.count(newer) == 1, (name, newer)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == previous, (name, 'dual vertex storage budget inverse')
    forward = source
    for newer, older in reversed(edits):
        assert forward.count(older) == 1, (name, older)
        forward = forward.replace(older, newer, 1)
    assert forward == original, name
    return source

def restore_stage_storage_budget(name, source):
    if name.split('/')[-1] == "global_memory_to_storage_buffer_pass.cpp":
        # Reviewed Bananza native graphics global fallback: reverse only this
        # delta before the lot82 fail-closed storage-budget receipts.
        for newer, older in (
            ('#include "shader_recompiler/frontend/ampere/native_indirect_cbuf.h"\n', ''),
            ("    // Native graphics shaders can dereference pointers loaded from a storage\n"
             "    // buffer table. Leave those accesses on the SPIR-V global fallback instead\n"
             "    // of rejecting the whole graphics pipeline; native Compute keeps its\n"
             "    // fail-closed tracking contract.\n"
             "    u32 native_graphics_fallbacks{};\n", ''),
            ("void LeaveNativeGraphicsGlobal(StorageInfo& info, const IR::Inst& inst) {\n"
             "    if (info.native_graphics_fallbacks++ < 8) {\n"
             "        LOG_WARNING(Shader, \"Native graphics global memory opcode {} kept on fallback\",\n"
             "                    static_cast<u32>(inst.GetOpcode()));\n"
             "    }\n"
             "}\n\n"
             "/// Collects the storage buffer used by a global memory instruction and the instruction itself\n"
             "void CollectStorageBuffers(IR::Block& block, IR::Inst& inst, StorageInfo& info,\n"
             "                           bool native_graphics) {\n",
             "/// Collects the storage buffer used by a global memory instruction and the instruction itself\n"
             "void CollectStorageBuffers(IR::Block& block, IR::Inst& inst, StorageInfo& info) {\n"),
            ("    if (!low_addr_info) {\n"
             "        if (native_graphics) {\n"
             "            LeaveNativeGraphicsGlobal(info, inst);\n"
             "            return;\n"
             "        }\n"
             "        throw NotImplementedException(\"Storage buffer failed to track low address\");\n"
             "    }\n",
             "    if (!low_addr_info) {\n"
             "        throw NotImplementedException(\"Storage buffer failed to track low address\");\n"
             "    }\n"),
            ("        if (!storage_buffer) {\n"
             "            if (native_graphics) {\n"
             "                LeaveNativeGraphicsGlobal(info, inst);\n"
             "                return;\n"
             "            }\n"
             "            throw NotImplementedException(\"Storage buffer failed to track\");\n"
             "        }\n",
             "        if (!storage_buffer) {\n"
             "            throw NotImplementedException(\"Storage buffer failed to track\");\n"
             "        }\n"),
            ("    const bool native_graphics =\n"
             "        Shader::Ampere::NativeSpirvCbufBoundsActive() && program.stage != Stage::Compute;\n"
             "    for (IR::Block* const block : program.post_order_blocks) {\n"
             "        for (IR::Inst& inst : block->Instructions()) {\n"
             "            if (!IsGlobalMemory(inst)) {\n"
             "                continue;\n"
             "            }\n"
             "            CollectStorageBuffers(*block, inst, info, native_graphics);\n"
             "        }\n"
             "    }\n",
             "    for (IR::Block* const block : program.post_order_blocks) {\n"
             "        for (IR::Inst& inst : block->Instructions()) {\n"
             "            if (!IsGlobalMemory(inst)) {\n"
             "                continue;\n"
             "            }\n"
             "            CollectStorageBuffers(*block, inst, info);\n"
             "        }\n"
             "    }\n"),
        ):
            count = source.count(newer)
            if count == 0:
                continue
            assert count == 1, (name, newer)
            source = source.replace(newer, older, 1)
        newer = (
            "    // A value returned by a global memory operation can name a different\n"
            "    // storage buffer. Do not select the descriptor used to read that value.\n"
            "    // Nor follow a 1-bit value (a comparison, a select's condition): it decides\n"
            "    // which value the address takes, and a word it compares is no part of the\n"
            "    // address. The resolver is applied to the root and every operand, before the\n"
            "    // shared exhausted-subgraph cache, in both bias domains.\n"
            "    const auto stop_at_memory_or_bool = [](IR::Value operand) {\n"
            "        if (!operand.IsImmediate() &&\n"
            "            (IsGlobalMemory(*operand.InstRecursive()) || operand.Type() == IR::Type::U1)) {\n"
            "            return IR::Value{};\n"
            "        }\n"
            "        return operand;\n"
            "    };\n"
            "    return BreadthFirstSearchPruned(value, pred, exhausted, stop_at_memory_or_bool);"
        )
        older = (
            "    // A value returned by a global memory operation can name a different\n"
            "    // storage buffer. Do not select the descriptor used to read that value.\n"
            "    // The resolver is applied to the root and every operand, before the\n"
            "    // shared exhausted-subgraph cache, in both bias domains.\n"
            "    const auto stop_at_memory = [](IR::Value operand) {\n"
            "        if (!operand.IsImmediate() && IsGlobalMemory(*operand.InstRecursive())) {\n"
            "            return IR::Value{};\n"
            "        }\n"
            "        return operand;\n"
            "    };\n"
            "    return BreadthFirstSearchPruned(value, pred, exhausted, stop_at_memory);"
        )
        if source.count(newer) == 1:
            source = source.replace(newer, older, 1)
        # Reviewed lot82 fail-closed SSBO tracking: reverse only this delta
        # before the exact pre-fail-closed storage-budget receipts.
        for newer, older in (
            ("    if (!low_addr_info) {\n"
             "        throw NotImplementedException(\"Storage buffer failed to track low address\");\n"
             "    }\n",
             "    if (!low_addr_info) {\n"
             "        // Failed to track the low address, use NVN fallbacks\n"
             "        return;\n"
             "    }\n"),
            ("        if (!storage_buffer) {\n"
             "            throw NotImplementedException(\"Storage buffer failed to track\");\n"
             "        }\n",
             "        if (!storage_buffer) {\n"
             "            // If that also fails, use NVN fallbacks\n"
             "            if (info.tracking_warnings++ < 4) {\n"
             "                LOG_WARNING(Shader, \"Storage buffer failed to track, using global memory fallbacks\");\n"
             "            }\n"
             "            return;\n"
             "        }\n"),
            ("    const std::optional<LowAddrInfo> low_addr{TrackLowAddress(&inst)};\n"
             "    if (!low_addr) {\n"
             "        throw NotImplementedException(\"Storage buffer offset low address could not be tracked\");\n"
             "    }\n"
             "    offset = low_addr->value;\n"
             "    if (low_addr->imm_offset != 0) {\n"
             "        offset = ir.IAdd(offset, ir.Imm32(low_addr->imm_offset));\n"
             "    }\n",
             "    if (const std::optional<LowAddrInfo> low_addr{TrackLowAddress(&inst)}) {\n"
             "        offset = low_addr->value;\n"
             "        if (low_addr->imm_offset != 0) {\n"
             "            offset = ir.IAdd(offset, ir.Imm32(low_addr->imm_offset));\n"
             "        }\n"
             "    } else {\n"
             "        offset = ir.UConvert(32, IR::U64{inst.Arg(0)});\n"
             "    }\n"),
        ):
            count = source.count(newer)
            if count == 0:
                continue
            assert count == 1, (name, newer)
            source = source.replace(newer, older, 1)
        # Reviewed lot77 diagnostic throttle: reverse only this delta before
        # the exact pre-throttle storage-budget receipts.
        for newer, older in (
            ("    std::unordered_set<const IR::Inst*> unbiased_exhausted;\n"
             "    // A large native shader can reach tens of thousands of global memory\n"
             "    // instructions. Log the first few fallbacks only; one warning per\n"
             "    // instruction flooded console logs and slowed shader compilation.\n"
             "    u32 tracking_warnings{};\n",
             "    std::unordered_set<const IR::Inst*> unbiased_exhausted;\n"),
            ("            if (info.tracking_warnings++ < 4) {\n"
             "                LOG_WARNING(Shader, \"Storage buffer failed to track, using global memory fallbacks\");\n"
             "            }\n",
             "            LOG_WARNING(Shader, \"Storage buffer failed to track, using global memory fallbacks\");\n"),
            ("        if (info.tracking_warnings++ < 4) {\n"
             "            LOG_WARNING(Shader, \"Storage buffer tracked without bias, index {} offset {}\",\n"
             "                        storage_buffer->index, storage_buffer->offset);\n"
             "        }\n",
             "        LOG_WARNING(Shader, \"Storage buffer tracked without bias, index {} offset {}\",\n"
             "                    storage_buffer->index, storage_buffer->offset);\n"),
        ):
            count = source.count(newer)
            if count == 0:
                continue
            assert count == 1, (name, newer)
            source = source.replace(newer, older, 1)
    source = restore_dual_vertex_storage_budget(name, source)
    receipt = STAGE_STORAGE_BUDGET_RECEIPTS.get(name.split('/')[-1])
    if receipt is None:
        return source
    previous, current, edits = receipt
    if blob(source.encode()) != current:
        return source
    for newer, older in edits:
        assert source.count(newer) == 1, (name, newer)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == previous, (name, 'stage storage budget inverse')
    return source

# Undo only the exact, audited host-view-range addition before historical
# R23/QMD texture-owner receipts. Shipping C++ is never modified by this inverse;
# predecessor identity remains enforced byte for byte.
def restore_host_view_range_owner(name, source):
    if name.split('/')[-1] != "vk_texture_cache.h":
        return source
    current = blob(source.encode())
    before = "57ae50a7d0295d6d9f98f7f8f121e1e03418a03f"
    after = "5a1c63de8aa069a578a7f902b450bba5b83f34ae"
    if current == before:
        return source
    if current != after:
        return source  # Historical receipt below still rejects unknown successors.
    added = (
        "    // Host-only bounds for Vulkan views; never rewrite the guest texture range.\n"
        "    std::optional<VideoCommon::SubresourceRange> host_view_range;\n"
    )
    assert source.count(added) == 1, ('host view range inverse drift', name)
    restored = source.replace(added, "", 1)
    assert blob(restored.encode()) == before, ('host view range predecessor drift', name)
    return restored

# Preserve the immutable packed-R16/FC27 predecessor after the bounded
# first-use shader-rejection diagnostic was added to the active PS5 cache.
# Only the exact reviewed successor is reversible. Unknown edits still fail
# the historical receipt below; its expected SHAs and hunks are unchanged.
def restore_shader_reject_reason(name, source):
    if name != "vk_pipeline_cache_cost.cpp":
        return source
    before = "4f6f13318f27436a04964bcb98e8fee3b720db7e"
    after = "24030483f32a7864c7901eb3c6b37294437144a2"
    digest = blob(source.encode())
    if digest == before or digest != after:
        return source

    helper_start = "// The normal LOG_ERROR shader exceptions are absent from quiet PS5 captures.\n"
    helper_end = "#endif\n#ifdef PS5_NATIVE\n// Keep the OPTIONAL graphics optimizer"
    assert source.count(helper_start) == 1, ("shader reason helper drift", name)
    assert source.count(helper_end) == 1, ("shader reason helper suffix drift", name)
    start = source.index(helper_start)
    stop = source.index(helper_end, start)
    assert start < stop, ("shader reason helper order drift", name)
    source = source[:start] + source[stop:]

    graphics_added = (
        "    // Retain NS1 guest translation failures; native Ampere has its own\n"
        "    // authenticated diagnostics. Never spend the cap on unrelated NS2 titles.\n"
        "    if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()\n"
        "             .CaptureGraphicsTicket(maxwell3d))\n"
        "        ReportNativeShaderException(\"graphics\", key.Hash(), exception);\n"
    )
    compute_added = (
        "#ifdef PS5_NATIVE\n"
        "    ReportNativeShaderException(\"compute\", key.Hash(), exception);\n"
        "#endif\n"
    )
    assert source.count(graphics_added) == 1, ("shader graphics reject inverse drift", name)
    assert source.count(compute_added) == 1, ("shader compute reject inverse drift", name)
    source = source.replace(graphics_added, "", 1).replace(compute_added, "", 1)
    assert blob(source.encode()) == before, ("shader reason predecessor drift", name)
    return source

# Strict inverse of native quiet-mode shader key guards. The pinned
# diagnostic remains tested, and non-matching future sources still fail.
def restore_quiet_shader_hash_owner(name, source):
    if name != "vk_pipeline_cache_cost.cpp" or blob(source.encode()) != "3ed746ed9a037fac2c33e832ec4489e6c91bb64e":
        return source
    for newer, older in [["    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed) &&\n        !Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()\n             .CaptureGraphicsTicket(maxwell3d))\n        ReportNativeShaderException(\"graphics\", key.Hash(), exception);","    if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()\n             .CaptureGraphicsTicket(maxwell3d))\n        ReportNativeShaderException(\"graphics\", key.Hash(), exception);"],["    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed))\n        ReportNativeShaderException(\"compute\", key.Hash(), exception);","    ReportNativeShaderException(\"compute\", key.Hash(), exception);"]]:
        assert source.count(newer) == 1, ("quiet shader hash owner drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == "24030483f32a7864c7901eb3c6b37294437144a2", ("quiet shader hash predecessor drift", name)
    return source

def restore_fc27_error_receipt(name: str, source: str)->str:
    """Reverse ONLY the reviewed per-PipelineCache diagnostic successor.

    Keep the historical packed-R16 source oracle strict: verify complete
    source blobs on both sides, then give its unchanged reverse routine the
    byte-identical predecessor. This never edits the shipping owner.
    """
    if name != "vk_pipeline_cache_cost.cpp":
        return source
    predecessor = "75627a0cdcb65a97814047b9610e8377c7eb94ef"
    successor = "6a4c480c4c457b28924a47b9e7e7b25f31601d39"
    current = blob(source.encode())
    if current == predecessor:
        return source
    assert current == successor, ("unreviewed FC27 reporter source", name, current)
    replacements = (
        (
            "void ReportNativeShaderException(std::atomic<unsigned>& reported, const char* kind, u64 key,",
            "void ReportNativeShaderException(const char* kind, u64 key,"
        ),
        (
            "    // This cache lifetime owns its own bounded report budget. FC27 had 55\n"
            "    // distinct failed graphics first uses; 24 process-global receipts were\n"
            "    // insufficient even for one run and concealed the remaining causes.\n"
            "    if (reported.fetch_add(1, std::memory_order_relaxed) >= 128) return;",
            "    static std::atomic<unsigned> reported{0};\n"
            "    if (reported.fetch_add(1, std::memory_order_relaxed) >= 24) return;"
        ),
        (
            'ReportNativeShaderException(shader_error_receipts, "graphics", key.Hash(), exception);',
            'ReportNativeShaderException("graphics", key.Hash(), exception);'
        ),
        (
            'ReportNativeShaderException(shader_error_receipts, "compute", key.Hash(), exception);',
            'ReportNativeShaderException("compute", key.Hash(), exception);'
        ),
    )
    for newer, older in replacements:
        assert source.count(newer) == 1, ("FC27 reporter reverse hunk drift", name, newer)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == predecessor, ("FC27 reporter predecessor drift", name, blob(source.encode()))
    return source


def restore_fc27_masked_dead_cbuf_pair(name, source):
    """Undo only the reviewed partial AND-word canonicalization for old receipts.

    Never skip a source hash: an unreviewed shader edit must remain rejected.
    """
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "7458a584cfe6782439fe33aa3b12584d2aedc106"
    successor = "12cb474450614932b129648e35ce639d4376f0d1"
    if blob(source.encode()) != successor:
        return source
    newer = "        // AND may eliminate exactly one side of a reflected CBUF pair.\n        // Canonicalize it before Phi/Select compares descriptor identities.\n        // An entirely constant/masked pair keeps its original CBUF owner:\n        // reducing that case to an immediate loses TIC reflection provenance.\n        if (lhs->has_secondary && (VariableHandleBits(*lhs) & ~lhs->literal_bits) != 0) {\n            return PruneDeadHandlePair(*lhs);\n        }\n"
    assert source.count(newer) == 1, ("masked CBUF inverse hunk drift", name)
    prior = source.replace(newer, "", 1)
    assert blob(prior.encode()) == predecessor, (
        "masked CBUF predecessor drift", name, blob(prior.encode()))
    return prior


def restore_fc27_fixed_cbuf_or_canonicalization(name, source):
    """Undo reviewed fixed-CBUF OR total-order repair on a sealed audit copy."""
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "7a84ffdeb3e04818e0b0067d862f8c2104055d15"
    successor = "7458a584cfe6782439fe33aa3b12584d2aedc106"
    if blob(source.encode()) != successor:
        return source
    newer = "        // Fixed CBUF words must also have a *total* order. The old\n        // (lhs shift != 0 || lhs bank > rhs bank || lhs offset > rhs offset)\n        // rule could swap BOTH A|B and B|A, leaving opposite Phi arms\n        // with different descriptor identities despite identical guest bits.\n        (!lhs_dynamic && !rhs_dynamic &&\n         std::tie(lhs->shift_left, lhs->index, lhs->offset, lhs->primary_mask) >\n         std::tie(rhs->shift_left, rhs->index, rhs->offset, rhs->primary_mask))"
    older = "        (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&\n         (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))"
    assert source.count(newer) == 1, ("fixed OR order inverse hunk drift", name)
    prior = source.replace(newer, older, 1)
    assert blob(prior.encode()) == predecessor, ("fixed OR order predecessor drift", name, blob(prior.encode()))
    return prior


def restore_fc27_effective_phi_mask(name, source):
    """Reverse only the exact newer Phi mask-equivalence source successor."""
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "10f45639ee86d61f84ac2d3f75ea0df5d78b0a96"
    successor = "7a84ffdeb3e04818e0b0067d862f8c2104055d15"
    if blob(source.encode()) != successor:
        return source
    newer = "// Descriptor handles are modulo-32-bit words. Bits shifted out of that word,\n// or already forced to one by the same literal, cannot distinguish two\n// otherwise identical CBUF expressions. The actual *source bit* must still\n// match: (x & 1) << 1 is NOT equivalent to (x & 2).\nbool SameEffectiveHandleTerm(u32 mask_a, u32 shift_a,\n                             u32 mask_b, u32 shift_b, u32 literal_bits) {\n    const u32 lhs = TransformTextureHandleWord(~0U, mask_a, shift_a) & ~literal_bits;\n    const u32 rhs = TransformTextureHandleWord(~0U, mask_b, shift_b) & ~literal_bits;\n    // Distinct shifts can only be equivalent for every input word when\n    // neither contributes any live bit. Otherwise the source bit differs.\n    return lhs == rhs && (lhs == 0 || shift_a == shift_b);\n}\n\nbool SameHandleExpression(const ConstBufferAddr& a, const ConstBufferAddr& b) {\n    // Do not infer identity from a currently cached descriptor value. Both\n    // branches must read the exact same guest words and dynamic array index.\n    if (a.index != b.index || a.offset != b.offset ||\n        !SameHandleDynamicOffset(a.dynamic_offset, b.dynamic_offset) ||\n        a.count != b.count || a.literal_bits != b.literal_bits ||\n        a.has_secondary != b.has_secondary ||\n        !SameEffectiveHandleTerm(a.primary_mask, a.shift_left,\n                                 b.primary_mask, b.shift_left, a.literal_bits)) {\n        return false;\n    }\n    return !a.has_secondary ||\n           (a.secondary_index == b.secondary_index &&\n            a.secondary_offset == b.secondary_offset &&\n            a.secondary_is_dynamic == b.secondary_is_dynamic &&\n            SameEffectiveHandleTerm(a.secondary_mask, a.secondary_shift_left,\n                                    b.secondary_mask, b.secondary_shift_left, a.literal_bits));\n}\n\n"
    older = "bool SameHandleExpression(const ConstBufferAddr& a, const ConstBufferAddr& b) {\n    return SameHandlePrimarySource(a, b) && a.count == b.count &&\n           a.primary_mask == b.primary_mask && a.literal_bits == b.literal_bits &&\n           a.has_secondary == b.has_secondary &&\n           (!a.has_secondary ||\n            (a.secondary_index == b.secondary_index && a.secondary_offset == b.secondary_offset &&\n             a.secondary_shift_left == b.secondary_shift_left && a.secondary_mask == b.secondary_mask &&\n             a.secondary_is_dynamic == b.secondary_is_dynamic));\n}\n\n"
    assert source.count(newer) == 1, ("mask Phi inverse hunk drift", name)
    prior = source.replace(newer, older, 1)
    assert blob(prior.encode()) == predecessor, ("mask Phi predecessor drift", name, blob(prior.encode()))
    return prior


def restore_fc27_select_phi_identity(name, source):
    """Undo only the reviewed pure identical-arm SelectU32 backedge before
    every earlier whole-file SHA-gated FC27 shader predecessor is replayed.
    Unknown source revisions must remain rejected by the historic chain.
    """
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "ad32aa5709b5c00a0b5245f9cd0ee7556b544a84"
    successor = "10f45639ee86d61f84ac2d3f75ea0df5d78b0a96"
    if blob(source.encode()) != successor:
        return source
    select_case = (
        "        case IR::Opcode::SelectU32: {\n"
        "            // A select with identical SSA arms is the same value for either\n"
        "            // condition, even when the condition is dynamic. In particular,\n"
        "            // Select(cond, Phi, Phi) is a neutral loop backedge, not a\n"
        "            // cyclic texture descriptor requiring a second handle source.\n"
        "            const IR::Value lhs = source->Arg(1).Resolve();\n"
        "            const IR::Value rhs = source->Arg(2).Resolve();\n"
        "            if (lhs != rhs) return false;\n"
        "            incoming = lhs;\n"
        "            break;\n"
        "        }\n"
    )
    assert source.count(select_case) == 1, (
        "unreviewed Select-Phi inverse hunk",name)
    restored = source.replace(select_case,"",1)
    assert blob(restored.encode()) == predecessor, (
        "Select-Phi immediate historical predecessor drift",name,blob(restored.encode()))
    return restored


def restore_fc27_zero_mask_provenance_v2(name, source):
    """Reverse only the selected CBUF-provenance-preserving zero mask successor."""
    if name != "texture_pass.cpp":
        return source
    predecessor = "eb1a18bf741aa4e0f45308e46567e5b746fe5b33"
    successor = "bb0a008d046889822d40cb1552c76d33d5759522"
    digest = blob(source.encode())
    if digest == predecessor:
        return source
    assert digest == successor, ("unreviewed zero-mask provenance owner", name, digest)
    new_tracker = "        // Even a zero-masked handle must retain its CBUF source for\n        // descriptor reflection and TIC identity. Track valid descriptors\n        // normally, and short-circuit ONLY an exact proven zero mask when\n        // the irrelevant SSA dependency is a known deterministic cycle.\n        std::optional<ConstBufferAddr> lhs;\n        try {\n            lhs = TrackCached(op1, env, host_info, block);\n        } catch (const NotImplementedException& exception) {\n            if (op2.IsImmediate() && op2.U32() == 0 &&\n                std::string_view{exception.what()} ==\n                    \"Cyclic bindless handle expression is not implemented\") {\n                return LiteralHandle(0);\n            }\n            throw;\n        }"
    old_tracker = "        std::optional lhs{TrackCached(op1, env, host_info, block)};"
    new_entry = "        if (op1.IsImmediate()) {\n            std::swap(op1, op2);\n        }\n        if (!op2.IsImmediate() && !op1.IsImmediate()) {"
    old_entry = "        if (op1.IsImmediate()) {\n            std::swap(op1, op2);\n        }\n        // A mask proven zero after the block-aware Phi/select/vector resolver\n        // annihilates this handle. Do not descend into an unrelated cyclic\n        // SSA operand that cannot affect the result. No CBUF value is frozen.\n        if (op2.IsImmediate() && op2.U32() == 0) {\n            return LiteralHandle(0);\n        }\n        if (!op2.IsImmediate() && !op1.IsImmediate()) {"
    assert source.count(new_tracker) == 1 and old_tracker not in source, ("zero-mask tracker drift", name)
    source = source.replace(new_tracker, old_tracker, 1)
    assert source.count(new_entry) == 1 and old_entry not in source, ("zero-mask entry drift", name)
    source = source.replace(new_entry, old_entry, 1)
    added_header = "#include <optional>\n#include <string_view>\n"
    old_header = "#include <optional>\n"
    assert source.count(added_header) == 1, ("zero-mask added header drift", name)
    source = source.replace(added_header, old_header, 1)
    assert blob(source.encode()) == predecessor, ("zero-mask provenance inverse mismatch", name)
    return source


def restore_fc27_contextual_zero_mask(name, source):
    """Precisely reverse an exact selected contextual AND-zero fix for legacy receipts."""
    if name != "texture_pass.cpp":
        return source
    predecessor = "7c81c867921e61848252dc1b44ace012a9e0e8d5"
    successor = "eb1a18bf741aa4e0f45308e46567e5b746fe5b33"
    digest = blob(source.encode())
    if digest == predecessor:
        return source
    assert digest == successor, ("unreviewed bindless context owner", name, digest)
    new_hunk = "        if (op1.IsImmediate()) {\n            std::swap(op1, op2);\n        }\n        // A mask proven zero after the block-aware Phi/select/vector resolver\n        // annihilates this handle. Do not descend into an unrelated cyclic\n        // SSA operand that cannot affect the result. No CBUF value is frozen.\n        if (op2.IsImmediate() && op2.U32() == 0) {\n            return LiteralHandle(0);\n        }\n        if (!op2.IsImmediate() && !op1.IsImmediate()) {"
    old_hunk = "        if (op1.IsImmediate()) {\n            std::swap(op1, op2);\n        }\n        if (!op2.IsImmediate() && !op1.IsImmediate()) {"
    assert source.count(new_hunk) == 1 and old_hunk not in source, ("zero-mask hunk drift", name)
    restored = source.replace(new_hunk, old_hunk, 1)
    assert blob(restored.encode()) == predecessor, ("zero-mask inverse mismatch", name)
    return restored


def restore_fc27_self_subtraction(name, source):
    """Audit-only inverse: preserve the historical IR oracle exactly."""
    if name != "constant_propagation_pass.cpp":
        return source
    predecessor = "6f9d4367849c1a6877d270443f7f0dbbcb640f6d"
    successor = "778db5835f835a4c007f9122cc4c14b85a95f7c3"
    digest = blob(source.encode())
    if digest == predecessor:
        return source
    assert digest == successor, ("unreviewed Maxwell ISub32 owner", name, digest)
    added = "    // x - x is exactly zero for any 32-bit SSA value, including changing CBUF\n    // sources and loop-carried values. Never fold through a carry/overflow\n    // pseudo-operation that still depends on this instruction.\n    if (inst.HasAssociatedPseudoOperation()) return;\n    if (inst.Arg(0).Resolve() == inst.Arg(1).Resolve()) {\n        inst.ReplaceUsesWith(IR::Value{u32{0}});\n        return;\n    }\n"
    assert source.count(added) == 1, ("Maxwell ISub32 inverse hunk drift", name)
    restored = source.replace(added, "", 1)
    assert blob(restored.encode()) == predecessor, ("Maxwell ISub32 predecessor drift", name)
    return restored


def restore_fc27_or_xor(name, source):
    """Precisely reverse the selected algebraic OR/XOR fold for historical oracles."""
    if name != "constant_propagation_pass.cpp":
        return source
    predecessor = "b9fc38084037097a7f086e479ee0ab2aa69e1688"
    successor = "6f9d4367849c1a6877d270443f7f0dbbcb640f6d"
    digest = blob(source.encode())
    if digest == predecessor:
        return source
    assert digest == successor, ("unreviewed OR/XOR owner", name, digest)
    new_functions = "// Proven 32-bit identities must be canonical before TexturePass recursively\n// tracks bindless handle SSA. No CBUF snapshot specialization is involved;\n// never replace instructions carrying associated pseudo-operations.\nvoid FoldBitwiseOr32(IR::Inst& inst) {\n    if (FoldWhenAllImmediates(inst, [](u32 a, u32 b) { return a | b; })) {\n        return;\n    }\n    if (inst.HasAssociatedPseudoOperation()) return;\n    const IR::Value lhs{inst.Arg(0).Resolve()};\n    const IR::Value rhs{inst.Arg(1).Resolve()};\n    if (lhs == rhs) {\n        inst.ReplaceUsesWith(lhs);\n        return;\n    }\n    for (size_t arg = 0; arg < 2; ++arg) {\n        const IR::Value word{inst.Arg(arg).Resolve()};\n        if (!word.IsImmediate()) continue;\n        if (word.U32() == ~u32{0}) {\n            inst.ReplaceUsesWith(IR::Value{~u32{0}});\n            return;\n        }\n        if (word.U32() == 0) {\n            inst.ReplaceUsesWith(inst.Arg(1 - arg));\n            return;\n        }\n    }\n}\n\nvoid FoldBitwiseXor32(IR::Inst& inst) {\n    if (FoldWhenAllImmediates(inst, [](u32 a, u32 b) { return a ^ b; })) {\n        return;\n    }\n    if (inst.HasAssociatedPseudoOperation()) return;\n    const IR::Value lhs{inst.Arg(0).Resolve()};\n    const IR::Value rhs{inst.Arg(1).Resolve()};\n    if (lhs == rhs) {\n        inst.ReplaceUsesWith(IR::Value{u32{0}});\n        return;\n    }\n    for (size_t arg = 0; arg < 2; ++arg) {\n        const IR::Value word{inst.Arg(arg).Resolve()};\n        if (word.IsImmediate() && word.U32() == 0) {\n            inst.ReplaceUsesWith(inst.Arg(1 - arg));\n            return;\n        }\n    }\n}\n\n"
    assert source.count(new_functions) == 1, ("OR/XOR helper drift", name)
    source = source.replace(new_functions, "", 1)
    replacements = (
        ("    case IR::Opcode::BitwiseOr32:\n        return FoldBitwiseOr32(inst);", "    case IR::Opcode::BitwiseOr32:\n        FoldWhenAllImmediates(inst, [](u32 a, u32 b) { return a | b; });\n        return;"),
        ("    case IR::Opcode::BitwiseXor32:\n        return FoldBitwiseXor32(inst);", "    case IR::Opcode::BitwiseXor32:\n        FoldWhenAllImmediates(inst, [](u32 a, u32 b) { return a ^ b; });\n        return;"),
    )
    for newer, older in replacements:
        assert source.count(newer) == 1 and older not in source, ("OR/XOR dispatch drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == predecessor, ("OR/XOR inverse mismatch", name)
    return source


def restore_fc27_neutral_and32(name, source):
    """Review only the exact live neutral AND32 successor; restore historic oracle bytes."""
    if name != "constant_propagation_pass.cpp":
        return source
    predecessor = "debf2185642e6b16b0b910d8cb65fae4be328113"
    successor = "b9fc38084037097a7f086e479ee0ab2aa69e1688"
    digest = blob(source.encode())
    if digest == predecessor:
        return source
    assert digest == successor, ("unreviewed AND32 owner", name, digest)
    newer = "// A dynamic word masked to zero is independent of every Phi or memory load\n// feeding it. Canonicalize it before TexturePass traces bindless handle SSA;\n// the prior all-immediate-only fold left cycles that can never affect the handle.\n// The no-pseudo guard preserves the instruction's flags/side effects contract.\nvoid FoldBitwiseAnd32(IR::Inst& inst) {\n    if (FoldWhenAllImmediates(inst, [](u32 a, u32 b) { return a & b; })) {\n        return;\n    }\n    if (inst.HasAssociatedPseudoOperation()) return;\n    const IR::Value lhs{inst.Arg(0).Resolve()};\n    const IR::Value rhs{inst.Arg(1).Resolve()};\n    if (lhs == rhs) {\n        inst.ReplaceUsesWith(lhs);\n        return;\n    }\n    for (size_t arg = 0; arg < 2; ++arg) {\n        const IR::Value mask{inst.Arg(arg).Resolve()};\n        if (!mask.IsImmediate()) continue;\n        if (mask.U32() == 0) {\n            inst.ReplaceUsesWith(IR::Value{u32{0}});\n            return;\n        }\n        if (mask.U32() == ~u32{0}) {\n            inst.ReplaceUsesWith(inst.Arg(1 - arg));\n            return;\n        }\n    }\n}\n\n"
    older = ""
    assert source.count(newer) == 1, ("AND32 helper inverse drift", name)
    source = source.replace(newer, older, 1)
    new_case = "    case IR::Opcode::BitwiseAnd32:\n        return FoldBitwiseAnd32(inst);"
    old_case = "    case IR::Opcode::BitwiseAnd32:\n        FoldWhenAllImmediates(inst, [](u32 a, u32 b) { return a & b; });\n        return;"
    assert source.count(new_case) == 1 and old_case not in source
    source = source.replace(new_case, old_case, 1)
    assert blob(source.encode()) == predecessor, ("AND32 predecessor drift", name)
    return source


def restore_fc27_idempotent_masked_phi(name, source):
    # The reviewed compiler successor is reversed ONLY on its whole-file SHA.
    # This preserves historical shader receipts and does not waive new code.
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    if blob(source.encode()) != "ad32aa5709b5c00a0b5245f9cd0ee7556b544a84":
        return source
    newer = "// A loop applying an AND/OR mask does not change the descriptor if EVERY\n// initial value already satisfies that mask. This is a fixed-point proof,\n// not a fallback to the first reachable CBUF. Only a two-arm Phi with one\n// direct masked backedge and an explicitly constrained seed is supported.\nbool IsIdempotentMaskedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {\n    if (phi->NumArgs() != 2) return false;\n    const auto* operation = incoming.TryInstRecursive();\n    if (!operation) return false;\n    const auto opcode = operation->GetOpcode();\n    if (opcode != IR::Opcode::BitwiseAnd32 &&\n        opcode != IR::Opcode::BitwiseOr32) return false;\n    const auto lhs = operation->Arg(0).Resolve();\n    const auto rhs = operation->Arg(1).Resolve();\n    const IR::Value constant = lhs.IsImmediate() ? lhs : rhs;\n    const IR::Value value = lhs.IsImmediate() ? rhs : lhs;\n    if (!constant.IsImmediate() || constant.Type() != IR::Type::U32 ||\n        !IsUnchangedPhiBackedge(value, phi)) return false;\n    const u32 fixed_bits = constant.U32();\n    const auto seed_satisfies = [&](IR::Value seed) {\n        seed = seed.Resolve();\n        if (seed.IsImmediate()) {\n            if (seed.Type() != IR::Type::U32) return false;\n            const u32 raw = seed.U32();\n            return opcode == IR::Opcode::BitwiseAnd32\n                ? (raw & ~fixed_bits) == 0\n                : (raw & fixed_bits) == fixed_bits;\n        }\n        const auto* source = seed.TryInstRecursive();\n        if (!source || source->GetOpcode() != opcode) return false;\n        const auto a = source->Arg(0).Resolve();\n        const auto b = source->Arg(1).Resolve();\n        const IR::Value seed_constant = a.IsImmediate() ? a : b;\n        const IR::Value seed_value = a.IsImmediate() ? b : a;\n        if (!seed_constant.IsImmediate() ||\n            seed_constant.Type() != IR::Type::U32 ||\n            seed_value.IsImmediate()) return false;\n        const u32 seed_bits = seed_constant.U32();\n        return opcode == IR::Opcode::BitwiseAnd32\n            ? (seed_bits & ~fixed_bits) == 0\n            : (seed_bits & fixed_bits) == fixed_bits;\n    };\n    u32 backedges{};\n    for (size_t arg = 0; arg < phi->NumArgs(); ++arg) {\n        const auto candidate = phi->Arg(arg).Resolve();\n        if (candidate.TryInstRecursive() == operation) {\n            ++backedges;\n        } else if (!seed_satisfies(candidate)) {\n            return false;\n        }\n    }\n    return backedges == 1;\n}\n\n"
    newer_call = "if (IsUnchangedPhiBackedge(inst->Arg(arg), inst) ||\n                IsIdempotentMaskedPhiBackedge(inst->Arg(arg), inst)) continue;"
    older_call = "if (IsUnchangedPhiBackedge(inst->Arg(arg), inst)) continue;"
    assert source.count(newer) == 1 and source.count(newer_call) == 1
    predecessor = source.replace(newer, "", 1).replace(newer_call, older_call, 1)
    assert blob(predecessor.encode()) == "8599f57d94dae6124298c77d13038ea78e3b583f", (
        "Unreviewed idempotent masked Phi predecessor", blob(predecessor.encode()))
    return predecessor


def restore_fc27_track_exception_reason(name, source):
    # Reconstruct the exact sealed predecessor, without masking unrelated
    # compiler changes or broadening historical allowlists.
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    if blob(source.encode()) != "df566478c3f6ca63b213c0cf1c0be25d6ffcbf08":
        return source
    newer = 'throw NotImplementedException("Cyclic bindless handle expression is not implemented");'
    older = 'throw NotImplementedException("Cyclic bindless handle expression");'
    assert source.count(newer) == 1
    predecessor = source.replace(newer, older, 1)
    assert blob(predecessor.encode()) == "8599f57d94dae6124298c77d13038ea78e3b583f", (
        "Unreviewed TrackCached exception predecessor", blob(predecessor.encode()))
    return predecessor


def restore_fc27_wide_cbuf_lane(name, source):
    # Recover the exact preceding reviewed texture owner on an audit COPY.
    # This preserves the sealed historical SPIR-V/texture receipt unchanged.
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    # Review the later correction to the original eight-byte array extent.
    if blob(source.encode()) == "8599f57d94dae6124298c77d13038ea78e3b583f":
        current = "            if (element.U32() == 1) {\n                // Both lanes share the original eight-byte CBUF read and\n                // its array extent. Each upper word occupies bytes [4,8)\n                // within the very same entry; applying an extra eight-byte\n                // bound after +4 would falsely discard the final valid entry.\n                word->offset += 4U;\n            }"
        predecessor = "            if (element.U32() == 1) {\n                word->offset += 4U;\n                if (!word->dynamic_offset.IsEmpty()) {\n                    // The upper lane starts four bytes later in each pair;\n                    // recompute the bounded table extent from that address.\n                    const u32 size_shift = DynamicDescriptorSizeShift(word->dynamic_offset);\n                    const u32 sampled_limit = (std::max)(\n                        1U, (std::min)(host_info.max_per_stage_descriptor_sampled_images,\n                                        host_info.max_descriptor_set_sampled_images));\n                    const u32 resource_limit = (std::max)(1U, host_info.max_per_stage_resources);\n                    word->count = (std::min)(\n                        DynamicDescriptorCount(word->offset, size_shift,\n                            (std::min)({DESCRIPTOR_MAX_COUNT, sampled_limit, resource_limit})),\n                        DynamicDescriptorIndexLimit(word->dynamic_offset, size_shift));\n                }\n            }"
        assert source.count(current) == 1
        source = source.replace(current, predecessor, 1)
        assert blob(source.encode()) == "c37a0dde0c9e54e86c3fb95788e9f13b42c87f1a", (
            "Unreviewed wide CBUF upper-lane extent predecessor", blob(source.encode()))
    if blob(source.encode()) != "c37a0dde0c9e54e86c3fb95788e9f13b42c87f1a":
        return source
    new = "    case IR::Opcode::CompositeExtractU32x2: {\n        // The two words of GetCbufU32x2 come from the original guest byte\n        // offset and that offset + 4. Reflect exactly the selected word;\n        // never use the other lane's TIC identity. Refuse indirect vectors.\n        const auto element = inst->Arg(1).Resolve();\n        const auto* source = inst->Arg(0).TryInstRecursive();\n        if (element.IsImmediate() && element.U32() < 2 && source &&\n            source->GetOpcode() == IR::Opcode::GetCbufU32x2) {\n            auto word = TryGetConstBuffer(source, env, host_info, block);\n            if (!word) return std::nullopt;\n            if (element.U32() == 1) {\n                word->offset += 4U;\n                if (!word->dynamic_offset.IsEmpty()) {\n                    // The upper lane starts four bytes later in each pair;\n                    // recompute the bounded table extent from that address.\n                    const u32 size_shift = DynamicDescriptorSizeShift(word->dynamic_offset);\n                    const u32 sampled_limit = (std::max)(\n                        1U, (std::min)(host_info.max_per_stage_descriptor_sampled_images,\n                                        host_info.max_descriptor_set_sampled_images));\n                    const u32 resource_limit = (std::max)(1U, host_info.max_per_stage_resources);\n                    word->count = (std::min)(\n                        DynamicDescriptorCount(word->offset, size_shift,\n                            (std::min)({DESCRIPTOR_MAX_COUNT, sampled_limit, resource_limit})),\n                        DynamicDescriptorIndexLimit(word->dynamic_offset, size_shift));\n                }\n            }\n            return word;\n        }\n        throw NotImplementedException(\"Bindless handle from unresolved wide load\");\n    }"
    old = "    case IR::Opcode::CompositeExtractU32x2: {\n        // A wide CBUF load needs its original eight-byte span and lane.\n        // Preserve the historical low lane only for the exact direct load;\n        // never fall through to a different word for lane one.\n        const auto element = inst->Arg(1).Resolve();\n        const auto* source = inst->Arg(0).TryInstRecursive();\n        if (element.IsImmediate() && element.U32() == 0 && source &&\n            source->GetOpcode() == IR::Opcode::GetCbufU32x2) {\n            return TryGetConstBuffer(source, env, host_info, block);\n        }\n        throw NotImplementedException(\"Bindless handle from unresolved wide load\");\n    }"
    assert source.count(new) == 1
    prior = source.replace(new, old, 1)
    assert blob(prior.encode()) == "bb0a008d046889822d40cb1552c76d33d5759522", (
        "Unreviewed wide CBUF lane predecessor", blob(prior.encode()))
    return prior


def restore_compute_first_use_lifetime_history(name, source):
    """Reverse four reviewed queued compute builder successors on an audit COPY.

    Live compute/graphics runtime stays unchanged. Protect the exact source
    chain and all historical CBUF reflection receipts against unreviewed drift.
    """
    if name.split("/")[-1] != "vk_compute_pipeline_cost.cpp":
        return source
    if blob(source.encode()) != "dd1404315b081979c9051d58163a38acad3cdaed":
        return source
    # Exact predecessor 270e459682aa90cc002d48f80d97a79232ec502a; no new revision is auto-accepted.
    for newer, older in (
        ("ComputePipeline::~ComputePipeline() {\n    // All backends can have a queued asynchronous Vulkan builder. Join its\n    // publication before destroying shader modules and pipeline layouts.\n    // The native path additionally needs to retire a stale worker ticket.\n    // Unlike inline pipelines, the native queued first-use path can still\n    // have an unclaimed worker callback when the cache evicts this object.\n    // Wait for its actual Vulkan builder, then close the worker lease.\n    if (!is_built.load(std::memory_order_acquire)) {\n        std::unique_lock lock{build_mutex};\n        build_condvar.wait(lock, [this] {\n            return is_built.load(std::memory_order_acquire);\n        });\n    }\n#ifdef PS5_NATIVE\n    {\n        std::scoped_lock lock{build_queue_lifetime->mutex};\n        build_queue_lifetime->destroyed = true;\n    }\n#endif\n}\n",
         "ComputePipeline::~ComputePipeline() {\n#ifdef PS5_NATIVE\n    // Unlike inline pipelines, the native queued first-use path can still\n    // have an unclaimed worker callback when the cache evicts this object.\n    // Wait for its actual Vulkan builder, then close the worker lease.\n    if (!is_built.load(std::memory_order_acquire)) {\n        std::unique_lock lock{build_mutex};\n        build_condvar.wait(lock, [this] {\n            return is_built.load(std::memory_order_acquire);\n        });\n    }\n    {\n        std::scoped_lock lock{build_queue_lifetime->mutex};\n        build_queue_lifetime->destroyed = true;\n    }\n#endif\n}\n"),
    ):
        assert source.count(newer) == 1, ("compute lease inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == "270e459682aa90cc002d48f80d97a79232ec502a", (
        "compute first-use predecessor drift", name, blob(source.encode()))
    # Exact predecessor 6d4d25412063e34a66c3d32ba0567d57a591a1e2; no new revision is auto-accepted.
    for newer, older in (
        ("thread_worker->QueueWork([this, lease = build_queue_lifetime] {\n                std::scoped_lock lock{lease->mutex};\n                // The GPU FIFO may have built the compute pipeline and\n                // freed its owner while this shader-work ticket was queued.\n                if (lease->destroyed) return;\n                RunBuild();\n            });\n",
         "thread_worker->QueueWork([this] { RunBuild(); });\n"),
        ("ComputePipeline::~ComputePipeline() {\n#ifdef PS5_NATIVE\n    // Unlike inline pipelines, the native queued first-use path can still\n    // have an unclaimed worker callback when the cache evicts this object.\n    // Wait for its actual Vulkan builder, then close the worker lease.\n    if (!is_built.load(std::memory_order_acquire)) {\n        std::unique_lock lock{build_mutex};\n        build_condvar.wait(lock, [this] {\n            return is_built.load(std::memory_order_acquire);\n        });\n    }\n    {\n        std::scoped_lock lock{build_queue_lifetime->mutex};\n        build_queue_lifetime->destroyed = true;\n    }\n#endif\n}\n\n",
         ""),
    ):
        assert source.count(newer) == 1, ("compute lease inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == "6d4d25412063e34a66c3d32ba0567d57a591a1e2", (
        "compute first-use predecessor drift", name, blob(source.encode()))
    # Exact predecessor dd6c58838a705fb1bf6b6d0c92f7989287f43186; no new revision is auto-accepted.
    for newer, older in (
        ("auto func{[this, shader_notify, pipeline_statistics\n#ifdef PS5_NATIVE\n               , counted_first_use = (thread_worker != nullptr)\n#endif\n               ] {",
         "auto func{[this, shader_notify, pipeline_statistics,\n               counted_first_use = (thread_worker != nullptr)] {"),
    ):
        assert source.count(newer) == 1, ("compute lease inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == "dd6c58838a705fb1bf6b6d0c92f7989287f43186", (
        "compute first-use predecessor drift", name, blob(source.encode()))
    # Exact predecessor 104e050c9825fa28570fcfd967580ca3820c55f8; no new revision is auto-accepted.
    for newer, older in (
        ("auto func{[this, shader_notify, pipeline_statistics,\n               counted_first_use = (thread_worker != nullptr)] {\n#ifdef PS5_NATIVE\n        // The GPU FIFO may claim RunBuild() while the original shader worker\n        // merely observes a claimed task. Keep compute in the priority\n        // backlog until the ACTUAL builder finishes or fails.\n        SCOPE_EXIT {\n            if (counted_first_use)\n                pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);\n        };",
         "auto func{[this, shader_notify, pipeline_statistics] {\n#ifdef PS5_NATIVE"),
        ("#ifdef PS5_NATIVE\n        pending_first_use_compute_builds.fetch_add(1, std::memory_order_release);\n        try {\n            thread_worker->QueueWork([this] { RunBuild(); });\n        } catch (...) {\n            pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);\n            throw;\n        }\n        build_handed_off = true;\n",
         "#ifdef PS5_NATIVE\n        pending_first_use_compute_builds.fetch_add(1, std::memory_order_release);\n        try {\n            thread_worker->QueueWork([this] {\n                SCOPE_EXIT {\n                    pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);\n                };\n                RunBuild();\n            });\n        } catch (...) {\n            pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);\n            throw;\n        }\n        build_handed_off = true;\n"),
    ):
        assert source.count(newer) == 1, ("compute lease inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == "104e050c9825fa28570fcfd967580ca3820c55f8", (
        "compute first-use predecessor drift", name, blob(source.encode()))
    return source


def restore_graphics_first_use_lease_history(name, source):
    """Reverse two exact PS5 Vulkan callback lifetime successors on an audit COPY.

    Keep both fixes in the active runtime. Historic descriptor/CBUF receipts
    must compare the original renderer source, not a recently changed owner.
    An unreviewed graphics source is not accepted by either reversal.
    """
    if name.split("/")[-1] != "vk_graphics_pipeline_cost.cpp":
        return source
    current = "be15200eb91579024db34727653df383e0a42232"
    post_first_use = "92c22c742f5eace3ddfe95ffdab19b93089b7ae6"
    old_owner = "cb794656d0874c18320fcafa8542233edb0a6faf"
    if blob(source.encode()) != current:
        return source
    newer_worker = (
        "            worker_thread->QueueWork([this, lease = build_queue_lifetime] {\n"
        "                // Check the shared lease BEFORE any access to this pipeline:\n"
        "                // the GPU command worker may have completed this build and\n"
        "                // the cache may have destroyed its owner while we were queued.\n"
        "                std::scoped_lock lock{lease->mutex};\n"
        "                if (lease->destroyed) return;\n"
        "                RunBuild();\n"
        "            });"
    )
    simpler_worker = "            worker_thread->QueueWork([this] { RunBuild(); });"
    newer_destructor = (
        "#ifdef PS5_NATIVE\n"
        "    // A queued shader worker may still wake after is_built publication.\n"
        "    // Wait for a callback that started before teardown, then invalidate\n"
        "    // pending callbacks without dereferencing their captured stale 'this'.\n"
        "    {\n"
        "        std::scoped_lock lock{build_queue_lifetime->mutex};\n"
        "        build_queue_lifetime->destroyed = true;\n"
        "    }\n"
        "#endif\n"
    )
    assert source.count(newer_worker) == 1, ("lease callback inverse drift", name)
    assert source.count(newer_destructor) == 1, ("lease destructor inverse drift", name)
    source = source.replace(newer_worker, simpler_worker, 1)
    source = source.replace(newer_destructor, "", 1)
    assert blob(source.encode()) == post_first_use, (
        "lease callback source predecessor drift", name, blob(source.encode()))
    newer_builder_guard = (
        "        // A FIFO GPU callback can claim RunBuild() before the queued shader\n"
        "        // worker reaches it. Count the REAL builder until its callback ends,\n"
        "        // not an unclaimed queue ticket that may return without building.\n"
        "        // This scope guard only captures an immutable flag and a process-wide\n"
        "        // counter: is_built publication can let the owner destroy this object.\n"
        "        SCOPE_EXIT {\n"
        "            if (fast_first_runtime)\n"
        "                pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);\n"
        "        };\n"
    )
    older_worker = (
        "            worker_thread->QueueWork([this] {\n"
        "                SCOPE_EXIT {\n"
        "                    pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);\n"
        "                };\n"
        "                RunBuild();\n"
        "            });"
    )
    # Two identical one-line callbacks exist (native and desktop). Restore
    # only the native one, preserving the existing desktop implementation.
    native_worker = "        try {\n" + simpler_worker + "\n        } catch (...) {"
    assert source.count(newer_builder_guard) == 1
    assert source.count(native_worker) == 1
    source = source.replace(newer_builder_guard, "", 1)
    source = source.replace(native_worker,
                            "        try {\n" + older_worker + "\n        } catch (...) {", 1)
    assert blob(source.encode()) == old_owner, (
        "first-use counter source predecessor drift", name, blob(source.encode()))
    return source


def restore_fc27_proven_literal_phi(name, source):
    """Audit-only exact inverse of the three reviewed literal-Phi C++ hunks.

    No compiled source is changed; unknown predecessors must still fail
    the existing immutable shader receipts downstream.
    """
    if name != "texture_pass.cpp":
        return source
    predecessor = "12cb474450614932b129648e35ce639d4376f0d1"
    successor = "5dbbffc5e79c1b5c6f3c89dcc902747aa6a8c24d"
    if blob(source.encode()) == predecessor:
        return source
    if blob(source.encode()) != successor:
        return source
    for new, old in (
        ("\nstd::optional<u32> ConstantTextureHandleValue(const ConstBufferAddr& addr) {\n    // When every source bit is masked out (or forced to one), the handle\n    // no longer depends on the originating CBUF, array index, or table\n    // extent. Do not equate any still-live source words from different\n    // banks: that needs Lichii's full draw-time handle program.\n    if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)\n        return addr.offset;\n    const u32 primary = TransformTextureHandleWord(~0U, addr.primary_mask,\n                                                   addr.shift_left);\n    const u32 secondary = addr.has_secondary\n        ? TransformTextureHandleWord(~0U, addr.secondary_mask,\n                                     addr.secondary_shift_left)\n        : 0U;\n    if (((primary | secondary) & ~addr.literal_bits) != 0)\n        return std::nullopt;\n    return addr.literal_bits;\n}\n\nbool SameHandleExpression(const ConstBufferAddr& a, const ConstBufferAddr& b) {\n    const auto lhs_constant = ConstantTextureHandleValue(a);\n    const auto rhs_constant = ConstantTextureHandleValue(b);\n    if (lhs_constant || rhs_constant)\n        return lhs_constant && rhs_constant && *lhs_constant == *rhs_constant;\n", "bool SameHandleExpression(const ConstBufferAddr& a, const ConstBufferAddr& b) {\n"),
        ("        if (!chosen) throw NotImplementedException(\"Undefined bindless handle phi\");\n        // A dead-source CBUF is a literal handle, not a memory dependency.\n        // Lower it as such so Vulkan need not bind/read a discarded bank.\n        if (const auto constant = ConstantTextureHandleValue(*chosen))\n            return LiteralHandle(*constant);\n        return chosen;", "        if (!chosen) throw NotImplementedException(\"Undefined bindless handle phi\");\n        return chosen;"),
        ("        if (!lhs || !rhs || !SameHandleExpression(*lhs, *rhs))\n            throw NotImplementedException(\"Distinct bindless handle select arms\");\n        if (const auto constant = ConstantTextureHandleValue(*lhs))\n            return LiteralHandle(*constant);\n        return lhs;", "        if (!lhs || !rhs || !SameHandleExpression(*lhs, *rhs))\n            throw NotImplementedException(\"Distinct bindless handle select arms\");\n        return lhs;"),
    ):
        assert source.count(new) == 1, (
            "FC27 literal-Phi reviewed hunk drift", name)
        source = source.replace(new, old, 1)
    assert blob(source.encode()) == predecessor, (
        "FC27 literal-Phi predecessor changed unrelated bytes", name)
    return source


def restore_fc27_constant_minmax(name, source):
    """Review-only inverse of dead-CBUF literal canonicalization at min/max
    and exact intersect. The selected C++ code remains unchanged.
    """
    if name != "texture_pass.cpp":
        return source
    predecessor = "5dbbffc5e79c1b5c6f3c89dcc902747aa6a8c24d"
    successor = "b18bdc01523091f0730b7ca5c5ff858ce515c390"
    if blob(source.encode()) == predecessor:
        return source
    if blob(source.encode()) != successor:
        return source
    for newer, earlier in (
        ("// Avoid reflecting a dead CBUF as a live texture source after an exact\n// equality/ordered-choice proof. Preserve all live banks, dynamic indices,\n// source masks and descriptor extents unchanged.\nConstBufferAddr CanonicalizeConstantHandle(ConstBufferAddr addr) {\n    if (const auto raw = ConstantTextureHandleValue(addr))\n        return LiteralHandle(*raw);\n    return addr;\n}\n\n// Remove the variable contribution of positions already forced to one.\n", "// Remove the variable contribution of positions already forced to one.\n"),
        ("    if (SameHandleExpression(lhs, rhs)) return CanonicalizeConstantHandle(lhs);\n", "    if (SameHandleExpression(lhs, rhs)) return lhs;\n"),
        ("        if (SameHandleExpression(*lhs, *rhs)) return CanonicalizeConstantHandle(*lhs);\n", "        if (SameHandleExpression(*lhs, *rhs)) return lhs;\n"),
        ("        if (choose) return CanonicalizeConstantHandle(*choose ? *lhs : *rhs);\n", "        if (choose) return *choose ? lhs : rhs;\n"),
    ):
        assert source.count(newer) == 1, (
            "FC27 constant minmax reviewed hunk drift", name)
        source = source.replace(newer, earlier, 1)
    assert blob(source.encode()) == predecessor, (
        "FC27 constant minmax predecessor drift", name)
    return source


def restore_fc27_masked_phi_neutral_alias(name, source):
    """Undo exactly the reviewed FC27 masked-Phi alias fix on a sealed audit copy.

    Preserve the original historic texture receipts unchanged. An unknown
    owner still reaches the older SHA-guarded chain and fails closed.
    """
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "b18bdc01523091f0730b7ca5c5ff858ce515c390"
    successor = "f80e19d33e620888eebb85a71345afcff7bf8acd"
    digest = blob(source.encode())
    if digest != successor:
        return source
    newer = "// Identity and ConditionRef carry exactly the same SSA word. An alias\n// between a masked loop backedge and its Phi must not turn a proved\n// fixed-point into a false cycle. Never cross an arithmetic operation or\n// a cyclic alias graph while finding the original operation.\nconst IR::Inst* SkipMaskedPhiIdentityAlias(IR::Value value) {\n    boost::container::small_vector<const IR::Inst*, 16> visited;\n    for (u32 depth = 0; depth < 16; ++depth) {\n        const auto* const source = value.TryInstRecursive();\n        if (!source || std::ranges::find(visited, source) != visited.end())\n            return nullptr;\n        switch (source->GetOpcode()) {\n        case IR::Opcode::Identity:\n        case IR::Opcode::ConditionRef:\n            visited.push_back(source);\n            value = source->Arg(0).Resolve();\n            break;\n        default:\n            return source;\n        }\n    }\n    return nullptr;\n}\n\n// A loop applying an AND/OR mask does not change the descriptor if EVERY\n// initial value already satisfies that mask. This is a fixed-point proof,\n// not a fallback to the first reachable CBUF. Only a two-arm Phi with one\n// masked backedge (possibly behind neutral SSA aliases) and an explicitly\n// constrained seed is supported.\nbool IsIdempotentMaskedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {\n    if (phi->NumArgs() != 2) return false;\n    const auto* operation = SkipMaskedPhiIdentityAlias(incoming);\n    if (!operation) return false;\n    const auto opcode = operation->GetOpcode();\n    if (opcode != IR::Opcode::BitwiseAnd32 &&\n        opcode != IR::Opcode::BitwiseOr32) return false;\n    const auto lhs = operation->Arg(0).Resolve();\n    const auto rhs = operation->Arg(1).Resolve();\n    const IR::Value constant = lhs.IsImmediate() ? lhs : rhs;\n    const IR::Value value = lhs.IsImmediate() ? rhs : lhs;\n    if (!constant.IsImmediate() || constant.Type() != IR::Type::U32 ||\n        !IsUnchangedPhiBackedge(value, phi)) return false;\n    const u32 fixed_bits = constant.U32();\n    const auto seed_satisfies = [&](IR::Value seed) {\n        seed = seed.Resolve();\n        if (seed.IsImmediate()) {\n            if (seed.Type() != IR::Type::U32) return false;\n            const u32 raw = seed.U32();\n            return opcode == IR::Opcode::BitwiseAnd32\n                ? (raw & ~fixed_bits) == 0\n                : (raw & fixed_bits) == fixed_bits;\n        }\n        const auto* source = SkipMaskedPhiIdentityAlias(seed);\n        if (!source || source->GetOpcode() != opcode) return false;\n        const auto a = source->Arg(0).Resolve();\n        const auto b = source->Arg(1).Resolve();\n        const IR::Value seed_constant = a.IsImmediate() ? a : b;\n        const IR::Value seed_value = a.IsImmediate() ? b : a;\n        if (!seed_constant.IsImmediate() ||\n            seed_constant.Type() != IR::Type::U32 ||\n            seed_value.IsImmediate()) return false;\n        const u32 seed_bits = seed_constant.U32();\n        return opcode == IR::Opcode::BitwiseAnd32\n            ? (seed_bits & ~fixed_bits) == 0\n            : (seed_bits & fixed_bits) == fixed_bits;\n    };\n    u32 backedges{};\n    for (size_t arg = 0; arg < phi->NumArgs(); ++arg) {\n        const auto candidate = phi->Arg(arg).Resolve();\n        if (SkipMaskedPhiIdentityAlias(candidate) == operation) {\n            ++backedges;\n        } else if (!seed_satisfies(candidate)) {\n            return false;\n        }\n    }\n    return backedges == 1;\n}\n"
    older = "// A loop applying an AND/OR mask does not change the descriptor if EVERY\n// initial value already satisfies that mask. This is a fixed-point proof,\n// not a fallback to the first reachable CBUF. Only a two-arm Phi with one\n// direct masked backedge and an explicitly constrained seed is supported.\nbool IsIdempotentMaskedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {\n    if (phi->NumArgs() != 2) return false;\n    const auto* operation = incoming.TryInstRecursive();\n    if (!operation) return false;\n    const auto opcode = operation->GetOpcode();\n    if (opcode != IR::Opcode::BitwiseAnd32 &&\n        opcode != IR::Opcode::BitwiseOr32) return false;\n    const auto lhs = operation->Arg(0).Resolve();\n    const auto rhs = operation->Arg(1).Resolve();\n    const IR::Value constant = lhs.IsImmediate() ? lhs : rhs;\n    const IR::Value value = lhs.IsImmediate() ? rhs : lhs;\n    if (!constant.IsImmediate() || constant.Type() != IR::Type::U32 ||\n        !IsUnchangedPhiBackedge(value, phi)) return false;\n    const u32 fixed_bits = constant.U32();\n    const auto seed_satisfies = [&](IR::Value seed) {\n        seed = seed.Resolve();\n        if (seed.IsImmediate()) {\n            if (seed.Type() != IR::Type::U32) return false;\n            const u32 raw = seed.U32();\n            return opcode == IR::Opcode::BitwiseAnd32\n                ? (raw & ~fixed_bits) == 0\n                : (raw & fixed_bits) == fixed_bits;\n        }\n        const auto* source = seed.TryInstRecursive();\n        if (!source || source->GetOpcode() != opcode) return false;\n        const auto a = source->Arg(0).Resolve();\n        const auto b = source->Arg(1).Resolve();\n        const IR::Value seed_constant = a.IsImmediate() ? a : b;\n        const IR::Value seed_value = a.IsImmediate() ? b : a;\n        if (!seed_constant.IsImmediate() ||\n            seed_constant.Type() != IR::Type::U32 ||\n            seed_value.IsImmediate()) return false;\n        const u32 seed_bits = seed_constant.U32();\n        return opcode == IR::Opcode::BitwiseAnd32\n            ? (seed_bits & ~fixed_bits) == 0\n            : (seed_bits & fixed_bits) == fixed_bits;\n    };\n    u32 backedges{};\n    for (size_t arg = 0; arg < phi->NumArgs(); ++arg) {\n        const auto candidate = phi->Arg(arg).Resolve();\n        if (candidate.TryInstRecursive() == operation) {\n            ++backedges;\n        } else if (!seed_satisfies(candidate)) {\n            return false;\n        }\n    }\n    return backedges == 1;\n}\n"
    assert source.count(newer) == 1, ("masked Phi neutral alias inverse hunk drift", name)
    restored = source.replace(newer, older, 1)
    assert blob(restored.encode()) == predecessor, (
        "masked Phi neutral alias predecessor drift", name, blob(restored.encode()))
    return restored


def restore_fc27_dead_or_before_pair(name, source):
    """Review-only inverse: retain exact dead-OR canonicalization in production.

    Never weaken the immutable historical texture receipts; restore only the
    selected successor to its byte-identical predecessor on this audit copy.
    """
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "f80e19d33e620888eebb85a71345afcff7bf8acd"
    successor = "063f82b6f6f820e1a494defa1dfdfc857dc8e471"
    if blob(source.encode()) != successor:
        return source
    newer = "    // Pruning a pair may leave an all-masked single CBUF. Fold that exact\n    // constant BEFORE constructing another pair: otherwise a dead word can\n    // constrain the array count, consume a sampler binding and make an\n    // equivalent Phi arm appear distinct. This never evaluates live CBUF data.\n    lhs = CanonicalizeConstantHandle(PruneDeadHandlePair(*lhs));\n    rhs = CanonicalizeConstantHandle(PruneDeadHandlePair(*rhs));"
    older = "    lhs = PruneDeadHandlePair(*lhs);\n    rhs = PruneDeadHandlePair(*rhs);"
    assert source.count(newer) == 1, ("dead OR canonicalization hunk drift", name)
    prior = source.replace(newer, older, 1)
    assert blob(prior.encode()) == predecessor, (
        "dead OR predecessor drift", name, blob(prior.encode()))
    return prior


def restore_fc27_bounded_guest_shader_failures(name, source):
    """Reverse only the reviewed first-use failure dumps on an audit COPY.

    The shipping runtime keeps the bounded 16-failure NS1 detailed-mode
    capture. Older GPU/shader receipts still see their exact historical
    owner, never a modified or guessed SHA.
    """
    if name.split("/")[-1] != "vk_pipeline_cache_cost.cpp":
        return source
    predecessor = "6a4c480c4c457b28924a47b9e7e7b25f31601d39"
    successor = "6a65fd9db6120893a9cee0a54a9dee3dd2f50e49"
    if blob(source.encode()) != successor:
        return source
    graphics_new = "} catch (const Shader::Exception& exception) {\n#ifdef PS5_NATIVE\n    // A deterministic bindless IR cycle cannot recover two seconds later\n    // with an unchanged shader key. Only the matching rejection is skipped;\n    // all other failures retain their bounded retry.\n    GuestShaderRetryPolicy::ObserveFailure(exception.what());\n    // Retain NS1 guest translation failures; native Ampere has its own\n    // authenticated diagnostics. Never spend the cap on unrelated NS2 titles.\n    // The Nov 24 FC27 trace built four of the exact pipeline keys that\n    // rejected on Dec 14. Pipeline hashes alone cannot identify the failing\n    // guest stage or its Phi operands. In an EXISTING detailed-log session,\n    // reuse the established .ash dump owner only for the first 16 NS1 shader\n    // translation failures per pipeline cache. Quiet release and NS2-native\n    // behavior stay unchanged; no dump is attempted on the hot draw path.\n    bool capture_failed_ns1_shader{};\n    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed) &&\n        !Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()\n             .CaptureGraphicsTicket(maxwell3d)) {\n        ReportNativeShaderException(shader_error_receipts, \"graphics\", key.Hash(), exception);\n        capture_failed_ns1_shader =\n            shader_error_receipts.load(std::memory_order_relaxed) <= 16;\n    }\n    // A failed shader is not retried just for diagnostics. CFG and .ash\n    // recording happen only on explicit debug opt-in or this bounded,\n    // already-detailed failure path; errors never replace the real failure.\n    if (Settings::values.dump_guest_shaders || capture_failed_ns1_shader) {\n        try {\n#endif\n    auto hash = key.Hash();\n    size_t env_index{0};\n    for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {\n        if (key.unique_hashes[index] == 0) {\n            continue;\n        }\n        Shader::Environment& env{*envs[env_index]};\n        ++env_index;\n\n        const u32 cfg_offset{static_cast<u32>(env.StartAddress() + sizeof(Shader::ProgramHeader))};\n        ::Eden::Performance::CachePhaseTimer cfg_stage_cost{\n            ::Eden::Performance::CachePhase::ShaderCfg,\n            ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};\n        auto cfg_cost = Eden::Performance::VulkanTimer(20);\n        Shader::Maxwell::Flow::CFG cfg(env, pools.flow_block, cfg_offset, index == 0);\n        cfg_cost.reset();\n        cfg_stage_cost.Stop();\n        env.Dump(hash, key.unique_hashes[index]);\n#ifdef PS5_NATIVE\n        if (capture_failed_ns1_shader) {\n            std::printf(\"EDEN_VULKAN_FAILED_SHADER_STAGE key=%016llx stage=%zu shader=%016llx\\n\",\n                        static_cast<unsigned long long>(hash), index,\n                        static_cast<unsigned long long>(key.unique_hashes[index]));\n        }\n#endif\n    }\n#ifdef PS5_NATIVE\n        } catch (const std::exception& dump_error) {\n            // Preserve the original shader failure even if the diagnostic\n            // CFG pass or the dump file itself fails.\n            LOG_WARNING(Render_Vulkan, \"Failed shader diagnostic dump: {}\", dump_error.what());\n        } catch (...) {\n            LOG_WARNING(Render_Vulkan, \"Failed shader diagnostic dump: unknown exception\");\n        }\n    }\n#endif\n    LOG_ERROR(Render_Vulkan, \"{}\", exception.what());\n    return nullptr;\n}"
    graphics_old = "} catch (const Shader::Exception& exception) {\n#ifdef PS5_NATIVE\n    // A deterministic bindless IR cycle cannot recover two seconds later\n    // with an unchanged shader key. Only the matching rejection is skipped;\n    // all other failures retain their bounded retry.\n    GuestShaderRetryPolicy::ObserveFailure(exception.what());\n    // Retain NS1 guest translation failures; native Ampere has its own\n    // authenticated diagnostics. Never spend the cap on unrelated NS2 titles.\n    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed) &&\n        !Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()\n             .CaptureGraphicsTicket(maxwell3d))\n        ReportNativeShaderException(shader_error_receipts, \"graphics\", key.Hash(), exception);\n    // Failed first-use shaders can be retried. Do not rebuild their CFGs or\n    // write .ash dumps on the normal quiet PS5 path: this is optional debug\n    // work on the same GPU-owner thread that already failed translation.\n    if (Settings::values.dump_guest_shaders) {\n        try {\n#endif\n    auto hash = key.Hash();\n    size_t env_index{0};\n    for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {\n        if (key.unique_hashes[index] == 0) {\n            continue;\n        }\n        Shader::Environment& env{*envs[env_index]};\n        ++env_index;\n\n        const u32 cfg_offset{static_cast<u32>(env.StartAddress() + sizeof(Shader::ProgramHeader))};\n        ::Eden::Performance::CachePhaseTimer cfg_stage_cost{\n            ::Eden::Performance::CachePhase::ShaderCfg,\n            ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};\n        auto cfg_cost = Eden::Performance::VulkanTimer(20);\n        Shader::Maxwell::Flow::CFG cfg(env, pools.flow_block, cfg_offset, index == 0);\n        cfg_cost.reset();\n        cfg_stage_cost.Stop();\n        env.Dump(hash, key.unique_hashes[index]);\n    }\n#ifdef PS5_NATIVE\n        } catch (const std::exception& dump_error) {\n            // Preserve the original shader failure even if the diagnostic\n            // CFG pass or the dump file itself fails.\n            LOG_WARNING(Render_Vulkan, \"Failed shader diagnostic dump: {}\", dump_error.what());\n        } catch (...) {\n            LOG_WARNING(Render_Vulkan, \"Failed shader diagnostic dump: unknown exception\");\n        }\n    }\n#endif\n    LOG_ERROR(Render_Vulkan, \"{}\", exception.what());\n    return nullptr;\n}"
    compute_new = "} catch (const Shader::Exception& exception) {\n#ifdef PS5_NATIVE\n    GuestShaderRetryPolicy::ObserveFailure(exception.what());\n    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {\n        ReportNativeShaderException(shader_error_receipts, \"compute\", key.Hash(), exception);\n        // Compute has a single known stage; the ordinary .ash dump happens\n        // before translation only when explicitly enabled. Record the first\n        // 16 rejected NS1 stages for offline Phi/cycle replay, not every draw.\n        if (!Settings::values.dump_guest_shaders &&\n            shader_error_receipts.load(std::memory_order_relaxed) <= 16) {\n            try {\n                env.Dump(key.Hash(), key.unique_hash);\n                std::printf(\"EDEN_VULKAN_FAILED_SHADER_STAGE key=%016llx stage=compute shader=%016llx\\n\",\n                            static_cast<unsigned long long>(key.Hash()),\n                            static_cast<unsigned long long>(key.unique_hash));\n            } catch (const std::exception& dump_error) {\n                LOG_WARNING(Render_Vulkan, \"Failed compute shader diagnostic dump: {}\",\n                            dump_error.what());\n            } catch (...) {\n                LOG_WARNING(Render_Vulkan, \"Failed compute shader diagnostic dump: unknown exception\");\n            }\n        }\n    }\n#endif\n    LOG_ERROR(Render_Vulkan, \"{}\", exception.what());\n    return nullptr;\n}\n"
    compute_old = "} catch (const Shader::Exception& exception) {\n#ifdef PS5_NATIVE\n    GuestShaderRetryPolicy::ObserveFailure(exception.what());\n    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed))\n        ReportNativeShaderException(shader_error_receipts, \"compute\", key.Hash(), exception);\n#endif\n    LOG_ERROR(Render_Vulkan, \"{}\", exception.what());\n    return nullptr;\n}\n"
    assert source.count(graphics_new) == 1
    assert source.count(compute_new) == 1
    old_source = source.replace(graphics_new, graphics_old, 1)
    old_source = old_source.replace(compute_new, compute_old, 1)
    assert blob(old_source.encode()) == predecessor, (
        "bounded shader failure inverse mismatch", name, blob(old_source.encode()))
    return old_source



def restore_fc27_failed_shader_environment_replay(name: str, source: str) -> str:
    """Reverse ONLY the reviewed NS1 failure environment diagnostic on an audit COPY.

    Both complete blobs are pinned, and the existing historical shader oracle
    receives its byte-identical predecessor. Neither the live renderer nor
    any historical assertion is changed or relaxed.
    """
    if name.split("/")[-1] != "vk_pipeline_cache_cost.cpp":
        return source
    predecessor = "6a65fd9db6120893a9cee0a54a9dee3dd2f50e49"
    successor = "61bf9cac0979b183a6a73cf4dc0327005008a66a"
    if blob(source.encode()) != successor:
        return source
    start = "#ifdef PS5_NATIVE\n// This is the existing detailed GPU failure's missing replay artifact, not a\n"
    end = "std::unique_ptr<GraphicsPipeline> PipelineCache::CreateGraphicsPipeline(\n    ShaderPools& pools,"
    assert source.count(start) == 1 and source.count(end) == 1
    begin = source.index(start)
    stop = source.index(end, begin)
    helper = source[begin:stop]
    assert helper.endswith("}\n#endif\n\n")
    source = source[:begin] + source[stop:]
    newer_before = (
        "    // Only the detailed NS1 shader exception path increments this receipt.\n"
        "    const unsigned shader_rejections_before =\n"
        "        shader_error_receipts.load(std::memory_order_relaxed);\n"
        "    std::unique_ptr<GraphicsPipeline> pipeline;\n"
        "    if (parallel_environments) {"
    )
    older_before = (
        "    std::unique_ptr<GraphicsPipeline> pipeline;\n"
        "    if (parallel_environments) {"
    )
    newer_after = (
        "    if (!pipeline &&\n"
        "        ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {\n"
        "        const unsigned shader_rejections_after =\n"
        "            shader_error_receipts.load(std::memory_order_relaxed);\n"
        "        SaveFailedNs1ShaderEnvironmentReplay(\n"
        "            graphics_key, parallel_environments ? *parallel_environments : environments,\n"
        "            pipeline_cache_filename, shader_rejections_before,\n"
        "            shader_rejections_after, CACHE_VERSION);\n"
        "    }\n"
        "    auto& serialized_environments = parallel_environments ? *parallel_environments : environments;"
    )
    older_after = (
        "    auto& serialized_environments = parallel_environments ? *parallel_environments : environments;"
    )
    for newer, older in ((newer_before, older_before), (newer_after, older_after)):
        assert source.count(newer) == 1, ("FC27 failure replay inverse hunk drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == predecessor, (
        "FC27 failure replay predecessor drift", name, blob(source.encode()))
    return source


def restore_fc27_seeded_select_phi(name, source):
    """Undo exactly the reviewed, seed-independent Select/Phi fixed-point
    before replaying the old texture history. Preserve all earlier SHA seals.
    """
    if name != "texture_pass.cpp":
        return source
    successor = "f4960bca4b54da44e70808612278531a25543db9"
    predecessor = "063f82b6f6f820e1a494defa1dfdfc857dc8e471"
    if blob(source.encode()) != successor:
        return source
    first = "// A two-input loop Phi seeded by S and updated with Select(c, Phi, S)"
    last = "\nstd::optional<ConstBufferAddr> TryGetConstBuffer("
    assert source.count(first) == 1, ("seeded Phi inverse marker drift", name)
    start = source.index(first)
    end = source.index(last, start)
    assert source[start:end].count("bool IsSeedPreservingSelectPhiBackedge(") == 1
    source = source[:start] + source[end + 1:]
    new_gate = (
        "IsUnchangedPhiBackedge(inst->Arg(arg), inst) ||\n"
        "                IsIdempotentMaskedPhiBackedge(inst->Arg(arg), inst) ||\n"
        "                IsSeedPreservingSelectPhiBackedge(inst->Arg(arg), inst)) continue;"
    )
    old_gate = (
        "IsUnchangedPhiBackedge(inst->Arg(arg), inst) ||\n"
        "                IsIdempotentMaskedPhiBackedge(inst->Arg(arg), inst)) continue;"
    )
    assert source.count(new_gate) == 1, ("seeded Phi inverse gate drift", name)
    source = source.replace(new_gate, old_gate, 1)
    assert blob(source.encode()) == predecessor, (
        "seeded Phi predecessor drift", name, blob(source.encode()))
    return source


def restore_fc27_phi_select_identity_alias(name, source):
    """Undo one exact, independently tested Select/SSA Phi alias extension.

    The rollback is ONLY for the frozen 2026-11 FC27 audit; the runtime C++
    keeps the new code. Unknown owner SHA still fails in the existing chain.
    """
    if name != "texture_pass.cpp":
        return source
    predecessor = "3ed587b76423bba9b362d6073b490c58cc4481fd"
    successor = "b81de14bb872985eeee7fcb523b7ac0b7bcf14ef"
    if blob(source.encode()) != successor:
        return source
    inverse_hunks = (
        ("// This is narrower than Lichii's general dynamic handle-program evaluator.\n// A Select's arms may be distinct SSA aliases of the SAME loop Phi.\n// The existing bounded identity-only walker is defined below.\nconst IR::Inst* SkipMaskedPhiIdentityAlias(IR::Value value);\nbool IsUnchangedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {", "// This is narrower than Lichii's general dynamic handle-program evaluator.\nbool IsUnchangedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {"),
        ("            // Both branches must preserve the identical loop value.\n            // Two SSA aliases (Identity/ConditionRef) of Phi are just as\n            // invariant as Select(cond, Phi, Phi). Do not choose an arm if\n            // either has arithmetic, an independent seed or an alias cycle.\n            const IR::Value lhs = source->Arg(1).Resolve();\n            const IR::Value rhs = source->Arg(2).Resolve();\n            if (lhs != rhs &&\n                (SkipMaskedPhiIdentityAlias(lhs) != phi ||\n                 SkipMaskedPhiIdentityAlias(rhs) != phi)) return false;\n            incoming = lhs;", "            // A select with identical SSA arms is the same value for either\n            // condition, even when the condition is dynamic. In particular,\n            // Select(cond, Phi, Phi) is a neutral loop backedge, not a\n            // cyclic texture descriptor requiring a second handle source.\n            const IR::Value lhs = source->Arg(1).Resolve();\n            const IR::Value rhs = source->Arg(2).Resolve();\n            if (lhs != rhs) return false;\n            incoming = lhs;"),
    )
    for newer, older in inverse_hunks:
        assert source.count(newer) == 1, ("FC27 Select/Phi alias inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == predecessor, (
        "FC27 Select/Phi alias historical predecessor drift", name, blob(source.encode()))
    return source


def restore_fc27_shifted_dead_pair(name, source):
    """Audit-only reverse of the exact dead-CBUF shift-Phi patch.

    This restores only the known whole-file blob before historical source
    receipts. Every earlier assertion, SHA seal and negative witness remains.
    """
    if name.split("/")[-1] != "texture_pass.cpp":
        return source
    predecessor = "f4960bca4b54da44e70808612278531a25543db9"
    successor = "3ed587b76423bba9b362d6073b490c58cc4481fd"
    current = blob(source.encode())
    if current != successor:
        # The previous receipt chain still rejects unknown revisions.
        return source
    new_hunk = (
        "        // Shifting a handle can discard every bit from one CBUF of a\n"
        "        // reflected pair. Prune that dead source before Phi/Select compares\n"
        "        // identities; retain the exact live word and guest bit positions.\n"
        "        return ShiftExactHandle(*lhs, shift.U32(), right);"
    )
    old_hunk = (
        "        const u32 extra = shift.U32();\n"
        "        const auto shift_word = [&](u32 word) {\n"
        "            if (extra >= 32) return 0U;\n"
        "            return right ? word >> extra : word << extra;\n"
        "        };\n"
        "        if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)\n"
        "            return LiteralHandle(shift_word(lhs->offset));\n"
        "        lhs->literal_bits = shift_word(lhs->literal_bits);\n"
        "        AppendTextureHandleShift(lhs->primary_mask, lhs->shift_left, extra, right);\n"
        "        if (lhs->has_secondary) {\n"
        "            AppendTextureHandleShift(lhs->secondary_mask, lhs->secondary_shift_left, extra, right);\n"
        "        }\n"
        "        return lhs;"
    )
    assert source.count(new_hunk) == 1, ("unreviewed shifted handle inverse", name)
    restored = source.replace(new_hunk, old_hunk, 1)
    assert blob(restored.encode()) == predecessor, (
        "shifted handle historical predecessor drift", name, blob(restored.encode()))
    return restored


def restore_fc27_idempotent_phi_provenance(name, source):
    """Audit-only reverse of the exact reviewed idempotent Phi and seed fix.

    The selected shader runtime remains unchanged. This restores the exact
    prior blob before all historical FC27 source receipts are verified.
    A future change without a matching, byte-exact inverse must still fail.
    """
    if name != "texture_pass.cpp":
        return source
    predecessor = "b81de14bb872985eeee7fcb523b7ac0b7bcf14ef"
    successor = "eff8aadb890451002df9d7c8c8767a2921703b75"
    digest = blob(source.encode())
    if digest == predecessor:
        return source
    assert digest == successor, ("unreviewed Phi provenance owner", name, digest)
    inverse_hunks = (
        ("        case IR::Opcode::BitwiseOr32:\n        case IR::Opcode::BitwiseAnd32: {\n            // x | x == x and x & x == x for every 32-bit handle. The\n            // two operands must BOTH be aliases of this very Phi; a\n            // different Phi or an unresolved alias is never sufficient.\n            if (SkipMaskedPhiIdentityAlias(source->Arg(0)) == phi &&\n                SkipMaskedPhiIdentityAlias(source->Arg(1)) == phi) {\n                incoming = source->Arg(0);\n                break;\n            }\n            const u32 neutral = source->GetOpcode() == IR::Opcode::BitwiseOr32\n                                    ? 0U : ~u32{0};\n            if (!follow_neutral_binary(neutral)) return false;\n            break;\n        }\n        case IR::Opcode::UMin32:\n        case IR::Opcode::UMax32:\n        case IR::Opcode::SMin32:\n        case IR::Opcode::SMax32:\n            // Ordered min/max also preserve an identical loop value.\n            // Signedness and runtime CBUF contents cannot affect x op x.\n            if (SkipMaskedPhiIdentityAlias(source->Arg(0)) != phi ||\n                SkipMaskedPhiIdentityAlias(source->Arg(1)) != phi) return false;\n            incoming = source->Arg(0);\n            break;\n        case IR::Opcode::BitwiseXor32:\n        case IR::Opcode::IAdd32:\n            if (!follow_neutral_binary(0)) return false;\n            break;\n", "        case IR::Opcode::BitwiseOr32:\n        case IR::Opcode::BitwiseXor32:\n        case IR::Opcode::IAdd32:\n            if (!follow_neutral_binary(0)) return false;\n            break;\n        case IR::Opcode::BitwiseAnd32:\n            if (!follow_neutral_binary(~u32{0})) return false;\n            break;\n"),
        ("        const auto same_seed = [&](IR::Value arm) {\n            arm = arm.Resolve();\n            if (arm == seed) return true;\n            if (seed.IsImmediate()) return false;\n            // A depth-exhausted or cyclic alias walk returns nullptr.\n            // Two such failures are NOT a proof of equivalent handles.\n            const IR::Inst* const root = SkipMaskedPhiIdentityAlias(seed);\n            return root && SkipMaskedPhiIdentityAlias(arm) == root;\n        };\n", "        const auto same_seed = [&](IR::Value arm) {\n            arm = arm.Resolve();\n            return arm == seed || (!seed.IsImmediate() &&\n                   SkipMaskedPhiIdentityAlias(arm) ==\n                   SkipMaskedPhiIdentityAlias(seed));\n        };\n"),
    )
    for newer, older in inverse_hunks:
        assert source.count(newer) == 1, ("FC27 Phi provenance inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == predecessor, (
        "FC27 Phi provenance historical predecessor drift", name, blob(source.encode()))
    return source




def restore_fc27_handle_program(name, source):
    """Audit-only inverse of the reviewed draw-time handle program port.

    The selected shader runtime keeps the handle program builder and its
    renderer consumers. Historical FC27 and R23 source receipts must still see
    their exact predecessor blobs; an unreviewed change is rejected instead of
    waived.
    """
    record = HANDLE_PROGRAM_PREDECESSORS.get(name.split('/')[-1])
    if record is None:
        return source
    old_sha, new_sha, inverse = record
    digest = blob(source.encode())
    if digest != new_sha:
        return source
    lines = source.splitlines(keepends=True)
    for start, end, after, before in reversed(inverse):
        assert "".join(lines[start:end]) == after, ("handle-program inverse drift", name, start)
        lines[start:end] = before.splitlines(keepends=True)
    restored = "".join(lines)
    assert blob(restored.encode()) == old_sha, (
        "handle-program historical predecessor drift", name, blob(restored.encode()))
    return restored


HANDLE_PROGRAM_PREDECESSORS = {
    'environment.h': ('80ed163caf730dc348d3a6fa9be96cba4ed2d803', 'e82057f7b6e743fdf3e55a3ab59b7f2e81212df3', (
            (80, 81, '    u32 handle_program{~0U}; ///< index in Info::handle_programs for a handle computed per draw\n',
             ''),
    )),
    'texture_pass.cpp': ('60265a5a3f1b71000f5189e876c50e7e3610d168', '63c01417c6049540624aa9f7e4fba8bb1cc53deb', (
            (9, 10, '#include <exception>\n',
             ''),
            (11, 12, '#include <queue>\n',
             ''),
            (13, 16, '#include <unordered_map>\n#include <unordered_set>\n#include <vector>\n',
             ''),
            (396, 397, '    using ArrayKey = std::array<u32, 16>;\n',
             '    using ArrayKey = std::array<u32, 15>;\n'),
            (415, 416, '            cbuf.handle_program,\n',
             ''),
            (499, 500, '    if (cbuf.handle_program != ~0U) return 0;\n',
             ''),
            (518, 519, '    if (IsAttributeHandle(cbuf) || cbuf.handle_program != ~0U) {\n',
             '    if (IsAttributeHandle(cbuf)) {\n'),
            (525, 526, '    if (IsAttributeHandle(cbuf) || cbuf.handle_program != ~0U) {\n',
             '    if (IsAttributeHandle(cbuf)) {\n'),
            (667, 669, '    if (a.handle_program != b.handle_program ||\n        a.index != b.index || a.offset != b.offset ||\n',
             '    if (a.index != b.index || a.offset != b.offset ||\n'),
            (729, 730, '    if (!addr.has_secondary || addr.handle_program != ~0U) return addr;\n',
             '    if (!addr.has_secondary) return addr;\n'),
            (1692, 2095, '\n// Builds a handle program (shader_info.h) for a value computed from constant buffer and storage\n// buffer words; false when the value depends on anything else. Mirrors the Lichii/EglantinePS5\n// draw-time handle programs: a handle the static tracker cannot prove invariant is evaluated from\n// the live constant and storage buffer words when the pipeline binds the texture.\nthread_local IR::Opcode g_handle_failure{IR::Opcode::Void}; // the first operation not supported\n\nbool IsUndefined(IR::Opcode opcode) {\n    return opcode == IR::Opcode::UndefU1 || opcode == IR::Opcode::UndefU8 ||\n           opcode == IR::Opcode::UndefU16 || opcode == IR::Opcode::UndefU32 ||\n           opcode == IR::Opcode::UndefU64;\n}\n\nthread_local std::unordered_map<const IR::Inst*, u32> g_handle_slots;\nthread_local u32 g_handle_slot_count{};\nthread_local int g_handle_depth{};\nthread_local bool g_handle_too_deep{};\nconstexpr int MaxHandleDepth = 256;\n\nbool BuildHandleNode(const IR::Value& value, std::vector<u32>& code, int& budget,\n                     const IR::Block* block);\n\nbool BuildHandleProgram(const IR::Value& value, std::vector<u32>& code, int& budget,\n                        const IR::Block* block) {\n    using Op = HandleOp;\n    if (value.IsImmediate()) {\n        return BuildHandleNode(value, code, budget, block);\n    }\n    if (g_handle_depth >= MaxHandleDepth) {\n        g_handle_failure = value.InstRecursive()->GetOpcode();\n        g_handle_too_deep = true;\n        budget = -1;\n        return false;\n    }\n    const bool outermost = g_handle_depth++ == 0;\n    if (outermost) {\n        g_handle_slots.clear();\n        g_handle_slot_count = 0;\n    }\n    SCOPE_EXIT {\n        --g_handle_depth;\n        if (outermost) {\n            g_handle_slots.clear();\n            g_handle_slot_count = 0;\n        }\n    };\n    const IR::Inst* const inst{value.InstRecursive()};\n    bool result;\n    if (const auto it = g_handle_slots.find(inst); it != g_handle_slots.end()) {\n        if (it->second == ~0U) {\n            // Reached again while building it: a loop carries the value, which no single\n            // evaluation can give.\n            g_handle_failure = IR::Opcode::Phi;\n            result = false;\n        } else {\n            code.push_back(static_cast<u32>(Op::Load));\n            code.push_back(it->second);\n            result = true;\n        }\n    } else {\n        g_handle_slots.emplace(inst, ~0U);\n        const size_t start = code.size();\n        const u32 first_slot = g_handle_slot_count;\n        result = BuildHandleNode(value, code, budget, block);\n        g_handle_slots.erase(inst);\n        if (!result) {\n            // The Tee of every value the dropped code kept goes with it: a later use of one of\n            // them (another Phi input) must build it again, not load a slot nothing wrote.\n            code.resize(start);\n            std::erase_if(g_handle_slots, [first_slot](const auto& entry) {\n                return entry.second != ~0U && entry.second >= first_slot;\n            });\n            g_handle_slot_count = first_slot;\n        }\n        if (result && inst->UseCount() > 1 && g_handle_slots.size() < 256) {\n            const u32 slot = g_handle_slot_count++;\n            g_handle_slots.emplace(inst, slot);\n            code.push_back(static_cast<u32>(Op::Tee));\n            code.push_back(slot);\n        }\n    }\n    return result;\n}\n\nbool BuildHandleNode(const IR::Value& value, std::vector<u32>& code, int& budget,\n                     const IR::Block* block) {\n    if (--budget < 0) {\n        return false;\n    }\n    using Op = HandleOp;\n    const auto emit = [&](Op op) { code.push_back(static_cast<u32>(op)); };\n    if (value.IsImmediate()) {\n        emit(Op::Immediate);\n        code.push_back(value.Type() == IR::Type::U1 ? (value.U1() ? 1U : 0U) : value.U32());\n        return true;\n    }\n    const IR::Inst* const inst{value.InstRecursive()};\n    const auto build = [&](size_t arg) { return BuildHandleProgram(inst->Arg(arg), code, budget, block); };\n    const auto binary = [&](Op op) {\n        if (!build(0) || !build(1)) return false;\n        emit(op);\n        return true;\n    };\n    const auto unary = [&](Op op) {\n        if (!build(0)) return false;\n        emit(op);\n        return true;\n    };\n    // A word of a constant buffer read or of a storage buffer load, at byte offset +extra.\n    const auto load_word = [&](const IR::Inst* source, u32 extra) {\n        const auto add_extra = [&] {\n            if (extra != 0) {\n                emit(Op::Immediate);\n                code.push_back(extra);\n                emit(Op::Add);\n            }\n        };\n        switch (source->GetOpcode()) {\n        case IR::Opcode::GetCbufU32:\n        case IR::Opcode::GetCbufU32x2: {\n            const IR::Value index{source->Arg(0)};\n            const IR::Value offset{source->Arg(1)};\n            if (!index.IsImmediate()) return false;\n            if (offset.IsImmediate()) {\n                emit(Op::Cbuf);\n                code.push_back(index.U32());\n                code.push_back(offset.U32() + extra);\n                return true;\n            }\n            if (!BuildHandleProgram(offset, code, budget, block)) return false;\n            add_extra();\n            emit(Op::CbufDynamic);\n            code.push_back(index.U32());\n            return true;\n        }\n        case IR::Opcode::LoadStorage32:\n        case IR::Opcode::LoadStorage64:\n        case IR::Opcode::LoadStorage128: {\n            const IR::Value binding{source->Arg(0)};\n            if (!binding.IsImmediate()) return false;\n            if (!BuildHandleProgram(source->Arg(1), code, budget, block)) return false;\n            add_extra();\n            emit(Op::Storage);\n            code.push_back(binding.U32());\n            return true;\n        }\n        default:\n            return false;\n        }\n    };\n    switch (inst->GetOpcode()) {\n    case IR::Opcode::Identity:\n    case IR::Opcode::ConditionRef:\n    case IR::Opcode::ShuffleIndex: // a value made uniform (R2UR): the same in every lane\n    case IR::Opcode::VoteAny:      // of a condition on per-draw words only, the same in every lane\n    case IR::Opcode::VoteAll:\n        return build(0);\n    case IR::Opcode::GetCbufU32:\n    case IR::Opcode::LoadStorage32:\n        return load_word(inst, 0);\n    case IR::Opcode::CompositeExtractU32x2:\n    case IR::Opcode::CompositeExtractU32x3:\n    case IR::Opcode::CompositeExtractU32x4: {\n        const IR::Value element{inst->Arg(1)};\n        if (!element.IsImmediate() || inst->Arg(0).IsImmediate()) return false;\n        return load_word(inst->Arg(0).InstRecursive(), element.U32() * 4);\n    }\n    case IR::Opcode::Phi: {\n        // Keep the incoming value that is defined; of two, the one made uniform (the\n        // register-to-uniform move a conditional block makes for the handle).\n        const IR::Value resolved{ResolveConditionalPhi(value, block)};\n        if (resolved.IsImmediate() || resolved.InstRecursive() != inst) {\n            return BuildHandleProgram(resolved, code, budget, block);\n        }\n        std::optional<size_t> chosen;\n        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {\n            const IR::Value incoming{inst->Arg(arg)};\n            if (!incoming.IsImmediate() && IsUndefined(incoming.InstRecursive()->GetOpcode())) {\n                continue;\n            }\n            IR::Value probe{incoming};\n            bool shuffled = false;\n            for (int depth = 0; depth < 8 && !probe.IsImmediate(); ++depth) {\n                const IR::Inst* const probe_inst{probe.InstRecursive()};\n                if (probe_inst->GetOpcode() == IR::Opcode::ShuffleIndex) {\n                    shuffled = true;\n                    break;\n                }\n                if (probe_inst->GetOpcode() != IR::Opcode::Identity) break;\n                probe = probe_inst->Arg(0);\n            }\n            if (!chosen || shuffled) chosen = arg;\n        }\n        if (chosen && build(*chosen)) {\n            return true;\n        }\n        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {\n            const IR::Value incoming{inst->Arg(arg)};\n            if (arg == chosen || (!incoming.IsImmediate() && IsUndefined(incoming.InstRecursive()->GetOpcode()))) {\n                continue;\n            }\n            if (build(arg)) {\n                return true;\n            }\n        }\n        return false;\n    }\n    case IR::Opcode::IAdd32: return binary(Op::Add);\n    case IR::Opcode::ISub32: return binary(Op::Sub);\n    case IR::Opcode::IMul32: return binary(Op::Mul);\n    case IR::Opcode::BitwiseAnd32: return binary(Op::And);\n    case IR::Opcode::BitwiseOr32: return binary(Op::Or);\n    case IR::Opcode::BitwiseXor32: return binary(Op::Xor);\n    case IR::Opcode::ShiftLeftLogical32: return binary(Op::Shl);\n    case IR::Opcode::ShiftRightLogical32: return binary(Op::Shr);\n    case IR::Opcode::ShiftRightArithmetic32: return binary(Op::Sar);\n    case IR::Opcode::INeg32: return unary(Op::Neg);\n    case IR::Opcode::BitwiseNot32: return unary(Op::Not);\n    case IR::Opcode::UMin32: return binary(Op::UMin);\n    case IR::Opcode::UMax32: return binary(Op::UMax);\n    case IR::Opcode::SMin32: return binary(Op::SMin);\n    case IR::Opcode::SMax32: return binary(Op::SMax);\n    case IR::Opcode::SLessThan: return binary(Op::SLt);\n    case IR::Opcode::SLessThanEqual: return binary(Op::SLe);\n    case IR::Opcode::SGreaterThan: return binary(Op::SGt);\n    case IR::Opcode::SGreaterThanEqual: return binary(Op::SGe);\n    case IR::Opcode::ULessThan: return binary(Op::ULt);\n    case IR::Opcode::ULessThanEqual: return binary(Op::ULe);\n    case IR::Opcode::UGreaterThan: return binary(Op::UGt);\n    case IR::Opcode::UGreaterThanEqual: return binary(Op::UGe);\n    case IR::Opcode::IEqual: return binary(Op::Eq);\n    case IR::Opcode::INotEqual: return binary(Op::Ne);\n    case IR::Opcode::LogicalAnd: return binary(Op::LAnd);\n    case IR::Opcode::LogicalOr: return binary(Op::LOr);\n    case IR::Opcode::LogicalXor: return binary(Op::LXor);\n    case IR::Opcode::LogicalNot: return unary(Op::LNot);\n    case IR::Opcode::GetZeroFromOp: // the flag a producing operation sets on its result\n        if (!build(0)) return false;\n        emit(Op::Immediate);\n        code.push_back(0);\n        emit(Op::Eq);\n        return true;\n    case IR::Opcode::GetSignFromOp:\n        if (!build(0)) return false;\n        emit(Op::Immediate);\n        code.push_back(0);\n        emit(Op::SLt);\n        return true;\n    case IR::Opcode::GetCarryFromOp: {\n        // The carry of a 32-bit addition: the sum below an operand.\n        const IR::Value op{inst->Arg(0)};\n        if (op.IsImmediate() || op.InstRecursive()->GetOpcode() != IR::Opcode::IAdd32) {\n            g_handle_failure = inst->GetOpcode();\n            return false;\n        }\n        const IR::Inst* const add{op.InstRecursive()};\n        if (!BuildHandleProgram(op, code, budget, block) ||\n            !BuildHandleProgram(add->Arg(0), code, budget, block)) {\n            return false;\n        }\n        emit(Op::ULt);\n        return true;\n    }\n    case IR::Opcode::BitCastU32F32:\n    case IR::Opcode::BitCastF32U32:\n        return build(0);\n    case IR::Opcode::UndefU1:\n    case IR::Opcode::UndefU32:\n        // Read before any write on some path: no value to compute, take zero.\n        emit(Op::Immediate);\n        code.push_back(0);\n        return true;\n    case IR::Opcode::BitFieldUExtract: {\n        // (base >> offset) & ((1 << count) - 1), the shift by 32 giving the all-ones mask.\n        const auto mask = [&] {\n            emit(Op::Immediate);\n            code.push_back(1);\n            if (!build(2)) return false;\n            emit(Op::Shl);\n            emit(Op::Immediate);\n            code.push_back(1);\n            emit(Op::Sub);\n            return true;\n        };\n        if (!build(0) || !build(1)) return false;\n        emit(Op::Shr);\n        if (!mask()) return false;\n        emit(Op::And);\n        return true;\n    }\n    case IR::Opcode::BitFieldSExtract: {\n        // (base << (32 - offset - count)) >> (32 - count), arithmetic.\n        if (!build(0)) return false;\n        emit(Op::Immediate);\n        code.push_back(32);\n        if (!build(1)) return false;\n        emit(Op::Sub);\n        if (!build(2)) return false;\n        emit(Op::Sub);\n        emit(Op::Shl);\n        emit(Op::Immediate);\n        code.push_back(32);\n        if (!build(2)) return false;\n        emit(Op::Sub);\n        emit(Op::Sar);\n        return true;\n    }\n    case IR::Opcode::BitFieldInsert: {\n        // (base & ~mask) | ((insert << offset) & mask), mask = ((1 << count) - 1) << offset.\n        const auto mask = [&] {\n            emit(Op::Immediate);\n            code.push_back(1);\n            if (!build(3)) return false;\n            emit(Op::Shl);\n            emit(Op::Immediate);\n            code.push_back(1);\n            emit(Op::Sub);\n            if (!build(2)) return false;\n            emit(Op::Shl);\n            return true;\n        };\n        if (!build(0) || !mask()) return false;\n        emit(Op::Not);\n        emit(Op::And);\n        if (!build(1) || !build(2)) return false;\n        emit(Op::Shl);\n        if (!mask()) return false;\n        emit(Op::And);\n        emit(Op::Or);\n        return true;\n    }\n    case IR::Opcode::UClamp32:\n    case IR::Opcode::SClamp32: {\n        const bool is_signed = inst->GetOpcode() == IR::Opcode::SClamp32;\n        if (!build(0) || !build(1)) return false;\n        emit(is_signed ? Op::SMax : Op::UMax);\n        if (!build(2)) return false;\n        emit(is_signed ? Op::SMin : Op::UMin);\n        return true;\n    }\n    case IR::Opcode::SelectU1:\n    case IR::Opcode::SelectU32:\n        if (!build(0) || !build(1) || !build(2)) return false;\n        emit(Op::Select);\n        return true;\n    default:\n        g_handle_failure = inst->GetOpcode();\n        return false;\n    }\n}\n\n// Programs built while making the texture instructions of the pass running on this thread.\nthread_local std::vector<std::vector<u32>>* g_handle_programs{};\n\nbool IsMemoryLoad(IR::Opcode opcode) {\n    switch (opcode) {\n    case IR::Opcode::LoadGlobalU8: case IR::Opcode::LoadGlobalS8: case IR::Opcode::LoadGlobalU16:\n    case IR::Opcode::LoadGlobalS16: case IR::Opcode::LoadGlobal32: case IR::Opcode::LoadGlobal64:\n    case IR::Opcode::LoadGlobal128: case IR::Opcode::LoadStorageU8: case IR::Opcode::LoadStorageS8:\n    case IR::Opcode::LoadStorageU16: case IR::Opcode::LoadStorageS16: case IR::Opcode::LoadStorage32:\n    case IR::Opcode::LoadStorage64: case IR::Opcode::LoadStorage128: case IR::Opcode::LoadLocal:\n    case IR::Opcode::LoadSharedU8: case IR::Opcode::LoadSharedS8: case IR::Opcode::LoadSharedU16:\n    case IR::Opcode::LoadSharedS16: case IR::Opcode::LoadSharedU32: case IR::Opcode::LoadSharedU64:\n    case IR::Opcode::LoadSharedU128:\n        return true;\n    default:\n        return false;\n    }\n}\n\n// First constant buffer word reachable from a handle expression. Used only when no draw-wide\n// handle program can represent the value (a handle that changes in a loop), so the shader still\n// compiles with one texture instead of being rejected.\nstd::optional<ConstBufferAddr> LegacyTrackHandle(const IR::Value& value, Environment& env,\n                                                 const HostTranslateInfo& host_info,\n                                                 const IR::Block* block) {\n    const IR::Value start{ResolveTextureHandleValue(value, block)};\n    if (start.IsImmediate()) return std::nullopt;\n    std::unordered_set<const IR::Inst*> visited;\n    std::vector<const IR::Inst*> stack{start.InstRecursive()};\n    visited.insert(start.InstRecursive());\n    while (!stack.empty()) {\n        const IR::Inst* const inst{stack.back()};\n        stack.pop_back();\n        try {\n            if (const auto found = TryGetConstBuffer(inst, env, host_info, block)) {\n                if (found->handle_program == ~0U) return found;\n            }\n        } catch (const NotImplementedException&) {\n        }\n        if (IsMemoryLoad(inst->GetOpcode()) || IsTextureInstruction(*inst)) continue;\n        for (size_t arg = inst->NumArgs(); arg--;) {\n            const IR::Value arg_value{ResolveTextureHandleValue(inst->Arg(arg), block)};\n            if (arg_value.IsImmediate()) continue;\n            const IR::Inst* const arg_inst{arg_value.InstRecursive()};\n            if (visited.insert(arg_inst).second) {\n                stack.push_back(arg_inst);\n            }\n        }\n    }\n    return std::nullopt;\n}\n\n',
             ''),
            (2109, 2119, '        std::optional<ConstBufferAddr> track_addr;\n        std::exception_ptr track_error;\n        try {\n            track_addr = TrackCached(handle, env, host_info, block);\n        } catch (const NotImplementedException&) {\n            // A handle the static tracker cannot prove identical on every path (distinct Phi or\n            // Select arms, a cycle, an arithmetic expression) is tried as a draw-time program\n            // below, like Lichii and EglantinePS5.\n            track_error = std::current_exception();\n        }\n',
             '        const std::optional<ConstBufferAddr> track_addr{TrackCached(handle, env, host_info, block)};\n'),
            (2140, 2183, '            // Compute the handle from the live constant and storage buffer words when the\n            // pipeline binds the texture.\n            bool built{};\n            if (g_handle_programs) {\n                std::vector<u32> code;\n                int budget = 4096;\n                g_handle_failure = IR::Opcode::Void;\n                g_handle_too_deep = false;\n                built = BuildHandleProgram(inst.Arg(0), code, budget, block) && !g_handle_too_deep;\n                if (built) {\n                    auto& programs{*g_handle_programs};\n                    auto it{std::ranges::find(programs, code)};\n                    if (it == programs.end()) {\n                        programs.push_back(std::move(code));\n                        it = programs.end() - 1;\n                    }\n                    addr = ConstBufferAddr{\n                        .index = 0,\n                        .offset = 0,\n                        .shift_left = 0,\n                        .secondary_index = 0,\n                        .secondary_offset = 0,\n                        .secondary_shift_left = 0,\n                        .dynamic_offset = {},\n                        .count = 1,\n                        .has_secondary = false,\n                        .handle_program = static_cast<u32>(it - programs.begin()),\n                    };\n                }\n            }\n            if (!built) {\n                // A handle that changes in a loop has no draw-wide value: keep the earlier\n                // first-word search instead of rejecting the shader.\n                const auto legacy = LegacyTrackHandle(inst.Arg(0), env, host_info, block);\n                if (legacy) {\n                    addr = *legacy;\n                } else if (track_error) {\n                    std::rethrow_exception(track_error);\n                } else {\n                    throw NotImplementedException("Failed to track bindless texture constant buffer (stopped at {})",\n                                                  g_handle_failure);\n                }\n            }\n',
             '            throw NotImplementedException("Failed to track bindless texture constant buffer");\n'),
            (2255, 2257, '                   desc.has_secondary == existing.has_secondary &&\n                   desc.handle_program == existing.handle_program;\n',
             '                   desc.has_secondary == existing.has_secondary;\n'),
            (2273, 2275, '                   desc.size_shift == existing.size_shift &&\n                   desc.handle_program == existing.handle_program;\n',
             '                   desc.size_shift == existing.size_shift;\n'),
            (2296, 2298, '                   desc.count == existing.count && desc.size_shift == existing.size_shift &&\n                   desc.handle_program == existing.handle_program;\n',
             '                   desc.count == existing.count && desc.size_shift == existing.size_shift;\n'),
            (2319, 2321, '                   desc.size_shift == existing.size_shift &&\n                   desc.handle_program == existing.handle_program;\n',
             '                   desc.size_shift == existing.size_shift;\n'),
            (2415, 2417, '    g_handle_programs = &program.info.handle_programs;\n    SCOPE_EXIT { g_handle_programs = nullptr; };\n',
             ''),
            (2430, 2432, '        if (a.cbuf.offset != b.cbuf.offset) return a.cbuf.offset < b.cbuf.offset;\n        return a.cbuf.handle_program < b.cbuf.handle_program;\n',
             '        return a.cbuf.offset < b.cbuf.offset;\n'),
            (2445, 2446, '        if (IsAttributeHandle(cbuf_addr) || cbuf_addr.handle_program != ~0U) {\n',
             '        if (IsAttributeHandle(cbuf_addr)) {\n'),
            (2512, 2514, '                    flags.type != TextureType::Color2D || count != 1 || IsAttributeHandle(cbuf) ||\n                    cbuf.handle_program != ~0U) {\n',
             '                    flags.type != TextureType::Color2D || count != 1 || IsAttributeHandle(cbuf)) {\n'),
            (2545, 2546, '                    .handle_program = cbuf.handle_program,\n',
             ''),
            (2568, 2569, '                    .handle_program = cbuf.handle_program,\n',
             ''),
            (2595, 2596, '                    .handle_program = cbuf.handle_program,\n',
             ''),
            (2620, 2621, '                    .handle_program = cbuf.handle_program,\n',
             ''),
            (2828, 2840, '    // The handle programs of source join those of base (once each), and the joined\n    // descriptors refer to them at their new index.\n    std::vector<u32> program_index(source.handle_programs.size(), ~0U);\n    for (size_t program = 0; program < source.handle_programs.size(); ++program) {\n        auto& code{source.handle_programs[program]};\n        auto it{std::ranges::find(base.handle_programs, code)};\n        if (it == base.handle_programs.end()) {\n            base.handle_programs.push_back(std::move(code));\n            it = base.handle_programs.end() - 1;\n        }\n        program_index[program] = static_cast<u32>(it - base.handle_programs.begin());\n    }\n',
             ''),
            (2847, 2857, '    const auto add = [&](auto desc, std::vector<u32>& indices) {\n        if (desc.handle_program != ~0U) {\n            if (desc.handle_program >= program_index.size() ||\n                program_index[desc.handle_program] == ~0U) {\n                throw NotImplementedException("Unresolved dual vertex handle program");\n            }\n            desc.handle_program = program_index[desc.handle_program];\n        }\n        indices.push_back(descriptors.Add(desc));\n    };\n',
             ''),
            (2858, 2859, '        add(desc, joined.texture_buffers);\n',
             '        joined.texture_buffers.push_back(descriptors.Add(desc));\n'),
            (2861, 2862, '        add(desc, joined.image_buffers);\n',
             '        joined.image_buffers.push_back(descriptors.Add(desc));\n'),
            (2864, 2865, '        add(desc, joined.textures);\n',
             '        joined.textures.push_back(descriptors.Add(desc));\n'),
            (2867, 2868, '        add(desc, joined.images);\n',
             '        joined.images.push_back(descriptors.Add(desc));\n'),
    )),
    'shader_info.h': ('d3f79dbaf0670b9575bcb6786d113ce3ae7e5b33', '307fc5b1012fd7d431e5ad742cfc15a165c06fc7', (
            (11, 14, '#include <optional>\n#include <span>\n#include <vector>\n',
             ''),
            (202, 205, '    /// Index in Info::handle_programs when the handle is computed at draw time (constant\n    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.\n    u32 handle_program{~0U};\n',
             ''),
            (222, 225, '    /// Index in Info::handle_programs when the handle is computed at draw time (constant\n    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.\n    u32 handle_program{~0U};\n',
             ''),
            (256, 259, '    /// Index in Info::handle_programs when the handle is computed at draw time (constant\n    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.\n    u32 handle_program{~0U};\n',
             ''),
            (351, 354, '    /// Index in Info::handle_programs when the handle is computed at draw time (constant\n    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.\n    u32 handle_program{~0U};\n',
             ''),
            (491, 494, '    /// Texture handles the shader computes from constant buffer and storage buffer words, as\n    /// programs over those words (see EvaluateHandleProgram), evaluated for each draw.\n    std::vector<std::vector<u32>> handle_programs;\n',
             ''),
            (573, 686, '\n/// Operations of a handle program, a stack machine over 32-bit words. Operands follow the\n/// operation code in the program; values are popped right operand first.\nenum class HandleOp : u32 {\n    Immediate,     ///< value\n    Cbuf,          ///< index, offset: the constant buffer word\n    CbufDynamic,   ///< index: the word at the popped byte offset\n    Storage,       ///< binding: the storage buffer word at the popped byte offset\n    Add, Sub, Mul, And, Or, Xor, Shl, Shr, Sar, Neg, Not,\n    UMin, UMax, SMin, SMax,\n    SLt, SLe, SGt, SGe, ULt, ULe, UGt, UGe, Eq, Ne,\n    LAnd, LOr, LXor, LNot,\n    Select, ///< condition, true value, false value\n    Tee,    ///< slot: keeps the top value in the slot (shared subexpressions)\n    Load,   ///< slot: the value kept there\n    Index,  ///< the element of the descriptor array being computed\n};\n\n/// Runs a handle program; read_cbuf(index, offset) and read_storage(binding, offset) return the\n/// words it reads, and element is the descriptor array element computed (HandleOp::Index).\n/// Returns nothing for a malformed program.\ntemplate <typename ReadCbuf, typename ReadStorage>\nstd::optional<u32> EvaluateHandleProgram(std::span<const u32> code, ReadCbuf&& read_cbuf,\n                                         ReadStorage&& read_storage, u32 element = 0) {\n    std::array<u32, 64> stack{};\n    std::array<u32, 256> slots{};\n    size_t size = 0;\n    const auto pop = [&]() -> u32 { return size > 0 ? stack[--size] : 0; };\n    const auto push = [&](u32 value) {\n        if (size < stack.size()) stack[size++] = value;\n    };\n    for (size_t pc = 0; pc < code.size();) {\n        const HandleOp op = static_cast<HandleOp>(code[pc++]);\n        const auto operand = [&]() -> u32 { return pc < code.size() ? code[pc++] : 0; };\n        if (op == HandleOp::Immediate) {\n            push(operand());\n            continue;\n        }\n        if (op == HandleOp::Cbuf) {\n            const u32 index = operand();\n            push(read_cbuf(index, operand()));\n            continue;\n        }\n        if (op == HandleOp::CbufDynamic) {\n            const u32 index = operand();\n            push(read_cbuf(index, pop()));\n            continue;\n        }\n        if (op == HandleOp::Storage) {\n            const u32 binding = operand();\n            push(read_storage(binding, pop()));\n            continue;\n        }\n        if (op == HandleOp::Neg || op == HandleOp::Not || op == HandleOp::LNot) {\n            const u32 a = pop();\n            push(op == HandleOp::Neg ? 0U - a : op == HandleOp::Not ? ~a : (a == 0 ? 1U : 0U));\n            continue;\n        }\n        if (op == HandleOp::Tee) {\n            const u32 slot = operand();\n            if (slot < slots.size() && size > 0) slots[slot] = stack[size - 1];\n            continue;\n        }\n        if (op == HandleOp::Load) {\n            const u32 slot = operand();\n            push(slot < slots.size() ? slots[slot] : 0U);\n            continue;\n        }\n        if (op == HandleOp::Index) {\n            push(element);\n            continue;\n        }\n        if (op == HandleOp::Select) {\n            const u32 false_value = pop(), true_value = pop(), condition = pop();\n            push(condition != 0 ? true_value : false_value);\n            continue;\n        }\n        const u32 b = pop(), a = pop();\n        const s32 sa = static_cast<s32>(a), sb = static_cast<s32>(b);\n        switch (op) {\n        case HandleOp::Add: push(a + b); break;\n        case HandleOp::Sub: push(a - b); break;\n        case HandleOp::Mul: push(a * b); break;\n        case HandleOp::And: push(a & b); break;\n        case HandleOp::Or: push(a | b); break;\n        case HandleOp::Xor: push(a ^ b); break;\n        case HandleOp::Shl: push(b >= 32 ? 0U : a << b); break;\n        case HandleOp::Shr: push(b >= 32 ? 0U : a >> b); break;\n        case HandleOp::Sar: push(static_cast<u32>(sa >> (b >= 32 ? 31 : b))); break;\n        case HandleOp::UMin: push(a < b ? a : b); break;\n        case HandleOp::UMax: push(a > b ? a : b); break;\n        case HandleOp::SMin: push(static_cast<u32>(sa < sb ? sa : sb)); break;\n        case HandleOp::SMax: push(static_cast<u32>(sa > sb ? sa : sb)); break;\n        case HandleOp::SLt: push(sa < sb); break;\n        case HandleOp::SLe: push(sa <= sb); break;\n        case HandleOp::SGt: push(sa > sb); break;\n        case HandleOp::SGe: push(sa >= sb); break;\n        case HandleOp::ULt: push(a < b); break;\n        case HandleOp::ULe: push(a <= b); break;\n        case HandleOp::UGt: push(a > b); break;\n        case HandleOp::UGe: push(a >= b); break;\n        case HandleOp::Eq: push(a == b); break;\n        case HandleOp::Ne: push(a != b); break;\n        case HandleOp::LAnd: push(a != 0 && b != 0); break;\n        case HandleOp::LOr: push(a != 0 || b != 0); break;\n        case HandleOp::LXor: push((a != 0) != (b != 0)); break;\n        default: return std::nullopt;\n        }\n    }\n    if (size != 1) return std::nullopt;\n    return stack[0];\n}\n\n',
             ''),
    )),
    'gl_compute_pipeline.cpp': ('a73ce66b8a5ede6d98ffc410bc3ceef235b9f2dd', '4f23ba2a632efd143af658775158e0091928777c', (
            (14, 15, '#include "video_core/shader_handle_program.h"\n',
             ''),
            (107, 113, '    const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {\n        if (cbuf >= cbufs.size() || ((qmd.const_buffer_enable_mask >> cbuf) & 1U) == 0) {\n            return {};\n        }\n        return {cbufs[cbuf].Address(), static_cast<u32>(cbufs[cbuf].size)};\n    }};\n',
             ''),
            (114, 120, '        if (desc.handle_program != ~0U) {\n            // Handle computed from the live constant and storage buffer words.\n            return TexturePair(VideoCommon::EvaluateTextureHandle(\n                                   info, desc.handle_program, *gpu_memory, cbuf_binding, 1, index),\n                               via_header_index);\n        }\n',
             ''),
    )),
    'gl_graphics_pipeline.cpp': ('579edebc98f787acdf6a5824ec4b5be90862a01c', 'c82545a4f4821b3b0eaf3907bdf3ce688efe13cf', (
            (19, 20, '#include "video_core/shader_handle_program.h"\n',
             ''),
            (308, 314, '        const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {\n            if (cbuf >= cbufs.size() || !cbufs[cbuf].enabled) {\n                return {};\n            }\n            return {cbufs[cbuf].address, static_cast<u32>(cbufs[cbuf].size)};\n        }};\n',
             ''),
            (315, 322, '            if (desc.handle_program != ~0U) {\n                // Handle computed from the live constant and storage buffer words.\n                return TexturePair(VideoCommon::EvaluateTextureHandle(\n                                       info, desc.handle_program, *gpu_memory, cbuf_binding,\n                                       1, index),\n                                   via_header_index);\n            }\n',
             ''),
    )),
    'vk_compute_pipeline.cpp': ('58711e2703dc04dc37f351ab83e1a798768a65df', '73a53c23ba5168ef8c57cff91e9b16940f7d3673', (
            (23, 24, '#include "video_core/shader_handle_program.h"\n',
             ''),
            (214, 220, '            if (desc.handle_program != ~0U) {\n                if (desc.count != 1 || desc.handle_program >= info.handle_programs.size()) {\n                    return false;\n                }\n                continue;\n            }\n',
             ''),
            (284, 290, '    const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {\n        if (cbuf >= cbufs.size() || ((qmd.const_buffer_enable_mask >> cbuf) & 1U) == 0) {\n            return {};\n        }\n        return {cbufs[cbuf].Address(), static_cast<u32>(cbufs[cbuf].size)};\n    }};\n',
             ''),
            (291, 298, '        if (desc.handle_program != ~0U) {\n            // Handle computed from the live constant and storage buffer words.\n            return TexturePair(VideoCommon::EvaluateTextureHandle(\n                                   info, desc.handle_program, gpu_memory, cbuf_binding,\n                                   device.GetStorageBufferAlignment(), index),\n                               via_header_index);\n        }\n',
             ''),
    )),
    'vk_compute_pipeline_cost.cpp': ('dd1404315b081979c9051d58163a38acad3cdaed', 'd016a5e8cee5c4a3d81788aa0d9ee382a61fcc79', (
            (30, 31, '#include "video_core/shader_handle_program.h"\n',
             ''),
            (367, 373, '            if (desc.handle_program != ~0U) {\n                if (desc.count != 1 || desc.handle_program >= info.handle_programs.size()) {\n                    return false;\n                }\n                continue;\n            }\n',
             ''),
            (492, 498, '    const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {\n        if (cbuf >= cbufs.size() || ((qmd.const_buffer_enable_mask >> cbuf) & 1U) == 0) {\n            return {};\n        }\n        return {cbufs[cbuf].Address(), static_cast<u32>(cbufs[cbuf].size)};\n    }};\n',
             ''),
            (499, 506, '        if (desc.handle_program != ~0U) {\n            // Handle computed from the live constant and storage buffer words.\n            return TexturePair(VideoCommon::EvaluateTextureHandle(\n                                   info, desc.handle_program, gpu_memory, cbuf_binding,\n                                   device.GetStorageBufferAlignment(), index),\n                               via_header_index);\n        }\n',
             ''),
    )),
    'vk_graphics_pipeline.cpp': ('d380609867ccd8caf8d058b1dd8f6fda6bdba70f', '01615e31f1de6e5c88909b13d8ebef7b83822b1d', (
            (31, 32, '#include "video_core/shader_handle_program.h"\n',
             ''),
            (464, 470, '                if (desc.handle_program != ~0U) {\n                    if (desc.count != 1 || desc.handle_program >= info.handle_programs.size()) {\n                        return false;\n                    }\n                    continue;\n                }\n',
             ''),
            (525, 531, '        const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {\n            if (cbuf >= cbufs.size() || !cbufs[cbuf].enabled) {\n                return {};\n            }\n            return {cbufs[cbuf].address, static_cast<u32>(cbufs[cbuf].size)};\n        }};\n',
             ''),
            (532, 539, '            if (desc.handle_program != ~0U) {\n                // Handle computed from the live constant and storage buffer words.\n                return TexturePair(VideoCommon::EvaluateTextureHandle(\n                                       info, desc.handle_program, *gpu_memory, cbuf_binding,\n                                       device.GetStorageBufferAlignment(), index),\n                                   via_header_index);\n            }\n',
             ''),
    )),
    'vk_graphics_pipeline_cost.cpp': ('f28d14a969f6dd97a2b7b5ff5ca4b96b5a7224d8', '1b2f33ae15d138fa25ce4127f676782006bd2edd', (
            (40, 41, '#include "video_core/shader_handle_program.h"\n',
             ''),
            (757, 763, '                if (desc.handle_program != ~0U) {\n                    if (desc.count != 1 || desc.handle_program >= info.handle_programs.size()) {\n                        return false;\n                    }\n                    continue;\n                }\n',
             ''),
            (818, 824, '        const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {\n            if (cbuf >= cbufs.size() || !cbufs[cbuf].enabled) {\n                return {};\n            }\n            return {cbufs[cbuf].address, static_cast<u32>(cbufs[cbuf].size)};\n        }};\n',
             ''),
            (825, 832, '            if (desc.handle_program != ~0U) {\n                // Handle computed from the live constant and storage buffer words.\n                return TexturePair(VideoCommon::EvaluateTextureHandle(\n                                       info, desc.handle_program, *gpu_memory, cbuf_binding,\n                                       device.GetStorageBufferAlignment(), index),\n                                   via_header_index);\n            }\n',
             ''),
    )),
}



def restore_packed_r16(name, source):
    source = restore_fc27_handle_program(name, source)
    # Audit-only inverse of the whole-file authenticated native Phi neutral
    # min/max and full-width insertion identity extension. Historical FC27
    # receipts must still see their byte-identical predecessor, never a
    # relaxed source fingerprint. This never touches the selected C++ shader
    # runtime or source fixture.
    if name.split('/')[-1] == "texture_pass.cpp" and (
        blob(source.encode()) == "60265a5a3f1b71000f5189e876c50e7e3610d168"
    ):
        minmax_new = '''        case IR::Opcode::UMin32:
        case IR::Opcode::UMax32:
        case IR::Opcode::SMin32:
        case IR::Opcode::SMax32: {
            // Ordered min/max also preserve an identical loop value, and an
            // immediate neutral bound preserves every 32-bit word:
            // UMin(~0), UMax(0), SMin(INT_MAX), SMax(INT_MIN). Signedness
            // and runtime CBUF contents cannot change those identities.
            const u32 neutral = source->GetOpcode() == IR::Opcode::UMin32 ? ~u32{0} :
                                source->GetOpcode() == IR::Opcode::UMax32 ? 0U :
                                source->GetOpcode() == IR::Opcode::SMin32 ? 0x7FFFFFFFU :
                                                                           0x80000000U;
            const auto is_phi = [&](IR::Value operand) {
                return SkipMaskedPhiIdentityAlias(operand) == phi;
            };
            const auto is_neutral = [&](IR::Value operand) {
                return operand.IsImmediate() && operand.Type() == IR::Type::U32 &&
                       operand.U32() == neutral;
            };
            if (is_phi(source->Arg(0)) && is_neutral(source->Arg(1))) {
                incoming = source->Arg(0);
                break;
            }
            if (is_phi(source->Arg(1)) && is_neutral(source->Arg(0))) {
                incoming = source->Arg(1);
                break;
            }
            if (!is_phi(source->Arg(0)) || !is_phi(source->Arg(1))) return false;
            incoming = source->Arg(0);
            break;
        }
'''
        minmax_old = '''        case IR::Opcode::UMin32:
        case IR::Opcode::UMax32:
        case IR::Opcode::SMin32:
        case IR::Opcode::SMax32:
            // Ordered min/max also preserve an identical loop value.
            // Signedness and runtime CBUF contents cannot affect x op x.
            if (SkipMaskedPhiIdentityAlias(source->Arg(0)) != phi ||
                SkipMaskedPhiIdentityAlias(source->Arg(1)) != phi) return false;
            incoming = source->Arg(0);
            break;
'''
        insert_new = '''        case IR::Opcode::BitFieldInsert: {
            // The IR's bitfield insertion has no effect when the inserted
            // field is empty or begins after the 32-bit destination, and it
            // yields the inserted word when the whole 32-bit word is written
            // at offset zero. Prove those immediate bounds first; a partial
            // field may alter the handle on each loop.
            const IR::Value offset = source->Arg(2).Resolve();
            const IR::Value count = source->Arg(3).Resolve();
            if (!offset.IsImmediate() || !count.IsImmediate() ||
                offset.Type() != IR::Type::U32 || count.Type() != IR::Type::U32) return false;
            if (count.U32() == 0 || offset.U32() >= 32) {
                incoming = source->Arg(0);
                break;
            }
            if (offset.U32() == 0 && count.U32() >= 32) {
                incoming = source->Arg(1);
                break;
            }
            return false;
        }
'''
        insert_old = '''        case IR::Opcode::BitFieldInsert: {
            // The IR's bitfield insertion has no effect when the inserted
            // field is empty or begins after the 32-bit destination.
            // Ignore the inserted value ONLY after proving those immediate
            // bounds; a nonempty field may alter the handle on each loop.
            const IR::Value offset = source->Arg(2).Resolve();
            const IR::Value count = source->Arg(3).Resolve();
            if (!offset.IsImmediate() || !count.IsImmediate() ||
                offset.Type() != IR::Type::U32 || count.Type() != IR::Type::U32 ||
                (count.U32() != 0 && offset.U32() < 32)) return false;
            incoming = source->Arg(0);
            break;
        }
'''
        assert source.count(minmax_new) == 1 and source.count(insert_new) == 1, (
            "FC27 neutral min/max Phi inverse anchors drift")
        historical = source.replace(minmax_new, minmax_old, 1).replace(insert_new, insert_old, 1)
        assert blob(historical.encode()) == "c1b369b865e434a63efd00c209e591531d2f6f42", (
            "FC27 neutral min/max Phi predecessor drift", blob(historical.encode()))
        source = historical
    # Audit-only inverse of the *whole-file authenticated* native Phi
    # bitfield identity extension. Historical FC27 receipts must still see
    # their byte-identical predecessor, never a relaxed source fingerprint.
    # This never touches the selected C++ shader runtime or source fixture.
    if name.split('/')[-1] == "texture_pass.cpp" and (
        blob(source.encode()) == "c1b369b865e434a63efd00c209e591531d2f6f42"
    ):
        begin = "        case IR::Opcode::BitFieldInsert: {\n"
        end = "        case IR::Opcode::ISub32: {\n"
        assert source.count(begin) == 1 and source.count(end) == 1, (
            "FC27 bitfield Phi inverse anchors drift")
        first = source.index(begin)
        last = source.index(end, first)
        assert first < last, "FC27 bitfield Phi inverse order changed"
        historical = source[:first] + source[last:]
        assert blob(historical.encode()) == "b88925acc46947d656a5befeaf42bdce3033e2f9", (
            "FC27 bitfield Phi predecessor drift", blob(historical.encode()))
        source = historical
    # Lichii #3471 inserted exactly one indexed-store output mask in the
    # active shader reflection ABI. Older NS1 attribute receipts operate on
    # an in-memory view without it; keep the exact predecessor SHA sealed.
    if name.split('/')[-1] == "shader_info.h" and (
        blob(source.encode()) == "d3f79dbaf0670b9575bcb6786d113ce3ae7e5b33"
    ):
        marker = ("    // The guest output map: the only outputs an indexed store may address.\n"
                  "    VaryingState indexed_stores;\n")
        assert source.count(marker) == 1
        source = source.replace(marker, "", 1)
        assert blob(source.encode()) == "1ae5b9cc3f30d4dd58059f5f90ec1fee3103ea26", (
            "indexed-output mask ABI predecessor drift", blob(source.encode()))
    # The FC27 null-TIC / indexed-output compiler changes require a new
    # native Vulkan environment-cache generation. For historical shader
    # receipts, reconstruct the exact previous owner *before* all existing
    # per-feature reverse checks; no historical fingerprint is replaced.
    if name.split('/')[-1] == "vk_pipeline_cache_cost.cpp" and (
        blob(source.encode()) == "8a335d070713e20d78b7c005527749f49f957f68"
    ):
        assert source.count("constexpr u32 CACHE_VERSION = 22;") == 1
        source = source.replace("constexpr u32 CACHE_VERSION = 22;",
                                "constexpr u32 CACHE_VERSION = 21;", 1)
        assert blob(source.encode()) == "61bf9cac0979b183a6a73cf4dc0327005008a66a", (
            "FC27 cache-v22 predecessor drift", blob(source.encode()))
    source = restore_native_root_table_handles(name, source)
    if name.split('/')[-1] == "texture_pass.cpp" and "Invalid bound texture CBUF bank" in source:
        newer = "    } else {\n        // Bound handles must not turn a guest bank into an internal sentinel.\n        const u32 bank = env.TextureBoundBuffer();\n        if (bank >= Info::MAX_CBUFS) {\n            throw NotImplementedException(\"Invalid bound texture CBUF bank\");\n        }\n        addr = ConstBufferAddr{\n            .index = bank,"
        older = "    } else {\n        addr = ConstBufferAddr{\n            .index = env.TextureBoundBuffer(),"
        assert source.count(newer) == 1
        source = source.replace(newer, older, 1)
        assert blob(source.encode()) == "eff8aadb890451002df9d7c8c8767a2921703b75"
    source = restore_fc27_idempotent_phi_provenance(name, source)
    source = restore_fc27_phi_select_identity_alias(name, source)
    source = restore_fc27_shifted_dead_pair(name, source)
    source = restore_fc27_seeded_select_phi(name, source)
    source = restore_fc27_failed_shader_environment_replay(name, source)
    source = restore_fc27_bounded_guest_shader_failures(name, source)
    source = restore_fc27_dead_or_before_pair(name, source)
    source = restore_fc27_masked_phi_neutral_alias(name, source)
    source = restore_fc27_constant_minmax(name, source)
    source = restore_fc27_proven_literal_phi(name, source)
    source = restore_fc27_masked_dead_cbuf_pair(name, source)
    source = restore_fc27_fixed_cbuf_or_canonicalization(name, source)
    source = restore_fc27_effective_phi_mask(name, source)
    source = restore_fc27_select_phi_identity(name, source)
    source = restore_fc27_idempotent_masked_phi(name, source)
    source = restore_fc27_track_exception_reason(name, source)
    source = restore_fc27_wide_cbuf_lane(name, source)
    source = restore_fc27_zero_mask_provenance_v2(name, source)
    source = restore_fc27_contextual_zero_mask(name, source)
    source = restore_fc27_self_subtraction(name, source)
    source = restore_fc27_or_xor(name, source)
    source = restore_fc27_neutral_and32(name, source)
    source = restore_fc27_error_receipt(name, source)
    # The PS5-only FC27 deterministic retry policy postdates this historical
    # dynamic-handle receipt. Reverse ONLY the exact selected reviewed owner
    # on an in-memory audit copy; keep the live retry fix and all old seals.
    if name.split('/')[-1] == 'vk_pipeline_cache_cost.cpp' and blob(source.encode()) == '75627a0cdcb65a97814047b9610e8377c7eb94ef':
        snippets = (
            ('#ifdef PS5_NATIVE\n#include "video_core/renderer_vulkan/guest_shader_retry_policy.h"\n#endif\n', ''),
            ('        GuestShaderRetryPolicy::BeginFirstUse();\n', ''),
            ('        if (!pipeline && GuestShaderRetryPolicy::MayRetry()) {', '        if (!pipeline) {'),
            ('    // A deterministic bindless IR cycle cannot recover two seconds later\n'
             '    // with an unchanged shader key. Only the matching rejection is skipped;\n'
             '    // all other failures retain their bounded retry.\n'
             '    GuestShaderRetryPolicy::ObserveFailure(exception.what());\n', ''),
            ('    GuestShaderRetryPolicy::ObserveFailure(exception.what());\n', ''),
        )
        expected=(1,2,2,1,1)
        for (newer, older), occurrences in zip(snippets, expected):
            assert source.count(newer)==occurrences, ('FC27 retry successor drift', newer)
            source=source.replace(newer,older,occurrences)
        assert blob(source.encode())=='3ed746ed9a037fac2c33e832ec4489e6c91bb64e', (
            'FC27 retry predecessor drift', blob(source.encode()))
    source = restore_quiet_shader_hash_owner(name, source)
    source = restore_shader_reject_reason(name, source)
    source = restore_cbuf_handle_extent(name, source)
    source = restore_cbuf_handle_admission(name, source)
    source = restore_empty_compute(name, source)
    source = restore_early_compute_admission(name, source)
    source = restore_indexed_quad_receipt(name, source)
    source = restore_geometry_offset_receipt(name, source)
    source = restore_dispatch_owner_receipt(name, source)
    source = restore_acquired_owner_receipt(name, source)
    source = restore_owner_span_admission(name, source)
    source = restore_stage_storage_budget(name, source)
    source = restore_native_astc_tiling(name, source)
    if name.split('/')[-1] == 'vk_pipeline_cache_cost.cpp' and blob(source.encode()) == '24da5e7f7a11828c177fff959ea72f3dbe95dd6e':
        after = "void PipelineCache::SerializeVulkanPipelineCache(const std::filesystem::path& filename,\n                                                 const vk::PipelineCache& pipeline_cache,\n                                                 u32 cache_version) {\n    auto timer = Eden::Performance::VulkanTimer(18);\n#ifdef PS5_NATIVE\n    // A soft rejection must re-arm the existing GPU-owner quota. Only a\n    // complete, compatible and installed snapshot is a successful save.\n    struct SaveReceipt {\n        std::atomic_bool& failed;\n        bool saved{};\n        ~SaveReceipt() {\n            if (!saved) failed.store(true, std::memory_order_release);\n        }\n    } receipt{flush_worker_failed};\n    // Keep shutdown and background saves serialized, including the read.\n    static std::mutex save_mutex;\n    std::unique_lock<std::mutex> save_lock;\n    std::filesystem::path staging;\n    bool staging_started{};\n    try {\n        save_lock = std::unique_lock{save_mutex};\n        size_t cache_size = 0;\n        std::vector<char> cache_data;\n        if (!pipeline_cache || pipeline_cache.Read(&cache_size, nullptr) != VK_SUCCESS ||\n            cache_size < kNativeDriverCacheHeaderSize) {\n            throw std::runtime_error(\"Driver cache size query failed or returned a short header\");\n        }\n        if (cache_size > kNativeDriverCacheStagingLimit) {\n            throw std::runtime_error(\"Driver cache exceeds native staging budget\");\n        }\n        cache_data.resize(cache_size);\n        // Encore deliberately rejects VK_INCOMPLETE, even with usable\n        // bytes: an overtaken read must not replace the complete checkpoint.\n        if (pipeline_cache.Read(&cache_size, cache_data.data()) != VK_SUCCESS ||\n            cache_size < kNativeDriverCacheHeaderSize || cache_size > cache_data.size()) {\n            throw std::runtime_error(\"Driver cache snapshot incomplete or invalid\");\n        }\n        // Enforce the same identity contract as LoadVulkanPipelineCache,\n        // before opening the staging file or changing the last good cache.\n        std::array<unsigned char, kNativeDriverCacheHeaderSize> driver_header{};\n        std::copy_n(cache_data.begin(), driver_header.size(), driver_header.begin());\n        if (!NativeDriverCacheHeaderMatches(driver_header, device.GetPhysical().GetProperties())) {\n            throw std::runtime_error(\"Driver cache snapshot has an incompatible header\");\n        }\n        staging = filename;\n        staging += \".new\";\n        std::ofstream file;\n        file.exceptions(std::ios::failbit | std::ios::badbit);\n        staging_started = true;\n        file.open(staging, std::ios::binary | std::ios::trunc);\n        file.write(VULKAN_CACHE_MAGIC_NUMBER.data(), VULKAN_CACHE_MAGIC_NUMBER.size())\n            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));\n        file.write(cache_data.data(), static_cast<std::streamsize>(cache_size));\n        file.flush();\n        file.close();\n        std::error_code rename_error;\n        std::filesystem::rename(staging, filename, rename_error);\n        if (rename_error) {\n            std::error_code cleanup_error;\n            std::filesystem::remove(staging, cleanup_error);\n            staging_started = false;\n            throw std::runtime_error(\"Driver cache rename failed\");\n        }\n        last_cache_size.store(cache_size, std::memory_order_relaxed);\n        receipt.saved = true;\n        // Preserve the launcher/services success marker. Diagnostics are\n        // not part of the save receipt and cannot invalidate a saved file.\n        try {\n            LOG_INFO(Render_Vulkan, \"Saved PS5 driver pipeline cache atomically: {}\",\n                     Common::FS::PathToUTF8String(filename));\n        } catch (...) {\n        }\n    } catch (const std::exception& error) {\n        if (staging_started) {\n            std::error_code cleanup_error;\n            std::filesystem::remove(staging, cleanup_error);\n        }\n        // Cache saving is optional, including at shutdown after allocation\n        // failure. A failed warning must not terminate the process.\n        try {\n            LOG_WARNING(Common_Filesystem, \"Retained old driver cache after failed save: {}\", error.what());\n        } catch (...) {\n        }\n    }\n#else\n    try {\n        std::ofstream file(filename, std::ios::binary);\n        file.exceptions(std::ifstream::failbit);\n        if (!file.is_open())\n            return;\n        file.write(VULKAN_CACHE_MAGIC_NUMBER.data(), VULKAN_CACHE_MAGIC_NUMBER.size())\n            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));\n        size_t cache_size = 0;\n        std::vector<char> cache_data;\n        if (pipeline_cache) {\n            pipeline_cache.Read(&cache_size, nullptr);\n            cache_data.resize(cache_size);\n            pipeline_cache.Read(&cache_size, cache_data.data());\n        }\n        file.write(cache_data.data(), cache_size);\n    } catch (const std::ios_base::failure& error) {\n        LOG_ERROR(Common_Filesystem, \"{}\", error.what());\n    }\n#endif\n}\n"
        before = "void PipelineCache::SerializeVulkanPipelineCache(const std::filesystem::path& filename,\n                                                 const vk::PipelineCache& pipeline_cache,\n                                                 u32 cache_version) {\n    auto timer = Eden::Performance::VulkanTimer(18);\n#ifdef PS5_NATIVE\n    // A soft rejection (including a failed rename) must reach the same\n    // owner-thread retry handoff as an exception. Publish the exact size\n    // only after the staging file is successfully installed.\n    struct SaveReceipt {\n        std::atomic_bool& failed;\n        bool saved{};\n        ~SaveReceipt() {\n            if (!saved) failed.store(true, std::memory_order_release);\n        }\n    } receipt{flush_worker_failed};\n    // The foreground title may exit while background serializer work exists.\n    // Serialize staged files to one writer at a time. Never erase the\n    // previously verified driver cache in a write/rename failure path.\n    static std::mutex save_mutex;\n    const std::lock_guard save_lock{save_mutex};\n    auto staging = filename;\n    staging += \".new\";\n    try {\n        std::ofstream file;\n        file.exceptions(std::ios::failbit | std::ios::badbit);\n        file.open(staging, std::ios::binary | std::ios::trunc);\n        file.write(VULKAN_CACHE_MAGIC_NUMBER.data(), VULKAN_CACHE_MAGIC_NUMBER.size())\n            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));\n\n        size_t cache_size = 0;\n        std::vector<char> cache_data;\n        if (!pipeline_cache || pipeline_cache.Read(&cache_size, nullptr) != VK_SUCCESS ||\n            cache_size < kNativeDriverCacheHeaderSize) {\n            throw std::runtime_error(\"Driver cache size query failed or returned a short header\");\n        }\n        {\n            if (cache_size > kNativeDriverCacheStagingLimit) {\n                LOG_WARNING(Render_Vulkan, \"Driver cache exceeds native staging budget; retaining old cache\");\n                file.close();\n                std::error_code cleanup_error;\n                std::filesystem::remove(staging, cleanup_error);\n                return;\n            }\n            cache_data.resize(cache_size);\n            // The cache can grow between the query and the data read while\n            // pipeline workers compile. Never replace a complete disk cache\n            // with an incomplete or failed snapshot.\n            if (pipeline_cache.Read(&cache_size, cache_data.data()) != VK_SUCCESS ||\n                cache_size < kNativeDriverCacheHeaderSize || cache_size > cache_data.size()) {\n                throw std::runtime_error(\"Driver cache snapshot incomplete or invalid\");\n            }\n        }\n        if (cache_size != 0)\n            file.write(cache_data.data(), static_cast<std::streamsize>(cache_size));\n        file.flush();\n        file.close();\n        std::error_code rename_error;\n        std::filesystem::rename(staging, filename, rename_error);\n        if (rename_error) {\n            LOG_WARNING(Common_Filesystem, \"Driver cache rename failed: {}\", rename_error.message());\n            std::error_code cleanup_error;\n            std::filesystem::remove(staging, cleanup_error);\n            return;\n        }\n        last_cache_size.store(cache_size, std::memory_order_relaxed);\n        receipt.saved = true;\n        LOG_INFO(Render_Vulkan, \"Saved PS5 driver pipeline cache atomically: {}\",\n                 Common::FS::PathToUTF8String(filename));\n    } catch (const std::exception& error) {\n        LOG_WARNING(Common_Filesystem, \"Retained old driver cache after failed save: {}\", error.what());\n        std::error_code cleanup_error;\n        std::filesystem::remove(staging, cleanup_error);\n    }\n#else\n    try {\n        std::ofstream file(filename, std::ios::binary);\n        file.exceptions(std::ifstream::failbit);\n        if (!file.is_open())\n            return;\n        file.write(VULKAN_CACHE_MAGIC_NUMBER.data(), VULKAN_CACHE_MAGIC_NUMBER.size())\n            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));\n        size_t cache_size = 0;\n        std::vector<char> cache_data;\n        if (pipeline_cache) {\n            pipeline_cache.Read(&cache_size, nullptr);\n            cache_data.resize(cache_size);\n            pipeline_cache.Read(&cache_size, cache_data.data());\n        }\n        file.write(cache_data.data(), cache_size);\n    } catch (const std::ios_base::failure& error) {\n        LOG_ERROR(Common_Filesystem, \"{}\", error.what());\n    }\n#endif\n}\n"
        assert source.count(after) == 1, ('driver save reverse drift', name)
        source = source.replace(after, before, 1)
        assert blob(source.encode()) == '11ea44433b6890e40b68068ebe431de7f619d766', ('driver save predecessor drift', name)
    source = restore_dynamic_pair(name, source)
    source = restore_mesh_draw_limits(name, source)
    record = _PACKED_R16_RECEIPTS.get(name)
    if record is None:
        return source
    digest = blob(source.encode())
    if digest == record['before_blob']:
        return source
    assert digest == record['after_blob'], ('packed R16 owner drift', name, digest)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('packed R16 reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('packed R16 predecessor drift', name)
    return source

# Restore one exact NS2 presentation-format delta before the historical
# R23/QMD texture-owner oracles. Only the audited full-file successor is
# normalized; all original reverse hunks and predecessor digests remain strict.
def restore_ns2_framebuffer_formats(name, source):
    if name != "texture_cache.h" or blob(source.encode()) != "508e7dd930c7aed931799c44cc94fa71ac9a4aa0":
        return source
    after = (
        "        case Service::android::PixelFormat::Bgra8888:\n"
        "            return PixelFormat::B8G8R8A8_UNORM;\n"
        "        case Service::android::PixelFormat::Rgba1010102:\n"
        "            return PixelFormat::A2B10G10R10_UNORM;\n"
        "        case Service::android::PixelFormat::RgbaFp16:\n"
        "            return PixelFormat::R16G16B16A16_FLOAT;\n"
        "        default:"
    )
    before = (
        "        case Service::android::PixelFormat::Bgra8888:\n"
        "            return PixelFormat::B8G8R8A8_UNORM;\n"
        "        default:"
    )
    assert source.count(after) == 1, ("NS2 pixel-format successor drift", name)
    source = source.replace(after, before, 1)
    assert blob(source.encode()) == "82027e77091d3b85e607f9472e67cffb8d2c96ca", (
        "NS2 pixel-format predecessor drift", name
    )
    return source


# Strict audit-only inverse of the native PS5 Vulkan image/view changes.
# Only the exact reviewed successor is accepted. Shipping code is unchanged.
def restore_native_cost_physical_views(name, source):
    if name != "vk_texture_cache_cost.cpp":
        return source
    before = "ebd9f052dd5ec4bf59dd294c6305cff531045d19"
    after = "3e90f8fc7f8b00d746baad262e34e432acb3d6c2"
    current = blob(source.encode())
    if current == before:
        return source
    if current != after:
        return source  # Existing R23 receipts reject unreviewed sources.
    inverse = [
    [
        "    // Never manufacture a cube view bypassing the constructor's admission.\n    if (!image_handle ||\n        (image_id != VideoCommon::NULL_IMAGE_ID &&\n         ((view_type == VK_IMAGE_VIEW_TYPE_CUBE &&\n           !image_views[static_cast<size_t>(Shader::TextureType::ColorCube)]) ||\n          (view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY &&\n           !image_views[static_cast<size_t>(Shader::TextureType::ColorArrayCube)])))) {\n        return {};\n    }\n    return device->GetLogical().CreateImageView({\n        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,\n        .pNext = nullptr,\n        .flags = 0,\n        .image = image_handle,\n        .viewType = view_type,",
        "    return device->GetLogical().CreateImageView({\n        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,\n        .pNext = nullptr,\n        .flags = 0,\n        .image = image_handle,\n        .viewType = view_type,"
    ],
    [
        "        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:\n            break;\n        case VK_IMAGE_VIEW_TYPE_CUBE:\n            subresource_range.layerCount = 6;\n            break;\n        default:\n            subresource_range.layerCount = 1;\n            break;",
        "        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:\n            break;\n        default:\n            subresource_range.layerCount = 1;\n            break;"
    ],
    [
        "    VkImageSubresourceRange subresource_range = MakeSubresourceRange(\n        aspect_mask, host_view_range.value_or(range));\n#ifdef EDEN_NS2_VIEW_DIMENSION_GUARD",
        "    VkImageSubresourceRange subresource_range = MakeSubresourceRange(aspect_mask, range);\n#ifdef EDEN_NS2_VIEW_DIMENSION_GUARD"
    ],
    [
        "    auto view = MakeView(vk_format, VK_IMAGE_ASPECT_COLOR_BIT, texture_type);\n    if (!view) {\n        return VK_NULL_HANDLE;\n    }\n    const VkImageView handle = *view;\n    storage_views.push_back({vk_format, texture_type, std::move(view)});",
        "    auto view = MakeView(vk_format, VK_IMAGE_ASPECT_COLOR_BIT, texture_type);\n    const VkImageView handle = *view;\n    storage_views.push_back({vk_format, texture_type, std::move(view)});"
    ],
    [
        "    case VideoCommon::ImageViewType::Cube:\n    case VideoCommon::ImageViewType::CubeArray: {\n        const bool compatible = image.info.type == ImageType::e2D &&\n            image.info.num_samples == 1 && image.info.resources.layers >= 6 &&\n            image.info.size.width != 0 &&\n            image.info.size.width == image.info.size.height &&\n            !device->HasBrokenCubeImageCompatibility();\n        const bool valid_layers = range.base.layer >= 0 &&\n            range.extent.layers >= 6 && range.extent.layers % 6 == 0 &&\n            u64{static_cast<u32>(range.base.layer)} +\n                u64{static_cast<u32>(range.extent.layers)} <=\n                    u64{static_cast<u32>(image.info.resources.layers)};\n        const bool valid_levels = range.base.level >= 0 && range.extent.levels > 0 &&\n            u64{static_cast<u32>(range.base.level)} +\n                u64{static_cast<u32>(range.extent.levels)} <=\n                    u64{static_cast<u32>(host_levels)};\n        if (!compatible || !valid_layers || !valid_levels) {\n            static std::atomic<u32> rejected_cube_views{};\n            if (rejected_cube_views.fetch_add(1, std::memory_order_relaxed) < 8) {\n                LOG_WARNING(Render_Vulkan,\n                            \"Rejected native Vulkan cube view without compatible backing\");\n            }\n            break;\n        }\n        create(TextureType::ColorCube, 6);\n        if (device->GetPhysical().GetFeatures().imageCubeArray) {\n            create(TextureType::ColorArrayCube, std::nullopt);\n        }\n        break;\n    }",
        "    case VideoCommon::ImageViewType::Cube:\n    case VideoCommon::ImageViewType::CubeArray:\n        create(TextureType::ColorCube, 6);\n        create(TextureType::ColorArrayCube, std::nullopt);\n        break;"
    ],
    [
        "        .subresourceRange = MakeSubresourceRange(aspect_mask, *host_view_range),",
        "        .subresourceRange = MakeSubresourceRange(aspect_mask, info.range),"
    ],
    [
        "      samples(ConvertSampleCount(image.info.num_samples)) {\n    using Shader::TextureType;\n\n    // Mirror physical image allocation without modifying the guest range.\n    // 2D views of 3D depth slices remain legal under 2D_ARRAY_COMPATIBLE_BIT.\n    const s32 host_levels = image.info.num_samples == 1 ? image.info.resources.levels : 1;\n    const s32 host_layers = image.info.type != ImageType::e3D\n        ? image.info.resources.layers\n        : info.type == VideoCommon::ImageViewType::e3D\n            ? 1\n            : static_cast<s32>(std::max(1u, image.info.size.depth >>\n                std::min(std::max(range.base.level, 0), 31)));\n    if (!image_handle || host_levels <= 0 || host_layers <= 0 ||\n        range.base.level < 0 || range.base.level >= host_levels ||\n        range.base.layer < 0 || range.base.layer >= host_layers ||\n        range.extent.levels <= 0 || range.extent.layers <= 0) {\n        static std::atomic<u32> rejected_host_views{};\n        if (rejected_host_views.fetch_add(1, std::memory_order_relaxed) < 8) {\n            LOG_WARNING(Render_Vulkan,\n                        \"Rejected native Vulkan image view outside physical mip/layer bounds\");\n        }\n        // Later storage/depth/color aliases cannot retry the invalid view.\n        image_handle = VK_NULL_HANDLE;\n        return;\n    }\n    host_view_range = range;\n    host_view_range->extent.levels =\n        std::min(range.extent.levels, host_levels - range.base.level);\n    host_view_range->extent.layers =\n        std::min(range.extent.layers, host_layers - range.base.layer);\n\n    const VkImageAspectFlags aspect_mask = ImageViewAspectMask(info);",
        "      samples(ConvertSampleCount(image.info.num_samples)) {\n    using Shader::TextureType;\n\n    const VkImageAspectFlags aspect_mask = ImageViewAspectMask(info);"
    ],
    [
        "        // MSAA images have exactly one mip and 3D images one array layer.\n        // Leave the guest texture's layout and stride metadata unchanged.\n        .mipLevels = info.num_samples == 1 ? static_cast<u32>(info.resources.levels) : 1U,\n        .arrayLayers = info.type == ImageType::e3D ? 1U\n                                                 : static_cast<u32>(info.resources.layers),\n        .samples = ConvertSampleCount(info.num_samples),",
        "        .mipLevels = static_cast<u32>(info.resources.levels),\n        .arrayLayers = static_cast<u32>(info.resources.layers),\n        .samples = ConvertSampleCount(info.num_samples),"
    ],
    [
        "    if (info.type == ImageType::e2D && info.num_samples == 1 &&\n        info.resources.layers >= 6 && info.size.width != 0 &&\n        info.size.width == info.size.height && !device.HasBrokenCubeImageCompatibility()) {",
        "    if (info.type == ImageType::e2D && info.resources.layers >= 6 &&\n        info.size.width == info.size.height && !device.HasBrokenCubeImageCompatibility()) {"
    ]
]
    for newer, older in inverse:
        assert source.count(newer) == 1, ("native image/view inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == before, ("native image/view predecessor drift", name)
    return source

# Restore one exact reviewed sampled F07 texture upload instrumentation delta
# before the frozen historical QMD/texture receipts. This never edits runtime.
def restore_f07_texture_upload_phase_owner(name, source):
    if name != "texture_cache.h" or blob(source.encode()) != "50f792892c52e67f59425f08e99dcaa369ce2963":
        return source
    inverse = [["#ifdef PS5_NATIVE\n    // Restore the existing sampled F07 texture-CPU refresh phase on the\n    // shipping owner. Quiet frames take no clock reading.\n    ::Eden::Performance::CachePhaseTimer upload_phase{\n        ::Eden::Performance::CachePhase::TextureCpuRefresh};\n#endif\n",""],["#ifdef PS5_NATIVE\n        ::Eden::Performance::CachePhaseTimer staging_phase{\n            ::Eden::Performance::CachePhase::TextureUploadStaging};\n#endif\n        auto staging = runtime.UploadStagingBuffer(upload_size);\n#ifdef PS5_NATIVE\n        staging_phase.Stop();\n#endif","        auto staging = runtime.UploadStagingBuffer(upload_size);"],["#ifdef PS5_NATIVE\n        ::Eden::Performance::CachePhaseTimer contents_phase{\n            ::Eden::Performance::CachePhase::TextureUploadContents};\n#endif\n        UploadImageContents(image, staging);\n#ifdef PS5_NATIVE\n        contents_phase.Stop();\n#endif\n        }\n#ifdef PS5_NATIVE\n        ::Eden::Performance::CachePhaseTimer barrier_phase{\n            ::Eden::Performance::CachePhase::TextureUploadBarrier};\n#endif\n        runtime.InsertUploadMemoryBarrier();\n#ifdef PS5_NATIVE\n        barrier_phase.Stop();\n#endif","        UploadImageContents(image, staging);\n        }\n        runtime.InsertUploadMemoryBarrier();"]]
    for newer, older in inverse:
        assert source.count(newer) == 1, ("F07 texture phase inverse drift", name)
        source = source.replace(newer, older, 1)
    assert blob(source.encode()) == "55c8026363225826fa8f1de256e324ac63c03d9f", ("F07 texture phase predecessor drift", name)
    return source

def restore_native_qmd_image_write(name, source):
    source = restore_masked_mrt_successor(name, source)
    source = restore_f07_texture_upload_phase_owner(name, source)
    source = restore_native_cost_physical_views(name, source)
    source = restore_host_view_range_owner(name, source)
    source = restore_ns2_framebuffer_formats(name, source)
    source = restore_texture_sync_20261206(name, source)
    source = restore_packed_r16(name, source)
    record = _NATIVE_QMD_IMAGE_WRITE_RECEIPTS[name]
    assert blob(source.encode()) == record['after_blob'], ('QMD image commit owner drift', name)
    lines = source.split('\n')
    for hunk in reversed(record['hunks']):
        start = hunk['line']
        stop = start + len(hunk['after'])
        assert lines[start:stop] == hunk['after'], ('QMD image commit reverse drift', name)
        lines[start:stop] = hunk['before']
    source = '\n'.join(lines)
    assert blob(source.encode()) == record['before_blob'], ('QMD image predecessor drift', name)
    return source


# Exact inverse for historical witnesses only; the live owners remain unchanged.
_TEXTURE_SYNC_20261206 = {
    "vk_texture_cache_cost.cpp": ("f31744e0791fc8f6c466d22fb3e63ffc44c7eca9", "423ec1d3eb5675872513d2c509e56b06ce62180b", "void TextureCacheRuntime::CopyImage(Image& dst, Image& src,\n                                    std::span<const VideoCommon::ImageCopy> copies) {\n#ifdef PS5_NATIVE\n    // A compatible-format copy with zero regions records no image writes.\n    // Preserve the resolved shadow and avoid an empty Vulkan command batch.\n    // Size-INcompatible calls still reinterpret the whole image independently\n    // of the supplied region list, so they must not take this return.\n    if (copies.empty() &&\n        BytesPerBlock(src.info.format) == BytesPerBlock(dst.info.format)) {\n        return;\n    }\n    // ReinterpretImage owns invalidation after validating its copy and scratch\n    // buffer. Do not stale the old MSAA resolve when it rejects the operation.\n    if (ENABLE_MSAA_RESOLVE_CONSUME &&\n        BytesPerBlock(src.info.format) == BytesPerBlock(dst.info.format)) {\n        InvalidateResolveShadow(dst.Handle());\n    }\n#else\n    if (ENABLE_MSAA_RESOLVE_CONSUME) {\n        InvalidateResolveShadow(dst.Handle());\n    }\n#endif\n    // As per the size-compatible formats section of vulkan, copy manually via ReinterpretImage\n    // these images that aren't size-compatible\n    if (BytesPerBlock(src.info.format) != BytesPerBlock(dst.info.format)) {\n#ifdef _WIN32\n        // On Windows, linear images cause device loss when used in image copies.\n        // Tested with TitleID: 0x010067300059A00 (Mario + Rabbids Kingdom Battle)\n        if (src.info.type == ImageType::Linear || dst.info.type == ImageType::Linear) {\n            return;\n        }\n#endif\n        auto oneCopy = VideoCommon::ImageCopy{\n            .src_offset = VideoCommon::Offset3D(0, 0, 0),\n            .dst_offset = VideoCommon::Offset3D(0, 0, 0),\n            .extent = dst.info.size\n        };\n        return ReinterpretImage(dst, src, std::span{&oneCopy, 1});\n    }\n    boost::container::small_vector<VkImageCopy, 16> vk_copies(copies.size());\n    const VkImageAspectFlags aspect_mask = dst.AspectMask();\n    ASSERT(aspect_mask == src.AspectMask());\n\n    std::ranges::transform(copies, vk_copies.begin(), [aspect_mask](const auto& copy) {\n        return MakeImageCopy(copy, aspect_mask);\n    });\n    const VkImage dst_image = dst.Handle();\n    const VkImage src_image = src.Handle();\n    scheduler.RequestOutsideRenderPassOperationContext();\n    scheduler.Record([dst_image, src_image, aspect_mask, vk_copies = std::move(vk_copies)](vk::CommandBuffer cmdbuf) {\n        RangedBarrierRange dst_range;\n        RangedBarrierRange src_range;\n        for (const VkImageCopy& copy : vk_copies) {\n            dst_range.AddLayers(copy.dstSubresource);\n            src_range.AddLayers(copy.srcSubresource);\n        }\n        const std::array pre_barriers{\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_WRITE_BIT,\n                .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = src_image,\n                .subresourceRange = src_range.SubresourceRange(aspect_mask),\n            },\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_WRITE_BIT,\n                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = dst_image,\n                .subresourceRange = dst_range.SubresourceRange(aspect_mask),\n            },\n        };\n        const std::array post_barriers{\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,\n                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |\n                                 VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |\n                                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,\n                .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = src_image,\n                .subresourceRange = src_range.SubresourceRange(aspect_mask),\n            },\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,\n                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |\n                                 VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |\n                                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,\n                .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = dst_image,\n                .subresourceRange = dst_range.SubresourceRange(aspect_mask),\n            },\n        };\n        cmdbuf.PipelineBarrier(\n                vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,\n                VK_PIPELINE_STAGE_TRANSFER_BIT,\n                0, nullptr, nullptr, pre_barriers);\n        cmdbuf.CopyImage(src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst_image,\n                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VideoCommon::FixSmallVectorADL(vk_copies));\n        cmdbuf.PipelineBarrier(\n                VK_PIPELINE_STAGE_TRANSFER_BIT,\n                vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,\n                0, nullptr, nullptr, post_barriers);\n    });\n}\n", "void TextureCacheRuntime::CopyImage(Image& dst, Image& src,\n                                    std::span<const VideoCommon::ImageCopy> copies) {\n#ifdef PS5_NATIVE\n    // A compatible-format copy with zero regions records no image writes.\n    // Preserve the resolved shadow and avoid an empty Vulkan command batch.\n    // Size-INcompatible calls still reinterpret the whole image independently\n    // of the supplied region list, so they must not take this return.\n    if (copies.empty() &&\n        BytesPerBlock(src.info.format) == BytesPerBlock(dst.info.format)) {\n        return;\n    }\n    // ReinterpretImage owns invalidation after validating its copy and scratch\n    // buffer. Do not stale the old MSAA resolve when it rejects the operation.\n    if (ENABLE_MSAA_RESOLVE_CONSUME &&\n        BytesPerBlock(src.info.format) == BytesPerBlock(dst.info.format)) {\n        InvalidateResolveShadow(dst.Handle());\n    }\n#else\n    if (ENABLE_MSAA_RESOLVE_CONSUME) {\n        InvalidateResolveShadow(dst.Handle());\n    }\n#endif\n    // As per the size-compatible formats section of vulkan, copy manually via ReinterpretImage\n    // these images that aren't size-compatible\n    if (BytesPerBlock(src.info.format) != BytesPerBlock(dst.info.format)) {\n#ifdef _WIN32\n        // On Windows, linear images cause device loss when used in image copies.\n        // Tested with TitleID: 0x010067300059A00 (Mario + Rabbids Kingdom Battle)\n        if (src.info.type == ImageType::Linear || dst.info.type == ImageType::Linear) {\n            return;\n        }\n#endif\n        auto oneCopy = VideoCommon::ImageCopy{\n            .src_offset = VideoCommon::Offset3D(0, 0, 0),\n            .dst_offset = VideoCommon::Offset3D(0, 0, 0),\n            .extent = dst.info.size\n        };\n        return ReinterpretImage(dst, src, std::span{&oneCopy, 1});\n    }\n    boost::container::small_vector<VkImageCopy, 16> vk_copies(copies.size());\n    const VkImageAspectFlags aspect_mask = dst.AspectMask();\n    ASSERT(aspect_mask == src.AspectMask());\n\n    std::ranges::transform(copies, vk_copies.begin(), [aspect_mask](const auto& copy) {\n        return MakeImageCopy(copy, aspect_mask);\n    });\n    const VkImage dst_image = dst.Handle();\n    const VkImage src_image = src.Handle();\n    scheduler.RequestOutsideRenderPassOperationContext();\n    scheduler.Record([dst_image, src_image, aspect_mask, vk_copies = std::move(vk_copies)](vk::CommandBuffer cmdbuf) {\n        RangedBarrierRange dst_range;\n        RangedBarrierRange src_range;\n        for (const VkImageCopy& copy : vk_copies) {\n            dst_range.AddLayers(copy.dstSubresource);\n            src_range.AddLayers(copy.srcSubresource);\n        }\n        const std::array pre_barriers{\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_WRITE_BIT,\n                .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = src_image,\n                .subresourceRange = src_range.SubresourceRange(aspect_mask),\n            },\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_WRITE_BIT,\n                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = dst_image,\n                .subresourceRange = dst_range.SubresourceRange(aspect_mask),\n            },\n        };\n        const std::array post_barriers{\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = 0,\n                .dstAccessMask = 0,\n                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,\n                .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = src_image,\n                .subresourceRange = src_range.SubresourceRange(aspect_mask),\n            },\n            VkImageMemoryBarrier{\n                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n                .pNext = nullptr,\n                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,\n                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |\n                                 VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |\n                                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |\n                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |\n                                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,\n                .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,\n                .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n                .image = dst_image,\n                .subresourceRange = dst_range.SubresourceRange(aspect_mask),\n            },\n        };\n        cmdbuf.PipelineBarrier(\n                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |\n                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,\n                VK_PIPELINE_STAGE_TRANSFER_BIT,\n                0, nullptr, nullptr, pre_barriers);\n        cmdbuf.CopyImage(src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst_image,\n                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VideoCommon::FixSmallVectorADL(vk_copies));\n        cmdbuf.PipelineBarrier(\n                VK_PIPELINE_STAGE_TRANSFER_BIT,\n                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |\n                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,\n                0, nullptr, nullptr, post_barriers);\n    });\n}\n"),
    "vk_compute_pass_cost.cpp": ("a2a6c1ae70eb696857847d67e8047d2cc824f007", "1e651ff13ef069f3e6019bf3c713148627209b7e", "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,\n                               std::span<const VideoCommon::SwizzleParameters> swizzles) {\n    using namespace VideoCommon::Accelerated;\n    const std::array<u32, 2> block_dims{\n        VideoCore::Surface::DefaultBlockWidth(image.info.format),\n        VideoCore::Surface::DefaultBlockHeight(image.info.format),\n    };\n    scheduler.RequestOutsideRenderPassOperationContext();\n    const VkPipeline vk_pipeline = *pipeline;\n    const VkImageAspectFlags aspect_mask = image.AspectMask();\n    const VkImage vk_image = image.Handle();\n    const bool is_initialized = image.ExchangeInitialization();\n    scheduler.Record([vk_pipeline, vk_image, aspect_mask,\n                      is_initialized](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier image_barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = is_initialized ?\n                                 static_cast<VkAccessFlags>(VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT) : VkAccessFlags{},\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,\n            .oldLayout = is_initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(is_initialized ? vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER\n                              : VkPipelineStageFlags(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT),\n                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, image_barrier);\n        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, vk_pipeline);\n    });\n    for (const VideoCommon::SwizzleParameters& swizzle : swizzles) {\n        const size_t input_offset = swizzle.buffer_offset + map.offset;\n        const u32 num_dispatches_x = Common::DivCeil(swizzle.num_tiles.width, 8U);\n        const u32 num_dispatches_y = Common::DivCeil(swizzle.num_tiles.height, 8U);\n        const u32 num_dispatches_z = image.info.resources.layers;\n\n        compute_pass_descriptor_queue.Acquire(scheduler, 2);\n        compute_pass_descriptor_queue.AddBuffer(map.buffer, input_offset,\n                                                image.guest_size_bytes - swizzle.buffer_offset);\n        compute_pass_descriptor_queue.AddImage(image.StorageImageView(swizzle.level));\n        const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};\n\n        // To unswizzle the ASTC data\n        const auto params = MakeBlockLinearSwizzle2DParams(swizzle, image.info);\n        ASSERT(params.origin == (std::array<u32, 3>{0, 0, 0}));\n        ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));\n        ASSERT(params.bytes_per_block_log2 == 4);\n        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,\n                          params, descriptor_data](vk::CommandBuffer cmdbuf) {\n            const AstcPushConstants uniforms{\n                .blocks_dims = block_dims,\n                .layer_stride = params.layer_stride,\n                .block_size = params.block_size,\n                .x_shift = params.x_shift,\n                .block_height = params.block_height,\n                .block_height_mask = params.block_height_mask,\n            };\n            const VkDescriptorSet set = descriptor_allocator.Commit();\n            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);\n            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});\n            cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);\n            cmdbuf.Dispatch(num_dispatches_x, num_dispatches_y, num_dispatches_z);\n        });\n    }\n    scheduler.Record([vk_image, aspect_mask](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier image_barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |\n                             VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |\n                             VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |\n                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,\n            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,\n                       vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, 0, image_barrier);\n    });\n    { auto timer = Eden::Performance::VulkanTimer(12); scheduler.Flush(); }\n}\n", "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,\n                               std::span<const VideoCommon::SwizzleParameters> swizzles) {\n    using namespace VideoCommon::Accelerated;\n    const std::array<u32, 2> block_dims{\n        VideoCore::Surface::DefaultBlockWidth(image.info.format),\n        VideoCore::Surface::DefaultBlockHeight(image.info.format),\n    };\n    scheduler.RequestOutsideRenderPassOperationContext();\n    const VkPipeline vk_pipeline = *pipeline;\n    const VkImageAspectFlags aspect_mask = image.AspectMask();\n    const VkImage vk_image = image.Handle();\n    const bool is_initialized = image.ExchangeInitialization();\n    scheduler.Record([vk_pipeline, vk_image, aspect_mask,\n                      is_initialized](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier image_barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = static_cast<VkAccessFlags>(is_initialized ? VK_ACCESS_SHADER_WRITE_BIT\n                                                                       : VK_ACCESS_NONE),\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,\n            .oldLayout = is_initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(is_initialized ? vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER\n                              : VkPipelineStageFlags(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT),\n                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, image_barrier);\n        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, vk_pipeline);\n    });\n    for (const VideoCommon::SwizzleParameters& swizzle : swizzles) {\n        const size_t input_offset = swizzle.buffer_offset + map.offset;\n        const u32 num_dispatches_x = Common::DivCeil(swizzle.num_tiles.width, 8U);\n        const u32 num_dispatches_y = Common::DivCeil(swizzle.num_tiles.height, 8U);\n        const u32 num_dispatches_z = image.info.resources.layers;\n\n        compute_pass_descriptor_queue.Acquire(scheduler, 2);\n        compute_pass_descriptor_queue.AddBuffer(map.buffer, input_offset,\n                                                image.guest_size_bytes - swizzle.buffer_offset);\n        compute_pass_descriptor_queue.AddImage(image.StorageImageView(swizzle.level));\n        const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};\n\n        // To unswizzle the ASTC data\n        const auto params = MakeBlockLinearSwizzle2DParams(swizzle, image.info);\n        ASSERT(params.origin == (std::array<u32, 3>{0, 0, 0}));\n        ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));\n        ASSERT(params.bytes_per_block_log2 == 4);\n        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,\n                          params, descriptor_data](vk::CommandBuffer cmdbuf) {\n            const AstcPushConstants uniforms{\n                .blocks_dims = block_dims,\n                .layer_stride = params.layer_stride,\n                .block_size = params.block_size,\n                .x_shift = params.x_shift,\n                .block_height = params.block_height,\n                .block_height_mask = params.block_height_mask,\n            };\n            const VkDescriptorSet set = descriptor_allocator.Commit();\n            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);\n            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});\n            cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);\n            cmdbuf.Dispatch(num_dispatches_x, num_dispatches_y, num_dispatches_z);\n        });\n    }\n    scheduler.Record([vk_image, aspect_mask](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier image_barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,\n            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,\n                       vk::PIPELINE_STAGE_GRAPHICS_COMPUTE, 0, image_barrier);\n    });\n    { auto timer = Eden::Performance::VulkanTimer(12); scheduler.Flush(); }\n}\n"),
    "ns2_astc_assemble_layers.inc": ("ef1b437249e2a65dd0f05530b07b61b13ee279f2", "528dd4f4ba78a40a894d9f7c86ad125878201156", "// SPDX-License-Identifier: GPL-3.0-or-later\n// Maintained experimental N57 per-layer ASTC GPU decode owner.\n// Included only by the versioned PS5 Vulkan compute source, never built alone.\n// Partial uploads require N60 to hold staging until runtime.Finish retires GPU.\nvoid ASTCDecoderPass::AssembleLayers(\n    Image& image, const StagingBufferRef& map,\n    std::span<const VideoCommon::SwizzleParameters> swizzles,\n    std::span<const u32> layers) {\n    using namespace VideoCommon::Accelerated;\n    // Partial decoding is only valid after a successful full initialization.\n    // No speculative UNDEFINED -> GENERAL transition may discard other layers.\n    if (!image.IsInitializedForLayerUpload() ||\n        image.info.type != VideoCommon::ImageType::e2D ||\n        image.info.resources.layers <= 1 || image.info.resources.levels <= 0) {\n        throw std::runtime_error(\"NS2 ASTC partial decode requires initialized 2D array\");\n    }\n    const u64 stride = image.info.layer_stride;\n    std::vector<Eden::NS2::Eglantine::AstcMipSlice> mips;\n    mips.reserve(swizzles.size());\n    for (const auto& swizzle : swizzles) {\n        if (swizzle.level < 0) {\n            throw std::runtime_error(\"NS2 ASTC negative mip level\");\n        }\n        mips.push_back({swizzle.buffer_offset, static_cast<u32>(swizzle.level)});\n    }\n    if (!Eden::NS2::Eglantine::PreflightAstcLayerDecode(\n            static_cast<u32>(image.info.resources.layers),\n            static_cast<u32>(image.info.resources.levels), stride,\n            map.mapped_span.size_bytes(), layers, mips)) {\n        throw std::runtime_error(\"NS2 ASTC invalid partial staging or layer selection\");\n    }\n    const std::array<u32, 2> block_dims{\n        VideoCore::Surface::DefaultBlockWidth(image.info.format),\n        VideoCore::Surface::DefaultBlockHeight(image.info.format),\n    };\n    scheduler.RequestOutsideRenderPassOperationContext();\n    const VkPipeline vk_pipeline = *pipeline;\n    const VkImageAspectFlags aspect_mask = image.AspectMask();\n    const VkImage vk_image = image.Handle();\n    scheduler.Record([vk_pipeline, vk_image, aspect_mask](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,\n            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,\n                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, barrier);\n        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, vk_pipeline);\n    });\n    for (size_t index = 0; index < layers.size(); ++index) {\n        for (const auto& swizzle : swizzles) {\n            const VkDeviceSize input_offset =\n                map.offset + index * stride + swizzle.buffer_offset;\n            compute_pass_descriptor_queue.Acquire(scheduler, 2);\n            compute_pass_descriptor_queue.AddBuffer(\n                map.buffer, input_offset, stride - swizzle.buffer_offset);\n            compute_pass_descriptor_queue.AddImage(\n                image.StorageImageLayerView(swizzle.level, layers[index]));\n            const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};\n            const auto params = MakeBlockLinearSwizzle2DParams(swizzle, image.info);\n            ASSERT(params.origin == (std::array<u32, 3>{0, 0, 0}));\n            ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));\n            ASSERT(params.bytes_per_block_log2 == 4);\n            const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);\n            const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);\n            scheduler.Record([this, dx, dy, block_dims, params, descriptor_data](\n                                 vk::CommandBuffer cmdbuf) {\n                const AstcPushConstants uniforms{\n                    .blocks_dims = block_dims,\n                    .layer_stride = params.layer_stride,\n                    .block_size = params.block_size,\n                    .x_shift = params.x_shift,\n                    .block_height = params.block_height,\n                    .block_height_mask = params.block_height_mask,\n                };\n                const VkDescriptorSet set = descriptor_allocator.Commit();\n                device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);\n                cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});\n                cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);\n                cmdbuf.Dispatch(dx, dy, 1);\n            });\n        }\n    }\n    scheduler.Record([vk_image, aspect_mask](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |\n                             VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |\n                             VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |\n                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |\n                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,\n            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,\n                               vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, 0, barrier);\n    });\n    { auto timer = Eden::Performance::VulkanTimer(12); scheduler.Flush(); }\n}\n\n", "// SPDX-License-Identifier: GPL-3.0-or-later\n// Maintained experimental N57 per-layer ASTC GPU decode owner.\n// Included only by the versioned PS5 Vulkan compute source, never built alone.\n// Partial uploads require N60 to hold staging until runtime.Finish retires GPU.\nvoid ASTCDecoderPass::AssembleLayers(\n    Image& image, const StagingBufferRef& map,\n    std::span<const VideoCommon::SwizzleParameters> swizzles,\n    std::span<const u32> layers) {\n    using namespace VideoCommon::Accelerated;\n    // Partial decoding is only valid after a successful full initialization.\n    // No speculative UNDEFINED -> GENERAL transition may discard other layers.\n    if (!image.IsInitializedForLayerUpload() ||\n        image.info.type != VideoCommon::ImageType::e2D ||\n        image.info.resources.layers <= 1 || image.info.resources.levels <= 0) {\n        throw std::runtime_error(\"NS2 ASTC partial decode requires initialized 2D array\");\n    }\n    const u64 stride = image.info.layer_stride;\n    std::vector<Eden::NS2::Eglantine::AstcMipSlice> mips;\n    mips.reserve(swizzles.size());\n    for (const auto& swizzle : swizzles) {\n        if (swizzle.level < 0) {\n            throw std::runtime_error(\"NS2 ASTC negative mip level\");\n        }\n        mips.push_back({swizzle.buffer_offset, static_cast<u32>(swizzle.level)});\n    }\n    if (!Eden::NS2::Eglantine::PreflightAstcLayerDecode(\n            static_cast<u32>(image.info.resources.layers),\n            static_cast<u32>(image.info.resources.levels), stride,\n            map.mapped_span.size_bytes(), layers, mips)) {\n        throw std::runtime_error(\"NS2 ASTC invalid partial staging or layer selection\");\n    }\n    const std::array<u32, 2> block_dims{\n        VideoCore::Surface::DefaultBlockWidth(image.info.format),\n        VideoCore::Surface::DefaultBlockHeight(image.info.format),\n    };\n    scheduler.RequestOutsideRenderPassOperationContext();\n    const VkPipeline vk_pipeline = *pipeline;\n    const VkImageAspectFlags aspect_mask = image.AspectMask();\n    const VkImage vk_image = image.Handle();\n    scheduler.Record([vk_pipeline, vk_image, aspect_mask](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,\n            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,\n                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, barrier);\n        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, vk_pipeline);\n    });\n    for (size_t index = 0; index < layers.size(); ++index) {\n        for (const auto& swizzle : swizzles) {\n            const VkDeviceSize input_offset =\n                map.offset + index * stride + swizzle.buffer_offset;\n            compute_pass_descriptor_queue.Acquire(scheduler, 2);\n            compute_pass_descriptor_queue.AddBuffer(\n                map.buffer, input_offset, stride - swizzle.buffer_offset);\n            compute_pass_descriptor_queue.AddImage(\n                image.StorageImageLayerView(swizzle.level, layers[index]));\n            const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};\n            const auto params = MakeBlockLinearSwizzle2DParams(swizzle, image.info);\n            ASSERT(params.origin == (std::array<u32, 3>{0, 0, 0}));\n            ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));\n            ASSERT(params.bytes_per_block_log2 == 4);\n            const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);\n            const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);\n            scheduler.Record([this, dx, dy, block_dims, params, descriptor_data](\n                                 vk::CommandBuffer cmdbuf) {\n                const AstcPushConstants uniforms{\n                    .blocks_dims = block_dims,\n                    .layer_stride = params.layer_stride,\n                    .block_size = params.block_size,\n                    .x_shift = params.x_shift,\n                    .block_height = params.block_height,\n                    .block_height_mask = params.block_height_mask,\n                };\n                const VkDescriptorSet set = descriptor_allocator.Commit();\n                device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);\n                cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});\n                cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);\n                cmdbuf.Dispatch(dx, dy, 1);\n            });\n        }\n    }\n    scheduler.Record([vk_image, aspect_mask](vk::CommandBuffer cmdbuf) {\n        const VkImageMemoryBarrier barrier{\n            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,\n            .pNext = nullptr,\n            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,\n            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,\n            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .newLayout = VK_IMAGE_LAYOUT_GENERAL,\n            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,\n            .image = vk_image,\n            .subresourceRange{\n                .aspectMask = aspect_mask,\n                .baseMipLevel = 0,\n                .levelCount = VK_REMAINING_MIP_LEVELS,\n                .baseArrayLayer = 0,\n                .layerCount = VK_REMAINING_ARRAY_LAYERS,\n            },\n        };\n        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,\n                               vk::PIPELINE_STAGE_GRAPHICS_COMPUTE, 0, barrier);\n    });\n    { auto timer = Eden::Performance::VulkanTimer(12); scheduler.Flush(); }\n}\n\n"),
}

# Exact historical audit inverse of the two reviewed texture admission/retirement commits.
_TEXTURE_REVISION_20261207 = [
  {
    "before_blob": "ad5288e08d964a1c4784097914fadd1dd061824f",
    "after_blob": "7568e610a85decf37d1efb7905440148e77c02bd",
    "hunks": [
      {
        "old_line": 2605,
        "new_line": 2605,
        "before": [
          "        return;",
          "    }",
          "",
          "#ifdef PS5_NATIVE",
          "    // An older decode still owns the image. Preserve the newer guest",
          "    // revision until its owner retires, otherwise HUD/texture pixels go stale.",
          "    if (True(image.flags & ImageFlagBits::IsDecoding)) {",
          "        return;",
          "    }",
          "#endif",
          "    image.flags &= ~ImageFlagBits::CpuModified;",
          "#ifdef PS5_NATIVE",
          "    bool upload_completed = false;",
          "    SCOPE_EXIT {",
          "        if (!upload_completed) {"
        ],
        "after": [
          "        return;",
          "    }",
          "",
          "    // An older decode still owns the image. Preserve the newer guest",
          "    // revision until its owner retires, otherwise HUD/texture pixels go stale.",
          "    if (True(image.flags & ImageFlagBits::IsDecoding)) {",
          "        return;",
          "    }",
          "    image.flags &= ~ImageFlagBits::CpuModified;",
          "    bool upload_completed = false;",
          "    SCOPE_EXIT {",
          "        if (!upload_completed) {"
        ]
      },
      {
        "old_line": 2623,
        "new_line": 2620,
        "before": [
          "            image.flags |= ImageFlagBits::CpuModified;",
          "        }",
          "    };",
          "#endif",
          "",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE",
          "    if (image.ns2_astc_dirty && Ns2AstcEligible(image)) {"
        ],
        "after": [
          "            image.flags |= ImageFlagBits::CpuModified;",
          "        }",
          "    };",
          "",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE",
          "    if (image.ns2_astc_dirty && Ns2AstcEligible(image)) {"
        ]
      },
      {
        "old_line": 2632,
        "new_line": 2628,
        "before": [
          "                if (False(image.flags & ImageFlagBits::Tracked))",
          "                    TrackImage(image, image_id);",
          "                runtime.InsertUploadMemoryBarrier();",
          "#ifdef PS5_NATIVE",
          "                upload_completed = true;",
          "#endif",
          "                return;",
          "            }",
          "        } catch (...) {"
        ],
        "after": [
          "                if (False(image.flags & ImageFlagBits::Tracked))",
          "                    TrackImage(image, image_id);",
          "                runtime.InsertUploadMemoryBarrier();",
          "                upload_completed = true;",
          "                return;",
          "            }",
          "        } catch (...) {"
        ]
      },
      {
        "old_line": 2651,
        "new_line": 2645,
        "before": [
          "    if (image.info.num_samples > 1 && !runtime.CanUploadMSAA()) {",
          "        LOG_WARNING(HW_GPU, \"MSAA image uploads are not implemented\");",
          "        runtime.TransitionImageLayout(image);",
          "#ifdef PS5_NATIVE",
          "        upload_completed = true;",
          "#endif",
          "        return;",
          "    }",
          "    if (True(image.flags & ImageFlagBits::AsynchronousDecode)) {",
          "        QueueAsyncDecode(image, image_id);",
          "#ifdef PS5_NATIVE",
          "        upload_completed = true;",
          "#endif",
          "        return;",
          "    }",
          ""
        ],
        "after": [
          "    if (image.info.num_samples > 1 && !runtime.CanUploadMSAA()) {",
          "        LOG_WARNING(HW_GPU, \"MSAA image uploads are not implemented\");",
          "        runtime.TransitionImageLayout(image);",
          "        upload_completed = true;",
          "        return;",
          "    }",
          "    if (True(image.flags & ImageFlagBits::AsynchronousDecode)) {",
          "        QueueAsyncDecode(image, image_id);",
          "        upload_completed = true;",
          "        return;",
          "    }",
          ""
        ]
      },
      {
        "old_line": 2685,
        "new_line": 2675,
        "before": [
          "        False(image.flags & ImageFlagBits::GpuModified)) {",
          "",
          "        QueueAsyncUnswizzle(image, image_id);",
          "#ifdef PS5_NATIVE",
          "        upload_completed = true;",
          "#endif",
          "        return;",
          "    }",
          "#ifdef PS5_NATIVE",
          "    try {",
          "        const size_t upload_size = MapSizeBytes(image);",
          "        auto staging = runtime.UploadStagingBuffer(upload_size);",
          "        if (!staging.buffer || staging.mapped_span.size_bytes() < upload_size) {",
          "            return; // Dirty state and tracking restored by the scope guard.",
          "        }",
          "#else",
          "    auto staging = runtime.UploadStagingBuffer(MapSizeBytes(image));",
          "#endif",
          "    UploadImageContents(image, staging);",
          "    runtime.InsertUploadMemoryBarrier();",
          "#ifdef PS5_NATIVE",
          "    } catch (const std::bad_alloc&) {",
          "        // Transient memory pressure is retryable; never advertise stale pixels.",
          "        return;",
          "    }",
          "#endif",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE",
          "    if (Ns2AstcEligible(image)) {",
          "        image.ns2_astc_dirty.emplace("
        ],
        "after": [
          "        False(image.flags & ImageFlagBits::GpuModified)) {",
          "",
          "        QueueAsyncUnswizzle(image, image_id);",
          "        upload_completed = true;",
          "        return;",
          "    }",
          "    try {",
          "        const size_t upload_size = MapSizeBytes(image);",
          "        auto staging = runtime.UploadStagingBuffer(upload_size);",
          "        if (!staging.buffer || staging.mapped_span.size_bytes() < upload_size) {",
          "            return; // Dirty state and tracking restored by the scope guard.",
          "        }",
          "        UploadImageContents(image, staging);",
          "        runtime.InsertUploadMemoryBarrier();",
          "    } catch (const std::bad_alloc&) {",
          "        // Transient memory pressure is retryable; never advertise stale pixels.",
          "        return;",
          "    }",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE",
          "    if (Ns2AstcEligible(image)) {",
          "        image.ns2_astc_dirty.emplace("
        ]
      },
      {
        "old_line": 2717,
        "new_line": 2699,
        "before": [
          "            image.ns2_astc_dirty.reset();",
          "    }",
          "#endif",
          "#ifdef PS5_NATIVE",
          "    upload_completed = true;",
          "#endif",
          "}",
          "",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE"
        ],
        "after": [
          "            image.ns2_astc_dirty.reset();",
          "    }",
          "#endif",
          "    upload_completed = true;",
          "}",
          "",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE"
        ]
      },
      {
        "old_line": 2735,
        "new_line": 2715,
        "before": [
          "    const GPUVAddr gpu_addr = image.gpu_addr;",
          "",
          "    if (True(image.flags & ImageFlagBits::AcceleratedUpload)) {",
          "#ifdef PS5_NATIVE",
          "        // A pooled staging buffer may be power-of-two rounded and expose",
          "        // more mapped bytes than the image requested. Do not read unrelated",
          "        // guest memory or waste CPU DMA time filling the unused tail.",
          "        gpu_memory->ReadBlock(gpu_addr, mapped_span.data(), MapSizeBytes(image),",
          "                              VideoCommon::CacheType::NoTextureCache);",
          "#else",
          "        gpu_memory->ReadBlock(gpu_addr, mapped_span.data(), mapped_span.size_bytes(),",
          "                              VideoCommon::CacheType::NoTextureCache);",
          "#endif",
          "        const auto uploads = FullUploadSwizzles(image.info);",
          "        if constexpr (std::is_same_v<Runtime, Vulkan::TextureCacheRuntime>) {",
          "            // Carry the bound guest channel's layout to the ASTC GPU decoder."
        ],
        "after": [
          "    const GPUVAddr gpu_addr = image.gpu_addr;",
          "",
          "    if (True(image.flags & ImageFlagBits::AcceleratedUpload)) {",
          "        // Pooled staging can expose more mapped bytes than the image owns.",
          "        // Read the guest image payload, not the allocator's rounded capacity.",
          "        gpu_memory->ReadBlock(gpu_addr, mapped_span.data(), MapSizeBytes(image),",
          "                              VideoCommon::CacheType::NoTextureCache);",
          "        const auto uploads = FullUploadSwizzles(image.info);",
          "        if constexpr (std::is_same_v<Runtime, Vulkan::TextureCacheRuntime>) {",
          "            // Carry the bound guest channel's layout to the ASTC GPU decoder."
        ]
      },
      {
        "old_line": 2991,
        "new_line": 2965,
        "before": [
          "    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {",
          "        LOG_INFO(HW_GPU, \"Queuing async texture decode\");",
          "    }",
          "    // Roll back a task whose allocation or queue admission fails.",
          "    const bool was_decoding = True(image.flags & ImageFlagBits::IsDecoding);",
          "    AsyncDecodeContext* incomplete_decode{};"
        ],
        "after": [
          "    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {",
          "        LOG_INFO(HW_GPU, \"Queuing async texture decode\");",
          "    }",
          "#else",
          "    LOG_INFO(HW_GPU, \"Queuing async texture decode\");",
          "#endif",
          "    // Roll back a task whose allocation or queue admission fails.",
          "    const bool was_decoding = True(image.flags & ImageFlagBits::IsDecoding);",
          "    AsyncDecodeContext* incomplete_decode{};"
        ]
      },
      {
        "old_line": 3006,
        "new_line": 2983,
        "before": [
          "            }",
          "        }",
          "    };",
          "#else",
          "    LOG_INFO(HW_GPU, \"Queuing async texture decode\");",
          "#endif",
          "",
          "    image.flags |= ImageFlagBits::IsDecoding;",
          "    auto decode = std::make_unique<AsyncDecodeContext>();",
          "    auto* decode_ptr = decode.get();",
          "#ifdef PS5_NATIVE",
          "    incomplete_decode = decode_ptr;",
          "#endif",
          "    decode->image_id = image_id;",
          "    async_decodes.push_back(std::move(decode));",
          ""
        ],
        "after": [
          "            }",
          "        }",
          "    };",
          "",
          "    image.flags |= ImageFlagBits::IsDecoding;",
          "    auto decode = std::make_unique<AsyncDecodeContext>();",
          "    auto* decode_ptr = decode.get();",
          "    incomplete_decode = decode_ptr;",
          "    decode->image_id = image_id;",
          "    async_decodes.push_back(std::move(decode));",
          ""
        ]
      },
      {
        "old_line": 3054,
        "new_line": 3026,
        "before": [
          "#endif",
          "    };",
          "    texture_decode_worker.QueueWork(std::move(func));",
          "#ifdef PS5_NATIVE",
          "    decode_admitted = true;",
          "#endif",
          "}",
          "",
          "template <class P>"
        ],
        "after": [
          "#endif",
          "    };",
          "    texture_decode_worker.QueueWork(std::move(func));",
          "    decode_admitted = true;",
          "}",
          "",
          "template <class P>"
        ]
      },
      {
        "old_line": 3065,
        "new_line": 3035,
        "before": [
          "        return;",
          "    }",
          "",
          "#ifndef PS5_NATIVE",
          "    image.flags |= ImageFlagBits::IsDecoding;",
          "#endif",
          "    // Native: commit IsDecoding only after successful queue admission.",
          "    // A throwing allocation must not leave a permanently pending image.",
          "    unswizzle_queue.push_back({",
          "        .image_id = image_id,"
        ],
        "after": [
          "        return;",
          "    }",
          "",
          "    // Commit IsDecoding only after successful queue admission.",
          "    // A throwing allocation must not leave a permanently pending image.",
          "    unswizzle_queue.push_back({",
          "        .image_id = image_id,"
        ]
      },
      {
        "old_line": 3078,
        "new_line": 3045,
        "before": [
          "        .native_tiling = gpu_memory->UsesNativeTiling(),",
          "#endif",
          "    });",
          "#ifdef PS5_NATIVE",
          "    image.flags |= ImageFlagBits::IsDecoding;",
          "#endif",
          "}",
          "",
          "template <class P>"
        ],
        "after": [
          "        .native_tiling = gpu_memory->UsesNativeTiling(),",
          "#endif",
          "    });",
          "    image.flags |= ImageFlagBits::IsDecoding;",
          "}",
          "",
          "template <class P>"
        ]
      }
    ]
  },
  {
    "before_blob": "7568e610a85decf37d1efb7905440148e77c02bd",
    "after_blob": "df24abf56c0a6e0da47bf96fba42f8773da8834f",
    "hunks": [
      {
        "old_line": 3007,
        "new_line": 3007,
        "before": [
          "    auto func = [out_size, copies, info = image.info,",
          "                 input = std::move(local_unswizzle_data_buffer),",
          "                 async_decode = decode_ptr]() mutable {",
          "#ifdef PS5_NATIVE",
          "        try {",
          "#endif",
          "            async_decode->decoded_data.resize_destructive(out_size);",
          "            std::span copies_span{copies.data(), copies.size()};",
          "            ConvertImage(input, info, async_decode->decoded_data, copies_span);",
          "            std::unique_lock lock{async_decode->mutex};",
          "            async_decode->copies = std::move(copies);",
          "            async_decode->complete = true;",
          "#ifdef PS5_NATIVE",
          "        } catch (...) {",
          "            // Keep worker alive; the consumer retries the guest revision.",
          "            std::unique_lock lock{async_decode->mutex};",
          "            async_decode->decoded_data.resize_destructive(0);",
          "            async_decode->complete = true;",
          "        }",
          "#endif",
          "    };",
          "    texture_decode_worker.QueueWork(std::move(func));",
          "    decode_admitted = true;"
        ],
        "after": [
          "    auto func = [out_size, copies, info = image.info,",
          "                 input = std::move(local_unswizzle_data_buffer),",
          "                 async_decode = decode_ptr]() mutable {",
          "        try {",
          "            async_decode->decoded_data.resize_destructive(out_size);",
          "            std::span copies_span{copies.data(), copies.size()};",
          "            ConvertImage(input, info, async_decode->decoded_data, copies_span);",
          "            std::unique_lock lock{async_decode->mutex};",
          "            async_decode->copies = std::move(copies);",
          "            async_decode->complete = true;",
          "        } catch (...) {",
          "            // Keep worker alive; the consumer retries the guest revision.",
          "            std::unique_lock lock{async_decode->mutex};",
          "            async_decode->decoded_data.resize_destructive(0);",
          "            async_decode->complete = true;",
          "        }",
          "    };",
          "    texture_decode_worker.QueueWork(std::move(func));",
          "    decode_admitted = true;"
        ]
      },
      {
        "old_line": 3072,
        "new_line": 3068,
        "before": [
          "    // a rejected visibility barrier must invalidate the whole upload batch.",
          "    std::array<ImageId, kMaxCompletedDecodesPerTick> submitted_images{};",
          "    size_t submitted_count = 0;",
          "#endif",
          "    auto i = async_decodes.begin();",
          "    while (i != async_decodes.end()) {"
        ],
        "after": [
          "    // a rejected visibility barrier must invalidate the whole upload batch.",
          "    std::array<ImageId, kMaxCompletedDecodesPerTick> submitted_images{};",
          "    size_t submitted_count = 0;",
          "#else",
          "    // Reserve before consuming any contexts, so tracking the already queued",
          "    // uploads cannot fail after their worker contexts have been retired.",
          "    std::vector<ImageId> submitted_images;",
          "    submitted_images.reserve(async_decodes.size());",
          "#endif",
          "    auto i = async_decodes.begin();",
          "    while (i != async_decodes.end()) {"
        ]
      },
      {
        "old_line": 3115,
        "new_line": 3116,
        "before": [
          "            continue;",
          "        }",
          "        Image& image = slot_images[async_decode->image_id];",
          "#ifdef PS5_NATIVE",
          "        // A texture may have been remapped or resized while decode was queued.",
          "        // Do not copy the old revision beyond its current staging allocation.",
          "        const size_t expected_size = MapSizeBytes(image);"
        ],
        "after": [
          "            continue;",
          "        }",
          "        Image& image = slot_images[async_decode->image_id];",
          "        // A texture may have been remapped or resized while decode was queued.",
          "        // Do not copy the old revision beyond its current staging allocation.",
          "        const size_t expected_size = MapSizeBytes(image);"
        ]
      },
      {
        "old_line": 3155,
        "new_line": 3155,
        "before": [
          "            i = async_decodes.erase(i);",
          "            continue;",
          "        }",
          "#else",
          "        auto staging = runtime.UploadStagingBuffer(MapSizeBytes(image));",
          "#endif",
          "        std::memcpy(staging.mapped_span.data(), async_decode->decoded_data.data(),",
          "                    async_decode->decoded_data.size());",
          "#ifdef PS5_NATIVE",
          "        // A failed GPU submission must not strand a completed worker decode.",
          "        // Staging here is non-deferred; the pool owns its lifetime. Keep the",
          "        // source image dirty so a later refresh can upload a fresh revision.",
          "        try {",
          "#endif",
          "        image.UploadMemory(staging, FixSmallVectorADL(async_decode->copies));",
          "#ifdef PS5_NATIVE",
          "        } catch (...) {",
          "            image.flags &= ~ImageFlagBits::IsDecoding;",
          "            image.flags |= ImageFlagBits::CpuModified;"
        ],
        "after": [
          "            i = async_decodes.erase(i);",
          "            continue;",
          "        }",
          "        std::memcpy(staging.mapped_span.data(), async_decode->decoded_data.data(),",
          "                    async_decode->decoded_data.size());",
          "        // A failed GPU submission must not strand a completed worker decode.",
          "        // Staging here is non-deferred; the pool owns its lifetime. Keep the",
          "        // source image dirty so a later refresh can upload a fresh revision.",
          "        try {",
          "            image.UploadMemory(staging, FixSmallVectorADL(async_decode->copies));",
          "        } catch (...) {",
          "            image.flags &= ~ImageFlagBits::IsDecoding;",
          "            image.flags |= ImageFlagBits::CpuModified;"
        ]
      },
      {
        "old_line": 3178,
        "new_line": 3172,
        "before": [
          "            i = async_decodes.erase(i);",
          "            continue;",
          "        }",
          "#endif",
          "        image.flags &= ~ImageFlagBits::IsDecoding;",
          "        has_uploads = true;",
          "#ifdef PS5_NATIVE",
          "        submitted_images[submitted_count++] = async_decode->image_id;",
          "        ++completed_decodes;",
          "#endif",
          "        // The context owns async_decode->mutex. Unlock before destroying it.",
          "        lock.unlock();",
          "        i = async_decodes.erase(i);",
          "    }",
          "    if (has_uploads) {",
          "#ifdef PS5_NATIVE",
          "        try {",
          "#endif",
          "            runtime.InsertUploadMemoryBarrier();",
          "#ifdef PS5_NATIVE",
          "        } catch (...) {",
          "            // Re-upload current guest revisions after a rejected visibility",
          "            // barrier. All decoder contexts were unlocked/erased above.",
          "            for (size_t j = 0; j < submitted_count; ++j) {",
          "                const ImageId id = submitted_images[j];",
          "                Image& image = slot_images[id];",
          "                image.flags |= ImageFlagBits::CpuModified;",
          "                if (True(image.flags & ImageFlagBits::Tracked)) {",
          "                    UntrackImage(image, id);",
          "                }",
          "            }",
          "        }",
          "#endif",
          "    }",
          "}",
          ""
        ],
        "after": [
          "            i = async_decodes.erase(i);",
          "            continue;",
          "        }",
          "        image.flags &= ~ImageFlagBits::IsDecoding;",
          "        has_uploads = true;",
          "#ifdef PS5_NATIVE",
          "        submitted_images[submitted_count++] = async_decode->image_id;",
          "        ++completed_decodes;",
          "#else",
          "        submitted_images.push_back(async_decode->image_id);",
          "#endif",
          "        // The context owns async_decode->mutex. Unlock before destroying it.",
          "        lock.unlock();",
          "        i = async_decodes.erase(i);",
          "    }",
          "    if (has_uploads) {",
          "        try {",
          "            runtime.InsertUploadMemoryBarrier();",
          "        } catch (...) {",
          "            // Re-upload current guest revisions after a rejected visibility",
          "            // barrier. All decoder contexts were unlocked/erased above.",
          "#ifdef PS5_NATIVE",
          "            for (size_t j = 0; j < submitted_count; ++j) {",
          "                const ImageId id = submitted_images[j];",
          "#else",
          "            for (const ImageId id : submitted_images) {",
          "#endif",
          "                Image& image = slot_images[id];",
          "                image.flags |= ImageFlagBits::CpuModified;",
          "                if (True(image.flags & ImageFlagBits::Tracked)) {",
          "                    UntrackImage(image, id);",
          "                }",
          "            }",
          "        }",
          "    }",
          "}",
          ""
        ]
      },
      {
        "old_line": 3231,
        "new_line": 3226,
        "before": [
          "",
          "    PendingUnswizzle& task = unswizzle_queue.front();",
          "    Image& image = slot_images[task.image_id];",
          "#ifdef PS5_NATIVE",
          "    // This task may span several frames. A new CPU write or guest remap",
          "    // invalidates its staged bytes even when texture dimensions do not change.",
          "    // Abandon the old content before dispatching another GPU upload batch.",
          "    if (True(image.flags & (ImageFlagBits::CpuModified | ImageFlagBits::Remapped)) ||",
          "        swizzle_chunk_size == 0 || swizzle_slices_per_batch == 0) {",
          "        if (task.initialized) {",
          "            // Previously submitted batches may still be on the GPU worker.",
          "            // Return their source buffer using the EXISTING deferred free."
        ],
        "after": [
          "",
          "    PendingUnswizzle& task = unswizzle_queue.front();",
          "    Image& image = slot_images[task.image_id];",
          "    // This task may span several frames. A new CPU write or guest remap",
          "    // invalidates its staged bytes even when texture dimensions do not change.",
          "    // Abandon the old content before dispatching another GPU upload batch.",
          "    if (True(image.flags & (ImageFlagBits::CpuModified | ImageFlagBits::Remapped))",
          "#ifdef PS5_NATIVE",
          "        || swizzle_chunk_size == 0 || swizzle_slices_per_batch == 0",
          "#endif",
          "    ) {",
          "        if (task.initialized) {",
          "            // Previously submitted batches may still be on the GPU worker.",
          "            // Return their source buffer using the EXISTING deferred free."
        ]
      },
      {
        "old_line": 3253,
        "new_line": 3250,
        "before": [
          "        // as soon as RefreshContents observes the retained CPU modification.",
          "        return;",
          "    }",
          "#endif",
          "",
          "#ifdef PS5_NATIVE",
          "    if(current_unswizzle_frame > 0) {"
        ],
        "after": [
          "        // as soon as RefreshContents observes the retained CPU modification.",
          "        return;",
          "    }",
          "",
          "#ifdef PS5_NATIVE",
          "    if(current_unswizzle_frame > 0) {"
        ]
      }
    ]
  }
]


# Exact bidirectional inverse for the reviewed subresource and blit changes.
_SUBRESOURCE_ADMISSION_20261207 = {
    "image_base.cpp": {
        "before_blob": "6644c05a3e0b2feeadbbbea8600ebacfcbf604e9",
        "after_blob": "26753b026e185c59ec4305551137eebd41cb481d",
        "edits": [
            [
                "        // This can happen when two CPU addresses are used for different GPU addresses\n        return std::nullopt;\n    }\n    if (info.type != ImageType::e3D) {\n        const auto [layer, mip_offset] = LayerMipOffset(diff, info.layer_stride);\n        const auto end = mip_level_offsets.begin() + info.resources.levels;",
                "        // This can happen when two CPU addresses are used for different GPU addresses\n        return std::nullopt;\n    }\n    if (info.resources.levels <= 0 ||\n        static_cast<size_t>(info.resources.levels) > mip_level_offsets.size()) {\n        return std::nullopt;\n    }\n    if (info.type != ImageType::e3D) {\n        const auto [layer, mip_offset] = LayerMipOffset(diff, info.layer_stride);\n        const auto end = mip_level_offsets.begin() + info.resources.levels;"
            ],
            [
                "        if (it == slice_offsets.cend()) {\n            return std::nullopt;\n        }\n        return slice_subresources[std::distance(slice_offsets.begin(), it)];\n    }\n}\n",
                "        if (it == slice_offsets.cend()) {\n            return std::nullopt;\n        }\n        const auto index = static_cast<size_t>(std::distance(slice_offsets.cbegin(), it));\n        if (index >= slice_subresources.size()) {\n            return std::nullopt;\n        }\n        const auto subresource = slice_subresources[index];\n        if (subresource.level < 0 || subresource.level >= info.resources.levels ||\n            subresource.layer < 0) {\n            return std::nullopt;\n        }\n        return subresource;\n    }\n}\n"
            ]
        ]
    },
    "texture_cache.h": {
        "before_blob": "ab6c406fc2b94415ea1876a43b69a9d3522b5026",
        "after_blob": "82027e77091d3b85e607f9472e67cffb8d2c96ca",
        "edits": [
            [
                "    const ImageId dst_id = images.dst_id;\n    const ImageId src_id = images.src_id;\n\n    PrepareImage(src_id, false, false);\n    PrepareImage(dst_id, true, false);\n",
                "    const ImageId dst_id = images.dst_id;\n    const ImageId src_id = images.src_id;\n\n    // Resolve both guest addresses before marking the destination modified or\n    // creating framebuffers. A missing subresource must use the existing\n    // Fermi2D software fallback instead of throwing on the GPU worker.\n    const auto src_base = slot_images[src_id].TryFindBase(src.Address());\n    const auto dst_base = slot_images[dst_id].TryFindBase(dst.Address());\n    if (!src_base || !dst_base) {\n        return false;\n    }\n\n    PrepareImage(src_id, false, false);\n    PrepareImage(dst_id, true, false);\n"
            ],
            [
                "    };\n\n    // TODO: Deduplicate\n    const std::optional src_base = src_image.TryFindBase(src.Address());\n    const SubresourceRange src_range{.base = src_base.value(), .extent = {1, 1}};\n    const ImageViewInfo src_view_info(ImageViewType::e2D, images.src_format, src_range);\n    const auto [src_framebuffer_id, src_view_id] = RenderTargetFromImage(src_id, src_view_info);\n    const auto [src_samples_x, src_samples_y] = SamplesLog2(src_image.info.num_samples);",
                "    };\n\n    // TODO: Deduplicate\n    const SubresourceRange src_range{.base = *src_base, .extent = {1, 1}};\n    const ImageViewInfo src_view_info(ImageViewType::e2D, images.src_format, src_range);\n    const auto [src_framebuffer_id, src_view_id] = RenderTargetFromImage(src_id, src_view_info);\n    const auto [src_samples_x, src_samples_y] = SamplesLog2(src_image.info.num_samples);"
            ],
            [
                "        scale_region(src_region);\n    }\n\n    const std::optional dst_base = dst_image.TryFindBase(dst.Address());\n    const SubresourceRange dst_range{.base = dst_base.value(), .extent = {1, 1}};\n    const ImageViewInfo dst_view_info(ImageViewType::e2D, images.dst_format, dst_range);\n    const auto [dst_framebuffer_id, dst_view_id] = RenderTargetFromImage(dst_id, dst_view_info);\n    const auto [dst_samples_x, dst_samples_y] = SamplesLog2(dst_image.info.num_samples);",
                "        scale_region(src_region);\n    }\n\n    const SubresourceRange dst_range{.base = *dst_base, .extent = {1, 1}};\n    const ImageViewInfo dst_view_info(ImageViewType::e2D, images.dst_format, dst_range);\n    const auto [dst_framebuffer_id, dst_view_id] = RenderTargetFromImage(dst_id, dst_view_info);\n    const auto [dst_samples_x, dst_samples_y] = SamplesLog2(dst_image.info.num_samples);"
            ]
        ]
    },
    "util.cpp": {
        "before_blob": "5c5f85539b0c21d34087f49af070c13b5da8756b",
        "after_blob": "dfbea5c8c246753c02d6c9d1cea65e7a24004e2b",
        "edits": [
            [
                "}\n\nLevelArray CalculateMipLevelSizes(const ImageInfo& info) noexcept {\n    const u32 num_levels = info.resources.levels;\n    const LevelInfo level_info = MakeLevelInfo(info);\n    LevelArray sizes{};",
                "}\n\nLevelArray CalculateMipLevelSizes(const ImageInfo& info) noexcept {\n    if (info.resources.levels <= 0 || info.resources.levels > static_cast<s32>(MAX_MIP_LEVELS)) {\n        LOG_ERROR(HW_GPU, \"Invalid image mip level count={}\", info.resources.levels);\n        return {};\n    }\n    const u32 num_levels = info.resources.levels;\n    const LevelInfo level_info = MakeLevelInfo(info);\n    LevelArray sizes{};"
            ]
        ]
    }
}

def restore_subresource_admission_20261207(name, source):
    record = _SUBRESOURCE_ADMISSION_20261207.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    previous = source
    for before, after in reversed(record["edits"]):
        assert previous.count(after) == 1, (name, "subresource inverse drift")
        previous = previous.replace(after, before, 1)
    assert blob(previous.encode()) == record["before_blob"], name
    forward = previous
    for before, after in record["edits"]:
        assert forward.count(before) == 1, (name, "subresource forward drift")
        forward = forward.replace(before, after, 1)
    assert forward == source, name
    return previous

def restore_texture_revision_20261207(name, source):
    source = restore_subresource_admission_20261207(name, source)
    # Exact inverse of the accelerated DMA size correction (runtime owner unchanged).
    if name.split('/')[-1] == 'texture_cache.h' and blob(source.encode()) == 'ab6c406fc2b94415ea1876a43b69a9d3522b5026':
        after = '    const size_t buffer_size = static_cast<size_t>(buffer_operand.SizeBytes());'
        before = '    const u32 buffer_size = static_cast<u32>(buffer_operand.pitch * buffer_operand.height);'
        assert source.count(after) == 1, 'DMA size successor drift'
        predecessor = source.replace(after, before, 1)
        assert blob(predecessor.encode()) == '8f59ea1ab81b264c5fa88798968bedea9a88916e', 'DMA size predecessor drift'
        assert predecessor.count(before) == 1 and predecessor.replace(before, after, 1) == source
        source = predecessor
    source = restore_astc_partial_20261207(name, source)
    if name.split('/')[-1] != 'texture_cache.h':
        return source
    for record in reversed(_TEXTURE_REVISION_20261207):
        if blob(source.encode()) != record['after_blob']:
            continue
        lines = source.split('\n')
        for hunk in reversed(record['hunks']):
            start = hunk['new_line']
            end = start + len(hunk['after'])
            assert lines[start:end] == hunk['after'], ('texture revision inverse drift', name)
            lines[start:end] = hunk['before']
        predecessor = '\n'.join(lines)
        assert blob(predecessor.encode()) == record['before_blob'], ('texture revision predecessor drift', name)
        for hunk in reversed(record['hunks']):
            start = hunk['old_line']
            end = start + len(hunk['before'])
            assert lines[start:end] == hunk['before'], ('texture revision forward drift', name)
            lines[start:end] = hunk['after']
        assert '\n'.join(lines) == source
        source = predecessor
    return source


def restore_texture_sync_20261206(name, source):
    source = restore_texture_revision_20261207(name, source)
    source = restore_native_astc_tiling(name, source)
    source = restore_texture_layout_20261206(name, source)
    import hashlib
    def blob(text):
        raw = text.encode()
        return hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()
    entry = _TEXTURE_SYNC_20261206.get(name.split("/")[-1])
    if entry is None:
        return source
    current, previous, after, before = entry
    if blob(source) != current:
        return source
    assert source.count(after) == 1, "texture synchronization receipt drift"
    restored = source.replace(after, before, 1)
    assert blob(restored) == previous, "texture synchronization predecessor drift"
    return restored


# Exact layout-state successor, applied before the earlier synchronization receipt.
_TEXTURE_LAYOUT_20261206 = {
    "vk_texture_cache_cost.cpp": ("97bdafbfba76b5abac819b5aafed254c160f6a71", "f31744e0791fc8f6c466d22fb3e63ffc44c7eca9", [["            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,\n                                   vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, 0, barrier);\n        });\n        // A rejected record must leave the image eligible for initialization.\n        (void)image.ExchangeInitialization();\n    }\n}\n\n} // namespace Vulkan","            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE,\n                                   vk::PIPELINE_STAGE_GRAPHICS_COMPUTE, 0, barrier);\n        });\n    }\n}\n\n} // namespace Vulkan"],["void TextureCacheRuntime::TransitionImageLayout(Image& image) {\n    if (!image.IsInitialized()) {","void TextureCacheRuntime::TransitionImageLayout(Image& image) {\n    if (!image.ExchangeInitialization()) {"]]),
    "vk_compute_pass_cost.cpp": ("b9d16bfa18264d51ba4d759b6119cade12a80805", "a2a6c1ae70eb696857847d67e8047d2cc824f007", [["        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, vk_pipeline);\n    });\n    // The queued transition now owns GENERAL even if a later dispatch fails.\n    // The texture cache separately retains the dirty pixel revision on failure.\n    (void)image.ExchangeInitialization();\n    for (const VideoCommon::SwizzleParameters& swizzle : swizzles) {","        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, vk_pipeline);\n    });\n    for (const VideoCommon::SwizzleParameters& swizzle : swizzles) {"],["    const bool is_initialized = image.IsInitialized();","    const bool is_initialized = image.ExchangeInitialization();"]]),
    "vk_texture_cache.h": ("a08723d1574abeda2f8573b6760794603364f8c3", "4d700ffbb50bc011d0bc326bfe9d8bde29341105", [["    /// True once the initial layout transition has been accepted by the scheduler.\n    [[nodiscard]] bool IsInitialized() const noexcept { return initialized; }\n\n    /// Returns true when the image is already initialized and mark it as initialized\n","    /// Returns true when the image is already initialized and mark it as initialized\n"]]),
}

def restore_texture_layout_20261206(name, source):
    source = restore_native_astc_tiling(name, source)
    entry = _TEXTURE_LAYOUT_20261206.get(name.split("/")[-1])
    if entry is None:
        return source
    current, previous, edits = entry
    if blob(source.encode()) != current:
        return source
    for after, before in edits:
        assert source.count(after) == 1, "texture layout publication receipt drift"
        source = source.replace(after, before, 1)
    assert blob(source.encode()) == previous, "texture layout publication predecessor drift"
    return source

# Exact ASTC tiling ABI inverse for historical witnesses; never a runtime overlay.
_ASTC_TILING_20261206 = {
  "astc_decoder.comp": {
    "before_blob": "e059c683ff47c2022cbda7619909368affac1073",
    "after_blob": "a8bd74d445986baf5c866bd745015740e8d525b7",
    "hunks": [
      {
        "old_line": 32,
        "new_line": 32,
        "before": [
          "UNIFORM(4) uint x_shift;",
          "UNIFORM(5) uint block_height;",
          "UNIFORM(6) uint block_height_mask;",
          "END_PUSH_CONSTANTS",
          "",
          "struct EncodingData {"
        ],
        "after": [
          "UNIFORM(4) uint x_shift;",
          "UNIFORM(5) uint block_height;",
          "UNIFORM(6) uint block_height_mask;",
          "#ifdef VULKAN",
          "UNIFORM(7) uint native_tiling;",
          "#endif",
          "END_PUSH_CONSTANTS",
          "",
          "struct EncodingData {"
        ]
      },
      {
        "old_line": 1403,
        "new_line": 1406,
        "before": [
          "void main() {",
          "    uvec3 pos = gl_GlobalInvocationID;",
          "    pos.x <<= BYTES_PER_BLOCK_LOG2;",
          "    const uint swizzle = SwizzleOffset(pos.xy);",
          "    const uint block_y = pos.y >> GOB_SIZE_Y_SHIFT;",
          "",
          "    uint offset = 0;"
        ],
        "after": [
          "void main() {",
          "    uvec3 pos = gl_GlobalInvocationID;",
          "    pos.x <<= BYTES_PER_BLOCK_LOG2;",
          "    uint swizzle = SwizzleOffset(pos.xy);",
          "#ifdef VULKAN",
          "    // Same native GOB permutation as the maintained CPU decoder.",
          "    if (native_tiling != 0u) {",
          "        const uint difference = ((swizzle >> 5u) ^ (swizzle >> 6u)) & 1u;",
          "        swizzle ^= (difference << 5u) ^ (difference << 6u);",
          "    }",
          "#endif",
          "    const uint block_y = pos.y >> GOB_SIZE_Y_SHIFT;",
          "",
          "    uint offset = 0;"
        ]
      }
    ]
  },
  "ns2_astc_assemble_layers.inc": {
    "before_blob": "ef1b437249e2a65dd0f05530b07b61b13ee279f2",
    "after_blob": "e6b708edf6d6fdbf46ca4d30a544350e6504cbe3",
    "hunks": [
      {
        "old_line": 4,
        "new_line": 4,
        "before": [
          "void ASTCDecoderPass::AssembleLayers(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    std::span<const u32> layers) {",
          "    using namespace VideoCommon::Accelerated;",
          "    // Partial decoding is only valid after a successful full initialization.",
          "    // No speculative UNDEFINED -> GENERAL transition may discard other layers."
        ],
        "after": [
          "void ASTCDecoderPass::AssembleLayers(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    std::span<const u32> layers, bool native_tiling) {",
          "    using namespace VideoCommon::Accelerated;",
          "    // Partial decoding is only valid after a successful full initialization.",
          "    // No speculative UNDEFINED -> GENERAL transition may discard other layers."
        ]
      },
      {
        "old_line": 76,
        "new_line": 76,
        "before": [
          "            ASSERT(params.bytes_per_block_log2 == 4);",
          "            const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "            const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);",
          "            scheduler.Record([this, dx, dy, block_dims, params, descriptor_data](",
          "                                 vk::CommandBuffer cmdbuf) {",
          "                const AstcPushConstants uniforms{",
          "                    .blocks_dims = block_dims,"
        ],
        "after": [
          "            ASSERT(params.bytes_per_block_log2 == 4);",
          "            const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "            const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);",
          "            scheduler.Record([this, dx, dy, block_dims, params, native_tiling, descriptor_data](",
          "                                 vk::CommandBuffer cmdbuf) {",
          "                const AstcPushConstants uniforms{",
          "                    .blocks_dims = block_dims,"
        ]
      },
      {
        "old_line": 85,
        "new_line": 85,
        "before": [
          "                    .x_shift = params.x_shift,",
          "                    .block_height = params.block_height,",
          "                    .block_height_mask = params.block_height_mask,",
          "                };",
          "                const VkDescriptorSet set = descriptor_allocator.Commit();",
          "                device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);"
        ],
        "after": [
          "                    .x_shift = params.x_shift,",
          "                    .block_height = params.block_height,",
          "                    .block_height_mask = params.block_height_mask,",
          "                    .native_tiling = native_tiling ? 1U : 0U,",
          "                };",
          "                const VkDescriptorSet set = descriptor_allocator.Commit();",
          "                device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);"
        ]
      }
    ]
  },
  "vk_compute_pass.cpp": {
    "before_blob": "cb1d219466064995e7769511ad016ccea62209ca",
    "after_blob": "fba99dd5fe21f627a56a753ce6dd1064352fb795",
    "hunks": [
      {
        "old_line": 182,
        "new_line": 182,
        "before": [
          "    u32 x_shift;",
          "    u32 block_height;",
          "    u32 block_height_mask;",
          "};",
          "",
          "struct QueriesPrefixScanPushConstants {",
          "    u32 first_slot;"
        ],
        "after": [
          "    u32 x_shift;",
          "    u32 block_height;",
          "    u32 block_height_mask;",
          "    u32 native_tiling;",
          "};",
          "static_assert(sizeof(AstcPushConstants) == 32);",
          "",
          "struct QueriesPrefixScanPushConstants {",
          "    u32 first_slot;"
        ]
      },
      {
        "old_line": 524,
        "new_line": 526,
        "before": [
          "ASTCDecoderPass::~ASTCDecoderPass() = default;",
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ],
        "after": [
          "ASTCDecoderPass::~ASTCDecoderPass() = default;",
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                               bool native_tiling) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ]
      },
      {
        "old_line": 583,
        "new_line": 586,
        "before": [
          "        ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));",
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                          params, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "            const AstcPushConstants uniforms{",
          "                .blocks_dims = block_dims,",
          "                .layer_stride = params.layer_stride,",
          "                .block_size = params.block_size,",
          "                .x_shift = params.x_shift,",
          "                .block_height = params.block_height,",
          "                .block_height_mask = params.block_height_mask,",
          "            };",
          "            const VkDescriptorSet set = descriptor_allocator.Commit();",
          "            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);"
        ],
        "after": [
          "        ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));",
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                          params, native_tiling, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "            const AstcPushConstants uniforms{",
          "                .blocks_dims = block_dims,",
          "                .layer_stride = params.layer_stride,",
          "                .block_size = params.block_size,",
          "                .x_shift = params.x_shift,",
          "                .block_height = params.block_height,",
          "                .block_height_mask = params.block_height_mask,",
          "                .native_tiling = native_tiling ? 1U : 0U,",
          "            };",
          "            const VkDescriptorSet set = descriptor_allocator.Commit();",
          "            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);"
        ]
      }
    ]
  },
  "vk_compute_pass.h": {
    "before_blob": "90718ec00cdb3d46d461afea5ee96c776017a5a6",
    "after_blob": "d6d3c57a1fe92d712c28ed775fc75d3d5bf553fe",
    "hunks": [
      {
        "old_line": 127,
        "new_line": 127,
        "before": [
          "    ~ASTCDecoderPass();",
          "",
          "    void Assemble(Image& image, const StagingBufferRef& map,",
          "                  std::span<const VideoCommon::SwizzleParameters> swizzles);",
          "#ifdef EDEN_NS2_ASTC_LAYER_DECODE",
          "    void AssembleLayers(Image& image, const StagingBufferRef& map,",
          "                        std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                        std::span<const u32> layers);",
          "#endif",
          "",
          "private:"
        ],
        "after": [
          "    ~ASTCDecoderPass();",
          "",
          "    void Assemble(Image& image, const StagingBufferRef& map,",
          "                  std::span<const VideoCommon::SwizzleParameters> swizzles, bool native_tiling);",
          "#ifdef EDEN_NS2_ASTC_LAYER_DECODE",
          "    void AssembleLayers(Image& image, const StagingBufferRef& map,",
          "                        std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                        std::span<const u32> layers, bool native_tiling);",
          "#endif",
          "",
          "private:"
        ]
      }
    ]
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "b9d16bfa18264d51ba4d759b6119cade12a80805",
    "after_blob": "fba9df15e9183151a3bacc4bd512092bd3c14850",
    "hunks": [
      {
        "old_line": 188,
        "new_line": 188,
        "before": [
          "    u32 x_shift;",
          "    u32 block_height;",
          "    u32 block_height_mask;",
          "};",
          "",
          "struct QueriesPrefixScanPushConstants {",
          "    u32 first_slot;"
        ],
        "after": [
          "    u32 x_shift;",
          "    u32 block_height;",
          "    u32 block_height_mask;",
          "    u32 native_tiling;",
          "};",
          "static_assert(sizeof(AstcPushConstants) == 32);",
          "",
          "struct QueriesPrefixScanPushConstants {",
          "    u32 first_slot;"
        ]
      },
      {
        "old_line": 530,
        "new_line": 532,
        "before": [
          "ASTCDecoderPass::~ASTCDecoderPass() = default;",
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ],
        "after": [
          "ASTCDecoderPass::~ASTCDecoderPass() = default;",
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                               bool native_tiling) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ]
      },
      {
        "old_line": 589,
        "new_line": 592,
        "before": [
          "        ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));",
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                          params, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "            const AstcPushConstants uniforms{",
          "                .blocks_dims = block_dims,",
          "                .layer_stride = params.layer_stride,",
          "                .block_size = params.block_size,",
          "                .x_shift = params.x_shift,",
          "                .block_height = params.block_height,",
          "                .block_height_mask = params.block_height_mask,",
          "            };",
          "            const VkDescriptorSet set = descriptor_allocator.Commit();",
          "            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);"
        ],
        "after": [
          "        ASSERT(params.destination == (std::array<s32, 3>{0, 0, 0}));",
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                          params, native_tiling, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "            const AstcPushConstants uniforms{",
          "                .blocks_dims = block_dims,",
          "                .layer_stride = params.layer_stride,",
          "                .block_size = params.block_size,",
          "                .x_shift = params.x_shift,",
          "                .block_height = params.block_height,",
          "                .block_height_mask = params.block_height_mask,",
          "                .native_tiling = native_tiling ? 1U : 0U,",
          "            };",
          "            const VkDescriptorSet set = descriptor_allocator.Commit();",
          "            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);"
        ]
      }
    ]
  },
  "vk_texture_cache.cpp": {
    "before_blob": "4b8c12d42ca1d31fd6692b646b88aafea6acee5c",
    "after_blob": "167e2fd02720818bf97ca2ab35d6ab51c898acc6",
    "hunks": [
      {
        "old_line": 3163,
        "new_line": 3163,
        "before": [
          "void TextureCacheRuntime::AccelerateImageUpload(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ],
        "after": [
          "void TextureCacheRuntime::AccelerateImageUpload(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count, bool native_tiling) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles, native_tiling);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ]
      }
    ]
  },
  "vk_texture_cache.h": {
    "before_blob": "a08723d1574abeda2f8573b6760794603364f8c3",
    "after_blob": "74ddf29f3a4c94885d78b360f6694f44be7bacbf",
    "hunks": [
      {
        "old_line": 115,
        "new_line": 115,
        "before": [
          "",
          "    void AccelerateImageUpload(Image&, const StagingBufferRef&,",
          "                               std::span<const VideoCommon::SwizzleParameters>,",
          "                               u32 z_start, u32 z_count);",
          "",
          "#ifdef EDEN_NS2_ASTC_LAYER_DECODE",
          "    void AccelerateImageUploadLayers(Image&, const StagingBufferRef&,",
          "                                     std::span<const VideoCommon::SwizzleParameters>,",
          "                                     std::span<const u32> layers);",
          "#endif",
          "",
          "    void InsertUploadMemoryBarrier() {}"
        ],
        "after": [
          "",
          "    void AccelerateImageUpload(Image&, const StagingBufferRef&,",
          "                               std::span<const VideoCommon::SwizzleParameters>,",
          "                               u32 z_start, u32 z_count, bool native_tiling = false);",
          "",
          "#ifdef EDEN_NS2_ASTC_LAYER_DECODE",
          "    void AccelerateImageUploadLayers(Image&, const StagingBufferRef&,",
          "                                     std::span<const VideoCommon::SwizzleParameters>,",
          "                                     std::span<const u32> layers, bool native_tiling);",
          "#endif",
          "",
          "    void InsertUploadMemoryBarrier() {}"
        ]
      }
    ]
  },
  "vk_texture_cache_cost.cpp": {
    "before_blob": "97bdafbfba76b5abac819b5aafed254c160f6a71",
    "after_blob": "72b6f58d267e6d9465c8a9fe20078d0502bfd455",
    "hunks": [
      {
        "old_line": 3963,
        "new_line": 3963,
        "before": [
          "void TextureCacheRuntime::AccelerateImageUpload(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ],
        "after": [
          "void TextureCacheRuntime::AccelerateImageUpload(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count, bool native_tiling) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles, native_tiling);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ]
      },
      {
        "old_line": 3994,
        "new_line": 3994,
        "before": [
          "void TextureCacheRuntime::AccelerateImageUploadLayers(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    std::span<const u32> layers) {",
          "    if (!astc_decoder_pass || !IsPixelFormatASTC(image.info.format) ||",
          "        !WillUseAcceleratedAstcDecode(device, image.info)) {",
          "        throw std::runtime_error(\"NS2 ASTC layer decoder is not enabled for this image\");",
          "    }",
          "    astc_decoder_pass->AssembleLayers(image, map, swizzles, layers);",
          "}",
          "#endif",
          ""
        ],
        "after": [
          "void TextureCacheRuntime::AccelerateImageUploadLayers(",
          "    Image& image, const StagingBufferRef& map,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    std::span<const u32> layers, bool native_tiling) {",
          "    if (!astc_decoder_pass || !IsPixelFormatASTC(image.info.format) ||",
          "        !WillUseAcceleratedAstcDecode(device, image.info)) {",
          "        throw std::runtime_error(\"NS2 ASTC layer decoder is not enabled for this image\");",
          "    }",
          "    astc_decoder_pass->AssembleLayers(image, map, swizzles, layers, native_tiling);",
          "}",
          "#endif",
          ""
        ]
      }
    ]
  },
  "ns2_astc_texture_cache_bridge.inc": {
    "before_blob": "62f07399ee09c5ba10dc2f9cf5b962e0108bbd4b",
    "after_blob": "32ceb1107ea02abf20843deaef087fac6fccd528",
    "hunks": [
      {
        "old_line": 50,
        "new_line": 50,
        "before": [
          "                if (!staging)",
          "                    return false;",
          "                runtime.AccelerateImageUploadLayers(",
          "                    image, *staging, FixSmallVectorADL(swizzles), layers);",
          "                // Flush submits Vulkan; it does not necessarily retire commands.",
          "                // Do not free or reuse staging before the GPU completion fence.",
          "                runtime.Finish();"
        ],
        "after": [
          "                if (!staging)",
          "                    return false;",
          "                runtime.AccelerateImageUploadLayers(",
          "                    image, *staging, FixSmallVectorADL(swizzles), layers,",
          "                    gpu_memory->UsesNativeTiling());",
          "                // Flush submits Vulkan; it does not necessarily retire commands.",
          "                // Do not free or reuse staging before the GPU completion fence.",
          "                runtime.Finish();"
        ]
      }
    ]
  },
  "texture_cache.h": {
    "before_blob": "d41285a9a785337eb2c783787e168fcb15bbc237",
    "after_blob": "776c503c933dfe1c98ebde2a5680b1e2d43adc3f",
    "hunks": [
      {
        "old_line": 2737,
        "new_line": 2737,
        "before": [
          "                              VideoCommon::CacheType::NoTextureCache);",
          "#endif",
          "        const auto uploads = FullUploadSwizzles(image.info);",
          "        runtime.AccelerateImageUpload(image, staging, FixSmallVectorADL(uploads), 0, 0);",
          "        return;",
          "    }",
          ""
        ],
        "after": [
          "                              VideoCommon::CacheType::NoTextureCache);",
          "#endif",
          "        const auto uploads = FullUploadSwizzles(image.info);",
          "        if constexpr (std::is_same_v<Runtime, Vulkan::TextureCacheRuntime>) {",
          "            // Carry the bound guest channel's layout to the ASTC GPU decoder.",
          "            runtime.AccelerateImageUpload(image, staging, FixSmallVectorADL(uploads), 0, 0,",
          "                                          gpu_memory->UsesNativeTiling());",
          "        } else {",
          "            runtime.AccelerateImageUpload(image, staging, FixSmallVectorADL(uploads), 0, 0);",
          "        }",
          "        return;",
          "    }",
          ""
        ]
      }
    ]
  }
}

# Exact audit-only inverse of bounded ASTC layer groups. Keep historical oracles.
_ASTC_BATCH_20261207 = {
  "vk_compute_pass.cpp": {
    "before_blob": "1d3f26d6e085c5955ccca6559109cc95ddf69dfc",
    "after_blob": "7240742fbc92639f94da579463104d158aefffcd",
    "hunks": [
      {
        "old_line": 7,
        "new_line": 7,
        "before": [],
        "after": [
          "#include <stdexcept>",
          "#include \"video_core/renderer_vulkan/astc_layer_batches.h\""
        ]
      },
      {
        "old_line": 537,
        "new_line": 539,
        "before": [],
        "after": [
          "    // Plan every mip before accepting a layout transition. A rejected",
          "    // descriptor range must not publish an incomplete image.",
          "    const auto limits = device.GetMaxComputeWorkGroupCount();",
          "    if (!map.buffer || image.info.resources.layers <= 0 ||",
          "        image.info.resources.levels <= 0 || swizzles.empty() ||",
          "        swizzles.size() != static_cast<size_t>(image.info.resources.levels) ||",
          "        swizzles.size() > 16) {",
          "        throw std::runtime_error(\"Invalid ASTC upload shape\");",
          "    }",
          "    std::array<Astc::LayerBatchPlan, 16> plans{};",
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto plan = Astc::PlanLayers(map.offset, image.guest_size_bytes,",
          "            map.mapped_span.size_bytes(), image.info.layer_stride, swizzle.buffer_offset,",
          "            static_cast<u32>(image.info.resources.layers), device.GetMaxStorageBufferRange(),",
          "            device.GetStorageBufferAlignment(), limits[2]);",
          "        const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);",
          "        if (!plan || swizzle.level != static_cast<s32>(i) || !dx || !dy ||",
          "            dx > limits[0] || dy > limits[1]) {",
          "            throw std::runtime_error(\"ASTC upload exceeds Vulkan dispatch limits\");",
          "        }",
          "        plans[i] = *plan;",
          "    }",
          "    // Like Image::UploadMemory, decode the original extent then restore scale.",
          "    const bool was_rescaled = image.IsRescaled();",
          "    if (was_rescaled) {",
          "        image.ScaleDown(true);",
          "    }"
        ]
      },
      {
        "old_line": 572,
        "new_line": 603,
        "before": [
          "    for (const VideoCommon::SwizzleParameters& swizzle : swizzles) {",
          "        const size_t input_offset = swizzle.buffer_offset + map.offset;",
          "        const u32 num_dispatches_x = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 num_dispatches_y = Common::DivCeil(swizzle.num_tiles.height, 8U);",
          "        const u32 num_dispatches_z = image.info.resources.layers;",
          "",
          "        compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "        compute_pass_descriptor_queue.AddBuffer(map.buffer, input_offset,",
          "                                                image.guest_size_bytes - swizzle.buffer_offset);",
          "        compute_pass_descriptor_queue.AddImage(image.StorageImageView(swizzle.level));",
          "        const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          ""
        ],
        "after": [
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto& plan = plans[i];",
          "        const u32 num_dispatches_x = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 num_dispatches_y = Common::DivCeil(swizzle.num_tiles.height, 8U);"
        ]
      },
      {
        "old_line": 589,
        "new_line": 613,
        "before": [
          "        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                          params, native_tiling, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "            const AstcPushConstants uniforms{",
          "                .blocks_dims = block_dims,",
          "                .layer_stride = params.layer_stride,",
          "                .block_size = params.block_size,",
          "                .x_shift = params.x_shift,",
          "                .block_height = params.block_height,",
          "                .block_height_mask = params.block_height_mask,",
          "                .native_tiling = native_tiling ? 1U : 0U,",
          "            };",
          "            const VkDescriptorSet set = descriptor_allocator.Commit();",
          "            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "            cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);",
          "            cmdbuf.Dispatch(num_dispatches_x, num_dispatches_y, num_dispatches_z);",
          "        });"
        ],
        "after": [
          "        for (u32 base = 0; base < plan.layers;) {",
          "            const u32 num_dispatches_z = plan.Count(base);",
          "            const VkImageView view = image.StorageImageRangeView(swizzle.level, base,",
          "                                                                 num_dispatches_z);",
          "            compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "            compute_pass_descriptor_queue.AddBuffer(map.buffer, plan.Offset(base), plan.Range(base));",
          "            compute_pass_descriptor_queue.AddImage(view);",
          "            const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          "            scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                              params, native_tiling, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "                const AstcPushConstants uniforms{",
          "                    .blocks_dims = block_dims,",
          "                    .layer_stride = params.layer_stride,",
          "                    .block_size = params.block_size,",
          "                    .x_shift = params.x_shift,",
          "                    .block_height = params.block_height,",
          "                    .block_height_mask = params.block_height_mask,",
          "                    .native_tiling = native_tiling ? 1U : 0U,",
          "                };",
          "                const VkDescriptorSet set = descriptor_allocator.Commit();",
          "                device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "                cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "                cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);",
          "                cmdbuf.Dispatch(num_dispatches_x, num_dispatches_y, num_dispatches_z);",
          "            });",
          "            base += num_dispatches_z;",
          "        }"
        ]
      },
      {
        "old_line": 633,
        "new_line": 667,
        "before": [],
        "after": [
          "    if (was_rescaled) {",
          "        image.ScaleUp();",
          "    }"
        ]
      }
    ]
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "8972b0e9768dbf5148bad3f54216297ac05069dc",
    "after_blob": "fbf4cd52ff9bc9a0e8e23f6b8bfaeec0daf5fa9a",
    "hunks": [
      {
        "old_line": 8,
        "new_line": 8,
        "before": [],
        "after": [
          "#include <stdexcept>",
          "#include \"video_core/renderer_vulkan/astc_layer_batches.h\""
        ]
      },
      {
        "old_line": 543,
        "new_line": 545,
        "before": [],
        "after": [
          "    // Plan every mip before accepting a layout transition. A rejected",
          "    // descriptor range must not publish an incomplete image.",
          "    const auto limits = device.GetMaxComputeWorkGroupCount();",
          "    if (!map.buffer || image.info.resources.layers <= 0 ||",
          "        image.info.resources.levels <= 0 || swizzles.empty() ||",
          "        swizzles.size() != static_cast<size_t>(image.info.resources.levels) ||",
          "        swizzles.size() > 16) {",
          "        throw std::runtime_error(\"Invalid ASTC upload shape\");",
          "    }",
          "    std::array<Astc::LayerBatchPlan, 16> plans{};",
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto plan = Astc::PlanLayers(map.offset, image.guest_size_bytes,",
          "            map.mapped_span.size_bytes(), image.info.layer_stride, swizzle.buffer_offset,",
          "            static_cast<u32>(image.info.resources.layers), device.GetMaxStorageBufferRange(),",
          "            device.GetStorageBufferAlignment(), limits[2]);",
          "        const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);",
          "        if (!plan || swizzle.level != static_cast<s32>(i) || !dx || !dy ||",
          "            dx > limits[0] || dy > limits[1]) {",
          "            throw std::runtime_error(\"ASTC upload exceeds Vulkan dispatch limits\");",
          "        }",
          "        plans[i] = *plan;",
          "    }",
          "    // Like Image::UploadMemory, decode the original extent then restore scale.",
          "    const bool was_rescaled = image.IsRescaled();",
          "    if (was_rescaled) {",
          "        image.ScaleDown(true);",
          "    }"
        ]
      },
      {
        "old_line": 578,
        "new_line": 609,
        "before": [
          "    for (const VideoCommon::SwizzleParameters& swizzle : swizzles) {",
          "        const size_t input_offset = swizzle.buffer_offset + map.offset;",
          "        const u32 num_dispatches_x = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 num_dispatches_y = Common::DivCeil(swizzle.num_tiles.height, 8U);",
          "        const u32 num_dispatches_z = image.info.resources.layers;",
          "",
          "        compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "        compute_pass_descriptor_queue.AddBuffer(map.buffer, input_offset,",
          "                                                image.guest_size_bytes - swizzle.buffer_offset);",
          "        compute_pass_descriptor_queue.AddImage(image.StorageImageView(swizzle.level));",
          "        const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          ""
        ],
        "after": [
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto& plan = plans[i];",
          "        const u32 num_dispatches_x = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 num_dispatches_y = Common::DivCeil(swizzle.num_tiles.height, 8U);"
        ]
      },
      {
        "old_line": 595,
        "new_line": 619,
        "before": [
          "        scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                          params, native_tiling, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "            const AstcPushConstants uniforms{",
          "                .blocks_dims = block_dims,",
          "                .layer_stride = params.layer_stride,",
          "                .block_size = params.block_size,",
          "                .x_shift = params.x_shift,",
          "                .block_height = params.block_height,",
          "                .block_height_mask = params.block_height_mask,",
          "                .native_tiling = native_tiling ? 1U : 0U,",
          "            };",
          "            const VkDescriptorSet set = descriptor_allocator.Commit();",
          "            device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "            cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);",
          "            cmdbuf.Dispatch(num_dispatches_x, num_dispatches_y, num_dispatches_z);",
          "        });"
        ],
        "after": [
          "        for (u32 base = 0; base < plan.layers;) {",
          "            const u32 num_dispatches_z = plan.Count(base);",
          "            const VkImageView view = image.StorageImageRangeView(swizzle.level, base,",
          "                                                                 num_dispatches_z);",
          "            compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "            compute_pass_descriptor_queue.AddBuffer(map.buffer, plan.Offset(base), plan.Range(base));",
          "            compute_pass_descriptor_queue.AddImage(view);",
          "            const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
          "            scheduler.Record([this, num_dispatches_x, num_dispatches_y, num_dispatches_z, block_dims,",
          "                              params, native_tiling, descriptor_data](vk::CommandBuffer cmdbuf) {",
          "                const AstcPushConstants uniforms{",
          "                    .blocks_dims = block_dims,",
          "                    .layer_stride = params.layer_stride,",
          "                    .block_size = params.block_size,",
          "                    .x_shift = params.x_shift,",
          "                    .block_height = params.block_height,",
          "                    .block_height_mask = params.block_height_mask,",
          "                    .native_tiling = native_tiling ? 1U : 0U,",
          "                };",
          "                const VkDescriptorSet set = descriptor_allocator.Commit();",
          "                device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
          "                cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "                cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, uniforms);",
          "                cmdbuf.Dispatch(num_dispatches_x, num_dispatches_y, num_dispatches_z);",
          "            });",
          "            base += num_dispatches_z;",
          "        }"
        ]
      },
      {
        "old_line": 639,
        "new_line": 673,
        "before": [],
        "after": [
          "    if (was_rescaled) {",
          "        image.ScaleUp();",
          "    }"
        ]
      }
    ]
  },
  "vk_texture_cache.cpp": {
    "before_blob": "8a2d9415a4cb773d0cf8ec5f09fcee50419fc4a3",
    "after_blob": "f91ecc2667de3dbd50d91709f7043ea85847b020",
    "hunks": [
      {
        "old_line": 7,
        "new_line": 7,
        "before": [
          "#include <limits>"
        ],
        "after": [
          "#include \"video_core/renderer_vulkan/astc_layer_batches.h\"",
          "#include <limits>",
          "#include <stdexcept>"
        ]
      },
      {
        "old_line": 158,
        "new_line": 160,
        "before": [
          "    return Settings::values.astc_recompression.GetValue() ==",
          "              Settings::AstcRecompression::Uncompressed &&",
          "          info.size.depth == 1;"
        ],
        "after": [
          "    if (Settings::values.astc_recompression.GetValue() !=",
          "            Settings::AstcRecompression::Uncompressed ||",
          "        info.size.depth != 1 || info.resources.layers <= 0 || info.resources.levels <= 0 ||",
          "        info.resources.levels > 16) {",
          "        return false;",
          "    }",
          "    // An individually unrepresentable layer uses the existing CPU conversion",
          "    // path; a representable array uses bounded Vulkan groups, not CPU fallback.",
          "    const auto payload = VideoCommon::CalculateGuestSizeInBytes(info);",
          "    const auto limits = device.GetMaxComputeWorkGroupCount();",
          "    for (const auto& swizzle : VideoCommon::FullUploadSwizzles(info)) {",
          "        if (!Astc::PlanLayers(0, payload, payload, info.layer_stride, swizzle.buffer_offset,",
          "                              static_cast<u32>(info.resources.layers),",
          "                              device.GetMaxStorageBufferRange(), device.GetStorageBufferAlignment(),",
          "                              limits[2]) ||",
          "            !swizzle.num_tiles.width || !swizzle.num_tiles.height ||",
          "            (u64{swizzle.num_tiles.width} + 7) / 8 > limits[0] ||",
          "            (u64{swizzle.num_tiles.height} + 7) / 8 > limits[1]) {",
          "            return false;",
          "        }",
          "    }",
          "    return true;"
        ]
      },
      {
        "old_line": 252,
        "new_line": 273,
        "before": [
          "                                            VkFormat format) {"
        ],
        "after": [
          "                                            VkFormat format, u32 base_layer = 0,",
          "                                            u32 layer_count = VK_REMAINING_ARRAY_LAYERS) {"
        ]
      },
      {
        "old_line": 275,
        "new_line": 297,
        "before": [
          "            .baseArrayLayer = 0,",
          "            .layerCount = VK_REMAINING_ARRAY_LAYERS,"
        ],
        "after": [
          "            .baseArrayLayer = base_layer,",
          "            .layerCount = layer_count,"
        ]
      },
      {
        "old_line": 2336,
        "new_line": 2358,
        "before": [],
        "after": [
          "VkImageView Image::StorageImageRangeView(s32 level, u32 base_layer, u32 layer_count) {",
          "    if (level < 0 || static_cast<size_t>(level) >= storage_image_views.size() ||",
          "        info.resources.layers <= 0 || !layer_count ||",
          "        base_layer >= static_cast<u32>(info.resources.layers) ||",
          "        layer_count > static_cast<u32>(info.resources.layers) - base_layer) {",
          "        throw std::out_of_range(\"ASTC storage range outside image\");",
          "    }",
          "    if (base_layer == 0 && layer_count == static_cast<u32>(info.resources.layers)) {",
          "        return StorageImageView(level);",
          "    }",
          "    for (const auto& entry : astc_storage_range_views) {",
          "        if (entry.level == level && entry.base_layer == base_layer &&",
          "            entry.layer_count == layer_count) {",
          "            return *entry.view;",
          "        }",
          "    }",
          "    auto view = MakeStorageView(runtime->device.GetLogical(), level, *original_image,",
          "                                VK_FORMAT_A8B8G8R8_UNORM_PACK32, base_layer, layer_count);",
          "    astc_storage_range_views.push_back({level, base_layer, layer_count, std::move(view)});",
          "    return *astc_storage_range_views.back().view;",
          "}",
          ""
        ]
      }
    ]
  },
  "vk_texture_cache_cost.cpp": {
    "before_blob": "23a21a7fe518c5c3b1b352d2ca0f0b27727a8863",
    "after_blob": "96ed9f8fa377123c82877b9864f137ca73c7b0df",
    "hunks": [
      {
        "old_line": 11,
        "new_line": 11,
        "before": [],
        "after": [
          "#include \"video_core/renderer_vulkan/astc_layer_batches.h\""
        ]
      },
      {
        "old_line": 178,
        "new_line": 179,
        "before": [
          "    return Settings::values.astc_recompression.GetValue() ==",
          "              Settings::AstcRecompression::Uncompressed &&",
          "          info.size.depth == 1;"
        ],
        "after": [
          "    if (Settings::values.astc_recompression.GetValue() !=",
          "            Settings::AstcRecompression::Uncompressed ||",
          "        info.size.depth != 1 || info.resources.layers <= 0 || info.resources.levels <= 0 ||",
          "        info.resources.levels > 16) {",
          "        return false;",
          "    }",
          "    // An individually unrepresentable layer uses the existing CPU conversion",
          "    // path; a representable array uses bounded Vulkan groups, not CPU fallback.",
          "    const auto payload = VideoCommon::CalculateGuestSizeInBytes(info);",
          "    const auto limits = device.GetMaxComputeWorkGroupCount();",
          "    for (const auto& swizzle : VideoCommon::FullUploadSwizzles(info)) {",
          "        if (!Astc::PlanLayers(0, payload, payload, info.layer_stride, swizzle.buffer_offset,",
          "                              static_cast<u32>(info.resources.layers),",
          "                              device.GetMaxStorageBufferRange(), device.GetStorageBufferAlignment(),",
          "                              limits[2]) ||",
          "            !swizzle.num_tiles.width || !swizzle.num_tiles.height ||",
          "            (u64{swizzle.num_tiles.width} + 7) / 8 > limits[0] ||",
          "            (u64{swizzle.num_tiles.height} + 7) / 8 > limits[1]) {",
          "            return false;",
          "        }",
          "    }",
          "    return true;"
        ]
      },
      {
        "old_line": 3011,
        "new_line": 3031,
        "before": [],
        "after": [
          "VkImageView Image::StorageImageRangeView(s32 level, u32 base_layer, u32 layer_count) {",
          "    if (level < 0 || static_cast<size_t>(level) >= storage_image_views.size() ||",
          "        info.resources.layers <= 0 || !layer_count ||",
          "        base_layer >= static_cast<u32>(info.resources.layers) ||",
          "        layer_count > static_cast<u32>(info.resources.layers) - base_layer) {",
          "        throw std::out_of_range(\"ASTC storage range outside image\");",
          "    }",
          "    if (base_layer == 0 && layer_count == static_cast<u32>(info.resources.layers)) {",
          "        return StorageImageView(level);",
          "    }",
          "    for (const auto& entry : astc_storage_range_views) {",
          "        if (entry.level == level && entry.base_layer == base_layer &&",
          "            entry.layer_count == layer_count) {",
          "            return *entry.view;",
          "        }",
          "    }",
          "    auto view = MakeStorageView(runtime->device.GetLogical(), level, *original_image,",
          "                                VK_FORMAT_A8B8G8R8_UNORM_PACK32, base_layer, layer_count);",
          "    astc_storage_range_views.push_back({level, base_layer, layer_count, std::move(view)});",
          "    return *astc_storage_range_views.back().view;",
          "}",
          ""
        ]
      }
    ]
  },
  "vk_texture_cache.h": {
    "before_blob": "92f6374d9b0f96bcd11caffaa485e032b9db4341",
    "after_blob": "5af8bade7c12d5021569bfb3deb33867d9b24bae",
    "hunks": [
      {
        "old_line": 466,
        "new_line": 466,
        "before": [],
        "after": [
          "    VkImageView StorageImageRangeView(s32 level, u32 base_layer, u32 layer_count);"
        ]
      },
      {
        "old_line": 506,
        "new_line": 507,
        "before": [],
        "after": [
          "    struct AstcStorageRangeView {",
          "        s32 level;",
          "        u32 base_layer;",
          "        u32 layer_count;",
          "        vk::ImageView view;",
          "    };",
          "    // These views refer to the original image and retire with its owner.",
          "    std::vector<AstcStorageRangeView> astc_storage_range_views;"
        ]
      }
    ]
  }
}

def restore_astc_batches_20261207(name, source):
    record = _ASTC_BATCH_20261207.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    lines = source.split("\n")
    for hunk in reversed(record["hunks"]):
        start = hunk["new_line"]
        end = start + len(hunk["after"])
        assert lines[start:end] == hunk["after"], ("ASTC batch inverse drift", name)
        lines[start:end] = hunk["before"]
    predecessor = "\n".join(lines)
    assert blob(predecessor.encode()) == record["before_blob"], ("ASTC batch predecessor drift", name)
    for hunk in reversed(record["hunks"]):
        start = hunk["old_line"]
        end = start + len(hunk["before"])
        assert lines[start:end] == hunk["before"], ("ASTC batch forward drift", name)
        lines[start:end] = hunk["after"]
    assert "\n".join(lines) == source
    return predecessor


def restore_native_astc_tiling(name, source):
    source = restore_empty_compute(name, source)
    source = restore_early_compute_admission(name, source)
    source = restore_indexed_quad_receipt(name, source)
    source = restore_geometry_offset_receipt(name, source)
    source = restore_dispatch_owner_receipt(name, source)
    source = restore_acquired_owner_receipt(name, source)
    source = restore_astc_partial_20261207(name, source)
    source = restore_astc_batches_20261207(name, source)
    source = restore_bcn_guest_staging(name, source)
    record = _ASTC_TILING_20261206.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    lines = source.split("\n")
    for hunk in reversed(record["hunks"]):
        start = hunk["new_line"]
        end = start + len(hunk["after"])
        assert lines[start:end] == hunk["after"], ("ASTC tiling receipt drift", name)
        lines[start:end] = hunk["before"]
    predecessor = "\n".join(lines)
    assert blob(predecessor.encode()) == record["before_blob"], ("ASTC tiling predecessor drift", name)
    for hunk in reversed(record["hunks"]):
        start = hunk["old_line"]
        end = start + len(hunk["before"])
        assert lines[start:end] == hunk["before"], ("ASTC tiling forward drift", name)
        lines[start:end] = hunk["after"]
    assert "\n".join(lines) == source
    return predecessor

# BCn guest staging successors, reversed only for frozen historical oracles.
_BCN_GUEST_STAGING_20261206 = {
  "block_linear_unswizzle_3d_bcn.comp": {
    "before_blob": "e084837f25aa8d8a19b9683f0050391dd0c0c4fa",
    "after_blob": "70278af1fcb9a40048fef1387496c90f6893cce1",
    "hunks": [
      {
        "old_line": 41,
        "new_line": 41,
        "before": [
          "",
          "    uint block_depth;           // Offset 48",
          "    uint block_depth_mask;      // Offset 52",
          "    int _pad;                   // Offset 56",
          "",
          "    ivec3 destination;          // Offset 60",
          "} pc;",
          "#else",
          "BEGIN_PUSH_CONSTANTS"
        ],
        "after": [
          "",
          "    uint block_depth;           // Offset 48",
          "    uint block_depth_mask;      // Offset 52",
          "    uint native_tiling;         // Offset 56",
          "",
          "    ivec3 destination;          // Offset 64",
          "} pc;",
          "#else",
          "BEGIN_PUSH_CONSTANTS"
        ]
      },
      {
        "old_line": 136,
        "new_line": 136,
        "before": [
          "    pos.z = block_coord.z + pc.origin.z;",
          "",
          "    uint swizzle = SwizzleOffset(pos.xy);",
          "    uint block_y = pos.y >> GOB_SIZE_Y_SHIFT;",
          "    uint offset  = 0u;",
          "    // Apply block-linear offsets"
        ],
        "after": [
          "    pos.z = block_coord.z + pc.origin.z;",
          "",
          "    uint swizzle = SwizzleOffset(pos.xy);",
          "#ifdef VULKAN",
          "    if (pc.native_tiling != 0u) {",
          "        const uint difference = ((swizzle >> 5u) ^ (swizzle >> 6u)) & 1u;",
          "        swizzle ^= (difference << 5u) ^ (difference << 6u);",
          "    }",
          "#endif",
          "    uint block_y = pos.y >> GOB_SIZE_Y_SHIFT;",
          "    uint offset  = 0u;",
          "    // Apply block-linear offsets"
        ]
      }
    ]
  },
  "vk_compute_pass.cpp": {
    "before_blob": "fba99dd5fe21f627a56a753ce6dd1064352fb795",
    "after_blob": "1d3f26d6e085c5955ccca6559109cc95ddf69dfc",
    "hunks": [
      {
        "old_line": 4,
        "new_line": 4,
        "before": [
          "// SPDX-License-Identifier: GPL-2.0-or-later",
          "",
          "#include <array>",
          "#include <memory>",
          "#include <numeric>",
          "#include <optional>"
        ],
        "after": [
          "// SPDX-License-Identifier: GPL-2.0-or-later",
          "",
          "#include <array>",
          "#include <cstddef>",
          "#include <memory>",
          "#include <numeric>",
          "#include <optional>"
        ]
      },
      {
        "old_line": 649,
        "new_line": 650,
        "before": [
          "",
          "    u32 block_depth;             // Offset 48",
          "    u32 block_depth_mask;        // Offset 52",
          "    s32 _pad;                    // Offset 56",
          "",
          "    s32 destination[3];          // Offset 60",
          "    s32 _pad_end;                // Offset 72",
          "};",
          "static_assert(sizeof(BlockLinearUnswizzle3DPushConstants) <= 128);",
          "",
          "BlockLinearUnswizzle3DPass::BlockLinearUnswizzle3DPass(",
          "    const Device& device_, Scheduler& scheduler_,"
        ],
        "after": [
          "",
          "    u32 block_depth;             // Offset 48",
          "    u32 block_depth_mask;        // Offset 52",
          "    u32 native_tiling;           // Offset 56",
          "",
          "    s32 _pad_before_destination; // Offset 60",
          "    s32 destination[3];          // Offset 64",
          "};",
          "static_assert(offsetof(BlockLinearUnswizzle3DPushConstants, native_tiling) == 56);",
          "static_assert(offsetof(BlockLinearUnswizzle3DPushConstants, destination) == 64);",
          "static_assert(sizeof(BlockLinearUnswizzle3DPushConstants) == 80);",
          "",
          "BlockLinearUnswizzle3DPass::BlockLinearUnswizzle3DPass(",
          "    const Device& device_, Scheduler& scheduler_,"
        ]
      },
      {
        "old_line": 718,
        "new_line": 721,
        "before": [
          "    Image& image,",
          "    const StagingBufferRef& swizzled,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count)",
          "{",
          "    using namespace VideoCommon::Accelerated;",
          ""
        ],
        "after": [
          "    Image& image,",
          "    const StagingBufferRef& swizzled,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count, bool native_tiling)",
          "{",
          "    using namespace VideoCommon::Accelerated;",
          ""
        ]
      },
      {
        "old_line": 740,
        "new_line": 743,
        "before": [
          "        const u32 current_z_start = z_start + z_offset;",
          "",
          "        UnswizzleChunk(image, swizzled, sw, params, blocks_x, blocks_y,",
          "                       current_z_start, current_chunk_slices);",
          "    }",
          "}",
          ""
        ],
        "after": [
          "        const u32 current_z_start = z_start + z_offset;",
          "",
          "        UnswizzleChunk(image, swizzled, sw, params, blocks_x, blocks_y,",
          "                       current_z_start, current_chunk_slices, native_tiling);",
          "    }",
          "}",
          ""
        ]
      },
      {
        "old_line": 750,
        "new_line": 753,
        "before": [
          "    const VideoCommon::SwizzleParameters& sw,",
          "    const BlockLinearSwizzle3DParams& params,",
          "    u32 blocks_x, u32 blocks_y,",
          "    u32 z_start, u32 z_count)",
          "{",
          "    BlockLinearUnswizzle3DPushConstants pc{};",
          "    pc.origin[0] = params.origin[0];"
        ],
        "after": [
          "    const VideoCommon::SwizzleParameters& sw,",
          "    const BlockLinearSwizzle3DParams& params,",
          "    u32 blocks_x, u32 blocks_y,",
          "    u32 z_start, u32 z_count, bool native_tiling)",
          "{",
          "    BlockLinearUnswizzle3DPushConstants pc{};",
          "    pc.origin[0] = params.origin[0];"
        ]
      },
      {
        "old_line": 769,
        "new_line": 772,
        "before": [
          "    pc.block_height_mask    = params.block_height_mask;",
          "    pc.block_depth          = params.block_depth;",
          "    pc.block_depth_mask     = params.block_depth_mask;",
          "",
          "    pc.blocks_dim[0] = blocks_x;",
          "    pc.blocks_dim[1] = blocks_y;"
        ],
        "after": [
          "    pc.block_height_mask    = params.block_height_mask;",
          "    pc.block_depth          = params.block_depth;",
          "    pc.block_depth_mask     = params.block_depth_mask;",
          "    pc.native_tiling        = native_tiling ? 1U : 0U;",
          "",
          "    pc.blocks_dim[0] = blocks_x;",
          "    pc.blocks_dim[1] = blocks_y;"
        ]
      },
      {
        "old_line": 816,
        "new_line": 820,
        "before": [
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);",
          "        cmdbuf.Dispatch(gx, gy, gz);",
          "",
          "        // Single barrier for compute -> transfer (buffer ready, image transition)"
        ],
        "after": [
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);",
          "        // Every chunk writes the start of the same output buffer. Retire the",
          "        // previous transfer's reads before allowing another compute write.",
          "        if (was_initialized) {",
          "            const VkBufferMemoryBarrier reuse_barrier{",
          "                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,",
          "                .pNext = nullptr,",
          "                .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,",
          "                .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
          "                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "                .buffer = out_buffer,",
          "                .offset = 0,",
          "                .size = barrier_size,",
          "            };",
          "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,",
          "                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,",
          "                                   nullptr, reuse_barrier, nullptr);",
          "        }",
          "        cmdbuf.Dispatch(gx, gy, gz);",
          "",
          "        // Single barrier for compute -> transfer (buffer ready, image transition)"
        ]
      }
    ]
  },
  "vk_compute_pass.h": {
    "before_blob": "d6d3c57a1fe92d712c28ed775fc75d3d5bf553fe",
    "after_blob": "40979dc33e66a0f39f9f279c7db50edf01c32d7c",
    "hunks": [
      {
        "old_line": 152,
        "new_line": 152,
        "before": [
          "    void Unswizzle(Image& image,",
          "                   const StagingBufferRef& swizzled,",
          "                   std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                   u32 z_start, u32 z_count);",
          "",
          "    void UnswizzleChunk(",
          "        Image& image,",
          "        const StagingBufferRef& swizzled,",
          "        const VideoCommon::SwizzleParameters& sw,",
          "        const BlockLinearSwizzle3DParams& params,",
          "        u32 blocks_x, u32 blocks_y,",
          "        u32 z_start, u32 z_count);",
          "",
          "private:",
          "    Scheduler& scheduler;"
        ],
        "after": [
          "    void Unswizzle(Image& image,",
          "                   const StagingBufferRef& swizzled,",
          "                   std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                   u32 z_start, u32 z_count, bool native_tiling = false);",
          "",
          "    void UnswizzleChunk(",
          "        Image& image,",
          "        const StagingBufferRef& swizzled,",
          "        const VideoCommon::SwizzleParameters& sw,",
          "        const BlockLinearSwizzle3DParams& params,",
          "        u32 blocks_x, u32 blocks_y,",
          "        u32 z_start, u32 z_count, bool native_tiling);",
          "",
          "private:",
          "    Scheduler& scheduler;"
        ]
      }
    ]
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "fba9df15e9183151a3bacc4bd512092bd3c14850",
    "after_blob": "8972b0e9768dbf5148bad3f54216297ac05069dc",
    "hunks": [
      {
        "old_line": 5,
        "new_line": 5,
        "before": [
          "// SPDX-License-Identifier: GPL-2.0-or-later",
          "",
          "#include <array>",
          "#include <memory>",
          "#include <new>",
          "#include <numeric>"
        ],
        "after": [
          "// SPDX-License-Identifier: GPL-2.0-or-later",
          "",
          "#include <array>",
          "#include <cstddef>",
          "#include <memory>",
          "#include <new>",
          "#include <numeric>"
        ]
      },
      {
        "old_line": 658,
        "new_line": 659,
        "before": [
          "",
          "    u32 block_depth;             // Offset 48",
          "    u32 block_depth_mask;        // Offset 52",
          "    s32 _pad;                    // Offset 56",
          "",
          "    s32 destination[3];          // Offset 60",
          "    s32 _pad_end;                // Offset 72",
          "};",
          "static_assert(sizeof(BlockLinearUnswizzle3DPushConstants) <= 128);",
          "",
          "BlockLinearUnswizzle3DPass::BlockLinearUnswizzle3DPass(",
          "    const Device& device_, Scheduler& scheduler_,"
        ],
        "after": [
          "",
          "    u32 block_depth;             // Offset 48",
          "    u32 block_depth_mask;        // Offset 52",
          "    u32 native_tiling;           // Offset 56",
          "",
          "    s32 _pad_before_destination; // Offset 60",
          "    s32 destination[3];          // Offset 64",
          "};",
          "static_assert(offsetof(BlockLinearUnswizzle3DPushConstants, native_tiling) == 56);",
          "static_assert(offsetof(BlockLinearUnswizzle3DPushConstants, destination) == 64);",
          "static_assert(sizeof(BlockLinearUnswizzle3DPushConstants) == 80);",
          "",
          "BlockLinearUnswizzle3DPass::BlockLinearUnswizzle3DPass(",
          "    const Device& device_, Scheduler& scheduler_,"
        ]
      },
      {
        "old_line": 727,
        "new_line": 730,
        "before": [
          "    Image& image,",
          "    const StagingBufferRef& swizzled,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count)",
          "{",
          "    using namespace VideoCommon::Accelerated;",
          ""
        ],
        "after": [
          "    Image& image,",
          "    const StagingBufferRef& swizzled,",
          "    std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "    u32 z_start, u32 z_count, bool native_tiling)",
          "{",
          "    using namespace VideoCommon::Accelerated;",
          ""
        ]
      },
      {
        "old_line": 742,
        "new_line": 745,
        "before": [
          "    const auto& input = swizzles[0];",
          "    // The descriptor below subtracts this offset from guest_size_bytes and",
          "    // adds it to the Vulkan buffer offset. Both operations must be valid.",
          "    // Do not compare against mapped_span: guest block-linear and linear",
          "    // staging byte counts can intentionally differ.",
          "    if (input.buffer_offset >= image.guest_size_bytes ||",
          "        input.buffer_offset > (~VkDeviceSize{0} - swizzled.offset)) {",
          "        throw std::bad_alloc{};",
          "    }",
          "#endif"
        ],
        "after": [
          "    const auto& input = swizzles[0];",
          "    // The descriptor below subtracts this offset from guest_size_bytes and",
          "    // adds it to the Vulkan buffer offset. Both operations must be valid.",
          "    // The complete swizzled allocation must be staged, including padding.",
          "    if (input.buffer_offset >= image.guest_size_bytes ||",
          "        input.buffer_offset > (~VkDeviceSize{0} - swizzled.offset) ||",
          "        swizzled.mapped_span.size_bytes() < image.guest_size_bytes) {",
          "        throw std::bad_alloc{};",
          "    }",
          "#endif"
        ]
      },
      {
        "old_line": 783,
        "new_line": 786,
        "before": [
          "        const u32 current_z_start = z_start + z_offset;",
          "",
          "        UnswizzleChunk(image, swizzled, sw, params, blocks_x, blocks_y,",
          "                       current_z_start, current_chunk_slices);",
          "    }",
          "}",
          ""
        ],
        "after": [
          "        const u32 current_z_start = z_start + z_offset;",
          "",
          "        UnswizzleChunk(image, swizzled, sw, params, blocks_x, blocks_y,",
          "                       current_z_start, current_chunk_slices, native_tiling);",
          "    }",
          "}",
          ""
        ]
      },
      {
        "old_line": 793,
        "new_line": 796,
        "before": [
          "    const VideoCommon::SwizzleParameters& sw,",
          "    const BlockLinearSwizzle3DParams& params,",
          "    u32 blocks_x, u32 blocks_y,",
          "    u32 z_start, u32 z_count)",
          "{",
          "    BlockLinearUnswizzle3DPushConstants pc{};",
          "    pc.origin[0] = params.origin[0];"
        ],
        "after": [
          "    const VideoCommon::SwizzleParameters& sw,",
          "    const BlockLinearSwizzle3DParams& params,",
          "    u32 blocks_x, u32 blocks_y,",
          "    u32 z_start, u32 z_count, bool native_tiling)",
          "{",
          "    BlockLinearUnswizzle3DPushConstants pc{};",
          "    pc.origin[0] = params.origin[0];"
        ]
      },
      {
        "old_line": 812,
        "new_line": 815,
        "before": [
          "    pc.block_height_mask    = params.block_height_mask;",
          "    pc.block_depth          = params.block_depth;",
          "    pc.block_depth_mask     = params.block_depth_mask;",
          "",
          "    pc.blocks_dim[0] = blocks_x;",
          "    pc.blocks_dim[1] = blocks_y;"
        ],
        "after": [
          "    pc.block_height_mask    = params.block_height_mask;",
          "    pc.block_depth          = params.block_depth;",
          "    pc.block_depth_mask     = params.block_depth_mask;",
          "    pc.native_tiling        = native_tiling ? 1U : 0U;",
          "",
          "    pc.blocks_dim[0] = blocks_x;",
          "    pc.blocks_dim[1] = blocks_y;"
        ]
      },
      {
        "old_line": 877,
        "new_line": 881,
        "before": [
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);",
          "        cmdbuf.Dispatch(gx, gy, gz);",
          "",
          "        // Single barrier for compute -> transfer (buffer ready, image transition)"
        ],
        "after": [
          "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
          "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
          "        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);",
          "        // Every chunk writes the start of the same output buffer. Retire the",
          "        // previous transfer's reads before allowing another compute write.",
          "        if (was_initialized) {",
          "            const VkBufferMemoryBarrier reuse_barrier{",
          "                .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,",
          "                .pNext = nullptr,",
          "                .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,",
          "                .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
          "                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,",
          "                .buffer = out_buffer,",
          "                .offset = 0,",
          "                .size = barrier_size,",
          "            };",
          "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,",
          "                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,",
          "                                   nullptr, reuse_barrier, nullptr);",
          "        }",
          "        cmdbuf.Dispatch(gx, gy, gz);",
          "",
          "        // Single barrier for compute -> transfer (buffer ready, image transition)"
        ]
      }
    ]
  },
  "vk_texture_cache.cpp": {
    "before_blob": "167e2fd02720818bf97ca2ab35d6ab51c898acc6",
    "after_blob": "8a2d9415a4cb773d0cf8ec5f09fcee50419fc4a3",
    "hunks": [
      {
        "old_line": 3178,
        "new_line": 3178,
        "before": [
          "    }",
          "",
          "    if (bl3d_unswizzle_pass && IsPixelFormatBCn(image.info.format) && image.info.type == ImageType::e3D && image.info.resources.levels == 1 && image.info.resources.layers == 1) {",
          "        return bl3d_unswizzle_pass->Unswizzle(image, map, swizzles, z_start, z_count);",
          "    }",
          "",
          "    ASSERT(false);"
        ],
        "after": [
          "    }",
          "",
          "    if (bl3d_unswizzle_pass && IsPixelFormatBCn(image.info.format) && image.info.type == ImageType::e3D && image.info.resources.levels == 1 && image.info.resources.layers == 1) {",
          "        return bl3d_unswizzle_pass->Unswizzle(image, map, swizzles, z_start, z_count, native_tiling);",
          "    }",
          "",
          "    ASSERT(false);"
        ]
      }
    ]
  },
  "vk_texture_cache.h": {
    "before_blob": "74ddf29f3a4c94885d78b360f6694f44be7bacbf",
    "after_blob": "92f6374d9b0f96bcd11caffaa485e032b9db4341",
    "hunks": [
      {
        "old_line": 109,
        "new_line": 109,
        "before": [
          "        return false;",
          "    }",
          "",
          "    bool CanUploadMSAA() const noexcept {",
          "        return true;",
          "    }"
        ],
        "after": [
          "        return false;",
          "    }",
          "",
          "    bool CanAccelerateBcn3D() const noexcept {",
          "        return bl3d_unswizzle_pass.has_value();",
          "    }",
          "",
          "    bool CanUploadMSAA() const noexcept {",
          "        return true;",
          "    }"
        ]
      }
    ]
  },
  "vk_texture_cache_cost.cpp": {
    "before_blob": "72b6f58d267e6d9465c8a9fe20078d0502bfd455",
    "after_blob": "23a21a7fe518c5c3b1b352d2ca0f0b27727a8863",
    "hunks": [
      {
        "old_line": 2565,
        "new_line": 2565,
        "before": [
          "    if (!replacement) {",
          "        throw std::bad_alloc{};",
          "    }",
          "    compute_unswizzle_buffer = std::move(replacement);",
          "    compute_unswizzle_buffer_size = required_size;",
          "#else"
        ],
        "after": [
          "    if (!replacement) {",
          "        throw std::bad_alloc{};",
          "    }",
          "    // Only growth can replace an already recorded VkBuffer. Complete its",
          "    // uses before releasing the old allocation; ordinary batches never drain.",
          "    if (has_compute_unswizzle_buffer) {",
          "        runtime->Finish();",
          "    }",
          "    compute_unswizzle_buffer = std::move(replacement);",
          "    compute_unswizzle_buffer_size = required_size;",
          "#else"
        ]
      },
      {
        "old_line": 3984,
        "new_line": 3989,
        "before": [
          "    }",
          "",
          "    if (bl3d_unswizzle_pass && IsPixelFormatBCn(image.info.format) && image.info.type == ImageType::e3D && image.info.resources.levels == 1 && image.info.resources.layers == 1) {",
          "        return bl3d_unswizzle_pass->Unswizzle(image, map, swizzles, z_start, z_count);",
          "    }",
          "",
          "    ASSERT(false);"
        ],
        "after": [
          "    }",
          "",
          "    if (bl3d_unswizzle_pass && IsPixelFormatBCn(image.info.format) && image.info.type == ImageType::e3D && image.info.resources.levels == 1 && image.info.resources.layers == 1) {",
          "        return bl3d_unswizzle_pass->Unswizzle(image, map, swizzles, z_start, z_count, native_tiling);",
          "    }",
          "",
          "    ASSERT(false);"
        ]
      }
    ]
  },
  "texture_cache.h": {
    "before_blob": "776c503c933dfe1c98ebde2a5680b1e2d43adc3f",
    "after_blob": "ad5288e08d964a1c4784097914fadd1dd061824f",
    "hunks": [
      {
        "old_line": 10,
        "new_line": 10,
        "before": [
          "#include <cstdint>",
          "#include <exception>",
          "#include <new>",
          "#include <iterator>",
          "#include <limits>",
          "#include <span>"
        ],
        "after": [
          "#include <cstdint>",
          "#include <exception>",
          "#include <new>",
          "#include <mutex>",
          "#include <stdexcept>",
          "#include <iterator>",
          "#include <limits>",
          "#include <span>"
        ]
      },
      {
        "old_line": 2667,
        "new_line": 2669,
        "before": [
          "    if (gpu_unswizzle_enabled &&",
          "#ifdef PS5_NATIVE",
          "        swizzle_chunk_size != 0 && swizzle_slices_per_batch != 0 &&",
          "#endif",
          "        IsPixelFormatBCn(image.info.format) &&",
          "        image.info.type == ImageType::e3D &&"
        ],
        "after": [
          "    if (gpu_unswizzle_enabled &&",
          "#ifdef PS5_NATIVE",
          "        swizzle_chunk_size != 0 && swizzle_slices_per_batch != 0 &&",
          "        False(image.flags & ImageFlagBits::Converted) &&",
          "        [&] {",
          "            if constexpr (requires { runtime.CanAccelerateBcn3D(); }) {",
          "                return runtime.CanAccelerateBcn3D();",
          "            }",
          "            return false;",
          "        }() &&",
          "#endif",
          "        IsPixelFormatBCn(image.info.format) &&",
          "        image.info.type == ImageType::e3D &&"
        ]
      },
      {
        "old_line": 3063,
        "new_line": 3072,
        "before": [
          "    // A throwing allocation must not leave a permanently pending image.",
          "    unswizzle_queue.push_back({",
          "        .image_id = image_id,",
          "        .info = image.info",
          "    });",
          "#ifdef PS5_NATIVE",
          "    image.flags |= ImageFlagBits::IsDecoding;"
        ],
        "after": [
          "    // A throwing allocation must not leave a permanently pending image.",
          "    unswizzle_queue.push_back({",
          "        .image_id = image_id,",
          "        .info = image.info,",
          "#ifdef PS5_NATIVE",
          "        .address_space = gpu_memory->GetID(),",
          "        .native_tiling = gpu_memory->UsesNativeTiling(),",
          "#endif",
          "    });",
          "#ifdef PS5_NATIVE",
          "    image.flags |= ImageFlagBits::IsDecoding;"
        ]
      },
      {
        "old_line": 3286,
        "new_line": 3299,
        "before": [
          "",
          "    if (!task.initialized) {",
          "        task.total_size = MapSizeBytes(image);",
          "#ifndef PS5_NATIVE",
          "        task.staging_buffer = runtime.UploadStagingBuffer(task.total_size, true);",
          "#endif",
          ""
        ],
        "after": [
          "",
          "    if (!task.initialized) {",
          "        task.total_size = MapSizeBytes(image);",
          "#ifdef PS5_NATIVE",
          "        // The compute input is the full block-linear guest allocation, not",
          "        // the linear BCn output size. Padding and depth groups are real bytes.",
          "        task.total_size = image.guest_size_bytes;",
          "#else",
          "        task.staging_buffer = runtime.UploadStagingBuffer(task.total_size, true);",
          "#endif",
          ""
        ]
      },
      {
        "old_line": 3310,
        "new_line": 3327,
        "before": [
          "        // The current staging allocation must hold complete 3D slices.",
          "        // Reject zero, overflow and misaligned guest sizes before ANY read or",
          "        // accelerated upload; an incomplete final slice can overrun staging.",
          "        const bool invalid_slices =",
          "            task.bytes_per_slice == 0 || task.bytes_per_slice > task.total_size ||",
          "            task.total_size % task.bytes_per_slice != 0 ||",
          "            // This accelerated path admits one layer/level of 3D BCn;",
          "            // extra slices are as invalid as missing ones. Otherwise",
          "            // depth - z_start can underflow in the last upload batch.",
          "            task.total_size / task.bytes_per_slice != static_cast<size_t>(info.size.depth);",
          "        if (invalid_slices) {",
          "            // No GPU staging exists yet; reject invalid geometry without",
          "            // reserving a potentially huge upload buffer."
        ],
        "after": [
          "        // The current staging allocation must hold complete 3D slices.",
          "        // Reject zero, overflow and misaligned guest sizes before ANY read or",
          "        // accelerated upload; an incomplete final slice can overrun staging.",
          "        const size_t linear_size = image.unswizzled_size_bytes;",
          "        const bool invalid_slices =",
          "            task.bytes_per_slice == 0 || task.bytes_per_slice > linear_size ||",
          "            task.total_size < linear_size ||",
          "            linear_size % task.bytes_per_slice != 0 ||",
          "            // This accelerated path admits one layer/level of 3D BCn;",
          "            // extra slices are as invalid as missing ones. Otherwise",
          "            // depth - z_start can underflow in the last upload batch.",
          "            linear_size / task.bytes_per_slice != static_cast<size_t>(info.size.depth);",
          "        if (invalid_slices) {",
          "            // No GPU staging exists yet; reject invalid geometry without",
          "            // reserving a potentially huge upload buffer."
        ]
      },
      {
        "old_line": 3390,
        "new_line": 3409,
        "before": [
          "",
          "#ifdef PS5_NATIVE",
          "        try {",
          "#endif",
          "        gpu_memory->ReadBlock(image.gpu_addr + task.current_offset,",
          "                              task.staging_buffer.mapped_span.data() + task.current_offset,"
        ],
        "after": [
          "",
          "#ifdef PS5_NATIVE",
          "        try {",
          "            // Channel binding and erasure use config_mutex, independently of",
          "            // texture_cache.mutex. Never stage bytes from a different owner.",
          "            std::scoped_lock channel_lock{config_mutex};",
          "            if (!gpu_memory || gpu_memory->GetID() != task.address_space ||",
          "                gpu_memory->UsesNativeTiling() != task.native_tiling) {",
          "                throw std::runtime_error(\"BCn staging address space changed\");",
          "            }",
          "#endif",
          "        gpu_memory->ReadBlock(image.gpu_addr + task.current_offset,",
          "                              task.staging_buffer.mapped_span.data() + task.current_offset,"
        ]
      },
      {
        "old_line": 3413,
        "new_line": 3439,
        "before": [
          "    }",
          "",
          "    const bool is_final_batch = task.current_offset >= task.total_size;",
          "    const size_t bytes_ready = task.current_offset - task.last_submitted_offset;",
          "    const u32 complete_slices = static_cast<u32>(bytes_ready / task.bytes_per_slice);",
          "",
          "    if (complete_slices >= swizzle_slices_per_batch || (is_final_batch && complete_slices > 0)) {",
          "        const u32 z_start = static_cast<u32>(task.last_submitted_offset / task.bytes_per_slice);"
        ],
        "after": [
          "    }",
          "",
          "    const bool is_final_batch = task.current_offset >= task.total_size;",
          "#ifdef PS5_NATIVE",
          "    // A linear slice is not a contiguous swizzled input slice. Finish all",
          "    // bounded guest reads before any dispatch, then batch the linear output.",
          "    const u32 complete_slices = is_final_batch",
          "        ? image.info.size.depth - static_cast<u32>(task.last_submitted_offset / task.bytes_per_slice)",
          "        : 0U;",
          "#else",
          "    const size_t bytes_ready = task.current_offset - task.last_submitted_offset;",
          "    const u32 complete_slices = static_cast<u32>(bytes_ready / task.bytes_per_slice);",
          "#endif",
          "",
          "    if (complete_slices >= swizzle_slices_per_batch || (is_final_batch && complete_slices > 0)) {",
          "        const u32 z_start = static_cast<u32>(task.last_submitted_offset / task.bytes_per_slice);"
        ]
      },
      {
        "old_line": 3426,
        "new_line": 3460,
        "before": [
          "            try {",
          "#endif",
          "            const auto uploads = FullUploadSwizzles(task.info);",
          "            runtime.AccelerateImageUpload(image, task.staging_buffer, FixSmallVectorADL(uploads), z_start, z_count);",
          "#ifdef PS5_NATIVE",
          "            } catch (...) {",
          "                // Upload setup/recording may reject a batch. Submitted GPU"
        ],
        "after": [
          "            try {",
          "#endif",
          "            const auto uploads = FullUploadSwizzles(task.info);",
          "#ifdef PS5_NATIVE",
          "            if constexpr (std::is_same_v<Runtime, Vulkan::TextureCacheRuntime>) {",
          "                runtime.AccelerateImageUpload(image, task.staging_buffer, FixSmallVectorADL(uploads),",
          "                                              z_start, z_count, task.native_tiling);",
          "            } else",
          "#endif",
          "            {",
          "                runtime.AccelerateImageUpload(image, task.staging_buffer, FixSmallVectorADL(uploads), z_start, z_count);",
          "            }",
          "#ifdef PS5_NATIVE",
          "            } catch (...) {",
          "                // Upload setup/recording may reject a batch. Submitted GPU"
        ]
      }
    ]
  },
  "texture_cache_base.h": {
    "before_blob": "5a8c8e59b4a2f1163afb55f21080e8ac2a8f30eb",
    "after_blob": "e2c530867f27f207ae3c916c2faa3d4a9ccd4d0a",
    "hunks": [
      {
        "old_line": 149,
        "new_line": 149,
        "before": [
          "    struct PendingUnswizzle {",
          "        ImageId image_id;",
          "        VideoCommon::ImageInfo info;",
          "        size_t current_offset = 0;",
          "        size_t total_size = 0;",
          "        AsyncBuffer staging_buffer;"
        ],
        "after": [
          "    struct PendingUnswizzle {",
          "        ImageId image_id;",
          "        VideoCommon::ImageInfo info;",
          "#ifdef PS5_NATIVE",
          "        size_t address_space{};",
          "        bool native_tiling{};",
          "#endif",
          "        size_t current_offset = 0;",
          "        size_t total_size = 0;",
          "        AsyncBuffer staging_buffer;"
        ]
      }
    ]
  },
  "vulkan_rasterizer.cpp": {
    "before_blob": "cbe36bc408dce12a5a860f3ad619a804818f108f",
    "after_blob": "d352e7eca8d84d503d6c8ab0123acefaac89354b",
    "hunks": [
      {
        "old_line": 3164,
        "new_line": 3164,
        "before": [
          "            ::Eden::Performance::CachePhase::FrameTextureHeld, frame_sample};",
          "#endif",
          "#ifdef PS5_NATIVE",
          "        texture_cache.TickFrame(frame_memory_usage);",
          "#else",
          "        texture_cache.TickFrame();"
        ],
        "after": [
          "            ::Eden::Performance::CachePhase::FrameTextureHeld, frame_sample};",
          "#endif",
          "#ifdef PS5_NATIVE",
          "        // Deferred BCn guest reads can flush GPU-owned texture pages. The",
          "        // frame already owns texture_cache.mutex; retain the readback without",
          "        // attempting to acquire that non-recursive mutex again.",
          "        NativeTextureReadLockScope frame_texture_read_scope{this};",
          "        texture_cache.TickFrame(frame_memory_usage);",
          "#else",
          "        texture_cache.TickFrame();"
        ]
      }
    ]
  }
}

def restore_bcn_guest_staging(name, source):
    record = _BCN_GUEST_STAGING_20261206.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    lines = source.split("\n")
    for hunk in reversed(record["hunks"]):
        start = hunk["new_line"]
        end = start + len(hunk["after"])
        assert lines[start:end] == hunk["after"], ("BCn source inverse drift", name)
        lines[start:end] = hunk["before"]
    predecessor = "\n".join(lines)
    assert blob(predecessor.encode()) == record["before_blob"], ("BCn predecessor drift", name)
    for hunk in reversed(record["hunks"]):
        start = hunk["old_line"]
        end = start + len(hunk["before"])
        assert lines[start:end] == hunk["before"], ("BCn forward drift", name)
        lines[start:end] = hunk["after"]
    assert "\n".join(lines) == source
    return predecessor


# Exact production ASTC partial-cache successor; only historical receipts use this.
_ASTC_PARTIAL_20261207 = {
  "ns2_astc_texture_cache_bridge.inc": {
    "before_blob": "031564b5813d535207f7f1c843c9ddecb4744e5e",
    "after_blob": "97be692a30792308b600c29383314d4038d03235",
    "edits": [
      [
        "// N60 research-only generic ASTC layer refresh methods. Included exactly once",
        "// N60 production generic ASTC layer refresh methods. Included exactly once"
      ],
      [
        "            ImageFlagBits::GpuModified | ImageFlagBits::Converted |",
        "            ImageFlagBits::GpuModified | ImageFlagBits::BadOverlap |"
      ],
      [
        "        return True(image.flags & ImageFlagBits::AcceleratedUpload) &&\n            IsPixelFormatASTC(image.info.format) && False(image.flags & unsafe) &&\n            image.info.type == ImageType::e2D &&",
        "        // GPU ASTC decode deliberately sets Converted: it describes the host\n        // format, not a CPU conversion. AcceleratedUpload selects the decoder.\n        return True(image.flags & ImageFlagBits::AcceleratedUpload) &&\n            True(image.flags & ImageFlagBits::Tracked) &&\n            IsPixelFormatASTC(image.info.format) && False(image.flags & unsafe) &&\n            !image.HasScaled() && image.aliased_images.empty() && image.overlapping_images.empty() &&\n            image.info.type == ImageType::e2D && image.info.size.depth == 1 &&\n            image.info.num_samples == 1 &&"
      ],
      [
        "            image.guest_size_bytes >= (u64{64} << 20) && image.cpu_addr != 0;",
        "            image.guest_size_bytes >= (u64{64} << 20) && image.cpu_addr != 0 &&\n            image.guest_size_bytes == u64{image.info.layer_stride} * image.info.resources.layers &&\n            image.cpu_addr_end >= image.cpu_addr &&\n            image.cpu_addr_end - image.cpu_addr == image.guest_size_bytes;"
      ],
      [
        "        std::optional<decltype(runtime.UploadStagingBuffer(size_t{}))> staging;\n        const auto result = Eden::NS2::Eglantine::UploadAstcDirtyLayerBatches(\n            *image.ns2_astc_dirty, image.gpu_addr,",
        "        // A guest-memory read may reenter cache invalidation. Do not retain a\n        // reference into the image's optional while callbacks execute. Writes\n        // during the transaction now take the whole-image dirty fallback.\n        auto planner = std::move(image.ns2_astc_dirty);\n        image.ns2_astc_dirty.reset();\n        const auto revision = image.modification_tick;\n        const auto still_current = [&] {\n            return Ns2AstcEligible(image) && False(image.flags & ImageFlagBits::CpuModified) &&\n                   image.modification_tick == revision;\n        };\n        std::optional<decltype(runtime.UploadStagingBuffer(size_t{}))> staging;\n        const auto result = Eden::NS2::Eglantine::UploadAstcDirtyLayerBatches(\n            *planner, image.gpu_addr,"
      ],
      [
        "                gpu_memory->ReadBlock(guest, staging->mapped_span.data() + offset, count,\n                                      VideoCommon::CacheType::NoTextureCache);\n                return true;",
        "                gpu_memory->ReadBlock(guest, staging->mapped_span.data() + offset, count,\n                                      VideoCommon::CacheType::NoTextureCache);\n                return still_current();"
      ],
      [
        "            [&](u32, std::span<const u32> layers) {\n                if (!staging)",
        "            [&](u32, std::span<const u32> layers) {\n                if (!staging || !still_current())"
      ],
      [
        "                staging.reset();\n                return true;",
        "                staging.reset();\n                return still_current();"
      ],
      [
        "        return result.status == Eden::NS2::Eglantine::AstcTransferStatus::Completed ||\n               result.status == Eden::NS2::Eglantine::AstcTransferStatus::NoChanges;",
        "        if (!still_current() ||\n            (result.status != Eden::NS2::Eglantine::AstcTransferStatus::Completed &&\n             result.status != Eden::NS2::Eglantine::AstcTransferStatus::NoChanges)) {\n            return false;\n        }\n        image.ns2_astc_dirty = std::move(planner);\n        return true;"
      ]
    ]
  },
  "texture_cache.h": {
    "before_blob": "df24abf56c0a6e0da47bf96fba42f8773da8834f",
    "after_blob": "fc7eeb979aafb4a7ca2013a6a1312a7b15f37a73",
    "edits": [
      [
        "            if (image.ns2_astc_dirty->MarkWrite(cpu_addr, size)) {",
        "            if (Ns2AstcEligible(image) && image.ns2_astc_dirty->MarkWrite(cpu_addr, size)) {"
      ],
      [
        "            if (image.ns2_astc_dirty->MarkWrite(*dest, size)) {",
        "            if (Ns2AstcEligible(image) && image.ns2_astc_dirty->MarkWrite(*dest, size)) {"
      ],
      [
        "    if (Ns2AstcEligible(image)) {\n        image.ns2_astc_dirty.emplace(\n            image.cpu_addr, image.guest_size_bytes, image.info.layer_stride,\n            static_cast<u32>(image.info.resources.layers), 0, u64{64} << 20);\n        if (!image.ns2_astc_dirty->ResetAfterFullUpload())\n            image.ns2_astc_dirty.reset();\n    }",
        "    // A reentrant guest write during full staging leaves CpuModified set.\n    // Do not seed a clean layer history for that newer guest revision.\n    if (False(image.flags & ImageFlagBits::CpuModified) && Ns2AstcEligible(image)) {\n        try {\n            image.ns2_astc_dirty.emplace(\n                image.cpu_addr, image.guest_size_bytes, image.info.layer_stride,\n                static_cast<u32>(image.info.resources.layers), 0, u64{64} << 20);\n            if (!image.ns2_astc_dirty->ResetAfterFullUpload())\n                image.ns2_astc_dirty.reset();\n        } catch (const std::bad_alloc&) {\n            // Layer tracking is optional metadata; pixels already uploaded.\n            image.ns2_astc_dirty.reset();\n        }\n    }"
      ],
      [
        "        aliased.overlapping_images.push_back(new_image_id);\n        new_image.overlapping_images.push_back(aliased_id);",
        "        aliased.overlapping_images.push_back(new_image_id);\n        new_image.overlapping_images.push_back(aliased_id);\n#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE\n        aliased.ns2_astc_dirty.reset();\n        new_image.ns2_astc_dirty.reset();\n#endif"
      ],
      [
        "void TextureCache<P>::UntrackImage(ImageBase& image, ImageId image_id) {\n    ASSERT(True(image.flags & ImageFlagBits::Tracked));",
        "void TextureCache<P>::UntrackImage(ImageBase& image, ImageId image_id) {\n#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE\n    // Without page tracking, later guest writes cannot prove dirty layers.\n    image.ns2_astc_dirty.reset();\n#endif\n    ASSERT(True(image.flags & ImageFlagBits::Tracked));"
      ],
      [
        "void TextureCache<P>::MarkModification(ImageBase& image) noexcept {\n    image.flags |= ImageFlagBits::GpuModified;",
        "void TextureCache<P>::MarkModification(ImageBase& image) noexcept {\n#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE\n    // GPU-owned pixels invalidate the guest-only layer history.\n    image.ns2_astc_dirty.reset();\n#endif\n    image.flags |= ImageFlagBits::GpuModified;"
      ],
      [
        "    if (invalidate) {\n        image.flags &= ~(ImageFlagBits::CpuModified | ImageFlagBits::GpuModified);",
        "    if (invalidate) {\n#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE\n        image.ns2_astc_dirty.reset();\n#endif\n        image.flags &= ~(ImageFlagBits::CpuModified | ImageFlagBits::GpuModified);"
      ]
    ]
  },
  "image_base.cpp": {
    "before_blob": "9b0f33220d5bcf6eba31f4864e037308d1e7a12e",
    "after_blob": "41f7e219a8c2ab4f61acae4361952eff1867b815",
    "edits": [
      [
        "    lhs.aliased_images.push_back(std::move(lhs_alias));\n    rhs.aliased_images.push_back(std::move(rhs_alias));",
        "    lhs.aliased_images.push_back(std::move(lhs_alias));\n    rhs.aliased_images.push_back(std::move(rhs_alias));\n#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE\n    lhs.ns2_astc_dirty.reset();\n    rhs.ns2_astc_dirty.reset();\n#endif"
      ]
    ]
  },
  "ns2_astc_assemble_layers.inc": {
    "before_blob": "e6b708edf6d6fdbf46ca4d30a544350e6504cbe3",
    "after_blob": "4e426a33188057c384eed1e2257c103e358e8396",
    "edits": [
      [
        "// Maintained experimental N57 per-layer ASTC GPU decode owner.",
        "// Maintained production N57 per-layer ASTC GPU decode owner."
      ],
      [
        "    if (!image.IsInitializedForLayerUpload() ||",
        "    if (!map.buffer || !image.IsInitializedForLayerUpload() || image.IsRescaled() ||"
      ],
      [
        "    const std::array<u32, 2> block_dims{",
        "    // The compact staging input contains only selected layers. Validate every\n    // descriptor offset/range and dispatch before recording any GPU work.\n    const auto limits = device.GetMaxComputeWorkGroupCount();\n    const u64 payload = stride * layers.size();\n    for (const auto& swizzle : swizzles) {\n        if (!limits[2] || !Astc::PlanLayers(map.offset, payload, map.mapped_span.size_bytes(),\n                stride, swizzle.buffer_offset, static_cast<u32>(layers.size()),\n                device.GetMaxStorageBufferRange(), device.GetStorageBufferAlignment(), 1) ||\n            !swizzle.num_tiles.width || !swizzle.num_tiles.height ||\n            (u64{swizzle.num_tiles.width} + 7) / 8 > limits[0] ||\n            (u64{swizzle.num_tiles.height} + 7) / 8 > limits[1]) {\n            throw std::runtime_error(\"NS2 ASTC partial upload exceeds Vulkan dispatch limits\");\n        }\n    }\n    const std::array<u32, 2> block_dims{"
      ]
    ]
  }
}

def restore_astc_partial_20261207(name, source):
    source = restore_astc_bounded_upload_20261207(name, source)
    record = _ASTC_PARTIAL_20261207.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    previous = source
    for before, after in reversed(record["edits"]):
        assert previous.count(after) == 1, ("ASTC partial inverse drift", name)
        previous = previous.replace(after, before, 1)
    assert blob(previous.encode()) == record["before_blob"], ("ASTC partial predecessor", name)
    forward = previous
    for before, after in record["edits"]:
        assert forward.count(before) == 1, ("ASTC partial forward drift", name)
        forward = forward.replace(before, after, 1)
    assert forward == source
    return previous


# Exact source receipt for bounded ASTC staging; validate both directions.
ASTC_BOUNDED_UPLOAD_20261207 = {
  "astc_layer_batches.h": {
    "before_blob": "0e9aba78b88937c7250430bfe53608b8fe250a05",
    "after_blob": "89d0ae39f50ff44f63caebe104ec503780f0ee20",
    "hunks": [
      {
        "old_index": 7,
        "new_index": 7,
        "before": [
          "#include <optional>",
          "",
          "namespace Vulkan::Astc {",
          "struct LayerBatchPlan {",
          "    std::uint64_t offset;",
          "    std::uint64_t layer_bytes;"
        ],
        "after": [
          "#include <optional>",
          "",
          "namespace Vulkan::Astc {",
          "struct UploadLayerRange {",
          "    std::uint32_t first;",
          "    std::uint32_t count;",
          "    std::uint64_t bytes;",
          "};",
          "",
          "// A zero count is the legacy whole-image call. Explicit ranges are only",
          "// representable for complete, equally sized guest array layers.",
          "[[nodiscard]] constexpr std::optional<UploadLayerRange> PlanUploadRange(",
          "    std::uint32_t total, std::uint64_t stride, std::uint64_t guest_bytes,",
          "    std::uint32_t first, std::uint32_t count) {",
          "    if (!total || !guest_bytes || first >= total || (!count && first)) {",
          "        return std::nullopt;",
          "    }",
          "    if (!count) count = total;",
          "    if (count > total - first) return std::nullopt;",
          "    if (first == 0 && count == total) return UploadLayerRange{first, count, guest_bytes};",
          "    if (!stride || stride != guest_bytes / total || guest_bytes % total) {",
          "        return std::nullopt;",
          "    }",
          "    return UploadLayerRange{first, count, stride * count};",
          "}",
          "",
          "struct LayerBatchPlan {",
          "    std::uint64_t offset;",
          "    std::uint64_t layer_bytes;"
        ]
      }
    ]
  },
  "vk_compute_pass.cpp": {
    "before_blob": "7240742fbc92639f94da579463104d158aefffcd",
    "after_blob": "0bdd8d8e475989e7d90b0f7fe5b0c1db185c6c2b",
    "hunks": [
      {
        "old_index": 530,
        "new_index": 530,
        "before": [
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                               bool native_tiling) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ],
        "after": [
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                               bool native_tiling, u32 first_layer, u32 layer_count) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ]
      },
      {
        "old_index": 545,
        "new_index": 545,
        "before": [
          "        swizzles.size() > 16) {",
          "        throw std::runtime_error(\"Invalid ASTC upload shape\");",
          "    }",
          "    std::array<Astc::LayerBatchPlan, 16> plans{};",
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto plan = Astc::PlanLayers(map.offset, image.guest_size_bytes,",
          "            map.mapped_span.size_bytes(), image.info.layer_stride, swizzle.buffer_offset,",
          "            static_cast<u32>(image.info.resources.layers), device.GetMaxStorageBufferRange(),",
          "            device.GetStorageBufferAlignment(), limits[2]);",
          "        const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);"
        ],
        "after": [
          "        swizzles.size() > 16) {",
          "        throw std::runtime_error(\"Invalid ASTC upload shape\");",
          "    }",
          "    const auto range = Astc::PlanUploadRange(static_cast<u32>(image.info.resources.layers),",
          "        image.info.layer_stride, image.guest_size_bytes, first_layer, layer_count);",
          "    if (!range || (range->count != static_cast<u32>(image.info.resources.layers) &&",
          "                   (image.info.type != VideoCommon::ImageType::e2D || image.IsRescaled()))) {",
          "        throw std::runtime_error(\"Invalid ASTC upload layer range\");",
          "    }",
          "    std::array<Astc::LayerBatchPlan, 16> plans{};",
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto plan = Astc::PlanLayers(map.offset, range->bytes,",
          "            map.mapped_span.size_bytes(), image.info.layer_stride, swizzle.buffer_offset,",
          "            range->count, device.GetMaxStorageBufferRange(),",
          "            device.GetStorageBufferAlignment(), limits[2]);",
          "        const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);"
        ]
      },
      {
        "old_index": 612,
        "new_index": 618,
        "before": [
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        for (u32 base = 0; base < plan.layers;) {",
          "            const u32 num_dispatches_z = plan.Count(base);",
          "            const VkImageView view = image.StorageImageRangeView(swizzle.level, base,",
          "                                                                 num_dispatches_z);",
          "            compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "            compute_pass_descriptor_queue.AddBuffer(map.buffer, plan.Offset(base), plan.Range(base));"
        ],
        "after": [
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        for (u32 base = 0; base < plan.layers;) {",
          "            const u32 num_dispatches_z = plan.Count(base);",
          "            const VkImageView view = image.StorageImageRangeView(swizzle.level, range->first + base,",
          "                                                                 num_dispatches_z);",
          "            compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "            compute_pass_descriptor_queue.AddBuffer(map.buffer, plan.Offset(base), plan.Range(base));"
        ]
      }
    ]
  },
  "vk_compute_pass.h": {
    "before_blob": "40979dc33e66a0f39f9f279c7db50edf01c32d7c",
    "after_blob": "492de0d470f9457990e5f477f833e83b06d32313",
    "hunks": [
      {
        "old_index": 127,
        "new_index": 127,
        "before": [
          "    ~ASTCDecoderPass();",
          "",
          "    void Assemble(Image& image, const StagingBufferRef& map,",
          "                  std::span<const VideoCommon::SwizzleParameters> swizzles, bool native_tiling);",
          "#ifdef EDEN_NS2_ASTC_LAYER_DECODE",
          "    void AssembleLayers(Image& image, const StagingBufferRef& map,",
          "                        std::span<const VideoCommon::SwizzleParameters> swizzles,"
        ],
        "after": [
          "    ~ASTCDecoderPass();",
          "",
          "    void Assemble(Image& image, const StagingBufferRef& map,",
          "                  std::span<const VideoCommon::SwizzleParameters> swizzles, bool native_tiling,",
          "                  u32 first_layer = 0, u32 layer_count = 0);",
          "#ifdef EDEN_NS2_ASTC_LAYER_DECODE",
          "    void AssembleLayers(Image& image, const StagingBufferRef& map,",
          "                        std::span<const VideoCommon::SwizzleParameters> swizzles,"
        ]
      }
    ]
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "fbf4cd52ff9bc9a0e8e23f6b8bfaeec0daf5fa9a",
    "after_blob": "69d96862aef19764802742d67b46a2dcab8c155b",
    "hunks": [
      {
        "old_index": 536,
        "new_index": 536,
        "before": [
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                               bool native_tiling) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ],
        "after": [
          "",
          "void ASTCDecoderPass::Assemble(Image& image, const StagingBufferRef& map,",
          "                               std::span<const VideoCommon::SwizzleParameters> swizzles,",
          "                               bool native_tiling, u32 first_layer, u32 layer_count) {",
          "    using namespace VideoCommon::Accelerated;",
          "    const std::array<u32, 2> block_dims{",
          "        VideoCore::Surface::DefaultBlockWidth(image.info.format),"
        ]
      },
      {
        "old_index": 551,
        "new_index": 551,
        "before": [
          "        swizzles.size() > 16) {",
          "        throw std::runtime_error(\"Invalid ASTC upload shape\");",
          "    }",
          "    std::array<Astc::LayerBatchPlan, 16> plans{};",
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto plan = Astc::PlanLayers(map.offset, image.guest_size_bytes,",
          "            map.mapped_span.size_bytes(), image.info.layer_stride, swizzle.buffer_offset,",
          "            static_cast<u32>(image.info.resources.layers), device.GetMaxStorageBufferRange(),",
          "            device.GetStorageBufferAlignment(), limits[2]);",
          "        const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);"
        ],
        "after": [
          "        swizzles.size() > 16) {",
          "        throw std::runtime_error(\"Invalid ASTC upload shape\");",
          "    }",
          "    const auto range = Astc::PlanUploadRange(static_cast<u32>(image.info.resources.layers),",
          "        image.info.layer_stride, image.guest_size_bytes, first_layer, layer_count);",
          "    if (!range || (range->count != static_cast<u32>(image.info.resources.layers) &&",
          "                   (image.info.type != VideoCommon::ImageType::e2D || image.IsRescaled()))) {",
          "        throw std::runtime_error(\"Invalid ASTC upload layer range\");",
          "    }",
          "    std::array<Astc::LayerBatchPlan, 16> plans{};",
          "    for (size_t i = 0; i < swizzles.size(); ++i) {",
          "        const auto& swizzle = swizzles[i];",
          "        const auto plan = Astc::PlanLayers(map.offset, range->bytes,",
          "            map.mapped_span.size_bytes(), image.info.layer_stride, swizzle.buffer_offset,",
          "            range->count, device.GetMaxStorageBufferRange(),",
          "            device.GetStorageBufferAlignment(), limits[2]);",
          "        const u32 dx = Common::DivCeil(swizzle.num_tiles.width, 8U);",
          "        const u32 dy = Common::DivCeil(swizzle.num_tiles.height, 8U);"
        ]
      },
      {
        "old_index": 618,
        "new_index": 624,
        "before": [
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        for (u32 base = 0; base < plan.layers;) {",
          "            const u32 num_dispatches_z = plan.Count(base);",
          "            const VkImageView view = image.StorageImageRangeView(swizzle.level, base,",
          "                                                                 num_dispatches_z);",
          "            compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "            compute_pass_descriptor_queue.AddBuffer(map.buffer, plan.Offset(base), plan.Range(base));"
        ],
        "after": [
          "        ASSERT(params.bytes_per_block_log2 == 4);",
          "        for (u32 base = 0; base < plan.layers;) {",
          "            const u32 num_dispatches_z = plan.Count(base);",
          "            const VkImageView view = image.StorageImageRangeView(swizzle.level, range->first + base,",
          "                                                                 num_dispatches_z);",
          "            compute_pass_descriptor_queue.Acquire(scheduler, 2);",
          "            compute_pass_descriptor_queue.AddBuffer(map.buffer, plan.Offset(base), plan.Range(base));"
        ]
      }
    ]
  },
  "vk_texture_cache.cpp": {
    "before_blob": "f91ecc2667de3dbd50d91709f7043ea85847b020",
    "after_blob": "7cc0306619f1f3c423ae31eb6112e835c4e4040e",
    "hunks": [
      {
        "old_index": 3210,
        "new_index": 3210,
        "before": [
          "    u32 z_start, u32 z_count, bool native_tiling) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles, native_tiling);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ],
        "after": [
          "    u32 z_start, u32 z_count, bool native_tiling) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles, native_tiling, z_start, z_count);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ]
      }
    ]
  },
  "vk_texture_cache_cost.cpp": {
    "before_blob": "96ed9f8fa377123c82877b9864f137ca73c7b0df",
    "after_blob": "6957118270eafbb2472d3e5b6de2b887e79eb692",
    "hunks": [
      {
        "old_index": 4013,
        "new_index": 4013,
        "before": [
          "    u32 z_start, u32 z_count, bool native_tiling) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles, native_tiling);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ],
        "after": [
          "    u32 z_start, u32 z_count, bool native_tiling) {",
          "",
          "    if (IsPixelFormatASTC(image.info.format)) {",
          "        return astc_decoder_pass->Assemble(image, map, swizzles, native_tiling, z_start, z_count);",
          "    }",
          "",
          "    if (!Settings::values.gpu_unswizzle_enabled.GetValue() || !bl3d_unswizzle_pass) {"
        ]
      }
    ]
  },
  "texture_cache.h": {
    "before_blob": "fc7eeb979aafb4a7ca2013a6a1312a7b15f37a73",
    "after_blob": "e90596280a3e501608389f6e6d1fb2e86c5e8a52",
    "hunks": [
      {
        "old_index": 2679,
        "new_index": 2679,
        "before": [
          "        return;",
          "    }",
          "    try {",
          "        const size_t upload_size = MapSizeBytes(image);",
          "        auto staging = runtime.UploadStagingBuffer(upload_size);",
          "        if (!staging.buffer || staging.mapped_span.size_bytes() < upload_size) {",
          "            return; // Dirty state and tracking restored by the scope guard.",
          "        }",
          "        UploadImageContents(image, staging);",
          "        runtime.InsertUploadMemoryBarrier();",
          "    } catch (const std::bad_alloc&) {",
          "        // Transient memory pressure is retryable; never advertise stale pixels."
        ],
        "after": [
          "        return;",
          "    }",
          "    try {",
          "#ifdef EDEN_NS2_ASTC_CACHE_BRIDGE",
          "        bool bounded_astc_upload = false;",
          "        if constexpr (requires { &Runtime::AccelerateImageUploadLayers; }) {",
          "            // Large dense ASTC arrays already use the native grouped decoder.",
          "            // Bound the *allocation* as well as dispatches, without dropping mips.",
          "            constexpr u64 batch_budget = u64{64} << 20;",
          "            if (Ns2AstcEligible(image) && image.guest_size_bytes > batch_budget &&",
          "                image.gpu_addr <= (std::numeric_limits<u64>::max)() - image.guest_size_bytes) {",
          "                const u32 layers = static_cast<u32>(image.info.resources.layers);",
          "                const u64 stride = image.info.layer_stride;",
          "                const u32 per_batch = static_cast<u32>(batch_budget / stride);",
          "                const auto swizzles = FullUploadSwizzles(image.info);",
          "                const auto revision = image.modification_tick;",
          "                const auto still_current = [&] {",
          "                    return Ns2AstcEligible(image) && False(image.flags & ImageFlagBits::CpuModified) &&",
          "                           image.modification_tick == revision;",
          "                };",
          "                for (u32 first = 0; first < layers;) {",
          "                    const u32 count = (std::min)(per_batch, layers - first);",
          "                    const size_t bytes = static_cast<size_t>(stride * count);",
          "                    auto staging = runtime.UploadStagingBuffer(bytes);",
          "                    if (!staging.buffer || staging.mapped_span.size_bytes() < bytes || !still_current()) {",
          "                        return;",
          "                    }",
          "                    gpu_memory->ReadBlock(image.gpu_addr + stride * first, staging.mapped_span.data(),",
          "                                          bytes, VideoCommon::CacheType::NoTextureCache);",
          "                    if (!still_current()) return;",
          "                    runtime.AccelerateImageUpload(image, staging, FixSmallVectorADL(swizzles), first,",
          "                                                  count, gpu_memory->UsesNativeTiling());",
          "                    // A submitted batch still owns its staging bytes. Retire it",
          "                    // before allocating the next one, including the final batch.",
          "                    runtime.Finish();",
          "                    if (!still_current()) return;",
          "                    first += count;",
          "                }",
          "                bounded_astc_upload = true;",
          "            }",
          "        }",
          "        if (!bounded_astc_upload)",
          "#endif",
          "        {",
          "        const size_t upload_size = MapSizeBytes(image);",
          "        auto staging = runtime.UploadStagingBuffer(upload_size);",
          "        if (!staging.buffer || staging.mapped_span.size_bytes() < upload_size) {",
          "            return; // Dirty state and tracking restored by the scope guard.",
          "        }",
          "        UploadImageContents(image, staging);",
          "        }",
          "        runtime.InsertUploadMemoryBarrier();",
          "    } catch (const std::bad_alloc&) {",
          "        // Transient memory pressure is retryable; never advertise stale pixels."
        ]
      }
    ]
  }
}

def restore_astc_bounded_upload_20261207(name, source):
    source = restore_astc_range_completion_20261207(name, source)
    record = ASTC_BOUNDED_UPLOAD_20261207.get(name)
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    lines = source.split("\n")
    for h in reversed(record["hunks"]):
        i = h["new_index"]
        assert lines[i:i+len(h["after"])] == h["after"], name
        lines[i:i+len(h["after"])] = h["before"]
    restored = "\n".join(lines)
    assert blob(restored.encode()) == record["before_blob"], name
    for h in reversed(record["hunks"]):
        i = h["old_index"]
        assert lines[i:i+len(h["before"])] == h["before"], name
        lines[i:i+len(h["before"])] = h["after"]
    assert "\n".join(lines) == source, name
    return restored


# Exact bounded ASTC completion owner successor, checked in both directions.
ASTC_RANGE_COMPLETION_20261207 = {
  "vk_compute_pass.cpp": {
    "before_blob": "0bdd8d8e475989e7d90b0f7fe5b0c1db185c6c2b",
    "after_blob": "7c8db6c9da8d41d60a4a73f20dc8f7ae82ecfa52",
    "before": "    if (was_rescaled) {\n        image.ScaleUp();\n    }\n    scheduler.Finish();\n}",
    "after": "    if (was_rescaled) {\n        image.ScaleUp();\n    }\n    // Explicit layer batches are retired by the staging owner before reuse.\n    if (layer_count == 0) {\n        scheduler.Finish();\n    }\n}"
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "69d96862aef19764802742d67b46a2dcab8c155b",
    "after_blob": "307ed9f174a726799e406f808f16ed0598147b04",
    "before": "    if (was_rescaled) {\n        image.ScaleUp();\n    }\n    { auto timer = Eden::Performance::VulkanTimer(12); scheduler.Flush(); }\n}",
    "after": "    if (was_rescaled) {\n        image.ScaleUp();\n    }\n    // Explicit layer batches are submitted and retired by the staging owner.\n    if (layer_count == 0) {\n        auto timer = Eden::Performance::VulkanTimer(12);\n        scheduler.Flush();\n    }\n}"
  },
  "vk_compute_pass.h": {
    "before_blob": "492de0d470f9457990e5f477f833e83b06d32313",
    "after_blob": "890c23c0056b2b2df4a8b0097d272e6128605a71",
    "before": "    void Assemble(Image& image, const StagingBufferRef& map,\n                  std::span<const VideoCommon::SwizzleParameters> swizzles, bool native_tiling,\n                  u32 first_layer = 0, u32 layer_count = 0);",
    "after": "    // Explicit layer ranges record commands only; the staging owner must Finish\n    // before releasing or reusing their input. A zero count retains legacy submission.\n    void Assemble(Image& image, const StagingBufferRef& map,\n                  std::span<const VideoCommon::SwizzleParameters> swizzles, bool native_tiling,\n                  u32 first_layer = 0, u32 layer_count = 0);"
  }
}

# Exact shared ASTC mip-chain admission successor, historical witnesses only.
_ASTC_MIP_CHAIN_20261207 = {
  "astc_layer_batches.h": {
    "before_blob": "89d0ae39f50ff44f63caebe104ec503780f0ee20",
    "after_blob": "729bb3baffbe6ff792ccb91a89b7d427968bee59",
    "before": "#include <algorithm>\n#include <cstdint>\n#include <limits>\n#include <numeric>\n#include <optional>\n\nnamespace Vulkan::Astc {\nstruct UploadLayerRange {",
    "after": "#include <algorithm>\n#include <cstddef>\n#include <cstdint>\n#include <limits>\n#include <numeric>\n#include <optional>\n\nnamespace Vulkan::Astc {\n// A complete upload must start at mip zero and contain each mip exactly once.\n// Use the same admission contract for dense and compact staging.\ntemplate <typename Mips>\n[[nodiscard]] constexpr bool ValidMipSequence(const Mips& mips, std::uint32_t expected) {\n    if (!expected || expected > 16 || mips.size() != expected ||\n        mips.front().buffer_offset != 0) {\n        return false;\n    }\n    for (std::size_t i = 0; i < mips.size(); ++i) {\n        if (mips[i].level != static_cast<decltype(mips[i].level)>(i) ||\n            mips[i].buffer_offset % 16 != 0 ||\n            (i != 0 && mips[i].buffer_offset <= mips[i - 1].buffer_offset)) {\n            return false;\n        }\n    }\n    return true;\n}\n\nstruct UploadLayerRange {"
  },
  "ns2_astc_decode_preflight.h": {
    "before_blob": "11a02168085fd21ade7fa965fe36adf546cfedc6",
    "after_blob": "30ee1f1ed8090abde66950d2b33e773847224cd9",
    "before": "#include <vector>\nnamespace Eden::NS2::Eglantine {\nstruct AstcMipSlice {\n    std::uint64_t buffer_offset{};\n    std::uint32_t level{};\n};\n[[nodiscard]] inline bool PreflightAstcLayerDecode(\n    std::uint32_t image_layers, std::uint32_t host_levels,\n    std::uint64_t layer_stride, std::uint64_t staged_bytes,\n    std::span<const std::uint32_t> layers,\n    std::span<const AstcMipSlice> mips) {\n    // The pinned PS5 owner does not expose host_level_offset. Reject\n    // skipped-mip staging until a full trimmed-mip owner exists.\n    if (mips.empty() || mips.front().level != 0 || mips.front().buffer_offset != 0 ||\n        image_layers <= 1 || image_layers > 4096 || host_levels == 0 ||\n        host_levels > 16 || mips.size() != host_levels || layers.empty() ||\n        layer_stride == 0 || layer_stride > (std::numeric_limits<std::uint32_t>::max)() ||\n        layers.size() > image_layers || layer_stride > staged_bytes / layers.size())\n        return false;\n    for (std::size_t i = 0; i < layers.size(); ++i) {\n        if (layers[i] >= image_layers) return false;\n        for (std::size_t j = 0; j < i; ++j)\n            if (layers[i] == layers[j]) return false;\n    }\n    // A dirty layer is published as complete only after every guest mip\n    // has been decoded. FullUploadSwizzles supplies ordered level offsets;\n    // a missing, repeated, wrapped or unaligned offset must not be recorded.\n    for (std::size_t i = 0; i < mips.size(); ++i) {\n        const auto offset = mips[i].buffer_offset;\n        if (mips[i].level != i || offset >= layer_stride ||\n            offset % 16 != 0 || layer_stride - offset < 16 ||\n            (i != 0 && offset <= mips[i - 1].buffer_offset))\n            return false;",
    "after": "#include <vector>\n#include \"video_core/renderer_vulkan/astc_layer_batches.h\"\nnamespace Eden::NS2::Eglantine {\nstruct AstcMipSlice {\n    std::uint64_t buffer_offset{};\n    std::uint32_t level{};\n};\n[[nodiscard]] inline bool PreflightAstcLayerDecode(\n    std::uint32_t image_layers, std::uint32_t host_levels,\n    std::uint64_t layer_stride, std::uint64_t staged_bytes,\n    std::span<const std::uint32_t> layers,\n    std::span<const AstcMipSlice> mips) {\n    // The pinned PS5 owner does not expose host_level_offset. Reject\n    // skipped-mip staging until a full trimmed-mip owner exists.\n    if (!Vulkan::Astc::ValidMipSequence(mips, host_levels) ||\n        image_layers <= 1 || image_layers > 4096 || layers.empty() ||\n        layer_stride == 0 || layer_stride > (std::numeric_limits<std::uint32_t>::max)() ||\n        layers.size() > image_layers || layer_stride > staged_bytes / layers.size())\n        return false;\n    for (std::size_t i = 0; i < layers.size(); ++i) {\n        if (layers[i] >= image_layers) return false;\n        for (std::size_t j = 0; j < i; ++j)\n            if (layers[i] == layers[j]) return false;\n    }\n    // A dirty layer is published as complete only after every guest mip\n    // has been decoded. FullUploadSwizzles supplies ordered level offsets;\n    // a missing, repeated, wrapped or unaligned offset must not be recorded.\n    for (std::size_t i = 0; i < mips.size(); ++i) {\n        const auto offset = mips[i].buffer_offset;\n        if (offset >= layer_stride || layer_stride - offset < 16)\n            return false;"
  },
  "vk_texture_cache.cpp": {
    "before_blob": "7cc0306619f1f3c423ae31eb6112e835c4e4040e",
    "after_blob": "a3aa4f1a8828b6800b70011c1b67dbb1b0acb5bf",
    "before": "    const auto limits = device.GetMaxComputeWorkGroupCount();\n    for (const auto& swizzle : VideoCommon::FullUploadSwizzles(info)) {\n        if (!Astc::PlanLayers(0, payload, payload, info.layer_stride, swizzle.buffer_offset,",
    "after": "    const auto limits = device.GetMaxComputeWorkGroupCount();\n    const auto swizzles = VideoCommon::FullUploadSwizzles(info);\n    if (!Astc::ValidMipSequence(swizzles, static_cast<u32>(info.resources.levels))) {\n        return false;\n    }\n    for (const auto& swizzle : swizzles) {\n        if (!Astc::PlanLayers(0, payload, payload, info.layer_stride, swizzle.buffer_offset,"
  },
  "vk_texture_cache_cost.cpp": {
    "before_blob": "6957118270eafbb2472d3e5b6de2b887e79eb692",
    "after_blob": "ebd9f052dd5ec4bf59dd294c6305cff531045d19",
    "before": "    const auto limits = device.GetMaxComputeWorkGroupCount();\n    for (const auto& swizzle : VideoCommon::FullUploadSwizzles(info)) {\n        if (!Astc::PlanLayers(0, payload, payload, info.layer_stride, swizzle.buffer_offset,",
    "after": "    const auto limits = device.GetMaxComputeWorkGroupCount();\n    const auto swizzles = VideoCommon::FullUploadSwizzles(info);\n    if (!Astc::ValidMipSequence(swizzles, static_cast<u32>(info.resources.levels))) {\n        return false;\n    }\n    for (const auto& swizzle : swizzles) {\n        if (!Astc::PlanLayers(0, payload, payload, info.layer_stride, swizzle.buffer_offset,"
  },
  "vk_compute_pass.cpp": {
    "before_blob": "7c8db6c9da8d41d60a4a73f20dc8f7ae82ecfa52",
    "after_blob": "6a274706997aa17fb04ad987aad91abdc0e09fca",
    "before": "    if (!map.buffer || image.info.resources.layers <= 0 ||\n        image.info.resources.levels <= 0 || swizzles.empty() ||\n        swizzles.size() != static_cast<size_t>(image.info.resources.levels) ||\n        swizzles.size() > 16) {\n        throw std::runtime_error(\"Invalid ASTC upload shape\");",
    "after": "    if (!map.buffer || image.info.resources.layers <= 0 ||\n        image.info.resources.levels <= 0 ||\n        !Astc::ValidMipSequence(swizzles, static_cast<u32>(image.info.resources.levels))) {\n        throw std::runtime_error(\"Invalid ASTC upload shape\");"
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "307ed9f174a726799e406f808f16ed0598147b04",
    "after_blob": "598e1da57555501c050c50d381ecda4e36636aad",
    "before": "    if (!map.buffer || image.info.resources.layers <= 0 ||\n        image.info.resources.levels <= 0 || swizzles.empty() ||\n        swizzles.size() != static_cast<size_t>(image.info.resources.levels) ||\n        swizzles.size() > 16) {\n        throw std::runtime_error(\"Invalid ASTC upload shape\");",
    "after": "    if (!map.buffer || image.info.resources.layers <= 0 ||\n        image.info.resources.levels <= 0 ||\n        !Astc::ValidMipSequence(swizzles, static_cast<u32>(image.info.resources.levels))) {\n        throw std::runtime_error(\"Invalid ASTC upload shape\");"
  }
}

def restore_astc_mip_chain_20261207(name, source):
    source = restore_astc_allocation_bytes_20261207(name, source)
    record = _ASTC_MIP_CHAIN_20261207.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record['after_blob']:
        return source
    before, after = record['before'], record['after']
    assert source.count(after) == 1, name
    previous = source.replace(after, before, 1)
    assert blob(previous.encode()) == record['before_blob'], name
    assert previous.count(before) == 1 and previous.replace(before, after, 1) == source, name
    return previous


def restore_astc_range_completion_20261207(name, source):
    source = restore_astc_mip_chain_20261207(name, source)
    record = ASTC_RANGE_COMPLETION_20261207.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record['after_blob']:
        return source
    before, after = record['before'], record['after']
    assert source.count(after) == 1, name
    previous = source.replace(after, before, 1)
    assert blob(previous.encode()) == record['before_blob'], name
    assert previous.count(before) == 1 and previous.replace(before, after, 1) == source, name
    return previous


# Exact allocation-accounting successor, only for the historical source oracles.
_ASTC_ALLOCATION_BYTES_20261207 = {
  "vulkan_wrapper.h": {
    "before_blob": "05af4bc6940bc561659436e141aba8d2cc534814",
    "after_blob": "c09b306ba488cd025a65018c739b1b43d923f043",
    "edits": [
      [
        "    [[nodiscard]] VkImageUsageFlags UsageFlags() const noexcept {\n        return usage;\n    }",
        "    // Actual VMA-backed bytes, excluding shared block slack. Null/unbacked images return zero.\n    [[nodiscard]] VkDeviceSize AllocationSize() const noexcept;\n\n    [[nodiscard]] VkImageUsageFlags UsageFlags() const noexcept {\n        return usage;\n    }"
      ]
    ]
  },
  "vulkan_wrapper.cpp": {
    "before_blob": "90bf870381703ae080330494fe6fb7bb4f17be0d",
    "after_blob": "1f92c793c6c1433478c1d864a00df3224550ecb4",
    "edits": [
      [
        "void Image::Release() const noexcept {",
        "VkDeviceSize Image::AllocationSize() const noexcept {\n    if (!handle || !allocator || !allocation) {\n        return 0;\n    }\n    VmaAllocationInfo info{};\n    vmaGetAllocationInfo(allocator, allocation, &info);\n    return info.size;\n}\n\nvoid Image::Release() const noexcept {"
      ]
    ]
  },
  "vk_texture_cache.h": {
    "before_blob": "5af8bade7c12d5021569bfb3deb33867d9b24bae",
    "after_blob": "57ae50a7d0295d6d9f98f7f8f121e1e03418a03f",
    "edits": [
      [
        "    /// True once the initial layout transition has been accepted by the scheduler.",
        "    // The base and scaled images are accounted separately by TextureCache.\n    [[nodiscard]] u64 OriginalAllocationSize() const noexcept {\n        return original_image.AllocationSize();\n    }\n\n    /// True once the initial layout transition has been accepted by the scheduler."
      ]
    ]
  },
  "texture_cache.h": {
    "before_blob": "e90596280a3e501608389f6e6d1fb2e86c5e8a52",
    "after_blob": "8f59ea1ab81b264c5fa88798968bedea9a88916e",
    "edits": [
      [
        "using namespace Common::Literals;\n\ntemplate <class P>\nTextureCache<P>::TextureCache",
        "using namespace Common::Literals;\n\n// Use the actual dense Vulkan ASTC allocation rather than inferring it from\n// padded guest bytes and the current recompression setting. Keep the existing\n// estimate for other formats/backends and separately tracked scaled images.\ntemplate <typename Image>\n[[nodiscard]] u64 UnscaledImageMemoryBytes(const Image& image) {\n    if constexpr (requires { image.OriginalAllocationSize(); }) {\n        if (IsPixelFormatASTC(image.info.format) &&\n            True(image.flags & (ImageFlagBits::AcceleratedUpload | ImageFlagBits::Converted))) {\n            if (const u64 allocated = image.OriginalAllocationSize(); allocated != 0) {\n                return allocated;\n            }\n        }\n    }\n    u64 tentative_size = (std::max)(image.guest_size_bytes, image.unswizzled_size_bytes);\n    if ((IsPixelFormatASTC(image.info.format) &&\n         True(image.flags & ImageFlagBits::AcceleratedUpload)) ||\n        True(image.flags & ImageFlagBits::Converted)) {\n        tentative_size = TranscodedAstcSize(tentative_size, image.info.format);\n    }\n    return Common::AlignUp(tentative_size, 1024);\n}\n\ntemplate <class P>\nTextureCache<P>::TextureCache"
      ],
      [
        "                u64 reclaimed = (std::max)(image.guest_size_bytes, image.unswizzled_size_bytes);\n                if ((IsPixelFormatASTC(image.info.format) &&\n                     True(image.flags & ImageFlagBits::AcceleratedUpload)) ||\n                    True(image.flags & ImageFlagBits::Converted)) {\n                    reclaimed = TranscodedAstcSize(reclaimed, image.info.format);\n                }\n                reclaimed = Common::AlignUp(reclaimed, 1024);",
        "                const u64 reclaimed = UnscaledImageMemoryBytes(image);"
      ],
      [
        "    u64 tentative_size = (std::max)(image.guest_size_bytes, image.unswizzled_size_bytes);\n    if ((IsPixelFormatASTC(image.info.format) &&\n         True(image.flags & ImageFlagBits::AcceleratedUpload)) ||\n        True(image.flags & ImageFlagBits::Converted)) {\n        tentative_size = TranscodedAstcSize(tentative_size, image.info.format);\n    }\n    total_used_memory += Common::AlignUp(tentative_size, 1024);",
        "    total_used_memory += UnscaledImageMemoryBytes(slot_images[image_id]);"
      ],
      [
        "    u64 tentative_size = (std::max)(image.guest_size_bytes, image.unswizzled_size_bytes);\n    if ((IsPixelFormatASTC(image.info.format) &&\n         True(image.flags & ImageFlagBits::AcceleratedUpload)) ||\n        True(image.flags & ImageFlagBits::Converted)) {\n        tentative_size = TranscodedAstcSize(tentative_size, image.info.format);\n    }\n#ifdef PS5_NATIVE\n    const u64 reclaimed_bytes = Common::AlignUp(tentative_size, 1024);\n    total_used_memory -= (std::min)(total_used_memory, reclaimed_bytes);\n#else\n    total_used_memory -= Common::AlignUp(tentative_size, 1024);\n#endif",
        "    const u64 reclaimed_bytes = UnscaledImageMemoryBytes(slot_images[image_id]);\n#ifdef PS5_NATIVE\n    total_used_memory -= (std::min)(total_used_memory, reclaimed_bytes);\n#else\n    total_used_memory -= reclaimed_bytes;\n#endif"
      ]
    ]
  }
}

def restore_astc_allocation_bytes_20261207(name, source):
    record = _ASTC_ALLOCATION_BYTES_20261207.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    previous = source
    for before, after in reversed(record["edits"]):
        assert previous.count(after) == 1, name
        previous = previous.replace(after, before, 1)
    assert blob(previous.encode()) == record["before_blob"], name
    forward = previous
    for before, after in record["edits"]:
        assert forward.count(before) == 1, name
        forward = forward.replace(before, after, 1)
    assert forward == source, name
    return previous


_ACQUIRED_OWNER_RECEIPTS = {
  "vk_compute_pipeline_cost.cpp": {
    "before_blob": "c3f8b8653d4348454650a1e04c6b54a1cd64465f",
    "after_blob": "ae65e337b1a755b31011cbff228a8e697c0c3fd2",
    "start": 765,
    "before": [
      "        u32 offset{};",
      "        u32 bytes{};",
      "        u64 gpu{};",
      "        bool is_written{};",
      "    };",
      "    std::vector<BoundBuffer> staged;",
      "    staged.reserve(num_descriptor_entries);",
      "    const auto resolve = [&](u64 address, u32 size, bool written) {",
      "        auto [buffer, offset] = buffer_cache.ObtainBuffer(",
      "            address, size, VideoCommon::ObtainBufferSynchronize::FullSynchronize,",
      "            VideoCommon::ObtainBufferOperation::DoNothing);",
      "        if (!buffer || buffer->Handle() == VK_NULL_HANDLE ||",
      "            (uses_descriptor_buffer && buffer->DeviceAddress() == 0))",
      "            return false;",
      "        staged.push_back({buffer->Handle(), buffer->DeviceAddress(),",
      "                          offset, size, address, written});",
      "        return true;",
      "    };",
      "    const bool ready = resources.StageVulkanBufferBindings(",
      "        mapped,",
      "        [&](u32, u32, u64 address, u32 size) {",
      "            return resolve(address, size, false);",
      "        },",
      "        [&](u32, u64 address, u32 size, bool written) {",
      "            return resolve(address, size, written);",
      "        },",
      "        [&] { staged.clear(); }, with_images);",
      "    // Staging covers CBUF/SSBO only. Image descriptors are independently",
      "    // pinned and appended below, so comparing buffers to the full reflected",
      "    // descriptor count would reject every valid native image shader.",
      "    if (!ready || staged.size() !=",
      "                      num_descriptor_entries - images.size() - texels.size())",
      "        return false;",
      "    // Recheck: an unrelated GMMU unmap between staging and descriptor",
      "    // publication must never be mistaken for a valid compute binding.",
      "    if (!resources.ValidateGpuBufferMappings(mapped))",
      "        return false;",
      "",
      "    VkDeviceSize descriptor_buffer_offset{};",
      "    u32 descriptor_buffer_chunk{};",
      "    u8* descriptor_buffer_host{};",
      "    if (uses_descriptor_buffer) {",
      "        const DescriptorBufferRing::Allocation allocation{",
      "            descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};",
      "        if (!allocation.host)",
      "            return false;",
      "        descriptor_buffer_offset = allocation.offset;",
      "        descriptor_buffer_chunk = allocation.chunk;",
      "        descriptor_buffer_host = allocation.host;",
      "    }",
      "    // Match the optimized Switch 1 path: an empty native shader does not",
      "    // acquire the legacy 1024-entry reservation or wait on a GPU worker",
      "    // while BufferCache::mutex is held by the rasterizer.",
      "    if (num_descriptor_entries == 0) {",
      "        guest_descriptor_queue.AcquireKnownEmpty(uses_descriptor_buffer);",
      "    } else {",
      "        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,",
      "                                       uses_descriptor_buffer);",
      "    }",
      "    for (const auto& item : staged) {",
      "        guest_descriptor_queue.AddBuffer(item.handle, item.address,",
      "                                         item.offset, item.bytes);",
      "    }",
      "    // The shared BufferCache resolves/upload texel data and creates REAL",
      "    // VkBufferView objects. Its existing GPU tick/delayed-destruction path",
      "    // owns each view; there is no parallel Ampere texture-buffer cache.",
      "    // The same descriptor callback supports uniform and storage texel",
      "    // buffers; storage writes are committed by the renderer only after the",
      "    // final guest QMD/TIC/GMMU snapshot is authenticated.",
      "    for (const auto& texel : texels) {",
      "        const auto cpu = gpu_memory.GpuToCpuAddress(texel.guest_gpu_address);",
      "        if (!cpu || *cpu != texel.guest_cpu_address ||",
      "            !mapped(texel.guest_gpu_address, texel.guest_bytes))",
      "            return false;",
      "        auto [buffer, offset] = buffer_cache.ObtainBuffer(",
      "            texel.guest_gpu_address, texel.guest_bytes,",
      "            VideoCommon::ObtainBufferSynchronize::FullSynchronize,",
      "            VideoCommon::ObtainBufferOperation::DoNothing);",
      "        if (!buffer || buffer->Handle() == VK_NULL_HANDLE ||",
      "            (uses_descriptor_buffer && buffer->DeviceAddress() == 0))",
      "            return false;",
      "        buffer->MarkUsage(offset, texel.guest_bytes);",
      "        buffer_cache.runtime.BindTextureBuffer(",
      "            *buffer, offset, texel.guest_bytes, texel.format);"
    ],
    "after": [
      "        VkDeviceSize offset{};",
      "        u32 bytes{};",
      "        u64 gpu{};",
      "        DAddr physical{};",
      "    };",
      "    std::vector<BoundBuffer> staged;",
      "    std::vector<BoundBuffer> staged_texels;",
      "    staged.reserve(resources.uniform_buffers.size() + resources.storage_buffers.size());",
      "    staged_texels.reserve(texels.size());",
      "    const auto resolve = [&](u64 address, u32 size, std::vector<BoundBuffer>& output) {",
      "        const auto cpu = gpu_memory.GpuToCpuAddress(address);",
      "        if (!cpu || !mapped(address, size)) {",
      "            return false;",
      "        }",
      "        auto [buffer, offset] = buffer_cache.ObtainBuffer(",
      "            address, size, VideoCommon::ObtainBufferSynchronize::FullSynchronize,",
      "            VideoCommon::ObtainBufferOperation::DoNothing);",
      "        if (!buffer || buffer->IsFallback() || buffer->Handle() == VK_NULL_HANDLE ||",
      "            size == 0 || !buffer->IsInBounds(*cpu, size) ||",
      "            offset != *cpu - buffer->CpuAddr() ||",
      "            (uses_descriptor_buffer && buffer->DeviceAddress() == 0)) {",
      "            return false;",
      "        }",
      "        buffer->MarkUsage(offset, size);",
      "        output.push_back({buffer->Handle(), buffer->DeviceAddress(),",
      "                          offset, size, address, *cpu});",
      "        return true;",
      "    };",
      "    bool ready = false;",
      "    // A later CBUF, SSBO or TIC-backed buffer may merge the owner acquired",
      "    // earlier in this same dispatch. Resolve ALL of them in one transaction",
      "    // and repeat the complete plan after any cache deletion. Store handles,",
      "    // never pointers into SlotVector (its storage may also relocate on insert).",
      "    buffer_cache.BufferOperations([&] {",
      "        staged.clear();",
      "        staged_texels.clear();",
      "        ready = resources.StageVulkanBufferBindings(",
      "            mapped,",
      "            [&](u32, u32, u64 address, u32 size) {",
      "                return resolve(address, size, staged);",
      "            },",
      "            [&](u32, u64 address, u32 size, bool) {",
      "                return resolve(address, size, staged);",
      "            },",
      "            [&] { staged.clear(); }, with_images);",
      "        if (!ready) {",
      "            return;",
      "        }",
      "        for (const auto& texel : texels) {",
      "            const auto cpu = gpu_memory.GpuToCpuAddress(texel.guest_gpu_address);",
      "            if (!cpu || *cpu != texel.guest_cpu_address ||",
      "                !resolve(texel.guest_gpu_address, texel.guest_bytes, staged_texels) ||",
      "                staged_texels.back().offset > u64{~u32{0}}) {",
      "                ready = false;",
      "                return;",
      "            }",
      "        }",
      "    });",
      "    if (!ready || staged.size() !=",
      "                      num_descriptor_entries - images.size() - texels.size() ||",
      "        staged_texels.size() != texels.size()) {",
      "        return false;",
      "    }",
      "    // Reauthenticate the actual final owner, not merely GMMU continuity.",
      "    // No new buffer acquisition or descriptor allocation can repair a stale",
      "    // staged handle after publication. This lookup is strictly non-allocating.",
      "    const auto stable_owner = [&](const BoundBuffer& item) -> Buffer* {",
      "        const auto physical = gpu_memory.GpuToCpuAddress(item.gpu);",
      "        if (!physical || *physical != item.physical || !mapped(item.gpu, item.bytes)) {",
      "            return nullptr;",
      "        }",
      "        const auto [buffer, offset] = buffer_cache.LookupCPUBuffer(*physical, item.bytes);",
      "        if (!buffer || buffer->IsFallback() || buffer->Handle() != item.handle ||",
      "            buffer->DeviceAddress() != item.address || offset != item.offset) {",
      "            return nullptr;",
      "        }",
      "        return buffer;",
      "    };",
      "    if (!resources.ValidateGpuBufferMappings(mapped)) {",
      "        return false;",
      "    }",
      "    for (const auto& item : staged) {",
      "        if (!stable_owner(item)) return false;",
      "    }",
      "    for (const auto& item : staged_texels) {",
      "        if (!stable_owner(item)) return false;",
      "    }",
      "",
      "    VkDeviceSize descriptor_buffer_offset{};",
      "    u32 descriptor_buffer_chunk{};",
      "    u8* descriptor_buffer_host{};",
      "    if (uses_descriptor_buffer) {",
      "        const DescriptorBufferRing::Allocation allocation{",
      "            descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};",
      "        if (!allocation.host)",
      "            return false;",
      "        descriptor_buffer_offset = allocation.offset;",
      "        descriptor_buffer_chunk = allocation.chunk;",
      "        descriptor_buffer_host = allocation.host;",
      "    }",
      "    // Match the optimized Switch 1 path: an empty native shader does not",
      "    // acquire the legacy 1024-entry reservation or wait on a GPU worker",
      "    // while BufferCache::mutex is held by the rasterizer.",
      "    if (num_descriptor_entries == 0) {",
      "        guest_descriptor_queue.AcquireKnownEmpty(uses_descriptor_buffer);",
      "    } else {",
      "        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,",
      "                                       uses_descriptor_buffer);",
      "    }",
      "    for (const auto& item : staged) {",
      "        guest_descriptor_queue.AddBuffer(item.handle, item.address,",
      "                                         item.offset, item.bytes);",
      "    }",
      "    // Texel views use the exact owner from the stable acquisition pass.",
      "    // No ObtainBuffer call is permitted after CBUF/SSBO descriptor staging.",
      "    for (size_t i = 0; i < staged_texels.size(); ++i) {",
      "        const auto& item = staged_texels[i];",
      "        Buffer* const buffer = stable_owner(item);",
      "        if (!buffer) return false;",
      "        buffer_cache.runtime.BindTextureBuffer(",
      "            *buffer, static_cast<u32>(item.offset), item.bytes, texels[i].format);"
    ]
  },
  "vk_compute_pass_cost.cpp": {
    "before_blob": "598e1da57555501c050c50d381ecda4e36636aad",
    "after_blob": "05591d57dde7184a250d463116d40f7b9fd44b5d",
    "start": 399,
    "before": [
      "                                              u32 src_offset, bool compare_to_zero) {"
    ],
    "after": [
      "                                              VkDeviceSize src_offset, bool compare_to_zero) {"
    ]
  }
}

def restore_acquired_owner_receipt(name, source):
    record = _ACQUIRED_OWNER_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    lines = source.split("\n")
    start = record["start"]
    after = record["after"]
    before = record["before"]
    assert lines[start:start+len(after)] == after, name
    lines[start:start+len(after)] = before
    predecessor = "\n".join(lines)
    assert blob(predecessor.encode()) == record["before_blob"], name
    lines[start:start+len(before)] = after
    assert "\n".join(lines) == source, name
    return predecessor


# Exact source receipts for the reviewed indirect/DMA and native dispatch deltas.
_DISPATCH_OWNER_RECEIPTS = {
  "vulkan_rasterizer.cpp": [
    {
      "before_blob": "d352e7eca8d84d503d6c8ab0123acefaac89354b",
      "after_blob": "686ea1828ed086980fa13cbf7428770a2f73ed47",
      "start": 2583,
      "before": [
        "#ifdef PS5_NATIVE",
        "        // A guest indirect-command address can become unmapped after a",
        "        // shader/descriptor remap. Reject the missing binding before Vulkan",
        "        // barriers or a worker lambda captures buffer->Handle().",
        "        if (!buffer || buffer->Handle() == VK_NULL_HANDLE) {",
        "            return;",
        "        }",
        "#endif"
      ],
      "after": [
        "        // A fallback VkBuffer can have a handle but no guest storage.",
        "        if (!buffer || buffer->SizeBytes() < 12 || offset % 4 != 0 ||",
        "            offset > buffer->SizeBytes() - 12 || buffer->Handle() == VK_NULL_HANDLE) {",
        "            return;",
        "        }"
      ]
    },
    {
      "before_blob": "686ea1828ed086980fa13cbf7428770a2f73ed47",
      "after_blob": "300e5df8502452b2a40782cfd7cb9efefd2befb3",
      "start": 2594,
      "before": [
        "            if (::Eden::DevVulkan::compute_barriers) {",
        "                cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
        "                                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |",
        "                                           VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,",
        "                                       0, COMPUTE_INPUT_BARRIER);",
        "            }"
      ],
      "after": [
        "            // Indirect arguments are an API read dependency, not an optional",
        "            // development compute-write barrier.",
        "            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
        "                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |",
        "                                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,",
        "                                   0, COMPUTE_INPUT_BARRIER);"
      ]
    },
    {
      "before_blob": "300e5df8502452b2a40782cfd7cb9efefd2befb3",
      "after_blob": "d1452aa502de9486dbde1637b2aecaef4e261247",
      "start": 3423,
      "before": [
        "#ifdef PS5_NATIVE",
        "    // Guest size alone does not prove a valid GPU buffer handle.",
        "    if (!buffer || buffer->Handle() == VK_NULL_HANDLE) {",
        "        return false;",
        "    }",
        "#endif"
      ],
      "after": [
        "    // The fallback buffer may have a valid backend handle but no guest storage.",
        "    if (!buffer || buffer_size == 0 || buffer->SizeBytes() < buffer_size ||",
        "        offset > buffer->SizeBytes() - buffer_size || buffer->Handle() == VK_NULL_HANDLE) {",
        "        return false;",
        "    }"
      ]
    },
    {
      "before_blob": "d1452aa502de9486dbde1637b2aecaef4e261247",
      "after_blob": "66a755b0a3f0dcb9ea1a7eaca686cf08c6f6cf58",
      "start": 3419,
      "before": [
        "    const auto post_op = IS_IMAGE_UPLOAD ? VideoCommon::ObtainBufferOperation::DoNothing",
        "                                         : VideoCommon::ObtainBufferOperation::MarkAsWritten;",
        "    const auto [buffer, offset] =",
        "        buffer_cache.ObtainBuffer(buffer_operand.address, buffer_size, sync_info, post_op);",
        "    // The fallback buffer may have a valid backend handle but no guest storage.",
        "    if (!buffer || buffer_size == 0 || buffer->SizeBytes() < buffer_size ||",
        "        offset > buffer->SizeBytes() - buffer_size || buffer->Handle() == VK_NULL_HANDLE) {",
        "        return false;",
        "    }",
        "",
        "    const auto [image, copy] = texture_cache.DmaBufferImageCopy(",
        "        copy_info, buffer_operand, image_operand, image_id, IS_IMAGE_UPLOAD);",
        "    const std::span copy_span{&copy, 1};",
        "",
        "    if constexpr (IS_IMAGE_UPLOAD) {",
        "        texture_cache.PrepareImage(image_id, true, false);",
        "        image->UploadMemory(buffer->Handle(), offset, copy_span);",
        "    } else {",
        "        if (offset % BytesPerBlock(image->info.format)) {"
      ],
      "after": [
        "    // Acquisition alone must not publish a GPU write: alignment and the",
        "    // backend handle still need to be accepted.",
        "    static constexpr auto post_op = VideoCommon::ObtainBufferOperation::DoNothing;",
        "    const auto [buffer, offset] =",
        "        buffer_cache.ObtainBuffer(buffer_operand.address, buffer_size, sync_info, post_op);",
        "    // The fallback buffer may have a valid backend handle but no guest storage.",
        "    if (!buffer || buffer_size == 0 || buffer->SizeBytes() < buffer_size ||",
        "        offset > buffer->SizeBytes() - buffer_size || buffer->Handle() == VK_NULL_HANDLE) {",
        "        return false;",
        "    }",
        "",
        "    const auto [image, copy] = texture_cache.DmaBufferImageCopy(",
        "        copy_info, buffer_operand, image_operand, image_id, IS_IMAGE_UPLOAD);",
        "    const std::span copy_span{&copy, 1};",
        "",
        "    if constexpr (IS_IMAGE_UPLOAD) {",
        "        texture_cache.PrepareImage(image_id, true, false);",
        "        image->UploadMemory(buffer->Handle(), offset, copy_span);",
        "    } else {",
        "        const u32 block_bytes = BytesPerBlock(image->info.format);",
        "        if (block_bytes == 0 || offset % block_bytes != 0 ||",
        "            !buffer_cache.MarkObtainedBufferWritten(buffer_operand.address, buffer_size,",
        "                                                   *buffer, offset)) {"
      ]
    },
    {
      "before_blob": "66a755b0a3f0dcb9ea1a7eaca686cf08c6f6cf58",
      "after_blob": "fd0a79cd4d51575ca8a9e0f62aea3eae5a5df21f",
      "start": 2483,
      "before": [
        "    ComputePipeline* pipeline{pipeline_cache.CurrentComputePipeline()};",
        "    if (!pipeline) {",
        "        return;",
        "    }",
        "#ifdef PS5_NATIVE",
        "    // Select first: descriptor-free compute dispatches must not drain the",
        "    // legacy 1024-entry guest queue. After a real wait, consume guest page",
        "    // invalidations and reselect the possibly changed compute shader.",
        "    bool initial_compute_descriptor_drain = false;",
        "    if (pipeline->HasDescriptorEntries() &&",
        "        guest_descriptor_queue.PreflightGuestDraw([this] { scheduler.WaitWorker(); },",
        "                                                pipeline->DescriptorEntryReservation())) {",
        "        initial_compute_descriptor_drain = true;",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "    }",
        "#endif",
        "#ifdef PS5_NATIVE",
        "    // Compute reuses same-generation identical descriptor payloads.",
        "    // Pre-drain guaranteed allocations, not uncertain changed payloads,",
        "    // while neither guest cache is locked.",
        "    // Worker drains can publish guest shader/descriptor invalidations.",
        "    for (unsigned preflight = 0; preflight != 2; ++preflight) {",
        "        // No preceding worker drain means neither the descriptor cursor nor",
        "        // the selected shader changed since the first exact-capacity probe.",
        "        if (preflight == 0 && !initial_compute_descriptor_drain) break;",
        "        if (!pipeline->HasDescriptorEntries() ||",
        "            !guest_descriptor_queue.PreflightExactGuestDraw(",
        "                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation()))",
        "            break;",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "    }",
        "    if (pipeline->CanUseDescriptorBuffer() &&",
        "        descriptor_buffer_ring.PreflightFrameReuse(scheduler)) {",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "        if (pipeline->HasDescriptorEntries() &&",
        "            guest_descriptor_queue.PreflightExactGuestDraw(",
        "                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {",
        "            gpu_memory->FlushCaching();",
        "            pipeline = pipeline_cache.CurrentComputePipeline();",
        "            if (!pipeline) return;",
        "        }",
        "    }",
        "    if (descriptor_buffer_ring.PreflightCapacity(",
        "            scheduler, pipeline->DescriptorRingPreflightSize())) {",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "        if (pipeline->HasDescriptorEntries() &&",
        "            guest_descriptor_queue.PreflightExactGuestDraw(",
        "                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {",
        "            gpu_memory->FlushCaching();",
        "            pipeline = pipeline_cache.CurrentComputePipeline();",
        "            if (!pipeline) return;",
        "        }",
        "    }",
        "#endif",
        "#ifdef PS5_NATIVE",
        "    // Descriptor storage is bounded by this shader's immutable layout.",
        "    // Reserve on the GPU owner thread BEFORE cache-pair acquisition.",
        "    pipeline->PreflightDescriptorScratch();",
        "#endif",
        "    SCOPE_EXIT { SyncProbe(scheduler, \"dispatch\", pipeline); };",
        "#ifdef PS5_NATIVE",
        "    // P0.3: sampled compute lock wait versus time spent holding both guest",
        "    // caches. No fence, shader, descriptor or lock ordering change.",
        "    const bool compute_sample = ::Eden::Performance::ShouldSampleCacheDraw();",
        "    ::Eden::Performance::CachePhaseTimer compute_pair_wait{",
        "        ::Eden::Performance::CachePhase::ComputePairWait, compute_sample};",
        "#endif",
        "    std::scoped_lock lock{texture_cache.mutex, buffer_cache.mutex};",
        "#ifdef PS5_NATIVE",
        "    compute_pair_wait.Stop();",
        "    ::Eden::Performance::CachePhaseTimer compute_pair_held{",
        "        ::Eden::Performance::CachePhase::ComputePairHeld, compute_sample};",
        "    ::Eden::Performance::CachePhaseTimer compute_configure{",
        "        ::Eden::Performance::CachePhase::ComputeConfigure, compute_sample};",
        "#endif",
        "    if (!pipeline->Configure(*kepler_compute, *gpu_memory, scheduler, buffer_cache,",
        "                             texture_cache)) {",
        "        return;",
        "    }",
        "#ifdef PS5_NATIVE",
        "    compute_configure.Stop();",
        "#endif",
        "",
        "    const auto& qmd{kepler_compute->launch_description};",
        "    auto indirect_address = kepler_compute->GetIndirectComputeAddress();",
        "    if (indirect_address) {",
        "        // DispatchIndirect",
        "        static constexpr auto sync_info = VideoCommon::ObtainBufferSynchronize::FullSynchronize;",
        "        // Indirect arguments are read, not overwritten. Preserve GPU dirty bytes.",
        "        const auto post_op = VideoCommon::ObtainBufferOperation::DoNothing;",
        "        const auto [buffer, offset] =",
        "            buffer_cache.ObtainBuffer(*indirect_address, 12, sync_info, post_op);",
        "        // A fallback VkBuffer can have a handle but no guest storage.",
        "        if (!buffer || buffer->SizeBytes() < 12 || offset % 4 != 0 ||",
        "            offset > buffer->SizeBytes() - 12 || buffer->Handle() == VK_NULL_HANDLE) {",
        "            return;",
        "        }",
        "        buffer->MarkUsage(offset, 12);",
        "        scheduler.RequestOutsideRenderPassOperationContext();",
        "        // Lichii #1246: keep the input barrier in the dispatch command. Vulkan",
        "        // ordering is unchanged, but one scheduler/worker command disappears.",
        "        scheduler.Record([pipeline, indirect_buffer = buffer->Handle(),",
        "                          indirect_offset = offset](vk::CommandBuffer cmdbuf) {",
        "            // Indirect arguments are an API read dependency, not an optional",
        "            // development compute-write barrier.",
        "            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
        "                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |",
        "                                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,",
        "                                   0, COMPUTE_INPUT_BARRIER);",
        "            if (!pipeline->IsBound()) {",
        "                return;",
        "            }",
        "            cmdbuf.DispatchIndirect(indirect_buffer, indirect_offset);",
        "            if (::Eden::DevVulkan::compute_barriers)",
        "                cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, COMPUTE_CONSUMER_STAGES, 0,",
        "                                       COMPUTE_WRITE_BARRIER);",
        "        });",
        "        return;",
        "    }",
        "    const std::array<u32, 3> dim{qmd.grid_dim_x, qmd.grid_dim_y, qmd.grid_dim_z};"
      ],
      "after": [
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
        "    ComputePipeline* pipeline{pipeline_cache.CurrentComputePipeline()};",
        "    if (!pipeline) {",
        "        return;",
        "    }",
        "#ifdef PS5_NATIVE",
        "    // Select first: descriptor-free compute dispatches must not drain the",
        "    // legacy 1024-entry guest queue. After a real wait, consume guest page",
        "    // invalidations and reselect the possibly changed compute shader.",
        "    bool initial_compute_descriptor_drain = false;",
        "    if (pipeline->HasDescriptorEntries() &&",
        "        guest_descriptor_queue.PreflightGuestDraw([this] { scheduler.WaitWorker(); },",
        "                                                pipeline->DescriptorEntryReservation())) {",
        "        initial_compute_descriptor_drain = true;",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "    }",
        "#endif",
        "#ifdef PS5_NATIVE",
        "    // Compute reuses same-generation identical descriptor payloads.",
        "    // Pre-drain guaranteed allocations, not uncertain changed payloads,",
        "    // while neither guest cache is locked.",
        "    // Worker drains can publish guest shader/descriptor invalidations.",
        "    for (unsigned preflight = 0; preflight != 2; ++preflight) {",
        "        // No preceding worker drain means neither the descriptor cursor nor",
        "        // the selected shader changed since the first exact-capacity probe.",
        "        if (preflight == 0 && !initial_compute_descriptor_drain) break;",
        "        if (!pipeline->HasDescriptorEntries() ||",
        "            !guest_descriptor_queue.PreflightExactGuestDraw(",
        "                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation()))",
        "            break;",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "    }",
        "    if (pipeline->CanUseDescriptorBuffer() &&",
        "        descriptor_buffer_ring.PreflightFrameReuse(scheduler)) {",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "        if (pipeline->HasDescriptorEntries() &&",
        "            guest_descriptor_queue.PreflightExactGuestDraw(",
        "                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {",
        "            gpu_memory->FlushCaching();",
        "            pipeline = pipeline_cache.CurrentComputePipeline();",
        "            if (!pipeline) return;",
        "        }",
        "    }",
        "    if (descriptor_buffer_ring.PreflightCapacity(",
        "            scheduler, pipeline->DescriptorRingPreflightSize())) {",
        "        gpu_memory->FlushCaching();",
        "        pipeline = pipeline_cache.CurrentComputePipeline();",
        "        if (!pipeline) return;",
        "        if (pipeline->HasDescriptorEntries() &&",
        "            guest_descriptor_queue.PreflightExactGuestDraw(",
        "                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {",
        "            gpu_memory->FlushCaching();",
        "            pipeline = pipeline_cache.CurrentComputePipeline();",
        "            if (!pipeline) return;",
        "        }",
        "    }",
        "#endif",
        "#ifdef PS5_NATIVE",
        "    // Descriptor storage is bounded by this shader's immutable layout.",
        "    // Reserve on the GPU owner thread BEFORE cache-pair acquisition.",
        "    pipeline->PreflightDescriptorScratch();",
        "#endif",
        "    SCOPE_EXIT { SyncProbe(scheduler, \"dispatch\", pipeline); };",
        "#ifdef PS5_NATIVE",
        "    // P0.3: sampled compute lock wait versus time spent holding both guest",
        "    // caches. No fence, shader, descriptor or lock ordering change.",
        "    const bool compute_sample = ::Eden::Performance::ShouldSampleCacheDraw();",
        "    ::Eden::Performance::CachePhaseTimer compute_pair_wait{",
        "        ::Eden::Performance::CachePhase::ComputePairWait, compute_sample};",
        "#endif",
        "    std::scoped_lock lock{texture_cache.mutex, buffer_cache.mutex};",
        "#ifdef PS5_NATIVE",
        "    compute_pair_wait.Stop();",
        "    ::Eden::Performance::CachePhaseTimer compute_pair_held{",
        "        ::Eden::Performance::CachePhase::ComputePairHeld, compute_sample};",
        "    ::Eden::Performance::CachePhaseTimer compute_configure{",
        "        ::Eden::Performance::CachePhase::ComputeConfigure, compute_sample};",
        "#endif",
        "    if (!pipeline->Configure(*kepler_compute, *gpu_memory, scheduler, buffer_cache,",
        "                             texture_cache)) {",
        "        return;",
        "    }",
        "#ifdef PS5_NATIVE",
        "    compute_configure.Stop();",
        "#endif",
        "",
        "    if (indirect_address) {",
        "        // DispatchIndirect",
        "        static constexpr auto sync_info = VideoCommon::ObtainBufferSynchronize::FullSynchronize;",
        "        // Indirect arguments are read, not overwritten. Preserve GPU dirty bytes.",
        "        const auto post_op = VideoCommon::ObtainBufferOperation::DoNothing;",
        "        const auto [buffer, offset] =",
        "            buffer_cache.ObtainBuffer(*indirect_address, 12, sync_info, post_op);",
        "        // A fallback VkBuffer can have a handle but no guest storage.",
        "        if (!buffer || buffer->SizeBytes() < 12 || offset % 4 != 0 ||",
        "            offset > buffer->SizeBytes() - 12 || buffer->Handle() == VK_NULL_HANDLE) {",
        "            return;",
        "        }",
        "        buffer->MarkUsage(offset, 12);",
        "        scheduler.RequestOutsideRenderPassOperationContext();",
        "        // Lichii #1246: keep the input barrier in the dispatch command. Vulkan",
        "        // ordering is unchanged, but one scheduler/worker command disappears.",
        "        scheduler.Record([pipeline, indirect_buffer = buffer->Handle(),",
        "                          indirect_offset = offset](vk::CommandBuffer cmdbuf) {",
        "            // Indirect arguments are an API read dependency, not an optional",
        "            // development compute-write barrier.",
        "            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
        "                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |",
        "                                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,",
        "                                   0, COMPUTE_INPUT_BARRIER);",
        "            if (!pipeline->IsBound()) {",
        "                return;",
        "            }",
        "            cmdbuf.DispatchIndirect(indirect_buffer, indirect_offset);",
        "            if (::Eden::DevVulkan::compute_barriers)",
        "                cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, COMPUTE_CONSUMER_STAGES, 0,",
        "                                       COMPUTE_WRITE_BARRIER);",
        "        });",
        "        return;",
        "    }"
      ]
    },
    {
      "before_blob": "fd0a79cd4d51575ca8a9e0f62aea3eae5a5df21f",
      "after_blob": "0273b7c4299ccb257b5734ac0deaf1ca8f0caaea",
      "start": 2196,
      "before": [
        "        {",
        "            std::scoped_lock lock{buffer_cache.mutex};",
        "            const std::span<const NativeComputeImageBinding> bindings =",
        "                pinned_lifetime",
        "                    ? std::span<const NativeComputeImageBinding>{pinned_lifetime->images}",
        "                    : std::span<const NativeComputeImageBinding>{};",
        "            if (!pipeline->ConfigureNative(",
        "                    *resources, *gpu_memory, scheduler, buffer_cache,",
        "                    bindings, native_texels))",
        "                return false;",
        "        }",
        "        // ConfigureNative may have recorded descriptor closures already.",
        "        // Validate CBUF bytes one final time after staging; an inconsistent",
        "        // dispatch must retain its Vulkan owner until those commands retire.",
        "        bool current_after_staging = false;",
        "        try {",
        "            const auto after_binding = resource_owner->BuildResourcePlan(*compiled.info);",
        "            current_after_staging = after_binding &&",
        "                resources->SameBufferBindings(*after_binding);",
        "        } catch (...) {",
        "            // A guest CBUF may become unmapped while re-reading it. A failed",
        "            // read is a refused dispatch, never early pipeline destruction.",
        "        }",
        "        // A guest can remap CBUF/SSBO physical backing without altering",
        "        // the QMD descriptor bytes. Refuse the old Vulkan buffers BEFORE",
        "        // any native GPU-dirty write publication or vkCmdDispatch enqueue.",
        "        if (current_after_staging) {",
        "            current_after_staging = staged_buffer_mappings.Matches(",
        "                *resources, [this](u64 address) {",
        "                    return gpu_memory->GpuToCpuAddress(address);",
        "                });",
        "        }",
        "        // A guest can rewrite TIC/TSC after the shared TextureCache pinned",
        "        // the original view and while BufferCache stages its descriptors.",
        "        // The CBUF reread above cannot detect that race. Re-authenticate",
        "        // complete raw TIC/TSC records and channel identity once more AFTER",
        "        // staging, before any compute Dispatch is recorded. The outer",
        "        // texture mutex also preserves the scoped reentrant readback lease.",
        "        if (current_after_staging && staged_image_tables && staged_image_records) {",
        "            std::scoped_lock lock{texture_cache.mutex};",
        "            NativeTextureReadLockScope native_texture_read_scope{this};",
        "            const auto& live_regs = kepler_compute->regs;",
        "            current_after_staging = texture_cache.NativeChannelMatches(",
        "                    *kepler_compute, *gpu_memory) &&",
        "                staged_image_tables->SameRegisters(",
        "                    live_regs.tic.Address(), live_regs.tic.limit,",
        "                    live_regs.tsc.Address(), live_regs.tsc.limit,",
        "                    launch.linked_tsc) &&",
        "                staged_image_tables->MatchesSnapshot(",
        "                    *resources, *staged_image_records,",
        "                    [this](u64 address, void* bytes, std::size_t size) {",
        "                        return VideoCommon::ReadNs2GpuShader(",
        "                            gpu_memory, address, bytes, size);",
        "                    });",
        "            // Unchanged raw TIC/TSC words do not prove unchanged physical",
        "            // image contents. Recheck the full 4-KiB GMMU span and exact",
        "            // original CPU backing of every fence-owned VkImage before",
        "            // publishing any writable guest buffer side effects.",
        "            if (current_after_staging && pinned_lifetime) {",
        "                for (const auto& image : pinned_lifetime->images) {",
        "                    const auto cpu = gpu_memory->GpuToCpuAddress(",
        "                        image.guest_gpu_address);",
        "                    if (!cpu || *cpu != image.guest_cpu_address ||",
        "                        !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                            image.guest_gpu_address, image.guest_bytes,",
        "                            [this](u64 page) {",
        "                                return gpu_memory->GpuToCpuAddress(page);",
        "                            })) {",
        "                        current_after_staging = false;",
        "                        break;",
        "                    }",
        "                }",
        "            }",
        "        }",
        "        // Texel buffer VkBufferViews live in the shared BufferCache, not",
        "        // pinned VkImageViews. Reject same-VA GMMU remaps after staging.",
        "        // Storage writes are still not marked until ALL views pass.",
        "        if (current_after_staging) {",
        "            for (const auto& texel : native_texels) {",
        "                const auto cpu = gpu_memory->GpuToCpuAddress(texel.guest_gpu_address);",
        "                if (!cpu || *cpu != texel.guest_cpu_address ||",
        "                    !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                        texel.guest_gpu_address, texel.guest_bytes,",
        "                        [this](u64 page) {",
        "                            return gpu_memory->GpuToCpuAddress(page);",
        "                        })) {",
        "                    current_after_staging = false;",
        "                    break;",
        "                }",
        "            }",
        "        }",
        "        // SPIR-V compilation and descriptor staging can outlast a guest",
        "        // code rewrite without changing TIC, TSC or QMD CBUF metadata.",
        "        // Recheck the exact original Ampere words after image admission.",
        "        if (!current_after_staging ||",
        "            !captured.ComputeSourceMatches(",
        "                launch.program_address, VideoCommon::ReadNs2GpuShader,",
        "                gpu_memory) ||",
        "            !registry.IsComputeCurrent(kepler_compute, *ticket)) {",
        "            // Scope retirement also handles this rejection; do not release",
        "            // already recorded Vulkan descriptor-bind closures early.",
        "            return false;",
        "        }",
        "",
        "        // Deferred GPU write tracking is a commit, not descriptor staging.",
        "        // Rejecting a QMD because its guest CBUF or TIC/TSC changed must",
        "        // never tag unrelated guest RAM as GPU-written: a later CPU read",
        "        // could otherwise download stale Vulkan storage over newer CPU data.",
        "        // Keep the existing BufferCache lock and full 49-bit contiguous GMMU",
        "        // checks, but perform the side effect only after final authentication.",
        "        std::vector<VideoCommon::ImageId> native_written_images;",
        "        if (pinned_lifetime)",
        "            native_written_images.reserve(pinned_lifetime->images.size());",
        "        std::unique_lock texture_commit_lock{texture_cache.mutex, std::defer_lock};",
        "        {",
        "            std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};",
        "            if (pinned_lifetime)",
        "                std::lock(buffer_commit_lock, texture_commit_lock);",
        "            else",
        "                buffer_commit_lock.lock();",
        "            // A VA can stay mapped while a guest remaps its physical pages.",
        "            // Recheck the exact pre-staging backing here, under the commit",
        "            // lock, not merely contiguous coverage. Matches also validates",
        "            // the full 49-bit span, so no second mapping walk is needed.",
        "            if (!staged_buffer_mappings.Matches(",
        "                    *resources, [this](u64 address) {",
        "                        return gpu_memory->GpuToCpuAddress(address);",
        "                    }))",
        "                return false;",
        "            // Validate the live image/view slots under the same cache locks",
        "            // as writable buffers. A fence pin keeps a retired Vulkan object",
        "            // alive but does NOT make a recycled TextureCache slot its owner.",
        "            if (pinned_lifetime) {",
        "                if (!texture_cache.NativeChannelMatches(*kepler_compute, *gpu_memory))",
        "                    return false;",
        "                for (const auto& image : pinned_lifetime->images) {",
        "                    const auto id = texture_cache.ResolveNativePinnedImage(",
        "                        image.cache_view, image.image_pin, image.view_pin, image.is_written);",
        "                    const auto cpu = gpu_memory->GpuToCpuAddress(image.guest_gpu_address);",
        "                    if (!id || !cpu || *cpu != image.guest_cpu_address ||",
        "                        !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                            image.guest_gpu_address, image.guest_bytes,",
        "                            [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }))",
        "                        return false;",
        "                    if (packed_r16) {",
        "                        const auto& live_view = texture_cache.GetImageView(image.cache_view);",
        "                        const auto* backing = live_view.NativeBackingImage();",
        "                        if (!backing) return false;",
        "                        if (image.cache_view == packed_r16->cache_view) {",
        "                            if (!NativePackedR16Backing(live_view, device) ||",
        "                                backing->Handle() != packed_r16->original ||",
        "                                backing->gpu_addr != image.guest_gpu_address ||",
        "                                backing->cpu_addr != packed_r16->guest_cpu_address ||",
        "                                backing->guest_size_bytes != packed_r16->guest_bytes ||",
        "                                live_view.size.width / 2 != packed_r16->extent.width ||",
        "                                live_view.size.height != packed_r16->extent.height)",
        "                                return false;",
        "                        } else {",
        "                            const auto peer_cpu = gpu_memory->GpuToCpuAddress(backing->gpu_addr);",
        "                            if (!peer_cpu || *peer_cpu != backing->cpu_addr ||",
        "                                !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                                    backing->gpu_addr, backing->guest_size_bytes,",
        "                                    [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }) ||",
        "                                backing->Handle() == packed_r16->original ||",
        "                                packed_r16->Overlaps(*peer_cpu, backing->guest_size_bytes))",
        "                                return false;",
        "                        }",
        "                    }",
        "                    if (image.is_written &&",
        "                        std::find(native_written_images.begin(), native_written_images.end(), *id) ==",
        "                            native_written_images.end())",
        "                        native_written_images.push_back(*id);",
        "                }",
        "            }",
        "            // A packed surface is copied back in full. No descriptor may access an",
        "            // overlapping physical range through another image or buffer owner.",
        "            if (packed_r16) {",
        "                const auto disjoint = [&](u64 address, u32 bytes) {",
        "                    const auto cpu = gpu_memory->GpuToCpuAddress(address);",
        "                    return cpu && Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                        address, bytes, [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }) &&",
        "                        !packed_r16->Overlaps(*cpu, bytes);",
        "                };",
        "                for (const auto& uniform : resources->uniform_buffers)",
        "                    if (!disjoint(uniform.gpu_address, uniform.bytes)) return false;",
        "                for (const auto& storage : resources->storage_buffers)",
        "                    if (!disjoint(storage.gpu_address, storage.bytes)) return false;",
        "                for (const auto& texel : native_texels)",
        "                    if (!disjoint(texel.guest_gpu_address, texel.guest_bytes)) return false;",
        "                // Reject a repeated binding of the same view as well as a",
        "                // distinct view of the same backing image.",
        "                if (std::count_if(pinned_lifetime->images.begin(), pinned_lifetime->images.end(),",
        "                        [&](const auto& image) { return image.cache_view == packed_r16->cache_view; }) != 1)",
        "                    return false;",
        "            }",
        "            // Validate every writable VkBuffer BEFORE marking any guest",
        "            // page GPU-dirty. A null handle discovered on the Nth binding",
        "            // must not taint earlier buffers when no vkCmdDispatch exists.",
        "            for (const auto& storage : resources->storage_buffers) {",
        "                if (!storage.is_written) continue;",
        "                const auto [buffer, offset] = buffer_cache.ObtainBuffer(",
        "                    storage.gpu_address, storage.bytes,",
        "                    VideoCommon::ObtainBufferSynchronize::NoSynchronize,",
        "                    VideoCommon::ObtainBufferOperation::DoNothing);",
        "                if (!buffer || buffer->Handle() == VK_NULL_HANDLE)",
        "                    return false;",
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
        "                if (!buffer || buffer->Handle() == VK_NULL_HANDLE)",
        "                    return false;",
        "                static_cast<void>(offset);",
        "            }",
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
        "            }",
        "        }",
        "",
        "        const auto dim = launch.grid;",
        "        scheduler.Record([](vk::CommandBuffer cmdbuf) {",
        "            cmdbuf.PipelineBarrier(",
        "                vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
        "                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, COMPUTE_INPUT_BARRIER);",
        "        });",
        "        scheduler.Record([pipeline, dim, packed_r16](vk::CommandBuffer cmdbuf) {",
        "            if (!pipeline->IsBound()) return;",
        "            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, false);",
        "            cmdbuf.Dispatch(dim[0], dim[1], dim[2]);",
        "            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, true);",
        "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
        "                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);",
        "        });",
        "        // Publish only after the actual dispatch closure was accepted. CPU",
        "        // readback/invalidation cannot observe the queue without its dirty",
        "        // image ownership while texture_commit_lock remains held.",
        "        for (const auto id : native_written_images)",
        "            texture_cache.MarkModification(id);",
        "        if (texture_commit_lock.owns_lock())",
        "            texture_commit_lock.unlock();"
      ],
      "after": [
        "        std::vector<NativeComputeBufferBinding> staged_native_buffers;",
        "        {",
        "            std::scoped_lock lock{buffer_cache.mutex};",
        "            const std::span<const NativeComputeImageBinding> bindings =",
        "                pinned_lifetime",
        "                    ? std::span<const NativeComputeImageBinding>{pinned_lifetime->images}",
        "                    : std::span<const NativeComputeImageBinding>{};",
        "            if (!pipeline->ConfigureNative(",
        "                    *resources, *gpu_memory, scheduler, buffer_cache,",
        "                    bindings, native_texels, staged_native_buffers))",
        "                return false;",
        "        }",
        "        // ConfigureNative may have recorded descriptor closures already.",
        "        // Validate CBUF bytes one final time after staging; an inconsistent",
        "        // dispatch must retain its Vulkan owner until those commands retire.",
        "        bool current_after_staging = false;",
        "        try {",
        "            const auto after_binding = resource_owner->BuildResourcePlan(*compiled.info);",
        "            current_after_staging = after_binding &&",
        "                resources->SameBufferBindings(*after_binding);",
        "        } catch (...) {",
        "            // A guest CBUF may become unmapped while re-reading it. A failed",
        "            // read is a refused dispatch, never early pipeline destruction.",
        "        }",
        "        // A guest can remap CBUF/SSBO physical backing without altering",
        "        // the QMD descriptor bytes. Refuse the old Vulkan buffers BEFORE",
        "        // any native GPU-dirty write publication or vkCmdDispatch enqueue.",
        "        if (current_after_staging) {",
        "            current_after_staging = staged_buffer_mappings.Matches(",
        "                *resources, [this](u64 address) {",
        "                    return gpu_memory->GpuToCpuAddress(address);",
        "                });",
        "        }",
        "        // A guest can rewrite TIC/TSC after the shared TextureCache pinned",
        "        // the original view and while BufferCache stages its descriptors.",
        "        // The CBUF reread above cannot detect that race. Re-authenticate",
        "        // complete raw TIC/TSC records and channel identity once more AFTER",
        "        // staging, before any compute Dispatch is recorded. The outer",
        "        // texture mutex also preserves the scoped reentrant readback lease.",
        "        if (current_after_staging && staged_image_tables && staged_image_records) {",
        "            std::scoped_lock lock{texture_cache.mutex};",
        "            NativeTextureReadLockScope native_texture_read_scope{this};",
        "            const auto& live_regs = kepler_compute->regs;",
        "            current_after_staging = texture_cache.NativeChannelMatches(",
        "                    *kepler_compute, *gpu_memory) &&",
        "                staged_image_tables->SameRegisters(",
        "                    live_regs.tic.Address(), live_regs.tic.limit,",
        "                    live_regs.tsc.Address(), live_regs.tsc.limit,",
        "                    launch.linked_tsc) &&",
        "                staged_image_tables->MatchesSnapshot(",
        "                    *resources, *staged_image_records,",
        "                    [this](u64 address, void* bytes, std::size_t size) {",
        "                        return VideoCommon::ReadNs2GpuShader(",
        "                            gpu_memory, address, bytes, size);",
        "                    });",
        "            // Unchanged raw TIC/TSC words do not prove unchanged physical",
        "            // image contents. Recheck the full 4-KiB GMMU span and exact",
        "            // original CPU backing of every fence-owned VkImage before",
        "            // publishing any writable guest buffer side effects.",
        "            if (current_after_staging && pinned_lifetime) {",
        "                for (const auto& image : pinned_lifetime->images) {",
        "                    const auto cpu = gpu_memory->GpuToCpuAddress(",
        "                        image.guest_gpu_address);",
        "                    if (!cpu || *cpu != image.guest_cpu_address ||",
        "                        !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                            image.guest_gpu_address, image.guest_bytes,",
        "                            [this](u64 page) {",
        "                                return gpu_memory->GpuToCpuAddress(page);",
        "                            })) {",
        "                        current_after_staging = false;",
        "                        break;",
        "                    }",
        "                }",
        "            }",
        "        }",
        "        // Texel buffer VkBufferViews live in the shared BufferCache, not",
        "        // pinned VkImageViews. Reject same-VA GMMU remaps after staging.",
        "        // Storage writes are still not marked until ALL views pass.",
        "        if (current_after_staging) {",
        "            for (const auto& texel : native_texels) {",
        "                const auto cpu = gpu_memory->GpuToCpuAddress(texel.guest_gpu_address);",
        "                if (!cpu || *cpu != texel.guest_cpu_address ||",
        "                    !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                        texel.guest_gpu_address, texel.guest_bytes,",
        "                        [this](u64 page) {",
        "                            return gpu_memory->GpuToCpuAddress(page);",
        "                        })) {",
        "                    current_after_staging = false;",
        "                    break;",
        "                }",
        "            }",
        "        }",
        "        // SPIR-V compilation and descriptor staging can outlast a guest",
        "        // code rewrite without changing TIC, TSC or QMD CBUF metadata.",
        "        // Recheck the exact original Ampere words after image admission.",
        "        if (!current_after_staging ||",
        "            !captured.ComputeSourceMatches(",
        "                launch.program_address, VideoCommon::ReadNs2GpuShader,",
        "                gpu_memory) ||",
        "            !registry.IsComputeCurrent(kepler_compute, *ticket)) {",
        "            // Scope retirement also handles this rejection; do not release",
        "            // already recorded Vulkan descriptor-bind closures early.",
        "            return false;",
        "        }",
        "",
        "        // Deferred GPU write tracking is a commit, not descriptor staging.",
        "        // Rejecting a QMD because its guest CBUF or TIC/TSC changed must",
        "        // never tag unrelated guest RAM as GPU-written: a later CPU read",
        "        // could otherwise download stale Vulkan storage over newer CPU data.",
        "        // Keep the existing BufferCache lock and full 49-bit contiguous GMMU",
        "        // checks, but perform the side effect only after final authentication.",
        "        std::vector<VideoCommon::ImageId> native_written_images;",
        "        if (pinned_lifetime)",
        "            native_written_images.reserve(pinned_lifetime->images.size());",
        "        std::unique_lock texture_commit_lock{texture_cache.mutex, std::defer_lock};",
        "        std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};",
        "        {",
        "            if (pinned_lifetime)",
        "                std::lock(buffer_commit_lock, texture_commit_lock);",
        "            else",
        "                buffer_commit_lock.lock();",
        "            // A VA can stay mapped while a guest remaps its physical pages.",
        "            // Recheck the exact pre-staging backing here, under the commit",
        "            // lock, not merely contiguous coverage. Matches also validates",
        "            // the full 49-bit span, so no second mapping walk is needed.",
        "            if (!staged_buffer_mappings.Matches(",
        "                    *resources, [this](u64 address) {",
        "                        return gpu_memory->GpuToCpuAddress(address);",
        "                    }))",
        "                return false;",
        "            // Validate the live image/view slots under the same cache locks",
        "            // as writable buffers. A fence pin keeps a retired Vulkan object",
        "            // alive but does NOT make a recycled TextureCache slot its owner.",
        "            if (pinned_lifetime) {",
        "                if (!texture_cache.NativeChannelMatches(*kepler_compute, *gpu_memory))",
        "                    return false;",
        "                for (const auto& image : pinned_lifetime->images) {",
        "                    const auto id = texture_cache.ResolveNativePinnedImage(",
        "                        image.cache_view, image.image_pin, image.view_pin, image.is_written);",
        "                    const auto cpu = gpu_memory->GpuToCpuAddress(image.guest_gpu_address);",
        "                    if (!id || !cpu || *cpu != image.guest_cpu_address ||",
        "                        !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                            image.guest_gpu_address, image.guest_bytes,",
        "                            [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }))",
        "                        return false;",
        "                    if (packed_r16) {",
        "                        const auto& live_view = texture_cache.GetImageView(image.cache_view);",
        "                        const auto* backing = live_view.NativeBackingImage();",
        "                        if (!backing) return false;",
        "                        if (image.cache_view == packed_r16->cache_view) {",
        "                            if (!NativePackedR16Backing(live_view, device) ||",
        "                                backing->Handle() != packed_r16->original ||",
        "                                backing->gpu_addr != image.guest_gpu_address ||",
        "                                backing->cpu_addr != packed_r16->guest_cpu_address ||",
        "                                backing->guest_size_bytes != packed_r16->guest_bytes ||",
        "                                live_view.size.width / 2 != packed_r16->extent.width ||",
        "                                live_view.size.height != packed_r16->extent.height)",
        "                                return false;",
        "                        } else {",
        "                            const auto peer_cpu = gpu_memory->GpuToCpuAddress(backing->gpu_addr);",
        "                            if (!peer_cpu || *peer_cpu != backing->cpu_addr ||",
        "                                !Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                                    backing->gpu_addr, backing->guest_size_bytes,",
        "                                    [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }) ||",
        "                                backing->Handle() == packed_r16->original ||",
        "                                packed_r16->Overlaps(*peer_cpu, backing->guest_size_bytes))",
        "                                return false;",
        "                        }",
        "                    }",
        "                    if (image.is_written &&",
        "                        std::find(native_written_images.begin(), native_written_images.end(), *id) ==",
        "                            native_written_images.end())",
        "                        native_written_images.push_back(*id);",
        "                }",
        "            }",
        "            // A packed surface is copied back in full. No descriptor may access an",
        "            // overlapping physical range through another image or buffer owner.",
        "            if (packed_r16) {",
        "                const auto disjoint = [&](u64 address, u32 bytes) {",
        "                    const auto cpu = gpu_memory->GpuToCpuAddress(address);",
        "                    return cpu && Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "                        address, bytes, [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); }) &&",
        "                        !packed_r16->Overlaps(*cpu, bytes);",
        "                };",
        "                for (const auto& uniform : resources->uniform_buffers)",
        "                    if (!disjoint(uniform.gpu_address, uniform.bytes)) return false;",
        "                for (const auto& storage : resources->storage_buffers)",
        "                    if (!disjoint(storage.gpu_address, storage.bytes)) return false;",
        "                for (const auto& texel : native_texels)",
        "                    if (!disjoint(texel.guest_gpu_address, texel.guest_bytes)) return false;",
        "                // Reject a repeated binding of the same view as well as a",
        "                // distinct view of the same backing image.",
        "                if (std::count_if(pinned_lifetime->images.begin(), pinned_lifetime->images.end(),",
        "                        [&](const auto& image) { return image.cache_view == packed_r16->cache_view; }) != 1)",
        "                    return false;",
        "            }",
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
        "                        }))",
        "                    return false;",
        "                const auto [buffer, offset] =",
        "                    buffer_cache.LookupCPUBuffer(binding.physical, binding.bytes);",
        "                if (!buffer || buffer->IsFallback() || buffer->Handle() != binding.handle ||",
        "                    buffer->DeviceAddress() != binding.address || offset != binding.offset)",
        "                    return false;",
        "                buffer->MarkUsage(offset, binding.bytes);",
        "            }",
        "        }",
        "",
        "        const auto dim = launch.grid;",
        "        scheduler.Record([](vk::CommandBuffer cmdbuf) {",
        "            cmdbuf.PipelineBarrier(",
        "                vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,",
        "                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, COMPUTE_INPUT_BARRIER);",
        "        });",
        "        scheduler.Record([pipeline, dim, packed_r16](vk::CommandBuffer cmdbuf) {",
        "            if (!pipeline->IsBound()) return;",
        "            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, false);",
        "            cmdbuf.Dispatch(dim[0], dim[1], dim[2]);",
        "            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, true);",
        "            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
        "                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);",
        "        });",
        "        // Publish only after the actual dispatch closure was accepted. Both",
        "        // cache locks remain held: rejected submission never dirties RAM,",
        "        // and no lookup may allocate or change the validated VkBuffer.",
        "        for (const auto& binding : staged_native_buffers) {",
        "            if (binding.is_written)",
        "                buffer_cache.CommitRegisteredBufferWrite(binding.physical, binding.bytes);",
        "        }",
        "        for (const auto id : native_written_images)",
        "            texture_cache.MarkModification(id);",
        "        if (texture_commit_lock.owns_lock())",
        "            texture_commit_lock.unlock();",
        "        buffer_commit_lock.unlock();"
      ]
    }
  ],
  "vk_compute_pipeline_cost.cpp": [
    {
      "before_blob": "ae65e337b1a755b31011cbff228a8e697c0c3fd2",
      "after_blob": "9ec4059a344ab176fddf757b740c78af00014736",
      "start": 651,
      "before": [
        "    std::span<const NativeComputeTexelBinding> texels) {",
        "    // Exactly the shared NS1 descriptor layout: CBUF, SSBO, sampled texel,",
        "    // storage texel, sampled image, storage image. Native QMD3 owns guest",
        "    // addresses and the GPU fence; BufferCache owns VkBuffer/VkBufferView.",
        "    const size_t sampled = Shader::NumDescriptors(info.texture_descriptors);",
        "    const size_t storage = Shader::NumDescriptors(info.image_descriptors);",
        "    const size_t sampled_texel = Shader::NumDescriptors(info.texture_buffer_descriptors);",
        "    const size_t storage_texel = Shader::NumDescriptors(info.image_buffer_descriptors);",
        "    const bool with_images = !images.empty() || !texels.empty();",
        "    if (!resources.HasResolvedGpuBufferBindings() ||",
        "        resources.requires_tic_tsc != with_images ||",
        "        texels.size() != sampled_texel + storage_texel ||",
        "        images.size() != sampled + storage ||",
        "        resources.uniform_buffers.size() + resources.storage_buffers.size() +",
        "            images.size() + texels.size() != num_descriptor_entries)",
        "        return false;",
        "    // Shared SPIR-V global load/store masks NVN SSBO addresses to this",
        "    // physical device's alignment. Reject a native QMD record whose",
        "    // BufferCache base would differ from the address seen in the shader.",
        "    // This also checks the 1:1 reflected NVN-used slot layout and rejects",
        "    // missing/unknown-size backing. NS1 Configure is untouched.",
        "    if (resources.uses_global_memory &&",
        "        (!device.IsShaderInt64Supported() ||",
        "         !Shader::Ampere::NativeQmdGlobalMemoryLayoutMatches(",
        "             info, resources, device.GetStorageBufferAlignment())))",
        "        return false;",
        "    for (size_t i = 0; i < images.size(); ++i) {",
        "        const auto& image = images[i];",
        "        const bool expected_storage = i >= sampled;",
        "        if (!image.view || !image.image_pin || !image.view_pin ||",
        "            !image.guest_gpu_address || !image.guest_bytes ||",
        "            image.storage != expected_storage ||",
        "            (!expected_storage && (!image.sampler || !image.sampler_pin)) ||",
        "            (expected_storage && image.sampler != VK_NULL_HANDLE))",
        "            return false;",
        "    }",
        "    // Refuse a mismatched TIC-backed texel span before allocating a Vulkan",
        "    // descriptor. Only buffer-mode TIC views can arrive through this path.",
        "    for (size_t i = 0; i < texels.size(); ++i) {",
        "        const auto& texel = texels[i];",
        "        if (!texel.guest_gpu_address || !texel.guest_bytes ||",
        "            texel.format == VideoCore::Surface::PixelFormat::Invalid ||",
        "            texel.storage != (i >= sampled_texel))",
        "            return false;",
        "    }",
        "    // Never bind the wrong bank. Layout order is fixed by the compiled SPIR-V",
        "    // descriptor vectors; QMD CBUF bank indices are not contiguous in general.",
        "    size_t uniform_pos{};",
        "    for (const auto& entry : info.constant_buffer_descriptors) {",
        "        for (u32 n = 0; n < entry.count; ++n) {",
        "            if (uniform_pos >= resources.uniform_buffers.size() ||",
        "                resources.uniform_buffers[uniform_pos++].qmd_index != entry.index + n)",
        "                return false;",
        "        }",
        "    }",
        "    if (uniform_pos != resources.uniform_buffers.size())",
        "        return false;",
        "    // Match the same flattened SPIR-V layout used by Switch 1. Native GPU",
        "    // VA mapping/epoch safety still belongs to its QMD3 owner below.",
        "    size_t storage_count{};",
        "    const bool native_layout_valid = ComputeStorageLayout::ForEach(",
        "        info.storage_buffers_descriptors,",
        "        static_cast<u32>(resources.storage_buffers.size()),",
        "        [&](u32 index, u32, u32, bool writable) {",
        "            ++storage_count;",
        "            return resources.storage_buffers[index].is_written == writable;",
        "        });",
        "    if (!native_layout_valid || storage_count != resources.storage_buffers.size() ||",
        "        storage_count > device.GetMaxPerStageDescriptorStorageBuffers() ||",
        "        storage_count > device.GetMaxDescriptorSetStorageBuffers())",
        "        return false;",
        "    for (const auto& buffer : resources.storage_buffers) {",
        "        if (buffer.bytes > device.GetMaxStorageBufferRange())",
        "            return false;",
        "    }",
        "",
        "    // CBUF/SSBO and TIC images share ONE 49-bit GMMU admission policy.",
        "    // Only physically contiguous full spans are admitted; sparse mappings",
        "    // must be handled by their dedicated residency owner, never guessed.",
        "    const auto mapped = [&](u64 addr, u32 bytes) {",
        "        return Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "            addr, bytes, [&](u64 page) {",
        "                return gpu_memory.GpuToCpuAddress(page);",
        "            });",
        "    };",
        "    if (!resources.ValidateGpuBufferMappings(mapped))",
        "        return false;",
        "    for (const auto& texel : texels) {",
        "        const auto cpu = gpu_memory.GpuToCpuAddress(texel.guest_gpu_address);",
        "        if (!cpu || *cpu != texel.guest_cpu_address ||",
        "            !mapped(texel.guest_gpu_address, texel.guest_bytes))",
        "            return false;",
        "    }",
        "",
        "    // Avoid declaring a pending asynchronous pipeline successful. Unlike the",
        "    // NS1 path, this experimental path fails closed if driver creation failed.",
        "    {",
        "        std::unique_lock lock{build_mutex};",
        "        build_condvar.wait(lock, [this] {",
        "            return is_built.load(std::memory_order_acquire);",
        "        });",
        "        // A successful native QMD3 dispatch must have both the Vulkan",
        "        // pipeline layout and every required descriptor-set layout. The",
        "        // recorded lambda would otherwise silently skip descriptor binding",
        "        // while the renderer could still mark guest SSBOs as GPU-written.",
        "        // Empty shaders are allowed to omit a descriptor-set layout.",
        "        if (!pipeline || !pipeline_layout ||",
        "            (num_descriptor_entries && !descriptor_set_layout))",
        "            return false;",
        "    }",
        "",
        "    struct BoundBuffer {",
        "        VkBuffer handle{};",
        "        VkDeviceAddress address{};",
        "        VkDeviceSize offset{};",
        "        u32 bytes{};",
        "        u64 gpu{};",
        "        DAddr physical{};",
        "    };",
        "    std::vector<BoundBuffer> staged;",
        "    std::vector<BoundBuffer> staged_texels;",
        "    staged.reserve(resources.uniform_buffers.size() + resources.storage_buffers.size());",
        "    staged_texels.reserve(texels.size());",
        "    const auto resolve = [&](u64 address, u32 size, std::vector<BoundBuffer>& output) {",
        "        const auto cpu = gpu_memory.GpuToCpuAddress(address);",
        "        if (!cpu || !mapped(address, size)) {",
        "            return false;",
        "        }",
        "        auto [buffer, offset] = buffer_cache.ObtainBuffer(",
        "            address, size, VideoCommon::ObtainBufferSynchronize::FullSynchronize,",
        "            VideoCommon::ObtainBufferOperation::DoNothing);",
        "        if (!buffer || buffer->IsFallback() || buffer->Handle() == VK_NULL_HANDLE ||",
        "            size == 0 || !buffer->IsInBounds(*cpu, size) ||",
        "            offset != *cpu - buffer->CpuAddr() ||",
        "            (uses_descriptor_buffer && buffer->DeviceAddress() == 0)) {",
        "            return false;",
        "        }",
        "        buffer->MarkUsage(offset, size);",
        "        output.push_back({buffer->Handle(), buffer->DeviceAddress(),",
        "                          offset, size, address, *cpu});",
        "        return true;",
        "    };",
        "    bool ready = false;",
        "    // A later CBUF, SSBO or TIC-backed buffer may merge the owner acquired",
        "    // earlier in this same dispatch. Resolve ALL of them in one transaction",
        "    // and repeat the complete plan after any cache deletion. Store handles,",
        "    // never pointers into SlotVector (its storage may also relocate on insert).",
        "    buffer_cache.BufferOperations([&] {",
        "        staged.clear();",
        "        staged_texels.clear();",
        "        ready = resources.StageVulkanBufferBindings(",
        "            mapped,",
        "            [&](u32, u32, u64 address, u32 size) {",
        "                return resolve(address, size, staged);",
        "            },",
        "            [&](u32, u64 address, u32 size, bool) {",
        "                return resolve(address, size, staged);",
        "            },",
        "            [&] { staged.clear(); }, with_images);",
        "        if (!ready) {",
        "            return;",
        "        }",
        "        for (const auto& texel : texels) {",
        "            const auto cpu = gpu_memory.GpuToCpuAddress(texel.guest_gpu_address);",
        "            if (!cpu || *cpu != texel.guest_cpu_address ||",
        "                !resolve(texel.guest_gpu_address, texel.guest_bytes, staged_texels) ||",
        "                staged_texels.back().offset > u64{~u32{0}}) {",
        "                ready = false;",
        "                return;",
        "            }",
        "        }",
        "    });",
        "    if (!ready || staged.size() !=",
        "                      num_descriptor_entries - images.size() - texels.size() ||",
        "        staged_texels.size() != texels.size()) {",
        "        return false;",
        "    }",
        "    // Reauthenticate the actual final owner, not merely GMMU continuity.",
        "    // No new buffer acquisition or descriptor allocation can repair a stale",
        "    // staged handle after publication. This lookup is strictly non-allocating.",
        "    const auto stable_owner = [&](const BoundBuffer& item) -> Buffer* {",
        "        const auto physical = gpu_memory.GpuToCpuAddress(item.gpu);",
        "        if (!physical || *physical != item.physical || !mapped(item.gpu, item.bytes)) {",
        "            return nullptr;",
        "        }",
        "        const auto [buffer, offset] = buffer_cache.LookupCPUBuffer(*physical, item.bytes);",
        "        if (!buffer || buffer->IsFallback() || buffer->Handle() != item.handle ||",
        "            buffer->DeviceAddress() != item.address || offset != item.offset) {",
        "            return nullptr;",
        "        }",
        "        return buffer;",
        "    };",
        "    if (!resources.ValidateGpuBufferMappings(mapped)) {",
        "        return false;",
        "    }",
        "    for (const auto& item : staged) {",
        "        if (!stable_owner(item)) return false;",
        "    }",
        "    for (const auto& item : staged_texels) {",
        "        if (!stable_owner(item)) return false;",
        "    }",
        "",
        "    VkDeviceSize descriptor_buffer_offset{};",
        "    u32 descriptor_buffer_chunk{};",
        "    u8* descriptor_buffer_host{};",
        "    if (uses_descriptor_buffer) {",
        "        const DescriptorBufferRing::Allocation allocation{",
        "            descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};",
        "        if (!allocation.host)",
        "            return false;",
        "        descriptor_buffer_offset = allocation.offset;",
        "        descriptor_buffer_chunk = allocation.chunk;",
        "        descriptor_buffer_host = allocation.host;",
        "    }",
        "    // Match the optimized Switch 1 path: an empty native shader does not",
        "    // acquire the legacy 1024-entry reservation or wait on a GPU worker",
        "    // while BufferCache::mutex is held by the rasterizer.",
        "    if (num_descriptor_entries == 0) {",
        "        guest_descriptor_queue.AcquireKnownEmpty(uses_descriptor_buffer);",
        "    } else {",
        "        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,",
        "                                       uses_descriptor_buffer);",
        "    }",
        "    for (const auto& item : staged) {",
        "        guest_descriptor_queue.AddBuffer(item.handle, item.address,",
        "                                         item.offset, item.bytes);",
        "    }",
        "    // Texel views use the exact owner from the stable acquisition pass.",
        "    // No ObtainBuffer call is permitted after CBUF/SSBO descriptor staging.",
        "    for (size_t i = 0; i < staged_texels.size(); ++i) {",
        "        const auto& item = staged_texels[i];",
        "        Buffer* const buffer = stable_owner(item);",
        "        if (!buffer) return false;",
        "        buffer_cache.runtime.BindTextureBuffer(",
        "            *buffer, static_cast<u32>(item.offset), item.bytes, texels[i].format);",
        "    }",
        "    // Match SPIR-V descriptor order: sampled then storage images after",
        "    // CBUF/SSBO and texel buffers. Image owners survive until GPU fence.",
        "    for (const auto& item : images) {",
        "        if (item.storage)",
        "            guest_descriptor_queue.AddImage(item.view);",
        "        else",
        "            guest_descriptor_queue.AddSampledImage(item.view, item.sampler);",
        "    }",
        "    // Do not mark any guest SSBO written yet. The renderer has not checked",
        "    // whether the mutable QMD CBUF and TIC/TSC records still match their",
        "    // capture after descriptor staging. It commits write tracking only",
        "    // after that final check, immediately before recording vkCmdDispatch.",
        "",
        "    if (guest_descriptor_queue.UpdateCount() != num_descriptor_entries) {",
        "        LOG_CRITICAL(Render_Vulkan, \"Native compute descriptor count mismatch: expected {}, got {}\",",
        "                     num_descriptor_entries, guest_descriptor_queue.UpdateCount());",
        "        return false;",
        "    }",
        "    const DescriptorUpdateEntry* const data = guest_descriptor_queue.UpdateData();",
        "    const bool bind_descriptor_buffer =",
        "        uses_descriptor_buffer &&",
        "        scheduler.UpdateDescriptorBufferChunk(descriptor_buffer_chunk);",
        "    if (uses_descriptor_buffer) {",
        "        // The ring owns this exact mapped allocation until GPU retirement.",
        "        WriteDescriptorBuffer(device, descriptor_buffer_layout,",
        "                              data, descriptor_buffer_host);",
        "    }",
        "    scheduler.Record([this, data, descriptor_buffer_offset,",
        "                      descriptor_buffer_chunk, bind_descriptor_buffer](",
        "                         vk::CommandBuffer cmdbuf) {",
        "        if (!pipeline) return;",
        "        if (bind_descriptor_buffer) {",
        "            cmdbuf.BindDescriptorBuffersEXT(",
        "                descriptor_buffer_ring.BindingInfo(descriptor_buffer_chunk));",
        "        }",
        "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
        "        if (!descriptor_set_layout) return;",
        "        if (uses_descriptor_buffer) {",
        "            // The wrapper expects a typed u32 descriptor-binding index;",
        "            // an int literal selects the generic vk::Span constructor.",
        "            const u32 buffer_index{};",
        "            cmdbuf.SetDescriptorBufferOffsetsEXT(",
        "                VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,",
        "                0, buffer_index, descriptor_buffer_offset);",
        "        } else if (uses_push_descriptor) {",
        "            cmdbuf.PushDescriptorSetWithTemplateKHR(",
        "                *descriptor_update_template, *pipeline_layout, 0, data);",
        "        } else {",
        "            const VkDescriptorSet descriptor_set{descriptor_allocator.Commit()};",
        "            device.GetLogical().UpdateDescriptorSet(",
        "                descriptor_set, *descriptor_update_template, data);",
        "            cmdbuf.BindDescriptorSets(",
        "                VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,",
        "                0, descriptor_set, nullptr);",
        "        }",
        "    });"
      ],
      "after": [
        "    std::span<const NativeComputeTexelBinding> texels,",
        "    std::vector<NativeComputeBufferBinding>& buffer_bindings) {",
        "    buffer_bindings.clear();",
        "    // Exactly the shared NS1 descriptor layout: CBUF, SSBO, sampled texel,",
        "    // storage texel, sampled image, storage image. Native QMD3 owns guest",
        "    // addresses and the GPU fence; BufferCache owns VkBuffer/VkBufferView.",
        "    const size_t sampled = Shader::NumDescriptors(info.texture_descriptors);",
        "    const size_t storage = Shader::NumDescriptors(info.image_descriptors);",
        "    const size_t sampled_texel = Shader::NumDescriptors(info.texture_buffer_descriptors);",
        "    const size_t storage_texel = Shader::NumDescriptors(info.image_buffer_descriptors);",
        "    const bool with_images = !images.empty() || !texels.empty();",
        "    if (!resources.HasResolvedGpuBufferBindings() ||",
        "        resources.requires_tic_tsc != with_images ||",
        "        texels.size() != sampled_texel + storage_texel ||",
        "        images.size() != sampled + storage ||",
        "        resources.uniform_buffers.size() + resources.storage_buffers.size() +",
        "            images.size() + texels.size() != num_descriptor_entries)",
        "        return false;",
        "    // Shared SPIR-V global load/store masks NVN SSBO addresses to this",
        "    // physical device's alignment. Reject a native QMD record whose",
        "    // BufferCache base would differ from the address seen in the shader.",
        "    // This also checks the 1:1 reflected NVN-used slot layout and rejects",
        "    // missing/unknown-size backing. NS1 Configure is untouched.",
        "    if (resources.uses_global_memory &&",
        "        (!device.IsShaderInt64Supported() ||",
        "         !Shader::Ampere::NativeQmdGlobalMemoryLayoutMatches(",
        "             info, resources, device.GetStorageBufferAlignment())))",
        "        return false;",
        "    for (size_t i = 0; i < images.size(); ++i) {",
        "        const auto& image = images[i];",
        "        const bool expected_storage = i >= sampled;",
        "        if (!image.view || !image.image_pin || !image.view_pin ||",
        "            !image.guest_gpu_address || !image.guest_bytes ||",
        "            image.storage != expected_storage ||",
        "            (!expected_storage && (!image.sampler || !image.sampler_pin)) ||",
        "            (expected_storage && image.sampler != VK_NULL_HANDLE))",
        "            return false;",
        "    }",
        "    // Refuse a mismatched TIC-backed texel span before allocating a Vulkan",
        "    // descriptor. Only buffer-mode TIC views can arrive through this path.",
        "    for (size_t i = 0; i < texels.size(); ++i) {",
        "        const auto& texel = texels[i];",
        "        if (!texel.guest_gpu_address || !texel.guest_bytes ||",
        "            texel.format == VideoCore::Surface::PixelFormat::Invalid ||",
        "            texel.storage != (i >= sampled_texel))",
        "            return false;",
        "    }",
        "    // Never bind the wrong bank. Layout order is fixed by the compiled SPIR-V",
        "    // descriptor vectors; QMD CBUF bank indices are not contiguous in general.",
        "    size_t uniform_pos{};",
        "    for (const auto& entry : info.constant_buffer_descriptors) {",
        "        for (u32 n = 0; n < entry.count; ++n) {",
        "            if (uniform_pos >= resources.uniform_buffers.size() ||",
        "                resources.uniform_buffers[uniform_pos++].qmd_index != entry.index + n)",
        "                return false;",
        "        }",
        "    }",
        "    if (uniform_pos != resources.uniform_buffers.size())",
        "        return false;",
        "    // Match the same flattened SPIR-V layout used by Switch 1. Native GPU",
        "    // VA mapping/epoch safety still belongs to its QMD3 owner below.",
        "    size_t storage_count{};",
        "    const bool native_layout_valid = ComputeStorageLayout::ForEach(",
        "        info.storage_buffers_descriptors,",
        "        static_cast<u32>(resources.storage_buffers.size()),",
        "        [&](u32 index, u32, u32, bool writable) {",
        "            ++storage_count;",
        "            return resources.storage_buffers[index].is_written == writable;",
        "        });",
        "    if (!native_layout_valid || storage_count != resources.storage_buffers.size() ||",
        "        storage_count > device.GetMaxPerStageDescriptorStorageBuffers() ||",
        "        storage_count > device.GetMaxDescriptorSetStorageBuffers())",
        "        return false;",
        "    for (const auto& buffer : resources.storage_buffers) {",
        "        if (buffer.bytes > device.GetMaxStorageBufferRange())",
        "            return false;",
        "    }",
        "",
        "    // CBUF/SSBO and TIC images share ONE 49-bit GMMU admission policy.",
        "    // Only physically contiguous full spans are admitted; sparse mappings",
        "    // must be handled by their dedicated residency owner, never guessed.",
        "    const auto mapped = [&](u64 addr, u32 bytes) {",
        "        return Shader::Ampere::NativeQmdContiguousGpuSpan(",
        "            addr, bytes, [&](u64 page) {",
        "                return gpu_memory.GpuToCpuAddress(page);",
        "            });",
        "    };",
        "    if (!resources.ValidateGpuBufferMappings(mapped))",
        "        return false;",
        "    for (const auto& texel : texels) {",
        "        const auto cpu = gpu_memory.GpuToCpuAddress(texel.guest_gpu_address);",
        "        if (!cpu || *cpu != texel.guest_cpu_address ||",
        "            !mapped(texel.guest_gpu_address, texel.guest_bytes))",
        "            return false;",
        "    }",
        "",
        "    // Avoid declaring a pending asynchronous pipeline successful. Unlike the",
        "    // NS1 path, this experimental path fails closed if driver creation failed.",
        "    {",
        "        std::unique_lock lock{build_mutex};",
        "        build_condvar.wait(lock, [this] {",
        "            return is_built.load(std::memory_order_acquire);",
        "        });",
        "        // A successful native QMD3 dispatch must have both the Vulkan",
        "        // pipeline layout and every required descriptor-set layout. The",
        "        // recorded lambda would otherwise silently skip descriptor binding",
        "        // while the renderer could still mark guest SSBOs as GPU-written.",
        "        // Empty shaders are allowed to omit a descriptor-set layout.",
        "        if (!pipeline || !pipeline_layout ||",
        "            (num_descriptor_entries && !descriptor_set_layout))",
        "            return false;",
        "    }",
        "",
        "    using BoundBuffer = NativeComputeBufferBinding;",
        "    std::vector<BoundBuffer> staged;",
        "    std::vector<BoundBuffer> staged_texels;",
        "    staged.reserve(resources.uniform_buffers.size() + resources.storage_buffers.size());",
        "    staged_texels.reserve(texels.size());",
        "    const auto resolve = [&](u64 address, u32 size, bool written,",
        "                             std::vector<BoundBuffer>& output) {",
        "        const auto cpu = gpu_memory.GpuToCpuAddress(address);",
        "        if (!cpu || !mapped(address, size)) {",
        "            return false;",
        "        }",
        "        auto [buffer, offset] = buffer_cache.ObtainBuffer(",
        "            address, size, VideoCommon::ObtainBufferSynchronize::FullSynchronize,",
        "            VideoCommon::ObtainBufferOperation::DoNothing);",
        "        if (!buffer || buffer->IsFallback() || buffer->Handle() == VK_NULL_HANDLE ||",
        "            size == 0 || !buffer->IsInBounds(*cpu, size) ||",
        "            offset != *cpu - buffer->CpuAddr() ||",
        "            (uses_descriptor_buffer && buffer->DeviceAddress() == 0)) {",
        "            return false;",
        "        }",
        "        buffer->MarkUsage(offset, size);",
        "        output.push_back({buffer->Handle(), buffer->DeviceAddress(),",
        "                          offset, size, address, *cpu, written});",
        "        return true;",
        "    };",
        "    bool ready = false;",
        "    // A later CBUF, SSBO or TIC-backed buffer may merge the owner acquired",
        "    // earlier in this same dispatch. Resolve ALL of them in one transaction",
        "    // and repeat the complete plan after any cache deletion. Store handles,",
        "    // never pointers into SlotVector (its storage may also relocate on insert).",
        "    buffer_cache.BufferOperations([&] {",
        "        staged.clear();",
        "        staged_texels.clear();",
        "        ready = resources.StageVulkanBufferBindings(",
        "            mapped,",
        "            [&](u32, u32, u64 address, u32 size) {",
        "                return resolve(address, size, false, staged);",
        "            },",
        "            [&](u32, u64 address, u32 size, bool written) {",
        "                return resolve(address, size, written, staged);",
        "            },",
        "            [&] { staged.clear(); }, with_images);",
        "        if (!ready) {",
        "            return;",
        "        }",
        "        for (const auto& texel : texels) {",
        "            const auto cpu = gpu_memory.GpuToCpuAddress(texel.guest_gpu_address);",
        "            if (!cpu || *cpu != texel.guest_cpu_address ||",
        "                !resolve(texel.guest_gpu_address, texel.guest_bytes, texel.is_written, staged_texels) ||",
        "                staged_texels.back().offset > u64{~u32{0}}) {",
        "                ready = false;",
        "                return;",
        "            }",
        "        }",
        "    });",
        "    if (!ready || staged.size() !=",
        "                      num_descriptor_entries - images.size() - texels.size() ||",
        "        staged_texels.size() != texels.size()) {",
        "        return false;",
        "    }",
        "    // Reauthenticate the actual final owner, not merely GMMU continuity.",
        "    // No new buffer acquisition or descriptor allocation can repair a stale",
        "    // staged handle after publication. This lookup is strictly non-allocating.",
        "    const auto stable_owner = [&](const BoundBuffer& item) -> Buffer* {",
        "        const auto physical = gpu_memory.GpuToCpuAddress(item.gpu);",
        "        if (!physical || *physical != item.physical || !mapped(item.gpu, item.bytes)) {",
        "            return nullptr;",
        "        }",
        "        const auto [buffer, offset] = buffer_cache.LookupCPUBuffer(*physical, item.bytes);",
        "        if (!buffer || buffer->IsFallback() || buffer->Handle() != item.handle ||",
        "            buffer->DeviceAddress() != item.address || offset != item.offset) {",
        "            return nullptr;",
        "        }",
        "        return buffer;",
        "    };",
        "    if (!resources.ValidateGpuBufferMappings(mapped)) {",
        "        return false;",
        "    }",
        "    for (const auto& item : staged) {",
        "        if (!stable_owner(item)) return false;",
        "    }",
        "    for (const auto& item : staged_texels) {",
        "        if (!stable_owner(item)) return false;",
        "    }",
        "",
        "    std::vector<NativeComputeBufferBinding> accepted;",
        "    accepted.reserve(staged.size() + staged_texels.size());",
        "    accepted.insert(accepted.end(), staged.begin(), staged.end());",
        "    accepted.insert(accepted.end(), staged_texels.begin(), staged_texels.end());",
        "",
        "    VkDeviceSize descriptor_buffer_offset{};",
        "    u32 descriptor_buffer_chunk{};",
        "    u8* descriptor_buffer_host{};",
        "    if (uses_descriptor_buffer) {",
        "        const DescriptorBufferRing::Allocation allocation{",
        "            descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};",
        "        if (!allocation.host)",
        "            return false;",
        "        descriptor_buffer_offset = allocation.offset;",
        "        descriptor_buffer_chunk = allocation.chunk;",
        "        descriptor_buffer_host = allocation.host;",
        "    }",
        "    // Match the optimized Switch 1 path: an empty native shader does not",
        "    // acquire the legacy 1024-entry reservation or wait on a GPU worker",
        "    // while BufferCache::mutex is held by the rasterizer.",
        "    if (num_descriptor_entries == 0) {",
        "        guest_descriptor_queue.AcquireKnownEmpty(uses_descriptor_buffer);",
        "    } else {",
        "        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,",
        "                                       uses_descriptor_buffer);",
        "    }",
        "    for (const auto& item : staged) {",
        "        guest_descriptor_queue.AddBuffer(item.handle, item.address,",
        "                                         item.offset, item.bytes);",
        "    }",
        "    // Texel views use the exact owner from the stable acquisition pass.",
        "    // No ObtainBuffer call is permitted after CBUF/SSBO descriptor staging.",
        "    for (size_t i = 0; i < staged_texels.size(); ++i) {",
        "        const auto& item = staged_texels[i];",
        "        Buffer* const buffer = stable_owner(item);",
        "        if (!buffer) return false;",
        "        buffer_cache.runtime.BindTextureBuffer(",
        "            *buffer, static_cast<u32>(item.offset), item.bytes, texels[i].format);",
        "    }",
        "    // Match SPIR-V descriptor order: sampled then storage images after",
        "    // CBUF/SSBO and texel buffers. Image owners survive until GPU fence.",
        "    for (const auto& item : images) {",
        "        if (item.storage)",
        "            guest_descriptor_queue.AddImage(item.view);",
        "        else",
        "            guest_descriptor_queue.AddSampledImage(item.view, item.sampler);",
        "    }",
        "    // Do not mark any guest SSBO written yet. The renderer has not checked",
        "    // whether the mutable QMD CBUF and TIC/TSC records still match their",
        "    // capture after descriptor staging. It commits write tracking only",
        "    // after that final check, immediately before recording vkCmdDispatch.",
        "",
        "    if (guest_descriptor_queue.UpdateCount() != num_descriptor_entries) {",
        "        LOG_CRITICAL(Render_Vulkan, \"Native compute descriptor count mismatch: expected {}, got {}\",",
        "                     num_descriptor_entries, guest_descriptor_queue.UpdateCount());",
        "        return false;",
        "    }",
        "    const DescriptorUpdateEntry* const data = guest_descriptor_queue.UpdateData();",
        "    const bool bind_descriptor_buffer =",
        "        uses_descriptor_buffer &&",
        "        scheduler.UpdateDescriptorBufferChunk(descriptor_buffer_chunk);",
        "    if (uses_descriptor_buffer) {",
        "        // The ring owns this exact mapped allocation until GPU retirement.",
        "        WriteDescriptorBuffer(device, descriptor_buffer_layout,",
        "                              data, descriptor_buffer_host);",
        "    }",
        "    scheduler.Record([this, data, descriptor_buffer_offset,",
        "                      descriptor_buffer_chunk, bind_descriptor_buffer](",
        "                         vk::CommandBuffer cmdbuf) {",
        "        if (!pipeline) return;",
        "        if (bind_descriptor_buffer) {",
        "            cmdbuf.BindDescriptorBuffersEXT(",
        "                descriptor_buffer_ring.BindingInfo(descriptor_buffer_chunk));",
        "        }",
        "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
        "        if (!descriptor_set_layout) return;",
        "        if (uses_descriptor_buffer) {",
        "            // The wrapper expects a typed u32 descriptor-binding index;",
        "            // an int literal selects the generic vk::Span constructor.",
        "            const u32 buffer_index{};",
        "            cmdbuf.SetDescriptorBufferOffsetsEXT(",
        "                VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,",
        "                0, buffer_index, descriptor_buffer_offset);",
        "        } else if (uses_push_descriptor) {",
        "            cmdbuf.PushDescriptorSetWithTemplateKHR(",
        "                *descriptor_update_template, *pipeline_layout, 0, data);",
        "        } else {",
        "            const VkDescriptorSet descriptor_set{descriptor_allocator.Commit()};",
        "            device.GetLogical().UpdateDescriptorSet(",
        "                descriptor_set, *descriptor_update_template, data);",
        "            cmdbuf.BindDescriptorSets(",
        "                VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,",
        "                0, descriptor_set, nullptr);",
        "        }",
        "    });",
        "    buffer_bindings = std::move(accepted);"
      ]
    }
  ],
  "vk_compute_pipeline.h": [
    {
      "before_blob": "2d8fd3e7a2ce653127375bc6dec0c7f27ff7a8bc",
      "after_blob": "5f2c2de21e7136f08992efb590430c8cacfacfd7",
      "start": 46,
      "before": [
        "struct NativeComputeTexelBinding {",
        "    u64 guest_gpu_address{};",
        "    u64 guest_cpu_address{};",
        "    u32 guest_bytes{};",
        "    VideoCore::Surface::PixelFormat format{VideoCore::Surface::PixelFormat::Invalid};",
        "    bool storage{};",
        "    bool is_written{};",
        "};",
        "struct NativeComputeImageBinding {",
        "    VkImageView view{VK_NULL_HANDLE};",
        "    VkSampler sampler{VK_NULL_HANDLE};",
        "    bool storage{};",
        "    bool is_written{};",
        "    VideoCommon::ImageViewId cache_view{};",
        "    // Authenticated guest TIC layout, pinned to the exact physical mapping.",
        "    // Metadata is revalidated after Vulkan descriptor staging.",
        "    u64 guest_gpu_address{};",
        "    u64 guest_cpu_address{};",
        "    u32 guest_bytes{};",
        "    std::shared_ptr<u8> image_pin;",
        "    std::shared_ptr<u8> view_pin;",
        "    std::shared_ptr<u8> sampler_pin;",
        "};",
        "#endif",
        "",
        "class ComputePipeline {",
        "public:",
        "    explicit ComputePipeline(const Device& device, Scheduler& scheduler, vk::PipelineCache& pipeline_cache,",
        "                             DescriptorPool& descriptor_pool,",
        "                             GuestDescriptorQueue& guest_descriptor_queue,",
        "                             DescriptorBufferRing& descriptor_buffer_ring,",
        "                             Common::ThreadWorker* thread_worker,",
        "                             PipelineStatistics* pipeline_statistics,",
        "                             VideoCore::ShaderNotify* shader_notify, const Shader::Info& info,",
        "                             vk::ShaderModule spv_module, u64 shader_hash);",
        "",
        "    ComputePipeline& operator=(ComputePipeline&&) noexcept = delete;",
        "    ComputePipeline(ComputePipeline&&) noexcept = delete;",
        "",
        "    ComputePipeline& operator=(const ComputePipeline&) = delete;",
        "    ComputePipeline(const ComputePipeline&) = delete;",
        "",
        "    [[nodiscard]] bool Configure(Tegra::Engines::KeplerCompute& kepler_compute,",
        "                                 Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,",
        "                                 BufferCache& buffer_cache, TextureCache& texture_cache);",
        "",
        "#ifdef PS5_NATIVE",
        "    // Called on the GPU owner before the paired buffer/texture cache locks.",
        "    void PreflightDescriptorScratch();",
        "    // Set before publication from PipelineCache; read by the FIFO GPU callback.",
        "    void SetDiagnosticCacheKeyHash(u64 hash) noexcept { diagnostic_cache_key_hash = hash; }",
        "    [[nodiscard]] bool HasDescriptorEntries() const noexcept {",
        "        return num_descriptor_entries != 0;",
        "    }",
        "    [[nodiscard]] bool CanUseDescriptorBuffer() const noexcept {",
        "        return uses_descriptor_buffer;",
        "    }",
        "    [[nodiscard]] size_t DescriptorEntryReservation() const noexcept {",
        "        return num_descriptor_entries != 0 ? num_descriptor_entries : 0x400;",
        "    }",
        "    [[nodiscard]] VkDeviceSize DescriptorRingPreflightSize() const noexcept {",
        "        // Only pre-drain guaranteed allocations; same-size changed data",
        "        // retains Allocate's normal fallback inside Configure.",
        "        return uses_descriptor_buffer &&",
        "                       (!last_descriptor_buffer_valid ||",
        "                        last_descriptor_buffer_generation !=",
        "                            descriptor_buffer_ring.CurrentGeneration() ||",
        "                        last_descriptor_payload.size() != num_descriptor_entries)",
        "                   ? descriptor_buffer_layout.size : 0;",
        "    }",
        "#endif",
        "#ifdef PS5_NATIVE",
        "    [[nodiscard]] bool ConfigureNative(",
        "        const Shader::Ampere::NativeQmdResourcePlan& resources,",
        "        Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,",
        "        BufferCache& buffer_cache,",
        "        std::span<const NativeComputeImageBinding> images,",
        "        std::span<const NativeComputeTexelBinding> texels);"
      ],
      "after": [
        "struct NativeComputeBufferBinding {",
        "    VkBuffer handle{};",
        "    VkDeviceAddress address{};",
        "    VkDeviceSize offset{};",
        "    u32 bytes{};",
        "    u64 gpu{};",
        "    DAddr physical{};",
        "    bool is_written{};",
        "};",
        "struct NativeComputeTexelBinding {",
        "    u64 guest_gpu_address{};",
        "    u64 guest_cpu_address{};",
        "    u32 guest_bytes{};",
        "    VideoCore::Surface::PixelFormat format{VideoCore::Surface::PixelFormat::Invalid};",
        "    bool storage{};",
        "    bool is_written{};",
        "};",
        "struct NativeComputeImageBinding {",
        "    VkImageView view{VK_NULL_HANDLE};",
        "    VkSampler sampler{VK_NULL_HANDLE};",
        "    bool storage{};",
        "    bool is_written{};",
        "    VideoCommon::ImageViewId cache_view{};",
        "    // Authenticated guest TIC layout, pinned to the exact physical mapping.",
        "    // Metadata is revalidated after Vulkan descriptor staging.",
        "    u64 guest_gpu_address{};",
        "    u64 guest_cpu_address{};",
        "    u32 guest_bytes{};",
        "    std::shared_ptr<u8> image_pin;",
        "    std::shared_ptr<u8> view_pin;",
        "    std::shared_ptr<u8> sampler_pin;",
        "};",
        "#endif",
        "",
        "class ComputePipeline {",
        "public:",
        "    explicit ComputePipeline(const Device& device, Scheduler& scheduler, vk::PipelineCache& pipeline_cache,",
        "                             DescriptorPool& descriptor_pool,",
        "                             GuestDescriptorQueue& guest_descriptor_queue,",
        "                             DescriptorBufferRing& descriptor_buffer_ring,",
        "                             Common::ThreadWorker* thread_worker,",
        "                             PipelineStatistics* pipeline_statistics,",
        "                             VideoCore::ShaderNotify* shader_notify, const Shader::Info& info,",
        "                             vk::ShaderModule spv_module, u64 shader_hash);",
        "",
        "    ComputePipeline& operator=(ComputePipeline&&) noexcept = delete;",
        "    ComputePipeline(ComputePipeline&&) noexcept = delete;",
        "",
        "    ComputePipeline& operator=(const ComputePipeline&) = delete;",
        "    ComputePipeline(const ComputePipeline&) = delete;",
        "",
        "    [[nodiscard]] bool Configure(Tegra::Engines::KeplerCompute& kepler_compute,",
        "                                 Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,",
        "                                 BufferCache& buffer_cache, TextureCache& texture_cache);",
        "",
        "#ifdef PS5_NATIVE",
        "    // Called on the GPU owner before the paired buffer/texture cache locks.",
        "    void PreflightDescriptorScratch();",
        "    // Set before publication from PipelineCache; read by the FIFO GPU callback.",
        "    void SetDiagnosticCacheKeyHash(u64 hash) noexcept { diagnostic_cache_key_hash = hash; }",
        "    [[nodiscard]] bool HasDescriptorEntries() const noexcept {",
        "        return num_descriptor_entries != 0;",
        "    }",
        "    [[nodiscard]] bool CanUseDescriptorBuffer() const noexcept {",
        "        return uses_descriptor_buffer;",
        "    }",
        "    [[nodiscard]] size_t DescriptorEntryReservation() const noexcept {",
        "        return num_descriptor_entries != 0 ? num_descriptor_entries : 0x400;",
        "    }",
        "    [[nodiscard]] VkDeviceSize DescriptorRingPreflightSize() const noexcept {",
        "        // Only pre-drain guaranteed allocations; same-size changed data",
        "        // retains Allocate's normal fallback inside Configure.",
        "        return uses_descriptor_buffer &&",
        "                       (!last_descriptor_buffer_valid ||",
        "                        last_descriptor_buffer_generation !=",
        "                            descriptor_buffer_ring.CurrentGeneration() ||",
        "                        last_descriptor_payload.size() != num_descriptor_entries)",
        "                   ? descriptor_buffer_layout.size : 0;",
        "    }",
        "#endif",
        "#ifdef PS5_NATIVE",
        "    [[nodiscard]] bool ConfigureNative(",
        "        const Shader::Ampere::NativeQmdResourcePlan& resources,",
        "        Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,",
        "        BufferCache& buffer_cache,",
        "        std::span<const NativeComputeImageBinding> images,",
        "        std::span<const NativeComputeTexelBinding> texels,",
        "        std::vector<NativeComputeBufferBinding>& buffer_bindings);"
      ]
    }
  ]
}

def restore_dispatch_owner_receipt(name, source):
    for record in reversed(_DISPATCH_OWNER_RECEIPTS.get(name.split('/')[-1], [])):
        if blob(source.encode()) != record["after_blob"]:
            continue
        start = record["start"]
        before, after = record["before"], record["after"]
        lines = source.split("\n")
        assert lines[start:start+len(after)] == after, name
        lines[start:start+len(after)] = before
        previous = "\n".join(lines)
        assert blob(previous.encode()) == record["before_blob"], name
        lines[start:start+len(before)] = after
        assert "\n".join(lines) == source, name
        source = previous
    return source


_GEOMETRY_OFFSET_RECEIPTS = {
  "vk_compute_pass_cost.cpp": {
    "before_blob": "05591d57dde7184a250d463116d40f7b9fd44b5d",
    "after_blob": "8cc80b15e4ff5729ee707286df96b79c1ce47541",
    "start": 298,
    "before": [
      "                                                      u32 src_offset) {",
      "    const u32 staging_size = static_cast<u32>(num_vertices * sizeof(u16));",
      "    const auto staging = staging_buffer_pool.Request(staging_size, MemoryUsage::DeviceLocal);",
      "",
      "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
      "    compute_pass_descriptor_queue.AddBuffer(src_buffer, src_offset, num_vertices);",
      "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, staging_size);",
      "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
      "",
      "    scheduler.RequestOutsideRenderPassOperationContext();",
      "    scheduler.Record([this, descriptor_data, num_vertices](vk::CommandBuffer cmdbuf) {",
      "        static constexpr u32 DISPATCH_SIZE = 1024;",
      "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
      "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
      "            .pNext = nullptr,",
      "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
      "            .dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT,",
      "        };",
      "        const VkDescriptorSet set = descriptor_allocator.Commit();",
      "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
      "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
      "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
      "        cmdbuf.Dispatch(Common::DivCeil(num_vertices, DISPATCH_SIZE), 1, 1);",
      "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
      "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
      "    });",
      "    return {staging.buffer, staging.offset};",
      "}",
      "",
      "QuadIndexedPass::QuadIndexedPass(const Device& device_, Scheduler& scheduler_,",
      "                                 DescriptorPool& descriptor_pool_,",
      "                                 StagingBufferPool& staging_buffer_pool_,",
      "                                 ComputePassDescriptorQueue& compute_pass_descriptor_queue_)",
      "    : ComputePass(device_, scheduler_, descriptor_pool_, INPUT_OUTPUT_DESCRIPTOR_SET_BINDINGS,",
      "                  INPUT_OUTPUT_DESCRIPTOR_UPDATE_TEMPLATE, INPUT_OUTPUT_BANK_INFO,",
      "                  COMPUTE_PUSH_CONSTANT_RANGE<sizeof(u32) * 3>, VULKAN_QUAD_INDEXED_COMP_SPV),",
      "      scheduler{scheduler_}, staging_buffer_pool{staging_buffer_pool_},",
      "      compute_pass_descriptor_queue{compute_pass_descriptor_queue_} {}",
      "",
      "QuadIndexedPass::~QuadIndexedPass() = default;",
      "",
      "std::pair<VkBuffer, VkDeviceSize> QuadIndexedPass::Assemble(",
      "    Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices, u32 base_vertex,",
      "    VkBuffer src_buffer, u32 src_offset, bool is_strip) {"
    ],
    "after": [
      "                                                      VkDeviceSize src_offset) {",
      "    const u64 staging_size = u64{num_vertices} * sizeof(u16);",
      "    const auto staging = staging_buffer_pool.Request(staging_size, MemoryUsage::DeviceLocal);",
      "",
      "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
      "    compute_pass_descriptor_queue.AddBuffer(src_buffer, src_offset, num_vertices);",
      "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, staging_size);",
      "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
      "",
      "    scheduler.RequestOutsideRenderPassOperationContext();",
      "    scheduler.Record([this, descriptor_data, num_vertices](vk::CommandBuffer cmdbuf) {",
      "        static constexpr u32 DISPATCH_SIZE = 1024;",
      "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
      "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
      "            .pNext = nullptr,",
      "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
      "            .dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT,",
      "        };",
      "        const VkDescriptorSet set = descriptor_allocator.Commit();",
      "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
      "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
      "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
      "        cmdbuf.Dispatch(Common::DivCeil(num_vertices, DISPATCH_SIZE), 1, 1);",
      "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
      "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
      "    });",
      "    return {staging.buffer, staging.offset};",
      "}",
      "",
      "QuadIndexedPass::QuadIndexedPass(const Device& device_, Scheduler& scheduler_,",
      "                                 DescriptorPool& descriptor_pool_,",
      "                                 StagingBufferPool& staging_buffer_pool_,",
      "                                 ComputePassDescriptorQueue& compute_pass_descriptor_queue_)",
      "    : ComputePass(device_, scheduler_, descriptor_pool_, INPUT_OUTPUT_DESCRIPTOR_SET_BINDINGS,",
      "                  INPUT_OUTPUT_DESCRIPTOR_UPDATE_TEMPLATE, INPUT_OUTPUT_BANK_INFO,",
      "                  COMPUTE_PUSH_CONSTANT_RANGE<sizeof(u32) * 3>, VULKAN_QUAD_INDEXED_COMP_SPV),",
      "      scheduler{scheduler_}, staging_buffer_pool{staging_buffer_pool_},",
      "      compute_pass_descriptor_queue{compute_pass_descriptor_queue_} {}",
      "",
      "QuadIndexedPass::~QuadIndexedPass() = default;",
      "",
      "std::pair<VkBuffer, VkDeviceSize> QuadIndexedPass::Assemble(",
      "    Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices, u32 base_vertex,",
      "    VkBuffer src_buffer, VkDeviceSize src_offset, bool is_strip) {"
    ]
  },
  "vk_compute_pass.h": {
    "before_blob": "31f439183cf23d92e14950ef1e28c313f06852f5",
    "after_blob": "6a36e2190acb186625dbb42a23e9ab38ff1298a7",
    "start": 67,
    "before": [
      "                                               u32 src_offset);",
      "",
      "private:",
      "    Scheduler& scheduler;",
      "    StagingBufferPool& staging_buffer_pool;",
      "    ComputePassDescriptorQueue& compute_pass_descriptor_queue;",
      "};",
      "",
      "class QuadIndexedPass final : public ComputePass {",
      "public:",
      "    explicit QuadIndexedPass(const Device& device_, Scheduler& scheduler_,",
      "                             DescriptorPool& descriptor_pool_,",
      "                             StagingBufferPool& staging_buffer_pool_,",
      "                             ComputePassDescriptorQueue& compute_pass_descriptor_queue_);",
      "    ~QuadIndexedPass();",
      "",
      "    std::pair<VkBuffer, VkDeviceSize> Assemble(",
      "        Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices,",
      "        u32 base_vertex, VkBuffer src_buffer, u32 src_offset, bool is_strip);"
    ],
    "after": [
      "                                               VkDeviceSize src_offset);",
      "",
      "private:",
      "    Scheduler& scheduler;",
      "    StagingBufferPool& staging_buffer_pool;",
      "    ComputePassDescriptorQueue& compute_pass_descriptor_queue;",
      "};",
      "",
      "class QuadIndexedPass final : public ComputePass {",
      "public:",
      "    explicit QuadIndexedPass(const Device& device_, Scheduler& scheduler_,",
      "                             DescriptorPool& descriptor_pool_,",
      "                             StagingBufferPool& staging_buffer_pool_,",
      "                             ComputePassDescriptorQueue& compute_pass_descriptor_queue_);",
      "    ~QuadIndexedPass();",
      "",
      "    std::pair<VkBuffer, VkDeviceSize> Assemble(",
      "        Tegra::Engines::Maxwell3D::Regs::IndexFormat index_format, u32 num_vertices,",
      "        u32 base_vertex, VkBuffer src_buffer, VkDeviceSize src_offset, bool is_strip);"
    ]
  }
}

def restore_geometry_offset_receipt(name, source):
    source = restore_uint8_aligned_plan(name, source)
    record = _GEOMETRY_OFFSET_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    start = record["start"]
    before, after = record["before"], record["after"]
    lines = source.split("\n")
    assert lines[start:start+len(after)] == after, name
    lines[start:start+len(after)] = before
    previous = "\n".join(lines)
    assert blob(previous.encode()) == record["before_blob"], name
    lines[start:start+len(before)] = after
    assert "\n".join(lines) == source, name
    return previous


_UINT8_ALIGNED_PLAN_RECEIPTS = {
  "vk_compute_pass_cost.cpp": {
    "before_blob": "8cc80b15e4ff5729ee707286df96b79c1ce47541",
    "after_blob": "7e6b95d8cd80c51cdbcaa8bec5ea8f30ee329c92",
    "start": 299,
    "before": [
      "    const u64 staging_size = u64{num_vertices} * sizeof(u16);",
      "    const auto staging = staging_buffer_pool.Request(staging_size, MemoryUsage::DeviceLocal);",
      "",
      "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
      "    compute_pass_descriptor_queue.AddBuffer(src_buffer, src_offset, num_vertices);",
      "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, staging_size);",
      "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
      "",
      "    scheduler.RequestOutsideRenderPassOperationContext();",
      "    scheduler.Record([this, descriptor_data, num_vertices](vk::CommandBuffer cmdbuf) {",
      "        static constexpr u32 DISPATCH_SIZE = 1024;",
      "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
      "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
      "            .pNext = nullptr,",
      "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
      "            .dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT,",
      "        };",
      "        const VkDescriptorSet set = descriptor_allocator.Commit();",
      "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
      "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
      "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
      "        cmdbuf.Dispatch(Common::DivCeil(num_vertices, DISPATCH_SIZE), 1, 1);",
      "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
      "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
      "    });",
      "    return {staging.buffer, staging.offset};"
    ],
    "after": [
      "    const auto plan = PlanUint8IndexConversion(",
      "        src_offset, num_vertices, device.GetStorageBufferAlignment(),",
      "        device.GetMaxStorageBufferRange(), device.GetMaxComputeWorkGroupCount()[0]);",
      "    if (!plan) return {VK_NULL_HANDLE, 0};",
      "    const auto staging = staging_buffer_pool.Request(plan->output_size, MemoryUsage::DeviceLocal);",
      "",
      "    compute_pass_descriptor_queue.Acquire(scheduler, 2);",
      "    compute_pass_descriptor_queue.AddBuffer(src_buffer, plan->input_offset, plan->input_count);",
      "    compute_pass_descriptor_queue.AddBuffer(staging.buffer, staging.offset, plan->output_size);",
      "    const void* const descriptor_data{compute_pass_descriptor_queue.UpdateData()};",
      "",
      "    scheduler.RequestOutsideRenderPassOperationContext();",
      "    scheduler.Record([this, descriptor_data, converted_count = plan->input_count](vk::CommandBuffer cmdbuf) {",
      "        static constexpr u32 DISPATCH_SIZE = 1024;",
      "        static constexpr VkMemoryBarrier WRITE_BARRIER{",
      "            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,",
      "            .pNext = nullptr,",
      "            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,",
      "            .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,",
      "        };",
      "        const VkDescriptorSet set = descriptor_allocator.Commit();",
      "        device.GetLogical().UpdateDescriptorSet(set, *descriptor_template, descriptor_data);",
      "        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);",
      "        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, set, {});",
      "        cmdbuf.Dispatch(Common::DivCeil(converted_count, DISPATCH_SIZE), 1, 1);",
      "        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,",
      "                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, WRITE_BARRIER);",
      "    });",
      "    return {staging.buffer, staging.offset + plan->output_bias};"
    ]
  },
  "vk_compute_pass.h": {
    "before_blob": "6a36e2190acb186625dbb42a23e9ab38ff1298a7",
    "after_blob": "e028b495bb7a134d2684ac6ccaae8fea32455030",
    "start": 57,
    "before": [],
    "after": [
      "// One admission contract for the index bind and its actual compute pass.",
      "// The SSBO must start at an aligned address. Widen any leading bytes too,",
      "// then bind past those converted bytes so guest firstIndex is unchanged.",
      "struct Uint8IndexConversionPlan {",
      "    VkDeviceSize input_offset{};",
      "    u32 input_count{};",
      "    VkDeviceSize output_size{};",
      "    VkDeviceSize output_bias{};",
      "};",
      "",
      "[[nodiscard]] inline std::optional<Uint8IndexConversionPlan> PlanUint8IndexConversion(",
      "    VkDeviceSize source_offset, u32 count, VkDeviceSize alignment,",
      "    VkDeviceSize max_range, u32 max_groups) {",
      "    if (count == 0 || alignment == 0) return std::nullopt;",
      "    const VkDeviceSize bias = source_offset % alignment;",
      "    if (bias > max_range || count > max_range - bias) return std::nullopt;",
      "    const VkDeviceSize converted = bias + count;",
      "    if (converted > u64{~u32{0}} || converted > max_range / sizeof(u16) ||",
      "        (converted + 1023) / 1024 > max_groups) {",
      "        return std::nullopt;",
      "    }",
      "    return Uint8IndexConversionPlan{",
      "        .input_offset = source_offset - bias,",
      "        .input_count = static_cast<u32>(converted),",
      "        .output_size = converted * sizeof(u16),",
      "        .output_bias = bias * sizeof(u16),",
      "    };",
      "}",
      ""
    ]
  }
}

def restore_uint8_aligned_plan(name, source):
    record = _UINT8_ALIGNED_PLAN_RECEIPTS.get(name.split('/')[-1])
    if record is None or blob(source.encode()) != record["after_blob"]:
        return source
    start = record["start"]
    before, after = record["before"], record["after"]
    lines = source.split("\n")
    assert lines[start:start+len(after)] == after, name
    lines[start:start+len(after)] = before
    previous = "\n".join(lines)
    assert blob(previous.encode()) == record["before_blob"], name
    lines[start:start+len(before)] = after
    assert "\n".join(lines) == source, name
    return previous
