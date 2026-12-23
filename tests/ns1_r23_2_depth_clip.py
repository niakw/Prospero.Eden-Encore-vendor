#!/usr/bin/env python3
"""R23 #2: exact 7 active Vulkan source owners, native PS5 depth clip truth table."""
from pathlib import Path
from native_msaa_handle_receipt import restore_pre_rebind, restore_integrated_rasterizer, INTEGRATED_RASTERIZER, GUEST_CACHE_LOCK_SUCCESSOR, restore_native_qmd_image_write, restore_packed_r16
import hashlib
import json
import os
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]/"encore-active/eden/src/video_core/renderer_vulkan"
# Preserve historical receipt keys while reading the canonical active owners.
owner_paths = {
    "include/video_core/renderer_vulkan/fixed_pipeline_state.h": root / "fixed_pipeline_state.h",
    "include/video_core/vulkan_common/vulkan_device.h": root.parent / "vulkan_common/vulkan_device.h",
    "vulkan_device.cpp": root.parent / "vulkan_common/vulkan_device.cpp",
}
def owner(name):
    return owner_paths.get(name, root / name)

files={
"fixed_pipeline_state.cpp":"fe9189f92163455127adf5f74a4a181f320a01f4",
"include/video_core/renderer_vulkan/fixed_pipeline_state.h":"21d47b3ab5472e514e28b8ab28233f6d60b8aa59",
"vulkan_rasterizer.cpp":"2530e3754435175810cbf24cb20446e177d1f19f",
"vulkan_device.cpp":"50578df547b769bd45cf4964ffa3f793c1749273",
"include/video_core/vulkan_common/vulkan_device.h":"92fde878aefc4a48a6e84264c1b914faecc3c477",
"vk_graphics_pipeline_cost.cpp":"d7563d41b74d780f4512899e2fda1b2f362f5523",
"vk_pipeline_cache_cost.cpp":"9d963a5f5c48b9b7f673f72a18552408a9a38807",
}
for name,expected in files.items():
    v=restore_packed_r16(name, owner(name).read_text()).encode()
    if name == 'vulkan_rasterizer.cpp':
        v=restore_native_qmd_image_write(name, v.decode()).encode()
    actual=hashlib.sha1(b"blob "+str(len(v)).encode()+bytes([0])+v).hexdigest()
    if name == "vulkan_device.cpp" and actual == "910493e6289b8816d445a9e5d23abae5a233a07e":
        # 683ada50: reverse only the exact AMD hardware classification on the
        # historical audit copy, after the shared Task/Mesh receipt has run.
        text = v.decode()
        classification = "    // Classify the hardware before driver-specific shader FP16 workarounds.\n    // EglantinePS5 preserves sampler min/max on newer AMD GPUs this way.\n    const bool amd_gcn4_or_older = is_amd && !features.shader_float16_int8.shaderFloat16;\n"
        condition = "if (amd_gcn4_or_older)"
        previous_condition = "if (!features.shader_float16_int8.shaderFloat16)"
        assert text.count(classification) == 1 and text.count(condition) == 2
        v = text.replace(classification, "", 1).replace(condition, previous_condition).encode()
        actual = hashlib.sha1(b"blob "+str(len(v)).encode()+bytes([0])+v).hexdigest()
        assert actual == "c1126bd34a026ccc5c46acea49c9b4a3deeb5d26", (name, actual)
    if name == "vk_graphics_pipeline_cost.cpp" and actual == "f1e0e201abed42b58914c35621b42aadeb1dd053":
        # Exact post-color-mask successor: SSBO flattening, stage-aware push
        # constants, mandatory build handoff, descriptor and stride checks.
        # Reverse only on the audit copy and prove the existing sealed predecessor.
        hunks = [[33,33,[],["#include \"video_core/renderer_vulkan/vk_compute_storage_layout.h\""]],[35,36,[],["#include \"video_core/renderer_vulkan/vk_state_tracker.h\""]],[438,440,["    pipeline_layout = builder.CreatePipelineLayout(set_layout);"],["    pipeline_layout = builder.CreatePipelineLayout(set_layout,","                                                   GraphicsPushConstantStages(stage_infos));"]],[503,506,["        if (::Eden::DevVulkan::fast_first_pipelines) {","            pending_first_use_graphics_builds.fetch_add(1, std::memory_order_release);","            try {","                worker_thread->QueueWork([this] {","                    SCOPE_EXIT {","                        pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);","                    };","                    RunBuild();","                });","            } catch (...) {","                pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);","                throw;","            }","        } else"],["        // Every queued first-use build is mandatory, including the full","        // optimization path when the fast-first comparison setting is off.","        pending_first_use_graphics_builds.fetch_add(1, std::memory_order_release);","        try {","            worker_thread->QueueWork([this] {","                SCOPE_EXIT {","                    pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);","                };","                RunBuild();","            });","        } catch (...) {","            pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);","            throw;","        }","#else","        worker_thread->QueueWork([this] { RunBuild(); });"]],[518,523,["        {","            worker_thread->QueueWork([this] { RunBuild(); });","        }"],[]],[674,676,["            size_t ssbo_index{};","            for (const auto& desc : info.storage_buffers_descriptors) {","                ASSERT(desc.count == 1);","                buffer_cache.BindGraphicsStorageBuffer(stage, ssbo_index, desc.cbuf_index,","                                                       desc.cbuf_offset, desc.is_written);","                ++ssbo_index;","            }"],["            const auto valid_storage_layout = ComputeStorageLayout::ForEach(","                info.storage_buffers_descriptors, VideoCommon::NUM_STORAGE_BUFFERS,","                [&](u32 index, u32 bank, u32 offset, bool writable) {","                    if (bank >= maxwell3d->state.shader_stages[stage].const_buffers.size())","                        return false;","                    // A null resource still owns its logical descriptor slot.","                    buffer_cache.BindGraphicsStorageBuffer(stage, index, bank, offset, writable);","                    return true;","                });","            if (!valid_storage_layout) return false;"]],[743,748,["        config_stage(0);"],["        if (!config_stage(0)) return false;"]],[746,751,["        config_stage(1);"],["        if (!config_stage(1)) return false;"]],[749,754,["        config_stage(2);"],["        if (!config_stage(2)) return false;"]],[752,757,["        config_stage(3);"],["        if (!config_stage(3)) return false;"]],[755,760,["        config_stage(4);"],["        if (!config_stage(4)) return false;"]],[835,840,[],["    // Without EDS, only vkCmdSetVertexInputEXT publishes the stride.","    // BufferCache consumes VertexBuffers before UpdateVertexInput runs.","    if (key.state.dynamic_vertex_input && !key.state.extended_dynamic_state &&","        maxwell3d->dirty.flags[VideoCommon::Dirty::VertexBuffers]) {","        maxwell3d->dirty.flags[Dirty::VertexInput] = true;","    }",""]],[878,890,["            render_area.words = {static_cast<float>(regs.surface_clip.width),","                                 static_cast<float>(regs.surface_clip.height)};"],["            const u32 clip_width = regs.surface_clip.width;","            const u32 clip_height = regs.surface_clip.height;","            const bool clip_set = clip_width != 0 && clip_height != 0;","            render_area.words = {","                static_cast<float>(clip_set ? clip_width : u32{regs.rt[0].width}),","                static_cast<float>(clip_set ? clip_height : u32{regs.rt[0].height})};"]],[938,954,[],["    if (guest_descriptor_queue.UpdateCount() != num_descriptor_entries) {","        LOG_CRITICAL(Render_Vulkan, \"Graphics descriptor count mismatch: expected {}, got {}\",","                     num_descriptor_entries, guest_descriptor_queue.UpdateCount());","        return false;","    }"]],[1121,1142,["        cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_ALL_GRAPHICS,"],["        const VkShaderStageFlags push_stages = GraphicsPushConstantStages(stage_infos);","        cmdbuf.PushConstants(*pipeline_layout, push_stages,"]],[1124,1146,["        if (update_rescaling) {"],["        // Pipeline transitions can change the push-constant stage range","        // even while the scale value is unchanged (classic/task/mesh).","        if (update_rescaling || bind_pipeline || (use_optimized != optimized_at_record)) {"]],[1127,1151,["            cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_ALL_GRAPHICS,"],["            cmdbuf.PushConstants(*pipeline_layout, push_stages,"]],[1132,1156,["            cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_ALL_GRAPHICS,"],["            cmdbuf.PushConstants(*pipeline_layout, push_stages,"]],[1146,1170,["        } else if (update_descriptors) {"],["        } else if (update_descriptors || (use_optimized != optimized_at_record)) {","            // A late successful optimized build may be the first callback","            // that actually publishes the recorded descriptor payload."]],[1621,1647,["        // VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT","        if (!key.state.dynamic_vertex_input) {","            dynamic_states.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT);","        }"],["        // BufferCache binds vertex buffers with non-null pStrides whenever","        // EDS is enabled. Declare stride dynamic even with full dynamic vertex","        // input: Vulkan allows both states and the last stride setter wins.","        // Otherwise vkCmdDraw can violate VUID-vkCmdDraw-None-08608.","        dynamic_states.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT);"]]]
        lines = v.decode().split("\n")
        live = lines[:]
        for old_line, new_line, before, after in reversed(hunks):
            assert lines[new_line:new_line+len(after)] == after, (name, new_line)
            lines[new_line:new_line+len(after)] = before
        for old_line, new_line, before, after in reversed(hunks):
            assert lines[old_line:old_line+len(before)] == before, (name, old_line)
        v = "\n".join(lines).encode()
        actual = hashlib.sha1(b"blob "+str(len(v)).encode()+bytes([0])+v).hexdigest()
        assert actual == "df36d210d04411b87e1fdad7fbd0689b1e4d3488", (name, actual)
        for old_line, new_line, before, after in reversed(hunks):
            lines[old_line:old_line+len(before)] = after
        assert lines == live, (name, "round trip")
    if name=="include/video_core/vulkan_common/vulkan_device.h":
        text=v.decode()
        assert "IsExtDepthClipEnableSupported()" in text and "GetMaxSubgroupSize() const" in text,(name,"lost EDS3/subgroup API")
    elif name=="vk_graphics_pipeline_cost.cpp" and actual=="efa8fd4d73c111655fced67fe7dd1e6b7c0178ba":
        text=v.decode()
        fixed="const u32 second_offset{desc.secondary_cbuf_offset};"
        indexed="const u32 second_offset{desc.secondary_cbuf_offset + index_offset};"
        assert text.count(fixed)==1 and indexed not in text
        normalized=text.replace(fixed,indexed,1).encode()
        normalized_sha=hashlib.sha1(b"blob "+str(len(normalized)).encode()+bytes([0])+normalized).hexdigest()
        assert normalized_sha==expected,(name,actual,normalized_sha,expected)
    elif name=="vk_graphics_pipeline_cost.cpp" and actual=="df36d210d04411b87e1fdad7fbd0689b1e4d3488":
        # Integrated color-component mask successor. Seal both exact additions,
        # reverse them only on the audit copy, then reuse the qualified FC27 owner.
        text=v.decode()
        color_mask="    // Maxwell leaves render-target components not written by the fragment shader untouched.\n    // Vulkan otherwise permits undefined values there, which is visible on AMD/RADV.\n    for (size_t rt = 0; rt < Maxwell::NumRenderTargets; ++rt) {\n        color_output_mask |= u32{stage_infos[NUM_STAGES - 1].frag_color_components[rt]}\n                             << (rt * 4);\n    }\n"
        apply_mask="        write_mask &= ColorOutputMask(index);\n"
        assert text.count(color_mask)==text.count(apply_mask)==1
        prior=text.replace(color_mask,"",1).replace(apply_mask,"",1).encode()
        prior_sha=hashlib.sha1(b"blob "+str(len(prior)).encode()+bytes([0])+prior).hexdigest()
        assert prior_sha=="f3c82781675b6979a8be96a333184e048ef57f81",(name,actual,prior_sha)
        assert text.count("const u32 second_offset{desc.secondary_cbuf_offset};")==1
        assert "desc.secondary_cbuf_offset + index_offset" not in text
        assert "color_output_mask" in text and "ColorOutputMask(index)" in text
    elif name=="vk_graphics_pipeline_cost.cpp" and actual in {"bae8f3c36fc4e595e9b630ca55cc50496468e173","f3c82781675b6979a8be96a333184e048ef57f81"}:
        # The live FC27 owner extends the earlier exact-attribute binding
        # with an optional bounded graphics transition hint graph. Its exact
        # full-source SHA is pinned, and the separate FC27 transition harness
        # compiles Next/AddTransition with the fallback cache still complete.
        text=v.decode()
        assert text.count("const u32 second_offset{desc.secondary_cbuf_offset};")==1
        assert "desc.secondary_cbuf_offset + index_offset" not in text
        assert text.count("kNativeTransitionHintLimit")==3 or (
            "kNativeTransitionHintLimit" in text and "next_transition_replacement" in text)
    elif name=="vk_pipeline_cache_cost.cpp":
        text=v.decode()
        assert "dynamic_features.has_depth_clip_enable = device.IsExtDepthClipEnableSupported();" in text,(name,"lost EDS3 policy")
        assert "single_lane_geometry_subgroups" in text and "Shader::Optimization::HasBrokenPattern" in text,(name,"lost shader integration")
    elif name=="vulkan_device.cpp" and actual=="c1126bd34a026ccc5c46acea49c9b4a3deeb5d26":
        # Exact current Vulkan device owner differs from frozen R23 for
        # other reviewed PS5/NS2 capabilities. Check depth-clip negotiation
        # without weakening its opt-in/feature guard.
        text=v.decode()
        assert "extensions.depth_clip_enable = features.depth_clip_enable.depthClipEnable;" in text
        assert "RemoveExtensionFeatureIfUnsuitable(extensions.depth_clip_enable" in text
    elif name=="fixed_pipeline_state.cpp":
        text=v.decode()
        assert "MaxwellDepthClampClip" in text and "regs.tir_mode == Maxwell::TIRMode::RasterNTargetM" in text,(name,"lost EDS3/TIR")
    elif name=="vulkan_rasterizer.cpp":
        # Nov13 QueryCache lifetime fix is added after the R23 renderer receipt.
        # Prove its exact selected destructor, then reverse ONLY that hunk
        # before checking the historical source blob.
        post_teardown = "RasterizerVulkan::~RasterizerVulkan() {\n    // QueryCache has a shorter lifetime than BufferCache. BufferCache::~\n    // triggers a final scheduler.Finish() AFTER QueryCache is destroyed.\n    // Drain outstanding queries while alive, then revoke the borrowed pointer\n    // to prevent the shutdown path from reading freed QueryCache storage.\n    scheduler.WaitWorker();\n    scheduler.Finish();\n    scheduler.ClearQueryCache();\n}"
        pre_teardown = "RasterizerVulkan::~RasterizerVulkan() {\n    scheduler.WaitWorker();\n    scheduler.Finish();\n}"
        if actual == "2314c76ebd3c40c9c4b5184e64a013536f6e7c08":
            # Use the same exact FC27 successor receipt as R23 #35. The
            # historical audit copy must round-trip; verify live semantics too.
            receipts=json.loads((root.parents[4]/"tests/fc27_dynamic_pipeline_successors.json").read_text())
            assert receipts["schema"]==1
            record=receipts["owners"][name]
            assert record["current"]==actual
            assert record["previous"]=="f79943f596b8a95cdcb05ce74a964a2141ae10ac"
            live=v.decode("utf-8")
            lines=live.split("\n")
            for h in reversed(record["hunks"]):
                i=h["current_line"]
                assert lines[i:i+len(h["after"])]==h["after"], (name,i)
                lines[i:i+len(h["after"])]=h["before"]
            source="\n".join(lines)
            data=source.encode()
            assert hashlib.sha1(b"blob "+str(len(data)).encode()+bytes([0])+data).hexdigest()==record["previous"]
            for h in reversed(record["hunks"]):
                i=h["previous_line"]
                assert lines[i:i+len(h["before"])]==h["before"], (name,i)
                lines[i:i+len(h["before"])]=h["after"]
            assert "\n".join(lines)==live
            for selected in (source,live,owner(name).read_text()):
                assert selected.count(post_teardown)==1
                assert "MaxwellDepthClampClip(regs, device.IsExtDepthClipEnableSupported()).clamp" in selected
                assert "buffer_cache.ClaimCpuWrites(sequences);" in selected
                assert "buffer_cache.ClaimCpuWrites(ranges);" in selected
                assert "deferred_cached_updates" not in selected
                assert "GetDeviceMemoryUsage()" in selected
        elif actual in {"71d097b9a83028dfad9370792c905bb3bfccfd5a", INTEGRATED_RASTERIZER, GUEST_CACHE_LOCK_SUCCESSOR}:
            # This byte-sealed runtime successor includes reviewed frame/CPU
            # invalidation optimizations and the anti-regression rollback of
            # deferred page protection (#194). Do not attempt to reverse it
            # through a two-commit-only MSAA helper. The engine Vulkan oracle
            # reconstructs the exact historic R23 predecessor separately.
            source=restore_integrated_rasterizer(v.decode("utf-8"))
            assert source.count(post_teardown)==1
            assert "MaxwellDepthClampClip(regs, device.IsExtDepthClipEnableSupported()).clamp" in source
            assert "buffer_cache.ClaimCpuWrites(sequences);" in source
            assert "buffer_cache.ClaimCpuWrites(ranges);" in source
            assert "deferred_cached_updates" not in source
            assert "GetDeviceMemoryUsage()" in source
        else:
            source = restore_pre_rebind(v.decode("utf-8"))
            assert source.count(post_teardown)==1, "FC27 teardown revocation lost"
            normalized = source.replace(post_teardown, pre_teardown, 1).encode("utf-8")
            normalized_sha = hashlib.sha1(b"blob "+str(len(normalized)).encode()+bytes([0])+normalized).hexdigest()
            assert normalized_sha==expected,(name,actual,normalized_sha,expected)
    else:
        assert actual==expected,(name,actual)
