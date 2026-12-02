#!/usr/bin/env python3
from pathlib import Path
R=Path(__file__).resolve().parents[1]
compute=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_compute_pipeline_cost.cpp").read_text()
graphics=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_graphics_pipeline_cost.cpp").read_text()
ch=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_compute_pipeline.h").read_text()
gh=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_graphics_pipeline.h").read_text()
cfg=(R/"sources/eden/src/shader_recompiler/frontend/maxwell/control_flow.cpp").read_text()
structured=(R/"encore-active/eden/src/shader_recompiler/frontend/maxwell/structured_control_flow.cpp").read_text()
for cls,src in (("ComputePipeline",compute),("GraphicsPipeline",graphics)):
    assert f"void {cls}::RunBuild()" in src
    assert "build_claimed.exchange(true, std::memory_order_acq_rel)" in src
    assert "scheduler.Record([this](vk::CommandBuffer) {\n            RunBuild();" in src
    assert "QueueWork([this]" in src
for src in (ch,gh):
    assert "#include <functional>" in src
    assert "std::function<void()> build_task;" in src
    assert "std::atomic_bool build_claimed{false};" in src
assert "function.blocks.upper_bound(pc, Compare{})" in cfg
assert "std::ranges::find_if(function.blocks" not in cfg
assert "for (Node left = left_sibling, right = right_sibling;;)" in structured
# RenderPassCache must not remember an unsuccessful driver creation.
# Compile the actual cache lookup/publication statements in a small host
# fixture, replacing only the Vulkan descriptor setup and driver calls.
import os
import shutil
import subprocess
import tempfile

renderpass=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_render_pass_cache.cpp").read_text()
get=renderpass.split("VkRenderPass RenderPassCache::Get(const RenderPassKey& key) {",1)[1]
lookup=get.split("    static constexpr size_t MAX_ATTACHMENTS",1)[0]
assert "cache.find(key)" in lookup and "try_emplace" not in lookup
assert "std::scoped_lock lock{mutex};" in lookup
publish="return *cache.try_emplace(key, std::move(render_pass)).first->second;"
assert get.count(publish)==2
assert "pair->second" not in get
for name in ("CreateRenderPass2", "CreateRenderPass"):
    branch=get.split("auto render_pass = device->GetLogical()."+name+"({",1)[1]
    assert branch.split("});",1)[1].lstrip().startswith(publish)

fixture=r"""
#include <cassert>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
struct Owner {
    std::mutex mutex;
    std::unordered_map<int,std::unique_ptr<int>> cache;
    unsigned builds{};
    int Get(int key, bool fail, bool v2) {
        LOOKUP
        auto create = [&]() {
            ++builds;
            if (fail) throw std::runtime_error("driver failure");
            return std::make_unique<int>(key+1);
        };
        if (v2) {
            auto render_pass = create();
            PUBLISH
        }
        auto render_pass = create();
        PUBLISH
    }
};
int main() {
    for (bool v2 : {false,true}) {
        Owner o;
        for (int attempt=0;attempt<3;++attempt) {
            bool failed=false;
            try { (void)o.Get(7,true,v2); } catch (const std::runtime_error&) { failed=true; }
            assert(failed && o.cache.empty());
        }
        assert(o.Get(7,false,v2)==8);
        assert(o.Get(7,true,v2)==8);
        assert(o.builds==4 && o.cache.size()==1);
        assert(o.Get(9,false,!v2)==10);
        assert(o.Get(7,true,v2)==8 && o.cache.size()==2 && o.builds==5);
    }
}
""".replace("LOOKUP", lookup).replace("PUBLISH",publish)
compilers=list(dict.fromkeys(filter(None,(os.environ.get("CXX"),shutil.which("clang++"),shutil.which("g++")))))
assert compilers, "host C++ compiler required"
with tempfile.TemporaryDirectory(prefix="fc27-renderpass-retry-") as tmp:
    source=Path(tmp)/"test.cpp"
    source.write_text(fixture)
    for cc in compilers:
        for opt in ("-O0","-O2"):
            out=Path(tmp)/"test"
            subprocess.run([cc,"-std=c++20",opt,"-Wall","-Wextra","-Werror",
                            "-fsanitize=undefined","-fno-sanitize-recover=all",
                            str(source),"-o",str(out)],check=True,timeout=45)
            subprocess.run([str(out)],check=True,timeout=10)
print("FC27_WAITED_PIPELINE_INLINE_SOURCE_PASS upstream=f8f29b5 renderpass_failure_retry=1 ps5=unverified")
