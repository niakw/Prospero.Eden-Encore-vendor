#!/usr/bin/env python3
"""NS1 R23 #64: hidden HWC producer never acquired; last composite retired before release."""
from pathlib import Path
import hashlib
import os
import subprocess
import tempfile
p=Path(__file__).resolve().parents[1]/"encore-active/eden/src/core/hle/service/nvnflinger/hardware_composer.cpp"
s=p.read_text()
raw=p.read_bytes()
sha=hashlib.sha1(b"blob "+str(len(raw)).encode()+bytes([0])+raw).hexdigest()
assert sha=="7daed9976d7576ef7339d65848770d8161e11bc5",sha
assert "const bool no_visible_layers = std::none_of(" in s
assert "!display.pending_removals.contains(layer->consumer_id)" in s
assert "display.stack.layers.begin(), display.stack.layers.end()," in s
assert "display.pending_removals.contains(layer->consumer_id)" in s
assert s.index("if (!nvdisp.TryWaitForComposite()) {") < s.index("this->ReleaseFramebuffersLocked(display);")
assert (s.index("if (!nvdisp.TryWaitForComposite()) {") <
        s.index("this->ReleaseFramebuffersLocked(display);") <
        s.index("if (no_visible_layers) {") <
        s.index("this->CacheFramebufferLocked(*layer, consumer_id);"))
assert "if (layer->visible && !layer->is_overlay &&" in s
assert s.index("this->ReleaseFramebuffersLocked(display);") < s.index("this->CacheFramebufferLocked(*layer, consumer_id)")
assert not s.split("m_frame_number += 1;",1)[1].split("return 1;",1)[0].count("ReleaseFramebuffersLocked")
code=r"""
#include <algorithm>
#include <cassert>
#include <vector>
struct Layer{bool visible;};
struct Composer{
 int waits=0,releases=0,acquires=0;
 bool gpu_ready=true, held=false;
 std::vector<Layer> layers;
 int Compose(){
    const bool none_visible=std::none_of(layers.begin(),layers.end(),
                     [](const auto& layer){ return layer.visible; });
    ++waits;
    if (!gpu_ready) return 1;
    if (held) {++releases; held=false;}
    if (none_visible) return 1;
    for(auto& layer:layers) {
      if (!layer.visible) continue;
      ++acquires;
      held=true;
    }
    return 1;
 }
};
int main(){
 Composer c;
 c.layers={{false},{false}};
 c.Compose();assert(c.waits==1 && c.acquires==0 && c.releases==0);
 c.layers={{false},{true},{false}};
 c.Compose();assert(c.waits==2 && c.releases==0 && c.acquires==1);
 c.layers={{false},{false}};
 c.gpu_ready=false;
 c.Compose();assert(c.waits==3 && c.releases==0 && c.acquires==1);
 c.gpu_ready=true;
 c.Compose();assert(c.waits==4 && c.releases==1 && c.acquires==1);
 c.layers={{true},{true}};
 c.Compose();assert(c.waits==5 && c.releases==1 && c.acquires==3);
}
""";
with tempfile.TemporaryDirectory(prefix="hwc-64-") as tmp:
 d=Path(tmp)
 (d/"x.cpp").write_text(code)
 subprocess.run([os.environ.get("CXX","clang++"),"-std=c++20","-O1","-g","-fsanitize=address,undefined",
                 str(d/"x.cpp"),"-o",str(d/"test")],check=True,timeout=60)
 subprocess.run([str(d/"test")],check=True,timeout=20,
                env={**os.environ,"ASAN_OPTIONS":"halt_on_error=1"})
print("NS1_R23_HWC_VISIBILITY_SOURCE_HOST_PASS hidden_acquisition=0 hidden_retirement=1 gated_by_gpu=1 visible=1")