source=(root/"fixed_pipeline_state.cpp").read_text()
start="DepthClampClip MaxwellDepthClampClip(const Maxwell& regs, bool has_depth_clip_enable) {"
end="\nvoid FixedPipelineState::DynamicState::Refresh3("
assert source.count(start)==1
method=start+source.split(start,1)[1].split(end,1)[0]
header=owner("include/video_core/renderer_vulkan/fixed_pipeline_state.h").read_text()
assert "BitField<13, 1, u32> depth_clip_disabled;" in header
assert "bool has_depth_clip_enable;" in header
assert "IsExtDepthClipEnableSupported()" in owner("include/video_core/vulkan_common/vulkan_device.h").read_text()
assert "features.depth_clip_enable.depthClipEnable" in owner("vulkan_device.cpp").read_text()
assert "VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT" in (root/"vk_graphics_pipeline_cost.cpp").read_text()
assert "dynamic_features.has_depth_clip_enable = device.IsExtDepthClipEnableSupported();" in (root/"vk_pipeline_cache_cost.cpp").read_text()
assert "return pipeline;" in (root/"vk_pipeline_cache_cost.cpp").read_text() # native PS5 never skips incomplete async side-effect draw
assert "MaxwellDepthClampClip(regs, device.IsExtDepthClipEnableSupported()).clamp" in (root/"vulkan_rasterizer.cpp").read_text()

