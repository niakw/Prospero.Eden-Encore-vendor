#!/usr/bin/env python3
"""Read the actual GenericEnvironment null-TIC normalization C++ and exercise it.

Lichii #2220: a header-populated descriptor with zero format AND zero address
is semantically null despite nonzero raw words. Genuine formats/addresses must
never be overwritten. Host C++20 with UBSan; no PS5/gameplay inference.
"""
from pathlib import Path
import os,subprocess,tempfile

root=Path(__file__).resolve().parents[1]
src=root/"encore-active/eden/src"
owner=(src/"video_core/shader_environment.cpp").read_text()
tic=(src/"video_core/textures/texture.h").read_text()
anchor="static void NormalizeEmptyTexture(Tegra::Texture::TICEntry& entry) {"
assert owner.count(anchor)==1
p=owner.index(anchor)
end=owner.index("\n}\n",p)+2
body=owner[p:end]
assert "entry.raw != decltype(entry.raw){}" in body
assert "entry.format.Value() != Tegra::Texture::TextureFormat{}" in body
assert "entry.Address() != 0" in body
assert "NormalizeEmptyTexture(entry);" in owner
assert "std::array<u64, 4> raw;" in tic
assert "((static_cast<GPUVAddr>(address_high) << 32) | address_low)" in tic

cpp=r"""
#include <array>
#include <cassert>
#include <cstdint>
using u64=std::uint64_t;
namespace Tegra::Texture {
enum class TextureFormat : std::uint32_t { A8B8G8R8=8, R16=27 };
enum class ComponentType : std::uint32_t { UNORM=1, SNORM=2 };
enum class TextureType : std::uint32_t { Texture1D=1, Texture2D=2 };
template <class T> struct Field {
    T value{};
    T Value() const noexcept { return value; }
    void Assign(T v) noexcept {value=v;}
};
template <> struct Field<std::uint32_t> {
    std::uint32_t value{};
    std::uint32_t Value() const noexcept{return value;}
    void Assign(std::uint32_t v) noexcept{value=v;}
};
struct TICEntry {
    std::array<u64,4> raw{};
    Field<TextureFormat> format{};
    Field<ComponentType> r_type{},g_type{},b_type{},a_type{};
    Field<TextureType> texture_type{};
    Field<std::uint32_t> normalized_coords{};
    u64 address{};
    u64 Address() const noexcept { return address; }
};
}
""" + body + r"""
int main() {
 using namespace Tegra::Texture;
 {
   TICEntry entry{};
   NormalizeEmptyTexture(entry);
   assert(entry.format.Value()==TextureFormat::A8B8G8R8);
   assert(entry.texture_type.Value()==TextureType::Texture2D);
   assert(entry.normalized_coords.Value()==1);
   assert(entry.r_type.Value()==ComponentType::UNORM);
   assert(entry.g_type.Value()==ComponentType::UNORM);
   assert(entry.b_type.Value()==ComponentType::UNORM);
   assert(entry.a_type.Value()==ComponentType::UNORM);
 }
 {
   TICEntry entry{};
   entry.raw[1]=0x1234; // header-populated, zero image address/format
   entry.texture_type.Assign(TextureType::Texture1D);
   NormalizeEmptyTexture(entry);
   assert(entry.texture_type.Value()==TextureType::Texture2D);
   assert(entry.format.Value()==TextureFormat::A8B8G8R8);
 }
 {
   TICEntry entry{};
   entry.raw[1]=42;
   entry.format.Assign(TextureFormat::R16);
   entry.address=0x1000;
   entry.texture_type.Assign(TextureType::Texture1D);
   NormalizeEmptyTexture(entry);
   assert(entry.format.Value()==TextureFormat::R16);
   assert(entry.texture_type.Value()==TextureType::Texture1D);
 }
 {
   TICEntry entry{};
   entry.raw[1]=42;
   entry.format.Assign(TextureFormat::R16);
   entry.texture_type.Assign(TextureType::Texture1D);
   NormalizeEmptyTexture(entry); // missing address, known format is NOT null
   assert(entry.format.Value()==TextureFormat::R16);
   assert(entry.texture_type.Value()==TextureType::Texture1D);
 }
 {
   TICEntry entry{};
   entry.raw[1]=42;
   entry.address=0x100000000ULL;
   entry.texture_type.Assign(TextureType::Texture1D);
   NormalizeEmptyTexture(entry); // valid address, unknown format not normal
   assert(entry.format.Value()==TextureFormat{});
   assert(entry.texture_type.Value()==TextureType::Texture1D);
 }
}
""";
with tempfile.TemporaryDirectory(prefix="encore-null-tic-") as directory:
    td=Path(directory)
    source=td/"test.cpp"
    source.write_text(cpp)
    for opt in ("-O0","-O2"):
        args=[os.environ.get("CXX","c++"),"-std=c++20",opt,"-Wall","-Wextra","-Werror",
              "-fsanitize=undefined","-fno-sanitize-recover=all",
              str(source),"-o",str(td/("test"+opt))]
        compile=subprocess.run(args,capture_output=True,text=True,timeout=60)
        if compile.returncode:
            raise RuntimeError("actual null TIC body failed to compile: \n"+compile.stdout+compile.stderr)
        run=subprocess.run([str(td/("test"+opt))],capture_output=True,text=True,timeout=20)
        if run.returncode:
            raise RuntimeError("actual null TIC body violated contract: \n"+run.stdout+run.stderr)
print("NULL_SEMANTIC_TIC_SHADER_PASS cases=5 O0_O2=1 UBSan=1 original_cpp=1 PS5=unverified")
