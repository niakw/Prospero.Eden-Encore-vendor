#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Execute the maintained C++ FS path owner with original ABI enums.

A real NS1 homebrew queried spaces 100/101 and got fatal source assertions.
Keep the capture oracle unchanged; verify the active source itself instead.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "encore-active/eden/src/core/file_sys/savedata_factory.cpp").read_text()
hdr = (ROOT / "encore-active/eden/src/core/file_sys/fs_save_data_types.h").read_text()
service = (ROOT / "encore-active/eden/src/core/hle/service/filesystem/fsp/fsp_srv.cpp").read_text()
reader = (ROOT / "encore-active/eden/src/core/hle/service/filesystem/fsp/fs_i_save_data_info_reader.cpp").read_text()
enum = re.search(r"enum class SaveDataSpaceId : u8 \{[^}]+\};", hdr)
assert enum, "original SaveDataSpaceId ABI missing"
begin = "std::string SaveDataFactory::GetSaveDataSpaceIdPath(SaveDataSpaceId space) {"
end = "\nstd::string SaveDataFactory::GetFullPath("
assert src.count(begin) == src.count(end) == 1
body = begin + src.split(begin, 1)[1].split(end, 1)[0]
assert 'ASSERT_MSG(false, "Unrecognized SaveDataSpaceId:' in body
for space in ("SdSystem", "ProperSystem", "SafeMode"):
    assert f"case SaveDataSpaceId::{space}:" in body, space
    assert f"{space} =" in enum.group(0), space
assert service.count("SaveDataSpaceId::ProperSystem:") >= 2
assert service.count("SaveDataSpaceId::SafeMode:") >= 2
assert "FindAllSaves(FileSys::SaveDataSpaceId::System);" in reader

cpp = """#include <array>
#include <cassert>
#include <cstdint>
#include <string>
using u8 = std::uint8_t;
#define ASSERT_MSG(cond, format, ...) assert(cond)
namespace FileSys {
""" + enum.group(0) + """
class SaveDataFactory {
public:
    static std::string GetSaveDataSpaceIdPath(SaveDataSpaceId);
};
""" + body + """
}
int main() {
    using namespace FileSys;
    const auto get = SaveDataFactory::GetSaveDataSpaceIdPath;
    assert(get(SaveDataSpaceId::System) == "/system/");
    assert(get(SaveDataSpaceId::User) == "/user/");
    assert(get(SaveDataSpaceId::SdUser) == "/user/"); // existing NS1 ABI
    assert(get(SaveDataSpaceId::Temporary) == "/temp/");
    assert(get(SaveDataSpaceId::SdSystem) == "/sd_system/");
    assert(get(SaveDataSpaceId::ProperSystem) == "/proper_system/");
    assert(get(SaveDataSpaceId::SafeMode) == "/safe_mode/");
    const std::array<std::string, 4> isolated = {
        get(SaveDataSpaceId::System), get(SaveDataSpaceId::SdSystem),
        get(SaveDataSpaceId::ProperSystem), get(SaveDataSpaceId::SafeMode)};
    for (unsigned i = 0; i < isolated.size(); ++i)
        for (unsigned j = i + 1; j < isolated.size(); ++j)
            assert(isolated[i] != isolated[j]);
}
"""
compiler = shutil.which("clang++") or shutil.which("g++")
assert compiler, "host C++ compiler required for active runtime owner"
with tempfile.TemporaryDirectory(prefix="encore-save-space-") as tmp:
    path = Path(tmp) / "save_spaces.cpp"
    binary = Path(tmp) / "save_spaces"
    path.write_text(cpp)
    subprocess.run([compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                    str(path), "-o", str(binary)], check=True, timeout=30)
    subprocess.run([str(binary)], check=True, timeout=15)
print("ACTIVE_SAVE_SPACE_PATH_PASS spaces=7 isolated=4")
