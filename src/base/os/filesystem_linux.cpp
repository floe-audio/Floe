// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <ftw.h>
#include <link.h>
#include <linux/limits.h>
#include <mntent.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"

#include "filesystem.hpp"

ErrorCodeOr<MutableString> MappedFilePath(void const* address, Allocator& a) {
    auto const maps = fopen("/proc/self/maps", "re");
    if (!maps) return FilesystemErrnoErrorCode(errno, "fopen");
    DEFER { fclose(maps); };

    char* line_buffer = nullptr;
    usize line_buffer_size = 0;
    DEFER { free(line_buffer); };

    while (true) {
        auto const line_size = getline(&line_buffer, &line_buffer_size, maps);
        if (line_size <= 0) return ErrorCode {FilesystemError::PathDoesNotExist};

        // Lines look like this. The path can have spaces.
        // 7f6bbc12e000-7f6bbc2bf000 r-xp 00000000 08:02 135522                     /usr/lib64/libglib-2.0.so
        auto line = TrimEndIfMatches(String {line_buffer, (usize)line_size}, '\n');

        auto const start = ParseIntTrimString(line, ParseIntBase::Hexadecimal, false);
        if (!start || !StartsWith(line, '-')) continue;
        line.RemovePrefix(1);
        auto const end = ParseIntTrimString(line, ParseIntBase::Hexadecimal, false);
        if (!end || (uintptr)address < (uintptr)*start || (uintptr)address >= (uintptr)*end) continue;

        // There can't be a slash before the path.
        auto const path_start = Find(line, '/');
        if (!path_start) return ErrorCode {FilesystemError::PathDoesNotExist};
        // The file might have been replaced by an update since it was loaded.
        return a.Clone(TrimEndIfMatches(line.SubSpan(*path_start), " (deleted)"_s));
    }
}

static ErrorCodeOr<ssize> CopyFile(char const* source, char const* destination) {
    int input;
    int output;
    if ((input = open(source, O_RDONLY)) == -1) return FilesystemErrnoErrorCode(errno);
    DEFER { close(input); };
    if ((output = creat(destination, 0660)) == -1) return FilesystemErrnoErrorCode(errno);
    DEFER { close(output); };

    off_t bytes_copied = 0;
    struct stat fileinfo = {};
    if (fstat(input, &fileinfo) != 0) return FilesystemErrnoErrorCode(errno);
    // sendfile transfers at most ~2 GiB per call and may return short counts
    while (bytes_copied < fileinfo.st_size) {
        auto const result =
            sendfile(output, input, &bytes_copied, CheckedCast<usize>(fileinfo.st_size - bytes_copied));
        if (result == -1) {
            if (errno == EINTR) continue;
            return FilesystemErrnoErrorCode(errno);
        }
        if (result == 0) break;
    }

    return (ssize)bytes_copied;
}

ErrorCodeOr<void> CopyFile(String from, String to, ExistingDestinationHandling existing) {
    NullTerminatedPathBuffer from_buffer;
    NullTerminatedPathBuffer to_buffer;
    auto from_nt = TRY(NullTerminatedPath(from, from_buffer));
    auto to_nt = TRY(NullTerminatedPath(to, to_buffer));

    if (access(to_nt, F_OK) == 0) {
        switch (existing) {
            case ExistingDestinationHandling::Fail: return ErrorCode(FilesystemError::PathAlreadyExists);
            case ExistingDestinationHandling::Skip: return k_success;
            case ExistingDestinationHandling::Overwrite: break;
        }
    }

    TRY(CopyFile(from_nt, to_nt));
    return k_success;
}

static Span<char> PasswdBuffer(Arena& arena) {
    return arena.Alloc<char>(({
        auto const size = sysconf(_SC_GETPW_R_SIZE_MAX);
        size > 0 ? (usize)size : (usize)1024;
    }));
}

static Optional<String> PasswdHomeDirectory(int lookup_result, passwd const* found_entry) {
    if (lookup_result != 0 || !found_entry || !found_entry->pw_dir) return k_nullopt;
    return FromNullTerminated(found_entry->pw_dir);
}

static Optional<String> CurrentUserHomeDirectory(Arena& arena) {
    if (auto const home = secure_getenv("HOME"); home && *home) return FromNullTerminated(home);
    auto const buffer = PasswdBuffer(arena);
    passwd entry {};
    passwd* found_entry = nullptr;
    auto const lookup_result = getpwuid_r(getuid(), &entry, buffer.data, buffer.size, &found_entry);
    return PasswdHomeDirectory(lookup_result, found_entry);
}

static Optional<String> NamedUserHomeDirectory(String username, Arena& arena) {
    auto const buffer = PasswdBuffer(arena);
    passwd entry {};
    passwd* found_entry = nullptr;
    auto const lookup_result =
        getpwnam_r(NullTerminated(username, arena), &entry, buffer.data, buffer.size, &found_entry);
    return PasswdHomeDirectory(lookup_result, found_entry);
}

ErrorCodeOr<MutableString> AbsolutePath(Allocator& a, String path) {
    ASSERT(path.size);

    ArenaStartingFixed<2000> temp_path_allocator {Malloc::Instance()};

    // Like macOS, a ~ or ~user that can't be expanded is left as-is.
    auto const expanded_path = ({
        String result = path;
        if (StartsWith(path, '~')) {
            auto const first_component_end = Find(path, '/').ValueOr(path.size);
            auto const username = path.SubSpan(1, first_component_end - 1);
            auto const home = username.size ? NamedUserHomeDirectory(username, temp_path_allocator)
                                            : CurrentUserHomeDirectory(temp_path_allocator);
            if (home) {
                result =
                    path::Join(temp_path_allocator,
                               Array {(String)*home,
                                      path::TrimDirectorySeparatorsStart(path.SubSpan(first_component_end))});
            }
        }
        result;
    });

    auto const trimmed_path = path::TrimDirectorySeparatorsEnd(expanded_path);
    if (path::IsAbsolute(trimmed_path)) return a.Clone(trimmed_path);

    char cwd[PATH_MAX] {};
    if (!getcwd(cwd, sizeof(cwd))) return FilesystemErrnoErrorCode(errno);
    auto const joined = path::Join(a, Array {(String)FromNullTerminated(cwd), trimmed_path});
    ASSERT(path::IsAbsolute(joined));
    return joined;
}

