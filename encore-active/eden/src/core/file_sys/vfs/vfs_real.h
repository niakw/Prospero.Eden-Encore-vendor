// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Ported from Lichii #3166 (therealshulgin) and 617b3864 (zortos293), via
// Eglantine #1280: concurrent real VFS reads with positional ReadAt.

#pragma once

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "common/intrusive_list.h"
#include "core/file_sys/fs_filesystem.h"
#include "core/file_sys/vfs/vfs.h"

namespace Common::FS {
class IOFile;
}

namespace FileSys {

struct FileReference : public Common::IntrusiveListBaseNode<FileReference> {
    std::shared_ptr<Common::FS::IOFile> file{};
    size_t active_reads{};
    size_t pending_closes{};
};

class RealVfsFile;
class RealVfsDirectory;

// State shared by a RealVfsFilesystem and every file it hands out. The
// filesystem owns one reference and each RealVfsFile holds another, so the
// block stays valid until the last file using it is gone, even when a file
// outlives its filesystem (see Lichii #1673). `alive` is cleared when the
// filesystem is destroyed; files then stop reopening handles or changing the
// cache and reference lists, and operations that need the filesystem fail.
struct RealVfsSharedState {
    using ReferenceListType = Common::IntrusiveListBaseTraits<FileReference>::ListType;
    using FileCache = std::map<std::string, std::weak_ptr<VfsFile>, std::less<>>;
    FileCache cache;
    ReferenceListType open_references;
    ReferenceListType closed_references;
    std::mutex list_lock;
    std::condition_variable reads_cv;
    size_t num_open_files{};
    std::atomic_bool alive{true};
};

class RealVfsFilesystem : public VfsFilesystem {
public:
    RealVfsFilesystem();
    ~RealVfsFilesystem() override;

    std::string GetName() const override;
    bool IsReadable() const override;
    bool IsWritable() const override;
    VfsEntryType GetEntryType(std::string_view path) const override;
    VirtualFile OpenFile(std::string_view path, OpenMode perms = OpenMode::Read) override;
    VirtualFile CreateFile(std::string_view path, OpenMode perms = OpenMode::ReadWrite) override;
    VirtualFile CopyFile(std::string_view old_path, std::string_view new_path) override;
    VirtualFile MoveFile(std::string_view old_path, std::string_view new_path) override;
    bool DeleteFile(std::string_view path) override;
    VirtualDir OpenDirectory(std::string_view path, OpenMode perms = OpenMode::Read) override;
    VirtualDir CreateDirectory(std::string_view path,
                               OpenMode perms = OpenMode::ReadWrite) override;
    VirtualDir CreateExtractionDirectory(std::string_view base_path,
                                         std::string_view relative_path) override;
    VirtualDir CopyDirectory(std::string_view old_path, std::string_view new_path) override;
    VirtualDir MoveDirectory(std::string_view old_path, std::string_view new_path) override;
    bool DeleteDirectory(std::string_view path) override;

private:
    std::shared_ptr<RealVfsSharedState> state;

private:
    friend class RealVfsFile;
    static void RefreshReferenceLocked(RealVfsSharedState& state, const std::string& path,
                                       OpenMode perms, FileReference& reference);
    static void DropReference(RealVfsSharedState& state,
                              std::unique_ptr<FileReference>&& reference);
    static bool MoveFileLocked(RealVfsSharedState& state, std::unique_lock<std::mutex>& lock,
                               const std::string& old_path, const std::string& new_path);

private:
    friend class RealVfsDirectory;
    VirtualFile OpenFileFromEntry(std::string_view path, std::optional<u64> size,
                                  std::optional<std::string> parent_path,
                                  OpenMode perms = OpenMode::Read);

private:
    static void CloseCachedReferenceLocked(RealVfsSharedState& state,
                                           std::unique_lock<std::mutex>& lock,
                                           const std::string& path);
    static void CloseReferenceLocked(RealVfsSharedState& state, FileReference& reference);
    static void EvictSingleReferenceLocked(RealVfsSharedState& state);
    static void InsertReferenceIntoListLocked(RealVfsSharedState& state, FileReference& reference);
    static void RemoveReferenceFromListLocked(RealVfsSharedState& state,
                                              FileReference& reference);
};

// An implementation of VfsFile that represents a file on the user's computer.
class RealVfsFile : public VfsFile {
    friend class RealVfsDirectory;
    friend class RealVfsFilesystem;

public:
    ~RealVfsFile() override;

    std::string GetName() const override;
    std::size_t GetSize() const override;
    bool Resize(std::size_t new_size) override;
    VirtualDir GetContainingDirectory() const override;
    bool IsWritable() const override;
    bool IsReadable() const override;
    std::size_t Read(u8* data, std::size_t length, std::size_t offset) const override;
    std::size_t Write(const u8* data, std::size_t length, std::size_t offset) override;
    bool Rename(std::string_view name) override;

private:
    RealVfsFile(RealVfsFilesystem& base, std::shared_ptr<RealVfsSharedState> state,
                std::unique_ptr<FileReference> reference, const std::string& path,
                OpenMode perms = OpenMode::Read, std::optional<u64> size = {},
                std::optional<std::string> parent_path = {});

    RealVfsFilesystem& base;
    std::shared_ptr<RealVfsSharedState> state;
    std::unique_ptr<FileReference> reference;
    std::string path;
    std::string parent_path;
    std::vector<std::string> path_components;
    std::optional<u64> size;
    OpenMode perms;
};

// An implementation of VfsDirectory that represents a directory on the user's computer.
class RealVfsDirectory : public VfsDirectory {
    friend class RealVfsFilesystem;

public:
    ~RealVfsDirectory() override;

    VirtualFile GetFileRelative(std::string_view relative_path) const override;
    VirtualDir GetDirectoryRelative(std::string_view relative_path) const override;
    VirtualFile GetFile(std::string_view name) const override;
    VirtualDir GetSubdirectory(std::string_view name) const override;
    VirtualFile CreateFileRelative(std::string_view relative_path) override;
    VirtualDir CreateDirectoryRelative(std::string_view relative_path) override;
    bool DeleteSubdirectoryRecursive(std::string_view name) override;
    std::vector<VirtualFile> GetFiles() const override;
    FileTimeStampRaw GetFileTimeStamp(std::string_view path) const override;
    std::vector<VirtualDir> GetSubdirectories() const override;
    bool IsWritable() const override;
    bool IsReadable() const override;
    std::string GetName() const override;
    VirtualDir GetParentDirectory() const override;
    VirtualDir CreateSubdirectory(std::string_view name) override;
    VirtualFile CreateFile(std::string_view name) override;
    bool DeleteSubdirectory(std::string_view name) override;
    bool DeleteFile(std::string_view name) override;
    bool Rename(std::string_view name) override;
    std::string GetFullPath() const override;
    std::map<std::string, VfsEntryType, std::less<>> GetEntries() const override;

private:
    RealVfsDirectory(RealVfsFilesystem& base, const std::string& path,
                     OpenMode perms = OpenMode::Read, bool extraction = false);

    template <typename T, typename R>
    std::vector<std::shared_ptr<R>> IterateEntries() const;

    RealVfsFilesystem& base;
    std::string path;
    std::string parent_path;
    std::vector<std::string> path_components;
    OpenMode perms;
    bool extraction;
};

} // namespace FileSys