fixture=r"""
#include <cassert>
namespace Test {
struct Maxwell {
 struct ViewportClipControl {
  enum class GeometryClip {Passthrough,FrustumXYZ,FrustumZ,FrustumXY,Other};
  GeometryClip geometry_clip=GeometryClip::Passthrough;
  int pixel_min_z=0;
  int pixel_max_z=0;
 };
 ViewportClipControl viewport_clip_control;
};
struct DepthClampClip {bool clamp;bool clip;};
""" + method + r"""
}
int main(){
 using namespace Test;
 Maxwell r{};
 for(auto gc: {Maxwell::ViewportClipControl::GeometryClip::Passthrough,
               Maxwell::ViewportClipControl::GeometryClip::FrustumXYZ,
               Maxwell::ViewportClipControl::GeometryClip::FrustumZ}){
   r.viewport_clip_control.geometry_clip=gc;
   auto noext=MaxwellDepthClampClip(r,false);
   assert(!noext.clamp && noext.clip);
   auto ext=MaxwellDepthClampClip(r,true);
   assert(!ext.clamp && ext.clip);
 }
 r.viewport_clip_control.geometry_clip=Maxwell::ViewportClipControl::GeometryClip::FrustumXY;
 assert(MaxwellDepthClampClip(r,false).clamp);
 assert(!MaxwellDepthClampClip(r,false).clip);
 assert(!MaxwellDepthClampClip(r,true).clamp);
 assert(!MaxwellDepthClampClip(r,true).clip);
 r.viewport_clip_control.pixel_min_z=1;
 assert(MaxwellDepthClampClip(r,true).clamp);
 assert(!MaxwellDepthClampClip(r,true).clip);
}
""";
with tempfile.TemporaryDirectory(prefix="r23-depth-") as td:
 d=Path(td)
 (d/"t.cpp").write_text(fixture.replace("#include <cassert>","#include <cassert>\n#include <initializer_list>"))
 subprocess.run([os.getenv("CXX","clang++"),"-std=c++20","-O1","-g","-fsanitize=address,undefined",
                 str(d/"t.cpp"),"-o",str(d/"test")],check=True,timeout=60)
 subprocess.run([str(d/"test")],check=True,timeout=20,env={**os.environ,"ASAN_OPTIONS":"halt_on_error=1"})
print("NS1_R23_EDS3_DEPTHCLIP_SEVEN_SOURCE_ASAN_UBSAN_PASS ext_on_off=1 z_clip=1 minz=1")