ErrorCodeOr<MutableString> CanonicalizePath(Allocator& a, String path) {
    ArenaStartingFixed<2000> temp_path_allocator {Malloc::Instance()};
    auto const absolute_path = TRY(AbsolutePath(temp_path_allocator, path));

    char result[PATH_MAX] {};
    if (!realpath(NullTerminated(absolute_path, temp_path_allocator), result))
        return FilesystemErrnoErrorCode(errno);
    return FromNullTerminated(result).Clone(a);
}

static Optional<String> TrashDir(Arena& arena) {
    // "For every user  [2]_ a “home trash” directory MUST be available. Its name and location are
    // $XDG_DATA_HOME/Trash".
    if (auto const xdg_data_home = secure_getenv("XDG_DATA_HOME"))
        return path::Join(arena, Array {(String)FromNullTerminated(xdg_data_home), "Trash"_s});
    else
        LogDebug(ModuleName::Filesystem, "XDG_DATA_HOME not set");

    // We also check a fallback, though this isn't in the spec.
    if (char const* home = secure_getenv("HOME")) {
        auto path = path::Join(arena, Array {FromNullTerminated(home), ".local/share/Trash\0"_s});

        // We only accept the fallback if it already exists as a directory.
        struct ::stat info;
        auto r = ::stat(path.data, &info);
        if (r == 0 && (info.st_mode & S_IFMT) == S_IFDIR) {
            path.RemoveSuffix(1); // Remove null terminator.
            return path;
        }
    } else {
        LogDebug(ModuleName::Filesystem, "HOME not set");
    }

    return k_nullopt;
}

// We follow Trash Specification v1.0.
// https://cgit.freedesktop.org/xdg/xdg-specs/tree/trash/index.rst

// "Top directory, $topdir — the directory where a file system is mounted."
// We walk up from a directory until the parent is on a different device.
static ErrorCodeOr<String> TopDirectory(String dir, dev_t device, Arena& arena) {
    while (true) {
        auto const parent = path::Directory(dir);
        if (!parent) return dir;
        struct ::stat info;
        if (::stat(NullTerminated(*parent, arena), &info) != 0) return FilesystemErrnoErrorCode(errno);
        if (info.st_dev != device) return dir;
        dir = *parent;
    }
}

static ErrorCodeOr<String> TopDirectoryTrashDir(String topdir, Arena& arena) {
    auto const uid = getuid();

    // "When trashing a file, if this directory does not exist for the current user, the implementation MUST
    // immediately create it, without any warnings or delays for the user."
    auto const create_user_trash_dir = [&](String dir) -> ErrorCodeOr<String> {
        auto const dir_nt = NullTerminated(dir, arena);
        if (mkdir(dir_nt, 0700) != 0 && errno != EEXIST) return FilesystemErrnoErrorCode(errno);

        // Someone else could have created it, or made it a symlink.
        struct ::stat info;
        if (lstat(dir_nt, &info) != 0) return FilesystemErrnoErrorCode(errno);
        if (!S_ISDIR(info.st_mode) || info.st_uid != uid) return ErrorCode {FilesystemError::AccessDenied};
        return dir;
    };

    // "(1) An administrator can create an $topdir/.Trash directory. [...] the “sticky bit” in the permissions
    // must be set [...] The implementation also MUST check that this directory is not a symbolic link."
    {
        auto const admin_trash_dir = (String)path::Join(arena, Array {topdir, ".Trash"_s});
        struct ::stat info;
        if (lstat(NullTerminated(admin_trash_dir, arena), &info) == 0) {
            if (S_ISDIR(info.st_mode) && (info.st_mode & S_ISVTX)) {
                // "the implementation MUST, by default, fall back to method (2)" if this fails.
                if (auto const o = create_user_trash_dir(Format(arena, "{}/{}", admin_trash_dir, uid));
                    o.HasValue())
                    return o.Value();
            } else {
                LogDebug(ModuleName::Filesystem, "ignoring a top directory .Trash that fails the checks");
            }
        }
    }

    // "(2) If an $topdir/.Trash directory is absent, an $topdir/.Trash-$uid directory is to be used as the
    // user's trash directory for this device/partition."
    return create_user_trash_dir(Format(arena, "{}/.Trash-{}", topdir, uid));
}

struct TrashLocation {
    String trash_dir;
    // Absolute for the home trash. For a top directory trash it's relative to $topdir: "The system SHOULD
    // support absolute pathnames only in the “home trash” directory, not in the directories under $topdir."
    String trashinfo_path;
    bool allow_copy_from_other_filesystem;
};

