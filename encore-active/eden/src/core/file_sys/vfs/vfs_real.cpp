// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Ported from Lichii #3166 (therealshulgin) and 617b3864 (zortos293), via
// Eglantine #1280: concurrent real VFS reads with positional ReadAt.

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>
#include "common/assert.h"
#include "common/fs/file.h"
#include "common/fs/fs.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "core/file_sys/vfs/vfs.h"
#include "core/file_sys/vfs/vfs_real.h"

// For FileTimeStampRaw
#include <sys/stat.h>

#ifdef _MSC_VER
#define stat _stat64
#endif

#ifdef __ANDROID__
#include "common/fs/fs_android.h"
#endif

namespace FileSys {

namespace FS = Common::FS;

namespace {

// PS5 has a substantially lower *effective* descriptor budget than
// RLIMIT_NOFILE reports. EglantinePS5's MKW/loose RomFS failure (267 real
// handles) was addressed by a 128-reference VFS cache budget together with
// limiting Mesa's multipart cache to four parts. Keep the existing locked
// LRU eviction/reopen machinery and the normal desktop limit.
#if defined(__PROSPERO__)
constexpr size_t MaxOpenFiles = 128;
#else
constexpr size_t MaxOpenFiles = 8192;
#endif

bool IsWithinRoot(std::string_view root, std::string_view full_path) {
    if (root.empty())
        return true;

    if (full_path.size() < root.size() || full_path.substr(0, root.size()) != root)
        return false;

    return full_path.size() == root.size() || full_path[root.size()] == '/' || full_path[root.size()] == '\\';
}

bool IsExtractionComponent(std::string_view name) {
    if (!IsArchivePathComponent(name)) {
        return false;
    }
#ifdef _WIN32
    if (name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("<>\"|?*") != std::string_view::npos ||
        std::ranges::any_of(name, [](unsigned char c) { return c < 32; })) {
        return false;
    }

    // DOS device names are reserved even with an extension.
    std::string device{name.substr(0, name.find('.'))};
    while (!device.empty() && device.back() == ' ') {
        device.pop_back();
    }
    for (char& c : device) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    if (device == "CON" || device == "PRN" || device == "AUX" || device == "NUL" ||
        device == "CONIN$" || device == "CONOUT$") {
        return false;
    }
    if (device.starts_with("COM") || device.starts_with("LPT")) {
        const auto number = std::string_view{device}.substr(3);
        if ((number.size() == 1 && number.front() >= '0' && number.front() <= '9') ||
            number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3") {
            return false;
        }
    }
#endif
    return true;
}

bool CanCreateExtractionEntry(std::string_view path, bool directory) {
    namespace fs = std::filesystem;
    const fs::path host_path{FS::ToU8String(path)};
#ifdef _WIN32
    // Reject every reparse tag, including junctions.
    const auto attributes = GetFileAttributesW(host_path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        return false;
    }
#endif
    std::error_code ec;
    const auto status = fs::symlink_status(host_path, ec);
    if (ec) {
        return ec == std::errc::no_such_file_or_directory;
    }
    if (directory) {
        return fs::is_directory(status);
    }
    // Truncating an existing hard link can also change a file outside the extraction tree.
    return fs::is_regular_file(status) && fs::hard_link_count(host_path, ec) == 1 && !ec;
}

constexpr FS::FileAccessMode ModeFlagsToFileAccessMode(OpenMode mode) {
    switch (mode) {
    case OpenMode::Read:
        return FS::FileAccessMode::Read;
    case OpenMode::Write:
    case OpenMode::ReadWrite:
    case OpenMode::AllowAppend:
    case OpenMode::All:
        return FS::FileAccessMode::ReadWrite;
    default:
        return {};
    }
}

} // Anonymous namespace

RealVfsFilesystem::RealVfsFilesystem()
    : VfsFilesystem(nullptr), state(std::make_shared<RealVfsSharedState>()) {}

RealVfsFilesystem::~RealVfsFilesystem() {
    // Files outliving this object only touch the shared state block, which
    // stays valid until the last file referencing it is gone. Take the lock
    // so a file operation already inside the filesystem finishes before the
    // state is marked dead, and later operations fail cleanly.
    std::scoped_lock lk{state->list_lock};
    state->alive.store(false);
}

std::string RealVfsFilesystem::GetName() const {
    return "Real";
}

bool RealVfsFilesystem::IsReadable() const {
    return true;
}

bool RealVfsFilesystem::IsWritable() const {
    return true;
}

VfsEntryType RealVfsFilesystem::GetEntryType(std::string_view path_) const {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    if (!FS::Exists(path)) {
        return VfsEntryType::None;
    }
    if (FS::IsDir(path)) {
        return VfsEntryType::Directory;
    }

    return VfsEntryType::File;
}

VirtualFile RealVfsFilesystem::OpenFileFromEntry(std::string_view path_, std::optional<u64> size,
                                                 std::optional<std::string> parent_path,
                                                 OpenMode perms) {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    std::scoped_lock lk{state->list_lock};

    if (auto it = state->cache.find(path); it != state->cache.end()) {
        if (auto file = it->second.lock(); file) {
            return file;
        }
    }

    if (!size && !FS::IsFile(path)) {
        return nullptr;
    }

    auto reference = std::make_unique<FileReference>();
    InsertReferenceIntoListLocked(*state, *reference);

    auto file = std::shared_ptr<RealVfsFile>(new RealVfsFile(
        *this, state, std::move(reference), path, perms, size, std::move(parent_path)));
    state->cache[path] = file;

    return file;
}

VirtualFile RealVfsFilesystem::OpenFile(std::string_view path_, OpenMode perms) {
    return OpenFileFromEntry(path_, {}, {}, perms);
}

VirtualFile RealVfsFilesystem::CreateFile(std::string_view path_, OpenMode perms) {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    {
        std::unique_lock lk{state->list_lock};
#ifdef _WIN32
        CloseCachedReferenceLocked(*state, lk, path);
#endif
        state->cache.erase(path);
    }

    // Current usages of CreateFile expect to delete the contents of an existing file.
    if (FS::IsFile(path)) {
        FS::IOFile temp{path, FS::FileAccessMode::Write, FS::FileType::BinaryFile};

        if (!temp.IsOpen()) {
            return nullptr;
        }

        temp.Close();

        return OpenFile(path, perms);
    }

    if (!FS::NewFile(path)) {
        return nullptr;
    }

    return OpenFile(path, perms);
}

VirtualFile RealVfsFilesystem::CopyFile(std::string_view old_path_, std::string_view new_path_) {
    // Unused
    return nullptr;
}

VirtualFile RealVfsFilesystem::MoveFile(std::string_view old_path_, std::string_view new_path_) {
    const auto old_path = FS::SanitizePath(old_path_, FS::DirectorySeparator::PlatformDefault);
    const auto new_path = FS::SanitizePath(new_path_, FS::DirectorySeparator::PlatformDefault);
    {
        std::unique_lock lk{state->list_lock};
        if (!MoveFileLocked(*state, lk, old_path, new_path)) {
            return nullptr;
        }
    }
    return OpenFile(new_path, OpenMode::ReadWrite);
}

bool RealVfsFilesystem::DeleteFile(std::string_view path_) {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    std::unique_lock lk{state->list_lock};
#ifdef _WIN32
    CloseCachedReferenceLocked(*state, lk, path);
#endif
    state->cache.erase(path);
    return FS::RemoveFile(path);
}

VirtualDir RealVfsFilesystem::OpenDirectory(std::string_view path_, OpenMode perms) {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    return std::shared_ptr<RealVfsDirectory>(new RealVfsDirectory(*this, path, perms));
}

VirtualDir RealVfsFilesystem::CreateDirectory(std::string_view path_, OpenMode perms) {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    if (!FS::CreateDirs(path)) {
        return nullptr;
    }
    return std::shared_ptr<RealVfsDirectory>(new RealVfsDirectory(*this, path, perms));
}

VirtualDir RealVfsFilesystem::CreateExtractionDirectory(std::string_view base_path,
                                                        std::string_view relative_path) {
    if (relative_path.empty() || relative_path.front() == '/' || relative_path.front() == '\\') {
        return nullptr;
    }
    const auto path = FS::SanitizePath(base_path, FS::DirectorySeparator::PlatformDefault);
    const auto components = FS::SplitPathComponents(relative_path);
    if (!std::ranges::all_of(components, IsExtractionComponent) || !FS::CreateDirs(path)) {
        return nullptr;
    }

    VirtualDir dir{new RealVfsDirectory(*this, path, OpenMode::ReadWrite, true)};
    for (const auto component : components) {
        dir = dir->CreateSubdirectory(component);
        if (!dir) {
            return nullptr;
        }
    }
    return dir;
}

VirtualDir RealVfsFilesystem::CopyDirectory(std::string_view old_path_,
                                            std::string_view new_path_) {
    // Unused
    return nullptr;
}

VirtualDir RealVfsFilesystem::MoveDirectory(std::string_view old_path_,
                                            std::string_view new_path_) {
    const auto old_path = FS::SanitizePath(old_path_, FS::DirectorySeparator::PlatformDefault);
    const auto new_path = FS::SanitizePath(new_path_, FS::DirectorySeparator::PlatformDefault);

    if (!FS::RenameDir(old_path, new_path)) {
        return nullptr;
    }
    return OpenDirectory(new_path, OpenMode::ReadWrite);
}

bool RealVfsFilesystem::DeleteDirectory(std::string_view path_) {
    const auto path = FS::SanitizePath(path_, FS::DirectorySeparator::PlatformDefault);
    return FS::RemoveDirRecursively(path);
}

bool RealVfsFilesystem::MoveFileLocked(RealVfsSharedState& state, std::unique_lock<std::mutex>& lk,
                                       const std::string& old_path,
                                       const std::string& new_path) {
#ifdef _WIN32
    CloseCachedReferenceLocked(state, lk, old_path);
#endif
    if (!FS::RenameFile(old_path, new_path)) {
        return false;
    }
#ifndef _WIN32
    CloseCachedReferenceLocked(state, lk, old_path);
#endif
    state.cache.erase(old_path);
    state.cache.erase(new_path);
    return true;
}

void RealVfsFilesystem::RefreshReferenceLocked(RealVfsSharedState& state, const std::string& path,
                                               OpenMode perms, FileReference& reference) {
    // The owning filesystem is gone: leave the reference lists untouched. The
    // caller still owns the reference and can use an already-open handle, but
    // nothing is reopened or re-linked after teardown.
    if (!state.alive.load()) {
        return;
    }

    // Temporarily remove from list.
    RemoveReferenceFromListLocked(state, reference);

    // Restore file if needed.
    if (!reference.file) {
        EvictSingleReferenceLocked(state);

        reference.file =
            FS::FileOpen(path, ModeFlagsToFileAccessMode(perms), FS::FileType::BinaryFile);
        if (reference.file) {
            state.num_open_files++;
        }
    }

    // Reinsert into list.
    InsertReferenceIntoListLocked(state, reference);
}

void RealVfsFilesystem::DropReference(RealVfsSharedState& state,
                                      std::unique_ptr<FileReference>&& reference) {
    // Safe after the owning filesystem is gone: everything touched here lives
    // in the shared block, which outlives every file using it.
    std::scoped_lock lk{state.list_lock};

    // Remove from list.
    RemoveReferenceFromListLocked(state, *reference);

    // Close the file.
    if (reference->file) {
        reference->file.reset();
        state.num_open_files--;
    }
}

void RealVfsFilesystem::CloseCachedReferenceLocked(RealVfsSharedState& state,
                                                   std::unique_lock<std::mutex>& lock,
                                                   const std::string& path) {
    while (true) {
        const auto it = state.cache.find(path);
        if (it == state.cache.end()) {
            return;
        }
        auto keep_alive = it->second.lock();
        if (!keep_alive) {
            state.cache.erase(it);
            return;
        }
        FileReference* const reference =
            static_cast<RealVfsFile*>(keep_alive.get())->reference.get();
        const bool had_file = reference->file != nullptr;
        if (had_file) {
            if (reference->active_reads == 0) {
                CloseReferenceLocked(state, *reference);
            } else {
                reference->pending_closes++;
                state.reads_cv.wait(lock, [&] { return reference->active_reads == 0; });
                if (--reference->pending_closes == 0) {
                    state.reads_cv.notify_all();
                }
                if (reference->file) {
                    CloseReferenceLocked(state, *reference);
                }
            }
        }
        lock.unlock();
        keep_alive.reset();
        lock.lock();
        if (!had_file) {
            const auto expired = state.cache.find(path);
            if (expired != state.cache.end() && expired->second.expired()) {
                state.cache.erase(expired);
            }
            return;
        }
    }
}

void RealVfsFilesystem::CloseReferenceLocked(RealVfsSharedState& state, FileReference& reference) {
    if (!reference.file) {
        return;
    }
    RemoveReferenceFromListLocked(state, reference);
    reference.file.reset();
    state.num_open_files--;
    InsertReferenceIntoListLocked(state, reference);
}

void RealVfsFilesystem::EvictSingleReferenceLocked(RealVfsSharedState& state) {
    if (state.num_open_files < MaxOpenFiles || state.open_references.empty()) {
        return;
    }

    // Skip references with readers or pending closes; they are not evictable yet.
    for (auto it = state.open_references.rbegin(); it != state.open_references.rend(); ++it) {
        if (it->active_reads == 0 && it->pending_closes == 0) {
            CloseReferenceLocked(state, *it);
            return;
        }
    }
}

void RealVfsFilesystem::InsertReferenceIntoListLocked(RealVfsSharedState& state,
                                                      FileReference& reference) {
    if (reference.file) {
        state.open_references.push_front(reference);
    } else {
        state.closed_references.push_front(reference);
    }
}

void RealVfsFilesystem::RemoveReferenceFromListLocked(RealVfsSharedState& state,
                                                      FileReference& reference) {
    if (reference.file) {
        state.open_references.erase(state.open_references.iterator_to(reference));
    } else {
        state.closed_references.erase(state.closed_references.iterator_to(reference));
    }
}

RealVfsFile::RealVfsFile(RealVfsFilesystem& base_, std::shared_ptr<RealVfsSharedState> state_,
                         std::unique_ptr<FileReference> reference_, const std::string& path_,
                         OpenMode perms_, std::optional<u64> size_,
                         std::optional<std::string> parent_path_)
    : base(base_), state(std::move(state_)), reference(std::move(reference_)), path(path_),
      parent_path(parent_path_ ? std::move(*parent_path_) : FS::GetParentPath(path_)),
      path_components(FS::SplitPathComponentsCopy(path_)), size(size_), perms(perms_) {}

RealVfsFile::~RealVfsFile() {
    RealVfsFilesystem::DropReference(*state, std::move(reference));
}

std::string RealVfsFile::GetName() const {
#ifdef __ANDROID__
    if (path[0] != '/') {
        return FS::Android::GetFilename(path);
    }
#endif
    return path_components.empty() ? "" : std::string(path_components.back());
}

std::size_t RealVfsFile::GetSize() const {
    if (size) {
        return *size;
    }
    std::scoped_lock lk{state->list_lock};
    RealVfsFilesystem::RefreshReferenceLocked(*state, path, perms, *reference);
    return reference->file ? reference->file->GetSize() : 0;
}

bool RealVfsFile::Resize(std::size_t new_size) {
    size.reset();
    std::scoped_lock lk{state->list_lock};
    RealVfsFilesystem::RefreshReferenceLocked(*state, path, perms, *reference);
    return reference->file ? reference->file->SetSize(new_size) : false;
}

VirtualDir RealVfsFile::GetContainingDirectory() const {
    // The lock stays held across OpenDirectory: the filesystem destructor takes
    // it before marking the state dead, so the owner cannot go away mid-call.
    std::scoped_lock lk{state->list_lock};
    if (!state->alive.load()) {
        return nullptr;
    }
    return base.OpenDirectory(parent_path, perms);
}

bool RealVfsFile::IsWritable() const {
    return True(perms & OpenMode::Write);
}

bool RealVfsFile::IsReadable() const {
    return True(perms & OpenMode::Read);
}

std::size_t RealVfsFile::Read(u8* data, std::size_t length, std::size_t offset) const {
    if (!IsWritable()) {
        std::shared_ptr<FS::IOFile> io_file;
        {
            std::unique_lock lk{state->list_lock};
            state->reads_cv.wait(lk, [this] { return reference->pending_closes == 0; });
            RealVfsFilesystem::RefreshReferenceLocked(*state, path, perms, *reference);
            io_file = reference->file;
            if (io_file) {
                reference->active_reads++;
            }
        }
        if (!io_file) {
            return 0;
        }
        const std::size_t read =
            io_file->ReadAt(static_cast<u64>(offset), std::span{data, length});
        io_file.reset();
        {
            std::scoped_lock lk{state->list_lock};
            if (--reference->active_reads == 0 && reference->pending_closes > 0) {
                state->reads_cv.notify_all();
            }
        }
        return read;
    }
    std::scoped_lock lk{state->list_lock};
    RealVfsFilesystem::RefreshReferenceLocked(*state, path, perms, *reference);
    if (!reference->file || !reference->file->Seek(static_cast<s64>(offset))) {
        return 0;
    }
    return reference->file->ReadSpan(std::span{data, length});
}

std::size_t RealVfsFile::Write(const u8* data, std::size_t length, std::size_t offset) {
    size.reset();
    std::scoped_lock lk{state->list_lock};
    RealVfsFilesystem::RefreshReferenceLocked(*state, path, perms, *reference);
    if (!reference->file || !reference->file->Seek(static_cast<s64>(offset))) {
        return 0;
    }
    return reference->file->WriteSpan(std::span{data, length});
}

bool RealVfsFile::Rename(std::string_view name) {
    std::unique_lock lk{state->list_lock};
    // The owning filesystem is gone: the cache this would re-key is no longer
    // being maintained.
    if (!state->alive.load()) {
        return false;
    }
    return RealVfsFilesystem::MoveFileLocked(*state, lk, path,
                                             parent_path + '/' + std::string(name));
}

// TODO(DarkLordZach): MSVC would not let me combine the following two functions using 'if
// constexpr' because there is a compile error in the branch not used.

template <>
std::vector<VirtualFile> RealVfsDirectory::IterateEntries<RealVfsFile, VfsFile>() const {
    if (perms == OpenMode::AllowAppend) {
        return {};
    }

    std::vector<VirtualFile> out;

    const FS::DirEntryCallable callback = [this,
                                           &out](const std::filesystem::directory_entry& entry) {
        const auto full_path_string = FS::PathToUTF8String(entry.path());

        out.emplace_back(base.OpenFileFromEntry(full_path_string, entry.file_size(), path, perms));

        return true;
    };

    FS::IterateDirEntries(path, callback, FS::DirEntryFilter::File);

    return out;
}

template <>
std::vector<VirtualDir> RealVfsDirectory::IterateEntries<RealVfsDirectory, VfsDirectory>() const {
    if (perms == OpenMode::AllowAppend) {
        return {};
    }

    std::vector<VirtualDir> out;

    const FS::DirEntryCallable callback = [this,
                                           &out](const std::filesystem::directory_entry& entry) {
        const auto full_path_string = FS::PathToUTF8String(entry.path());

        out.emplace_back(base.OpenDirectory(full_path_string, perms));

        return true;
    };

    FS::IterateDirEntries(path, callback, FS::DirEntryFilter::Directory);

    return out;
}

RealVfsDirectory::RealVfsDirectory(RealVfsFilesystem& base_, const std::string& path_,
                                   OpenMode perms_, bool extraction_)
    : base(base_), path(FS::RemoveTrailingSlash(path_)), parent_path(FS::GetParentPath(path)),
      path_components(FS::SplitPathComponentsCopy(path)), perms(perms_), extraction(extraction_) {
    if (!extraction && !FS::Exists(path) && True(perms & OpenMode::Write)) {
        void(FS::CreateDirs(path));
    }
}

RealVfsDirectory::~RealVfsDirectory() = default;

VirtualFile RealVfsDirectory::GetFileRelative(std::string_view relative_path) const {
    const auto full_path = FS::SanitizePath(path + '/' + std::string(relative_path));
    if (!FS::Exists(full_path) || FS::IsDir(full_path)
        || !IsWithinRoot(FS::SanitizePath(path), full_path)) {
        return nullptr;
    }
    return base.OpenFile(full_path, perms);
}

VirtualDir RealVfsDirectory::GetDirectoryRelative(std::string_view relative_path) const {
    const auto full_path = FS::SanitizePath(path + '/' + std::string(relative_path));
    if (!FS::Exists(full_path) || !FS::IsDir(full_path)
        || !IsWithinRoot(FS::SanitizePath(path), full_path)) {
        return nullptr;
    }
    return base.OpenDirectory(full_path, perms);
}

VirtualFile RealVfsDirectory::GetFile(std::string_view name) const {
    return GetFileRelative(name);
}

VirtualDir RealVfsDirectory::GetSubdirectory(std::string_view name) const {
    return GetDirectoryRelative(name);
}

VirtualFile RealVfsDirectory::CreateFileRelative(std::string_view relative_path) {
    if (extraction) {
        return CreateFile(relative_path);
    }
    const auto full_path = FS::SanitizePath(path + '/' + std::string(relative_path));
    if (!FS::CreateParentDirs(full_path) || !IsWithinRoot(FS::SanitizePath(path), full_path)) {
        return nullptr;
    }
    return base.CreateFile(full_path, perms);
}

VirtualDir RealVfsDirectory::CreateDirectoryRelative(std::string_view relative_path) {
    if (extraction) {
        return CreateSubdirectory(relative_path);
    }
    const auto full_path = FS::SanitizePath(path + '/' + std::string(relative_path));
    return base.CreateDirectory(full_path, perms);
}

bool RealVfsDirectory::DeleteSubdirectoryRecursive(std::string_view name) {
    const auto full_path = FS::SanitizePath(this->path + '/' + std::string(name));
    return FS::RemoveDirRecursively(full_path);
}

std::vector<VirtualFile> RealVfsDirectory::GetFiles() const {
    return IterateEntries<RealVfsFile, VfsFile>();
}

FileTimeStampRaw RealVfsDirectory::GetFileTimeStamp(std::string_view path_) const {
    const auto full_path = FS::SanitizePath(path + '/' + std::string(path_));
    const auto fs_path = std::filesystem::path{FS::ToU8String(full_path)};

#ifdef _WIN32
    struct _stat64 file_status;
    const auto stat_result = _wstat64(fs_path.c_str(), &file_status);
#else
    struct stat file_status;
    const auto stat_result = stat(fs_path.c_str(), &file_status);
#endif

    if (stat_result != 0) {
        return {};
    }

    return {
        .created{static_cast<u64>(file_status.st_ctime)},
        .accessed{static_cast<u64>(file_status.st_atime)},
        .modified{static_cast<u64>(file_status.st_mtime)},
    };
}

std::vector<VirtualDir> RealVfsDirectory::GetSubdirectories() const {
    return IterateEntries<RealVfsDirectory, VfsDirectory>();
}

bool RealVfsDirectory::IsWritable() const {
    return True(perms & OpenMode::Write);
}

bool RealVfsDirectory::IsReadable() const {
    return True(perms & OpenMode::Read);
}

std::string RealVfsDirectory::GetName() const {
    return path_components.empty() ? "" : std::string(path_components.back());
}

VirtualDir RealVfsDirectory::GetParentDirectory() const {
    if (path_components.size() <= 1) {
        return nullptr;
    }

    return base.OpenDirectory(parent_path, perms);
}

VirtualDir RealVfsDirectory::CreateSubdirectory(std::string_view name) {
    const std::string subdir_path = (path + '/').append(name);
    if (!extraction) {
        return base.CreateDirectory(subdir_path, perms);
    }
    if (!IsExtractionComponent(name)) {
        return nullptr;
    }
    const auto normalized = FS::SanitizePath(subdir_path, FS::DirectorySeparator::PlatformDefault);
    if (!CanCreateExtractionEntry(normalized, true) || !FS::CreateDirs(normalized)) {
        return nullptr;
    }
    return VirtualDir{new RealVfsDirectory(base, normalized, perms, true)};
}

VirtualFile RealVfsDirectory::CreateFile(std::string_view name) {
    const std::string file_path = (path + '/').append(name);
    if (!extraction) {
        return base.CreateFile(file_path, perms);
    }
    if (!IsExtractionComponent(name)) {
        return nullptr;
    }
    const auto normalized = FS::SanitizePath(file_path, FS::DirectorySeparator::PlatformDefault);
    if (!CanCreateExtractionEntry(normalized, false)) {
        return nullptr;
    }
    return base.CreateFile(normalized, perms);
}

bool RealVfsDirectory::DeleteSubdirectory(std::string_view name) {
    const std::string subdir_path = (path + '/').append(name);
    return FS::RemoveDir(subdir_path);
}

bool RealVfsDirectory::DeleteFile(std::string_view name) {
    const std::string file_path = (path + '/').append(name);
    return base.DeleteFile(file_path);
}

bool RealVfsDirectory::Rename(std::string_view name) {
    const std::string new_name = (parent_path + '/').append(name);
    return base.MoveFile(path, new_name) != nullptr;
}

std::string RealVfsDirectory::GetFullPath() const {
    auto out = path;
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

std::map<std::string, VfsEntryType, std::less<>> RealVfsDirectory::GetEntries() const {
    if (perms == OpenMode::AllowAppend) {
        return {};
    }

    std::map<std::string, VfsEntryType, std::less<>> out;

    const FS::DirEntryCallable callback = [&out](const std::filesystem::directory_entry& entry) {
        const auto filename = FS::PathToUTF8String(entry.path().filename());
        out.insert_or_assign(filename,
                             entry.is_directory() ? VfsEntryType::Directory : VfsEntryType::File);
        return true;
    };

    FS::IterateDirEntries(path, callback);

    return out;
}

} // namespace FileSys