static ErrorCodeOr<String> TrashInto(String path, TrashLocation location, Allocator& allocator) {
    ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};

    // "A trash directory contains two subdirectories, named **info** and **files**."
    auto const files_dir = (String)path::Join(temp_path_arena, Array {location.trash_dir, "files"_s});
    auto const info_dir = (String)path::Join(temp_path_arena, Array {location.trash_dir, "info"_s});

    TRY(CreateDirectory(files_dir, {.create_intermediate_directories = false, .fail_if_exists = false}));
    TRY(CreateDirectory(info_dir, {.create_intermediate_directories = false, .fail_if_exists = false}));

    auto seed = RandomSeed();
    constexpr usize k_attempts = 100;

    for (auto const _ : Range(k_attempts)) {
        auto const original_basename = path::Filename(path);

        // "The **$trash/files** directory contains the files and directories that were trashed. When a file
        // or directory is trashed, it MUST be moved into this directory  [5]_. The names of files in this
        // directory are to be determined by the implementation; the only limitation is that they must be
        // unique within the directory."
        auto const unique_name =
            Format(temp_path_arena,
                   "{}_{}",
                   original_basename,
                   IntToString(RandomU64(seed), {.base = IntToStringOptions::Base::Base32}));
        auto const trashed_path = (String)path::Join(temp_path_arena, Array {files_dir, unique_name});

        // The **$trash/info** directory contains an “information file” for every file and directory in
        // $trash/files. This file MUST have exactly the same name as the file or directory in $trash/files,
        // plus the extension “.trashinfo”
        auto const info_path = Format(temp_path_arena, "{}/{}.trashinfo\0", info_dir, unique_name);

        // When trashing a file or directory, the implementation MUST create the corresponding file in
        // $trash/info first. Moreover, it MUST try to do this in an atomic fashion, so that if two processes
        // try to trash files with the same filename this will result in two different trash files. On
        // Unix-line systems this is done by generating a filename, and then opening with O_EXCL. If that
        // succeeds the creation was atomic (at least on the same machine), if it fails you need to pick
        // another filename.
        {
            auto const info_fd = open(info_path.data, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (info_fd == -1) {
                if (errno == EEXIST) continue;
                return FilesystemErrnoErrorCode(errno, "failed to create .trashinfo file");
            }
            DEFER { close(info_fd); };

            AllocatingWriter info_content {temp_path_arena};
            {
                info_content.Reserve(path.size + 128);
                info_content.Append("[Trash Info]\n"_s);

                // The key “Path” contains the original location of the file/directory, as either an absolute
                // pathname (starting with the slash character “/”) or a relative pathname (starting with any
                // other character). A relative pathname is to be from the directory in which the trash
                // directory resides (for example, from $XDG_DATA_HOME for the “home trash” directory); it
                // MUST not include a “..” directory, and for files not “under” that directory, absolute
                // pathnames must be used. The system SHOULD support absolute pathnames only in the “home
                // trash” directory, not in the directories under $topdir.
                //
                // The value type for this key is “string”; it SHOULD store the file name as the sequence of
                // bytes produced by the file system, with characters escaped as in URLs (as defined by `RFC
                // 2396 <http://www.faqs.org/rfcs/rfc2396.html>`__, section 2).

                info_content.Append("Path="_s);
                for (auto const c : location.trashinfo_path) {
                    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
                        info_content.AppendChar(c);
                    } else {
                        FormatAppend(info_content, "%{02X}", (u8)c);
                    }
                }

                // The key “DeletionDate” contains the date and time when the file/directory was trashed. The
                // date and time are to be in the YYYY-MM-DDThh:mm:ss format (see `RFC 3339
                // <http://www.faqs.org/rfcs/rfc3339.html>`__). The time zone should be the user's (or
                // filesystem's) local time. The value type for this key is “string”.
                auto const time_now = LocalTimeNow();
                FormatAppend(info_content,
                             "\nDeletionDate={04}-{02}-{02}T{02}:{02}:{02}\n",
                             time_now.year,
                             time_now.months_since_jan + 1,
                             time_now.day_of_month,
                             time_now.hour,
                             time_now.minute,
                             time_now.second);
            }

            auto const written = info_content.Written();
            if (write(info_fd, written.data, written.size) != (ssize_t)written.size)
                return FilesystemErrnoErrorCode(errno, "failed to write .trashinfo file");
        }

        // Now move the actual item to trash/files
        auto const path_nt = NullTerminated(path, temp_path_arena);
        auto const trashed_path_nt = NullTerminated(trashed_path, temp_path_arena);
        if (rename(path_nt, trashed_path_nt) == 0) {
            // Success. Return the path in the trash.
            return trashed_path.Clone(allocator);
        } else {
            bool success = false;
            DEFER {
                if (!success) remove(info_path.data);
            };

            if (errno != EXDEV || !location.allow_copy_from_other_filesystem)
                return FilesystemErrnoErrorCode(errno, "failed to move file to trash");

            // We take the spec-compliant approach of trying to copy the file if we can't move it due to it
            // being on a different filesystem.
            //
            // "The implementation MAY also support trashing files from the rest of the system (including
            // other partitions, shared network resources, and removable devices) into the “home trash”
            // directory . This is a “failsafe” method: trashing works for all file locations, the user can
            // not fill up any space except the home directory, and as other users generally do not have
            // access to it, no security issues arise.
            //
            // However, this solution leads to costly file copying (between partitions, over the network, from
            // a removable device, etc.) A delay instead of a quick “delete” operation can be unpleasant to
            // users."

            // Copy to a temp file first in case something goes wrong during the copy. It must be on the
            // trash's filesystem so the final rename into the trash is atomic.
            auto const temp_dir =
                (String)TRY(TemporaryDirectoryOnSameFilesystemAs(files_dir, temp_path_arena));
            DEFER {
                auto _ =
                    Delete(temp_dir,
                           {.type = DeleteOptions::Type::DirectoryRecursively, .fail_if_not_exists = false});
            };

            switch (TRY(GetFileType(path))) {
                case FileType::File: {
                    auto const temp_file_path_nt = Format(temp_path_arena, "{}/trashedfile\0", temp_dir);
                    TRY(CopyFile(path_nt, temp_file_path_nt.data));

                    // Now move the temp file to the trashed location.
                    if (rename(temp_file_path_nt.data, trashed_path_nt) != 0)
                        return FilesystemErrnoErrorCode(errno, "failed to move copied file to trash");

                    break;
                }
                case FileType::Directory: {
                    auto it =
                        TRY(dir_iterator::RecursiveCreate(temp_path_arena,
                                                          path,
                                                          {.get_file_size = false, .skip_dot_files = false}));
                    DEFER { dir_iterator::Destroy(it); };

                    Arena inner_arena {PageAllocator::Instance()};
                    while (auto const entry = TRY(dir_iterator::Next(it, temp_path_arena))) {
                        inner_arena.Reset();

                        auto const full_destination_nt =
                            Format(inner_arena, "{}/{}\0", temp_dir, entry->subpath);
                        auto const full_destination =
                            full_destination_nt.SubSpan(0, full_destination_nt.size - 1);

                        switch (entry->type) {
                            case FileType::Directory: {
                                TRY(CreateDirectory(
                                    full_destination,
                                    {.create_intermediate_directories = true, .fail_if_exists = false}));
                                break;
                            }
                            case FileType::File: {
                                TRY(CreateDirectory(
                                    *path::Directory(full_destination),
                                    {.create_intermediate_directories = true, .fail_if_exists = false}));

                                TRY(CopyFile(dir_iterator::FullPath(it, *entry, inner_arena, true).data,
                                             full_destination_nt.data));
                            }
                        }
                    }

                    // Now move the temp directory to the trashed location.
                    if (rename(NullTerminated(temp_dir, inner_arena), trashed_path_nt) != 0)
                        return FilesystemErrnoErrorCode(errno, "failed to move copied directory to trash");

                    break;
                }
            }

            // Finally, delete the original item.
            TRY(Delete(path, {.type = DeleteOptions::Type::Any, .fail_if_not_exists = false}));
            success = true;
            return trashed_path.Clone(allocator);
        }
    }

    // We have tried too many times to find a unique filename.
    return ErrorCode(FilesystemError::FolderContainsTooManyFiles);
}

static ErrorCodeOr<String>
TrashIntoTopDirectoryTrash(String path, String parent_dir, dev_t device, Allocator& allocator) {
    ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};

    auto const topdir = TRY(TopDirectory(parent_dir, device, temp_path_arena));
    auto const trash_dir = TRY(TopDirectoryTrashDir(topdir, temp_path_arena));

    auto const relative_path = ({
        ASSERT(topdir == "/"_s || path::IsWithinDirectory(path, topdir));
        path.SubSpan(topdir == "/"_s ? 1 : topdir.size + 1);
    });

    return TrashInto(path,
                     {
                         .trash_dir = trash_dir,
                         .trashinfo_path = relative_path,
                         .allow_copy_from_other_filesystem = false,
                     },
                     allocator);
}

ErrorCodeOr<String> TrashFileOrDirectory(String path, Allocator& allocator) {
    ASSERT(path.size);
    ASSERT(path::IsAbsolute(path));

    ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};

    auto const home_trash_dir = TrashDir(temp_path_arena);
    if (!home_trash_dir) return ErrorCode {FilesystemError::NotSupported};

    // "A “home trash” directory SHOULD be automatically created for any new user. If this directory is needed
    // for a trashing operation but does not exist, the implementation SHOULD automatically create it, without
    // any warnings or delays."
    TRY(CreateDirectory(*home_trash_dir, {.create_intermediate_directories = true, .fail_if_exists = false}));

    // "Files that the user trashes from the same file system (device/partition) SHOULD be stored here". For
    // other filesystems we prefer the top directory trash because it's a quick rename rather than a copy. If
    // that's not possible, we fall back to copying into the home trash.
    if (auto const parent_dir = path::Directory(path)) {
        struct ::stat parent_info;
        struct ::stat home_trash_info;
        if (::stat(NullTerminated(*parent_dir, temp_path_arena), &parent_info) == 0 &&
            ::stat(NullTerminated(*home_trash_dir, temp_path_arena), &home_trash_info) == 0 &&
            parent_info.st_dev != home_trash_info.st_dev) {
            auto const o = TrashIntoTopDirectoryTrash(path, *parent_dir, parent_info.st_dev, allocator);
            if (o.HasValue()) return o.Value();
            LogDebug(ModuleName::Filesystem,
                     "top directory trash failed, falling back to home trash: {}",
                     o.Error());
        }
    }

    return TrashInto(path,
                     {
                         .trash_dir = *home_trash_dir,
                         .trashinfo_path = path,
                         .allow_copy_from_other_filesystem = true,
                     },
                     allocator);
}

ErrorCodeOr<void> Delete(String path, DeleteOptions options) {
    NullTerminatedPathBuffer path_buffer;
    auto const path_ptr = TRY(NullTerminatedPath(path, path_buffer));

    if (remove(path_ptr) == 0)
        return k_success;
    else {
        if (errno == ENOENT && !options.fail_if_not_exists) return k_success;
        if ((errno == EEXIST || errno == ENOTEMPTY) &&
            (options.type == DeleteOptions::Type::Any ||
             options.type == DeleteOptions::Type::DirectoryRecursively)) {

            char* files[] = {(char*)path_ptr, nullptr};
            auto ftsp = fts_open(files, FTS_NOCHDIR | FTS_PHYSICAL, nullptr);
            if (!ftsp) return FilesystemErrnoErrorCode(errno);
            DEFER { fts_close(ftsp); };

            while (auto curr = fts_read(ftsp)) {
                switch (curr->fts_info) {
                    // IMPROVE: handle more error cases
                    case FTS_DP:
                    case FTS_F:
                    case FTS_SL:
                    case FTS_SLNONE:
                    case FTS_DEFAULT:
                        if (remove(curr->fts_accpath) != 0) return FilesystemErrnoErrorCode(errno);
                        break;
                }
            }
            return k_success;
        }

        return FilesystemErrnoErrorCode(errno);
    }
}

ErrorCodeOr<void> CreateDirectory(String path, CreateDirectoryOptions options) {
    NullTerminatedPathBuffer path_buffer;
    auto const null_terminated_path = TRY(NullTerminatedPath(path, path_buffer));

    if (mkdir(null_terminated_path, 0700) == 0) {
        return k_success;
    } else {
        if (errno == EEXIST && !options.fail_if_exists) return k_success;
        if (errno == ENOENT && options.create_intermediate_directories) {
            // Create each ancestor in turn by temporarily terminating the path at each separator.
            for (auto const end_pos : Range(1uz, path.size + 1)) {
                if (end_pos != path.size && path[end_pos] != '/') continue;
                null_terminated_path[end_pos] = '\0';
                auto const mkdir_result = mkdir(null_terminated_path, 0700);
                auto const mkdir_errno = errno;
                if (end_pos != path.size) null_terminated_path[end_pos] = '/';
                if (mkdir_result != 0 && mkdir_errno != EEXIST) return FilesystemErrnoErrorCode(mkdir_errno);
            }
            return k_success;
        }

        return FilesystemErrnoErrorCode(errno);
    }
}

static ErrorCodeOr<String> FindMountPoint(char const* path, Arena& arena) {
    struct stat path_stat;
    if (stat(path, &path_stat) != 0) return FilesystemErrnoErrorCode(errno, "stat");

    auto mtab = setmntent("/etc/mtab", "r");
    if (!mtab) return FilesystemErrnoErrorCode(errno, "setmntent");
    DEFER { endmntent(mtab); };

    auto mnt_buffer = arena.Alloc<char>(1024);
    struct mntent entry;

    while (getmntent_r(mtab, &entry, mnt_buffer.data, (int)mnt_buffer.size) != nullptr) {
        struct stat mount_stat;
        if (stat(entry.mnt_dir, &mount_stat) == 0) {
            // ok to return the string here because it's in the arena
            if (path_stat.st_dev == mount_stat.st_dev) return FromNullTerminated(entry.mnt_dir);
        }
    }

    return ErrorCode {FilesystemError::PathDoesNotExist};
}

static bool CanRenameInto(String source_dir, String target_dir, Arena& arena) {
    auto seed = RandomSeed();
    auto const probe_name = UniqueFilename(k_temporary_directory_prefix, "", seed);
    auto const src = NullTerminated(path::Join(arena, Array {source_dir, probe_name}), arena);
    auto const dst = NullTerminated(path::Join(arena, Array {target_dir, probe_name}), arena);

    int const fd = open(src, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    close(fd);

    bool const same_fs = (rename(src, dst) == 0);
    unlink(same_fs ? dst : src);
    return same_fs;
}

ErrorCodeOr<MutableString> TemporaryDirectoryOnSameFilesystemAs(String path, Allocator& a) {
    ASSERT(path::IsAbsolute(path));

    auto const standard_temp = ({
        char const* str = "/tmp";
        if (auto const dir = secure_getenv("TMPDIR"))
            str = dir;
        else
            str = P_tmpdir;
        str;
    });

    ArenaStartingFixed<2000> temp_path_allocator {Malloc::Instance()};
    auto const path_nt = NullTerminated(path, temp_path_allocator);

    // The probe needs an existing directory to rename into. If `path` is itself a directory use it
    // directly; otherwise use its parent.
    String probe_target = path;
    if (auto const t = GetFileType(path); t.HasValue() && t.Value() == FileType::File) {
        if (auto const parent = path::Directory(path)) probe_target = *parent;
    }

    auto const create_temp_in = [&](String base) -> ErrorCodeOr<MutableString> {
        auto seed = RandomSeed();
        auto const result =
            path::Join(a, Array {base, UniqueFilename(k_temporary_directory_prefix, "", seed)});
        TRY(CreateDirectory(result, {.create_intermediate_directories = true, .fail_if_exists = false}));
        return result;
    };

    // Option 1: standard temp folder.
    if (CanRenameInto(FromNullTerminated(standard_temp), probe_target, temp_path_allocator))
        return create_temp_in(FromNullTerminated(standard_temp));

    // Option 2: attempt to find mount point.
    if (auto const mount = FindMountPoint(path_nt, temp_path_allocator); mount.HasValue())
        if (CanRenameInto(mount.Value(), probe_target, temp_path_allocator))
            return create_temp_in(mount.Value());

    // Fallback to a temp folder in the same folder.
    auto seed = RandomSeed();
    return TemporaryDirectoryWithinFolder(probe_target, a, seed);
}

MutableString KnownDirectory(Allocator& a, KnownDirectoryType type, KnownDirectoryOptions options) {
    Optional<String> home_path {};
    String abs_path {};
    switch (type) {
        case KnownDirectoryType::Temporary: {
            MutableString result {};
            if (auto const dir = secure_getenv("TMPDIR"))
                result = a.Clone(FromNullTerminated(dir));
            else
                result = a.Clone(String(P_tmpdir));
            if (options.create) {
                if (auto const o = CreateDirectory(result,
                                                   {
                                                       .create_intermediate_directories = true,
                                                       .fail_if_exists = false,
                                                   });
                    o.HasError()) {
                    if (options.error_log)
                        auto _ = FormatToWriter(*options.error_log,
                                                "Failed to create directory '{}': {}\n",
                                                path::Filename(result),
                                                o.Error());
                }
            }
            return result;
        }
        case KnownDirectoryType::Documents: home_path = "Documents"; break;
        case KnownDirectoryType::Downloads: home_path = "Downloads"; break;
        case KnownDirectoryType::Logs: home_path = ".local/state"; break;
        case KnownDirectoryType::GlobalData: home_path = ""; break;
        case KnownDirectoryType::UserData: home_path = ".local/state"; break;

        case KnownDirectoryType::UserClapPlugins: home_path = ".clap"; break;
        case KnownDirectoryType::UserVst3Plugins: home_path = ".vst3"; break;
        case KnownDirectoryType::GlobalClapPlugins: abs_path = "/usr/lib/clap"_s; break;
        case KnownDirectoryType::GlobalVst3Plugins: abs_path = "/usr/lib/vst3"_s; break;

        case KnownDirectoryType::MiragePreferencesAlternate: home_path = ""; break;
        case KnownDirectoryType::MirageGlobalPreferences:
        case KnownDirectoryType::MiragePreferences: home_path = ".config"; break;
        case KnownDirectoryType::MirageGlobalData: home_path = ""; break;

        case KnownDirectoryType::Count: PanicIfReached();
    }

    MutableString result {};
    if (home_path) {
        char const* home = secure_getenv("HOME");
        if (home == nullptr) {
            if (options.error_log)
                auto _ = FormatToWriter(*options.error_log, "HOME environment variable not set\n");
            home = "unknown";
        }
        result = path::Join(a, Array {FromNullTerminated(home), *home_path});
    } else {
        result = a.Clone(abs_path);
    }

    if (options.create) {
        auto const o = CreateDirectory(result,
                                       {
                                           .create_intermediate_directories = true,
                                           .fail_if_exists = false,
                                       });
        if (o.HasError() && options.error_log)
            auto _ = FormatToWriter(*options.error_log,
                                    "Failed to create directory '{}': {}\n",
                                    path::Filename(result),
                                    o.Error());
    }
    return result;
}

struct LinuxWatchedDirectory {
    struct SubDir {
        int watch_id;
        String subpath;
        bool watch_id_invalidated;
        Optional<u32> rename_cookie;
    };

    int root_watch_id;
    ArenaList<SubDir> subdirs;
    PathPool path_pool;
};

static ErrorCodeOr<int> InotifyWatch(int inotify_id, char const* path) {
    ZoneScoped;
    auto const watch_id = inotify_add_watch(inotify_id,
                                            path,
                                            IN_EXCL_UNLINK | IN_ONLYDIR | IN_MODIFY | IN_CREATE | IN_DELETE |
                                                IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM);
    if (watch_id == -1) return FilesystemErrnoErrorCode(errno);
    return watch_id;
}

static void InotifyUnwatch(int inotify_id, int watch_id) {
    auto const rc = inotify_rm_watch(inotify_id, watch_id);
    // EINVAL is acceptable - watch may have been automatically removed by kernel
    if (rc == -1) ASSERT_EQ(errno, EINVAL);
}

static void UnwatchDirectory(int inotify_id, DirectoryWatcher::WatchedDirectory& d) {
    auto native_data = (LinuxWatchedDirectory*)d.native_data.pointer;
    if (!native_data) return;
    auto const rc = inotify_rm_watch(inotify_id, native_data->root_watch_id);
    // EINVAL is acceptable - watch may have been automatically removed by kernel
    if (rc == -1) ASSERT_EQ(errno, EINVAL);
    d.arena.Delete(native_data);
}

ErrorCodeOr<DirectoryWatcher> CreateDirectoryWatcher(Allocator& a) {
    ZoneScoped;
    DirectoryWatcher result {
        .allocator = a,
        .watched_dirs = {},
    };
    auto h = inotify_init1(IN_NONBLOCK);
    if (h == -1) return FilesystemErrnoErrorCode(errno);
    result.native_data.int_id = h;
    return result;
}

void DestoryDirectoryWatcher(DirectoryWatcher& watcher) {
    ZoneScoped;
    ArenaStartingFixed<1000> scratch_arena {Malloc::Instance()};

    // We do not need to close each watch: "all associated watches are automatically freed"
    for (auto& dir : watcher.watched_dirs)
        if (dir.native_data.pointer != nullptr)
            dir.arena.Delete((LinuxWatchedDirectory*)dir.native_data.pointer);

    watcher.watched_dirs.Clear();

    close(watcher.native_data.int_id);
}

static ErrorCodeOr<LinuxWatchedDirectory*> WatchDirectory(DirectoryWatcher::WatchedDirectory& dir,
                                                          int inotify_id,
                                                          String path,
                                                          bool recursive,
                                                          Allocator& allocator,
                                                          Arena& scratch_arena) {
    bool success = false;
    auto watch_id = TRY(InotifyWatch(inotify_id, NullTerminated(path, scratch_arena)));
    DEFER {
        if (!success) InotifyUnwatch(inotify_id, watch_id);
    };

    ArenaList<LinuxWatchedDirectory::SubDir> subdirs {};
    PathPool path_pool {};
    if (recursive) {
        auto const try_watch_subdirs = [&]() -> ErrorCodeOr<void> {
            auto it = TRY(dir_iterator::RecursiveCreate(scratch_arena,
                                                        dir.path,
                                                        {
                                                            .wildcard = "*",
                                                            .get_file_size = false,
                                                        }));
            DEFER { dir_iterator::Destroy(it); };
            ArrayList<char> full_subpath {};
            Assign(full_subpath, scratch_arena, dir.path);
            while (auto const entry = TRY(dir_iterator::Next(it, scratch_arena))) {
                if (entry->type == FileType::Directory) {
                    String subpath = entry->subpath;

                    Resize(full_subpath, scratch_arena, dir.path.size);
                    path::JoinAppend(full_subpath, scratch_arena, subpath);

                    auto const subdir_watch_id =
                        TRY(InotifyWatch(inotify_id, NullTerminated(full_subpath, scratch_arena)));
                    auto subdir = subdirs.PrependUninitialised(dir.arena);
                    PLACEMENT_NEW(subdir)
                    LinuxWatchedDirectory::SubDir {
                        .watch_id = subdir_watch_id,
                        .subpath = path_pool.Clone(subpath, dir.arena),
                        .watch_id_invalidated = false,
                    };
                }
            }
            return k_success;
        };

        auto const outcome = try_watch_subdirs();
        if (outcome.HasError()) {
            for (auto const& subdir : subdirs)
                InotifyUnwatch(inotify_id, subdir.watch_id);
            return outcome.Error();
        }
    }

    auto result = allocator.New<LinuxWatchedDirectory>(watch_id, Move(subdirs), path_pool);
    success = true;
    return result;
}

constexpr bool k_debug_inotify = false && !PRODUCTION_BUILD;

ErrorCodeOr<Span<DirectoryWatcher::DirectoryChanges const>>
PollDirectoryChanges(DirectoryWatcher& watcher, PollDirectoryChangesArgs args) {
    watcher.HandleWatchedDirChanges(args.dirs_to_watch, args.retry_failed_directories);

    for (auto& dir : watcher.watched_dirs) {
        dir.directory_changes.Clear();

        if (dir.native_data.pointer != nullptr) {
            auto& native_dir = *(LinuxWatchedDirectory*)dir.native_data.pointer;
            native_dir.subdirs.RemoveIf([&](auto& subdir) {
                if (subdir.watch_id_invalidated) {
                    native_dir.path_pool.Free(subdir.subpath);
                    return true;
                }
                return false;
            });
        }

        switch (dir.state) {
            case DirectoryWatcher::WatchedDirectory::State::NotWatching: break; // no change
            case DirectoryWatcher::WatchedDirectory::State::Watching: break; // no change
            case DirectoryWatcher::WatchedDirectory::State::WatchingFailed: break; // no change
            case DirectoryWatcher::WatchedDirectory::State::NeedsWatching: {
                auto const outcome = WatchDirectory(dir,
                                                    watcher.native_data.int_id,
                                                    dir.path,
                                                    dir.recursive,
                                                    dir.arena,
                                                    args.scratch_arena);
                if (outcome.HasValue()) {
                    dir.state = DirectoryWatcher::WatchedDirectory::State::Watching;
                    dir.native_data.pointer = outcome.Value();
                } else {
                    dir.state = DirectoryWatcher::WatchedDirectory::State::WatchingFailed;
                    dir.directory_changes.error = outcome.Error();
                    ASSERT(dir.native_data.pointer == nullptr);
                }
                break;
            }
            case DirectoryWatcher::WatchedDirectory::State::NeedsUnwatching: {
                if (dir.native_data.pointer != nullptr) {
                    auto& native_dir = *(LinuxWatchedDirectory*)dir.native_data.pointer;
                    for (auto& subdir : native_dir.subdirs) {
                        // Note: subdir watch may have been automatically removed by kernel
                        InotifyUnwatch(watcher.native_data.int_id, subdir.watch_id);
                    }
                    UnwatchDirectory(watcher.native_data.int_id, dir);
                }
                dir.state = DirectoryWatcher::WatchedDirectory::State::NotWatching;
                dir.native_data.pointer = nullptr;
                break;
            }
        }
    }

    watcher.RemoveAllNotWatching();

    alignas(struct inotify_event) char buf[4096];
    while (true) {
        ZoneNamedN(read_trace, "inotify read", true);
        auto const bytes_read = read(watcher.native_data.int_id, buf, sizeof(buf));

        if (bytes_read == -1 && errno != EAGAIN) return FilesystemErrnoErrorCode(errno);
        if (bytes_read <= 0) break;
        if (bytes_read > (ssize_t)sizeof(buf)) break; // Shouldn't happen, broken read().

        auto const end = buf + bytes_read;

        const struct inotify_event* event_ptr;
        for (char* ptr = buf; ptr < end; ptr += sizeof(struct inotify_event) + event_ptr->len) {
            event_ptr = CheckedPointerCast<const struct inotify_event*>(ptr);
            auto const& event = *event_ptr;

            // event queue overflowed, we might be missing any number of events. event->wd is -1.
            if (event.mask & IN_Q_OVERFLOW) {
                for (auto& d : watcher.watched_dirs) {
                    d.directory_changes.Add(
                        {
                            .subpath = {},
                            .file_type = FileType::Directory,
                            .changes = DirectoryWatcher::ChangeType::ManualRescanNeeded,
                        },
                        args.result_arena);
                }
                continue;
            }

            struct ThisDir {
                String RootDirPath() const { return dir.path; }
                String SubDirPath() const { return subdir ? subdir->subpath : ""; }
                auto& Native() { return *(LinuxWatchedDirectory*)dir.native_data.pointer; }
                bool IsForRoot() const { return subdir == nullptr; }
                DirectoryWatcher::WatchedDirectory& dir;
                LinuxWatchedDirectory::SubDir* subdir; // if null, then it's for the root directory
            };
            ThisDir this_dir = ({
                Optional<ThisDir> d {};
                for (auto& watch : watcher.watched_dirs) {
                    if (watch.state != DirectoryWatcher::WatchedDirectory::State::Watching) continue;

                    auto& native_data = *(LinuxWatchedDirectory*)watch.native_data.pointer;
                    if (native_data.root_watch_id == event.wd) {
                        d.Emplace(watch, nullptr);
                        break;
                    } else {
                        for (auto& subdir : native_data.subdirs) {
                            if (subdir.watch_id == event.wd && !subdir.watch_id_invalidated) {
                                d.Emplace(watch, &subdir);
                                break;
                            }
                        }
                        if (d.HasValue()) break;
                    }
                }
                if (!d.HasValue()) {
                    if constexpr (k_debug_inotify) {
                        LogDebug(ModuleName::Filesystem,
                                 "ERROR: inotify event for unknown watch id: {}, name_len: {}, name: {}",
                                 event.wd,
                                 event.len,
                                 FromNullTerminated(event.len ? event.name : ""));
                        LogDebug({}, "Available watch ids:");
                        bool found_ids = false;
                        for (auto& watch : watcher.watched_dirs) {
                            if (watch.state != DirectoryWatcher::WatchedDirectory::State::Watching) continue;
                            found_ids = true;
                            auto& native_data = *(LinuxWatchedDirectory*)watch.native_data.pointer;
                            LogDebug(ModuleName::Filesystem,
                                     "  {}: {}",
                                     native_data.root_watch_id,
                                     watch.path);
                            for (auto& subdir : native_data.subdirs)
                                LogDebug(ModuleName::Filesystem,
                                         "    {}: {}",
                                         subdir.watch_id,
                                         subdir.subpath);
                        }
                        if (!found_ids) LogDebug(ModuleName::Filesystem, "  none");
                    }
                    continue;
                }
                d.Value();
            });

            if constexpr (k_debug_inotify) {
                Array<char, 2000> printout_storage;
                FixedWriter printout {printout_storage};
                printout.Append("{\n"_s);
                FormatAppend(printout, "  .wd = {}\n", event.wd);

                {
                    printout.Append("  .mask = "_s);
                    auto const size_before_flags = printout.writer.buffer_used;
                    if (event.mask & IN_ACCESS) printout.Append("ACCESS, "_s);
                    if (event.mask & IN_ATTRIB) printout.Append("ATTRIB, "_s);
                    if (event.mask & IN_CLOSE_WRITE) printout.Append("CLOSE_WRITE, "_s);
                    if (event.mask & IN_CLOSE_NOWRITE) printout.Append("CLOSE_NOWRITE, "_s);
                    if (event.mask & IN_CREATE) printout.Append("CREATE, "_s);
                    if (event.mask & IN_DELETE) printout.Append("DELETE, "_s);
                    if (event.mask & IN_DELETE_SELF) printout.Append("DELETE_SELF, "_s);
                    if (event.mask & IN_MODIFY) printout.Append("MODIFY, "_s);
                    if (event.mask & IN_MOVE_SELF) printout.Append("MOVE_SELF, "_s);
                    if (event.mask & IN_MOVED_FROM) printout.Append("MOVED_FROM, "_s);
                    if (event.mask & IN_MOVED_TO) printout.Append("MOVED_TO, "_s);
                    if (event.mask & IN_OPEN) printout.Append("OPEN, "_s);
                    if (event.mask & IN_IGNORED) printout.Append("IGNORED, "_s);
                    if (event.mask & IN_ISDIR) printout.Append("ISDIR, "_s);
                    if (size_before_flags != printout.writer.buffer_used) printout.writer.buffer_used -= 2;
                    printout.AppendChar('\n');
                }

                FormatAppend(printout,
                             "  .path = \"{}\" => \"{}\" => \"{}\"\n",
                             this_dir.RootDirPath(),
                             this_dir.SubDirPath(),
                             FromNullTerminated(event.len ? event.name : ""));
                printout.Append("}}");
                LogDebug(ModuleName::Filesystem, printout.WrittenString());
            }

            // "Watch was removed explicitly (inotify_rm_watch()) or automatically (file was deleted, or
            // filesystem was unmounted)"
            // This can be given BEFORE other events for this watch_id so we mustn't invalidate it here.
            if (event.mask & IN_IGNORED) {
                if (this_dir.IsForRoot()) {
                    this_dir.dir.state = DirectoryWatcher::WatchedDirectory::State::NotWatching;
                    this_dir.dir.native_data.pointer = nullptr;
                    this_dir.dir.directory_changes.Add(
                        {
                            .subpath = {},
                            .file_type = FileType::Directory,
                            .changes = DirectoryWatcher::ChangeType::Deleted,
                        },
                        args.result_arena);
                } else {
                    this_dir.subdir->watch_id_invalidated = true;
                }
                continue;
            }

            if (this_dir.dir.recursive && event.mask & IN_ISDIR) {
                // NOTE: we handle the 'deleted' case under IN_IGNORED above

                ArrayList<char> subpath {};
                if (!this_dir.IsForRoot())
                    path::JoinAppend(subpath, args.scratch_arena, this_dir.SubDirPath());
                if (event.len) path::JoinAppend(subpath, args.scratch_arena, FromNullTerminated(event.name));

                // If a folder has changed it's name we need to update that.
                // NOTE: IN_MOVED_TO and IN_MOVED_FROM are given to the parent directory of the thing that was
                // moved.
                if (event.mask & IN_MOVED_FROM) {
                    auto& native = this_dir.Native();
                    for (auto& s : native.subdirs)
                        if (s.subpath == subpath) s.rename_cookie = event.cookie;
                }
                if (event.mask & IN_MOVED_TO) {
                    auto& native = this_dir.Native();
                    for (auto& s : native.subdirs) {
                        if (s.rename_cookie == event.cookie) {
                            native.path_pool.Free(s.subpath);
                            s.subpath = native.path_pool.Clone(subpath, this_dir.dir.arena);
                            s.rename_cookie = k_nullopt;
                        }
                    }
                }

                // A new directory was created, we need to watch it if we are watching recursively
                if (event.mask & IN_CREATE) {
                    auto const full_path =
                        path::Join(args.scratch_arena, Array {this_dir.RootDirPath(), subpath});

                    // watch the created dir
                    {
                        auto const watch_id_outcome =
                            InotifyWatch(watcher.native_data.int_id,
                                         NullTerminated(full_path, args.scratch_arena));
                        if (watch_id_outcome.HasError()) {
                            auto const err = watch_id_outcome.Error();
                            if (err == FilesystemError::PathDoesNotExist) {
                                // The directory was deleted before we could watch it
                                continue;
                            } else {
                                return err;
                            }
                        }

                        auto subdir = this_dir.Native().subdirs.PrependUninitialised(this_dir.dir.arena);
                        PLACEMENT_NEW(subdir)
                        LinuxWatchedDirectory::SubDir {
                            .watch_id = watch_id_outcome.Value(),
                            .subpath = this_dir.Native().path_pool.Clone(subpath, this_dir.dir.arena),
                        };
                    }

                    // we also need to check the contents of the new directory, it might have already have
                    // files or subdirectories added
                    {
                        auto it = TRY(dir_iterator::RecursiveCreate(args.scratch_arena,
                                                                    full_path,
                                                                    {
                                                                        .wildcard = "*",
                                                                        .get_file_size = false,
                                                                    }));
                        DEFER { dir_iterator::Destroy(it); };
                        while (auto const entry = TRY(dir_iterator::Next(it, args.scratch_arena))) {
                            auto const entry_full_path =
                                path::Join(args.scratch_arena, Array {(String)full_path, entry->subpath});

                            ASSERT(StartsWithSpan(entry_full_path, this_dir.RootDirPath()));
                            auto subsubpath = entry_full_path.SubSpan(this_dir.RootDirPath().size);
                            if (StartsWith(subsubpath, '/')) subsubpath = subsubpath.SubSpan(1);

                            this_dir.dir.directory_changes.Add(
                                {
                                    .subpath = args.result_arena.Clone(subsubpath),
                                    .file_type = entry->type,
                                    .changes = DirectoryWatcher::ChangeType::Added,
                                },
                                args.result_arena);

                            if (entry->type == FileType::Directory) {
                                auto const sub_watch_id_outcome =
                                    InotifyWatch(watcher.native_data.int_id,
                                                 NullTerminated(entry_full_path, args.scratch_arena));
                                bool skip = false;
                                if (sub_watch_id_outcome.HasError()) {
                                    auto const err = sub_watch_id_outcome.Error();
                                    if (err == FilesystemError::PathDoesNotExist)
                                        skip = true;
                                    else
                                        return err;
                                }

                                if (!skip) {
                                    auto subsubdir =
                                        this_dir.Native().subdirs.PrependUninitialised(this_dir.dir.arena);
                                    PLACEMENT_NEW(subsubdir)
                                    LinuxWatchedDirectory::SubDir {
                                        .watch_id = sub_watch_id_outcome.Value(),
                                        .subpath =
                                            this_dir.Native().path_pool.Clone(subsubpath, this_dir.dir.arena),
                                    };
                                }
                            }
                        }
                    }
                }
            }

            if (event.mask & IN_MOVE_SELF) {
                // I've not seen this event occur yet, if it does happen we should probably do something
                if constexpr (!PRODUCTION_BUILD) PanicIfReached();
            }

            auto const event_name = event.len ? FromNullTerminated(event.name) : String {};

            DirectoryWatcher::ChangeTypeFlags changes {};
            if (event.mask & IN_MODIFY || event.mask & IN_CLOSE_WRITE)
                changes |= DirectoryWatcher::ChangeType::Modified;
            else if (event.mask & IN_MOVED_TO)
                changes |= DirectoryWatcher::ChangeType::RenamedNewName;
            else if (event.mask & IN_MOVED_FROM)
                changes |= DirectoryWatcher::ChangeType::RenamedOldName;
            else if (event.mask & IN_DELETE)
                changes |= DirectoryWatcher::ChangeType::Deleted;
            else if (event.mask & IN_CREATE)
                changes |= DirectoryWatcher::ChangeType::Added;

            if (changes) {
                this_dir.dir.directory_changes.Add(
                    {
                        .subpath =
                            this_dir.SubDirPath().size
                                ? path::Join(args.result_arena, Array {this_dir.SubDirPath(), event_name})
                                : args.result_arena.Clone(event_name),
                        .file_type = (event.mask & IN_ISDIR) ? FileType::Directory : FileType::File,
                        .changes = changes,
                    },
                    args.result_arena);
            }
        }
    }

    return watcher.AllDirectoryChanges(args.result_arena);
}
