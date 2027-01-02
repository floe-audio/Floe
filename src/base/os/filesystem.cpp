// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "filesystem.hpp"

#include <errno.h>
#if !IS_WINDOWS
#include <unistd.h>
#endif

#if __linux__
#include <fcntl.h>
#include <sys/mman.h>
#endif

#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"
#include "base/testing/test_framework.hpp"

ErrorCodeOr<usize> WriteFile(String filename, Span<char const> data) {
    return WriteFile(filename, data.ToByteSpan());
}

ErrorCodeOr<void>
WriteFileAtomically(String path, Span<char const> data, WriteFileAtomicallyOptions options) {
    return WriteFileAtomically(path, data.ToByteSpan(), options);
}

ErrorCodeOr<usize> AppendFile(String filename, Span<char const> data) {
    return AppendFile(filename, data.ToByteSpan());
}

BoundedString<48> UniqueFilename(String prefix, String suffix, u64& seed) {
    ASSERT(prefix.size <= 16);
    ASSERT(suffix.size <= 16);
    BoundedString<48> name;
    WriteAdvance(name, prefix);
    auto const chars_added =
        IntToString(RandomU64(seed), name.data.data + name.size, {.base = IntToStringOptions::Base::Base32});
    ASSERT(chars_added <= 16);
    name.size += chars_added;
    WriteAdvance(name, suffix);
    return name;
}

namespace dir_iterator {

Options Options::Clone(Allocator& a) const {
    return {
        .wildcard = a.Clone(wildcard),
        .get_file_size = get_file_size,
        .skip_dot_files = skip_dot_files,
    };
}

ErrorCodeOr<Iterator> Iterator::InternalCreate(Arena& arena, String path, Options options) {
    if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(path));
    ASSERT(path::IsAbsolute(path));
    ASSERT(options.wildcard.size);
    ASSERT(IsValidUtf8(options.wildcard));
    Iterator result {
        .options = options.Clone(arena),
        .base_path = arena.Clone(path),
    };
    return result;
}

} // namespace dir_iterator

void DirectoryWatcher::DirectoryChanges::Add(Change change, Arena& a) {
    if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(change.subpath));
    if (ContainsSpan(change.subpath, k_temporary_directory_prefix)) return;
    // try finding the subpath+file_type and add the change to it
    for (auto& subpath_changeset : subpath_changesets)
        // We check both subpath and file_type because a file can be deleted and then created as a
        // different type. We shouldn't coalesce in this case.
        if (path::Equal(subpath_changeset.subpath, change.subpath) &&
            subpath_changeset.file_type == change.file_type) {
            subpath_changeset.changes |= change.changes;
            return;
        }

    // else, we create a new one
    subpath_changesets.Append(a,
                              {
                                  .changes = change.changes,
                                  .subpath = change.subpath,
                                  .file_type = change.file_type,
                              });
}

Span<DirectoryWatcher::DirectoryChanges const>
DirectoryWatcher::AllDirectoryChanges(Arena& result_arena) const {
    ArrayList<DirectoryChanges> result {};
    for (auto const& dir : watched_dirs)
        if (dir.directory_changes.HasContent()) Append(result, result_arena, dir.directory_changes);
    return ToOwnedSpan(result, result_arena);
}

bool DirectoryWatcher::HandleWatchedDirChanges(Span<DirectoryToWatch const> dirs_to_watch,
                                               bool retry_failed_directories) {
    for (auto& dir : watched_dirs)
        dir.is_desired = false;

    bool any_states_changed = false;

    for (auto& dir_to_watch : dirs_to_watch) {
        if (auto dir_ptr = ({
                DirectoryWatcher::WatchedDirectory* d = nullptr;
                for (auto& dir : watched_dirs) {
                    if (path::Equal(dir.path, dir_to_watch.path) && dir.recursive == dir_to_watch.recursive) {
                        d = &dir;
                        break;
                    }
                }
                d;
            })) {
            dir_ptr->is_desired = true;
            dir_ptr->directory_changes.linked_dir_to_watch = &dir_to_watch;
            if (retry_failed_directories && dir_ptr->state == WatchedDirectory::State::WatchingFailed) {
                dir_ptr->state = WatchedDirectory::State::NeedsWatching;
                any_states_changed = true;
            }
            continue;
        }

        any_states_changed = true;

        auto new_dir = watched_dirs.PrependUninitialised(arena);
        PLACEMENT_NEW(new_dir)
        DirectoryWatcher::WatchedDirectory {
            .arena = {Malloc::Instance(), 0, 256},
            .state = DirectoryWatcher::WatchedDirectory::State::NeedsWatching,
            .recursive = dir_to_watch.recursive,
            .is_desired = true,
        };
        auto const path = new_dir->arena.Clone(dir_to_watch.path);
        new_dir->path = path;
        // Some backends (FSEvents) give us events containing paths with resolved symlinks, so we need
        // to resolve it ourselves to be able to correctly compare paths.
        new_dir->resolved_path = CanonicalizePath(new_dir->arena, dir_to_watch.path).ValueOr(path);
        new_dir->directory_changes.linked_dir_to_watch = &dir_to_watch;
    }

    for (auto& dir : watched_dirs)
        if (!dir.is_desired) {
            dir.state = DirectoryWatcher::WatchedDirectory::State::NeedsUnwatching;
            any_states_changed = true;
        }

    return any_states_changed;
}

static constexpr ErrorCodeCategory k_fp_error_category {
    .category_id = "FS",
    .message = [](Writer& writer, ErrorCode e) -> ErrorCodeOr<void> {
        auto const get_str = [code = e.code]() -> String {
            switch ((FilesystemError)code) {
                case FilesystemError::PathDoesNotExist: return "file or folder does not exist";
                case FilesystemError::TooManyFilesOpen: return "too many files open";
                case FilesystemError::FolderContainsTooManyFiles: return "folder is too large";
                case FilesystemError::AccessDenied: return "access is denied to this file or folder";
                case FilesystemError::UsedByAnotherProcess:
                    return "file or folder is used by another process";
                case FilesystemError::PathIsAFile: return "path is a file";
                case FilesystemError::PathIsAsDirectory: return "path is a folder";
                case FilesystemError::PathAlreadyExists: return "path already exists";
                case FilesystemError::FileWatcherCreationFailed: return "file watcher creation failed";
                case FilesystemError::FilesystemBusy: return "filesystem is busy";
                case FilesystemError::DiskFull: return "disk is full";
                case FilesystemError::NotSupported: return "not supported";
                case FilesystemError::DifferentFilesystems: return "paths are on different filesystems";
                case FilesystemError::NotEmpty: return "folder is not empty";
                case FilesystemError::NotPermittedBySystem:
                    return "the system is blocking access to this file or folder";
                case FilesystemError::Count: break;
            }
            return "";
        };
        return writer.WriteChars(get_str());
    },
};

ErrorCodeCategory const& ErrorCategoryForEnum(FilesystemError) { return k_fp_error_category; }

static constexpr Optional<FilesystemError> TranslateErrnoCode(s64 ec) {
    switch (ec) {
        case ENOENT: return FilesystemError::PathDoesNotExist;
        case EEXIST: return FilesystemError::PathAlreadyExists;
        case ENFILE: return FilesystemError::TooManyFilesOpen;
        case EROFS: // read-only
        case EACCES: return FilesystemError::AccessDenied;
        // EACCES is about file permissions. EPERM is the OS refusing the operation regardless of file
        // permissions; on macOS it's what the sandbox and privacy protections (TCC) return.
        case EPERM: return FilesystemError::NotPermittedBySystem;
        case EBUSY: return FilesystemError::FilesystemBusy;
#ifdef EDQUOT
        case EDQUOT: return FilesystemError::DiskFull;
#endif
        case ENOSPC: return FilesystemError::DiskFull;
        case EXDEV: return FilesystemError::DifferentFilesystems;
        case ENOTEMPTY: return FilesystemError::NotEmpty;
        case ENOTDIR: return FilesystemError::PathIsAFile;
        case EISDIR: return FilesystemError::PathIsAsDirectory;
    }
    return {};
}

ErrorCode FilesystemErrnoErrorCode(s64 error_code, char const* extra_debug_info, SourceLocation loc) {
    if (auto code = TranslateErrnoCode(error_code))
        return ErrorCode {ErrorCategoryForEnum(FilesystemError {}), (s64)code.Value(), extra_debug_info, loc};
    return ErrnoErrorCode(error_code, extra_debug_info, loc);
}

MutableString KnownDirectoryWithSubdirectories(Allocator& a,
                                               KnownDirectoryType type,
                                               Span<String const> subdirectories,
                                               Optional<String> filename,
                                               KnownDirectoryOptions options) {
    auto path = KnownDirectory(a, type, options);
    if (!subdirectories.size && !filename) return path;

    auto const full_path = a.Realloc(path,
                                     path.size,
                                     path.size + TotalSize(subdirectories) + subdirectories.size +
                                         (filename ? filename->size + 1 : 0));
    usize pos = path.size;
    for (auto const& sub : subdirectories) {
        ASSERT(sub.size);
        if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(sub));

        WriteAdvance(pos, full_path, path::k_dir_separator);
        WriteAdvance(pos, full_path, sub);

        if (options.create) {
            auto const dir = String {full_path.data, pos};
            auto const o = CreateDirectory(dir,
                                           {
                                               .create_intermediate_directories = false,
                                               .fail_if_exists = false,
                                               .win32_hide_dirs_starting_with_dot = true,
                                           });
            if (o.HasError() && options.error_log) {
                auto _ = FormatToWriter(*options.error_log,
                                        "Failed to create directory '{}': {}\n",
                                        path::Filename(dir),
                                        o.Error());
            }
        }
    }
    if (filename) {
        WriteAdvance(pos, full_path, path::k_dir_separator);
        WriteAdvance(pos, full_path, *filename);
    }

    ASSERT(path::IsAbsolute(full_path));
    if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(full_path));
    return full_path;
}

Optional<String> FloeHomeOverride() {
    static Optional<String> const result = []() -> Optional<String> {
        [[clang::no_destroy]] static ArenaStartingFixed<2000> allocator {PageAllocator::Instance()};
        auto const value = GetEnvironmentVariable("FLOE_HOME", allocator);
        if (!value || !value->size) return k_nullopt;
        auto const absolute = TRY_OR(AbsolutePath(allocator, *value), return k_nullopt);
        return (String)absolute;
    }();
    return result;
}

static Optional<String> FloeHomeSubdirectory(FloeKnownDirectoryType type) {
    switch (type) {
        case FloeKnownDirectoryType::Logs: return "Logs"_s;
        case FloeKnownDirectoryType::Preferences: return "Preferences"_s;
        case FloeKnownDirectoryType::Libraries: return "Libraries"_s;
        case FloeKnownDirectoryType::Presets: return "Presets"_s;
        case FloeKnownDirectoryType::Autosaves: return "Autosaves"_s;
        case FloeKnownDirectoryType::State: return "State"_s;
        case FloeKnownDirectoryType::MirageDefaultLibraries:
        case FloeKnownDirectoryType::MirageDefaultPresets: return k_nullopt;
    }
    PanicIfReached();
}

MutableString FloeKnownDirectory(Allocator& a,
                                 FloeKnownDirectoryType type,
                                 Optional<String> filename,
                                 KnownDirectoryOptions options) {
    if (auto const home = FloeHomeOverride()) {
        if (auto const subdirectory = FloeHomeSubdirectory(type)) {
            BoundedArray<String, 3> parts;
            Append(parts, *home);
            Append(parts, *subdirectory);
            if (filename) Append(parts, *filename);
            auto const result = path::Join(a, parts);
            if (options.create) {
                auto const dir = filename ? *path::Directory(result) : (String)result;
                auto const o = CreateDirectory(dir,
                                               {
                                                   .create_intermediate_directories = true,
                                                   .fail_if_exists = false,
                                               });
                if (o.HasError() && options.error_log) {
                    auto _ = FormatToWriter(*options.error_log,
                                            "Failed to create directory '{}': {}\n",
                                            path::Filename(dir),
                                            o.Error());
                }
            }
            return result;
        }
    }

    KnownDirectoryType known_dir_type {};
    Span<String const> subdirectories {};
    switch (type) {
        case FloeKnownDirectoryType::Logs: {
            known_dir_type = KnownDirectoryType::Logs;
#if IS_MACOS
            // On macOS, the folder is ~/Library/Logs
            static constexpr auto k_dirs = Array {"Floe"_s};
#else
            static constexpr auto k_dirs = Array {"Floe"_s, "Logs"};
#endif
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::Preferences: {
            known_dir_type = KnownDirectoryType::GlobalData;
            static constexpr auto k_dirs = Array {"Floe"_s, "Preferences"};
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::Presets: {
            known_dir_type = KnownDirectoryType::GlobalData;
            static constexpr auto k_dirs = Array {"Floe"_s, "Presets"};
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::Libraries: {
            known_dir_type = KnownDirectoryType::GlobalData;
            static constexpr auto k_dirs = Array {"Floe"_s, "Libraries"};
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::Autosaves: {
            known_dir_type = KnownDirectoryType::GlobalData;
            static constexpr auto k_dirs = Array {"Floe"_s, "Autosaves"};
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::State: {
            known_dir_type = KnownDirectoryType::UserData;
            static constexpr auto k_dirs = Array {"Floe"_s};
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::MirageDefaultLibraries: {
            known_dir_type = KnownDirectoryType::MirageGlobalData;
            static constexpr auto k_dirs = Array {"FrozenPlain"_s, "Mirage", "Libraries"};
            subdirectories = k_dirs;
            break;
        }
        case FloeKnownDirectoryType::MirageDefaultPresets: {
            known_dir_type = KnownDirectoryType::MirageGlobalData;
            static constexpr auto k_dirs = Array {"FrozenPlain"_s, "Mirage", "Presets"};
            subdirectories = k_dirs;
            break;
        }
    }
    return KnownDirectoryWithSubdirectories(a, known_dir_type, subdirectories, filename, options);
}

static String g_log_folder_path;
static CallOnceFlag g_log_folder_flag {};

void InitLogFolderIfNeeded() {
    [[clang::no_destroy]] static ArenaStartingFixed<2000> g_log_folder_allocator {PageAllocator::Instance()};
    CallOnce(g_log_folder_flag, [] {
        Array<u8, Kb(4)> buffer;
        auto writer = StdWriter(StdStream::Err, buffer);
        DEFER { writer.FlushOrDiscard(); };
        g_log_folder_path = FloeKnownDirectory(g_log_folder_allocator,
                                               FloeKnownDirectoryType::Logs,
                                               k_nullopt,
                                               {.create = true, .error_log = &writer});
    });
}

Optional<String> LogFolder() {
    if (!g_log_folder_flag.Called()) return k_nullopt;
    ASSERT(g_log_folder_path.size);
    if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(g_log_folder_path));
    return g_log_folder_path;
}

String PreferencesFilepath(String* error_log) {
    struct Result {
        String path;
        String error_log;
    };
    static Result const result = []() {
        [[clang::no_destroy]] static ArenaStartingFixed<2000> allocator {PageAllocator::Instance()};
        static Array<char, 200> error_log_storage;
        FixedWriter error_log_writer {error_log_storage};
        auto const path = FloeKnownDirectory(allocator,
                                             FloeKnownDirectoryType::Preferences,
                                             "floe.ini"_s,
                                             {.create = true, .error_log = &error_log_writer.writer});
        return Result {.path = path, .error_log = error_log_writer.WrittenString()};
    }();
    if (error_log) *error_log = result.error_log;
    return result.path;
}

ErrorCodeOr<MutableString>
TemporaryDirectoryWithinFolder(String existing_abs_folder, Allocator& a, u64& seed) {
    auto result =
        path::Join(a, Array {existing_abs_folder, UniqueFilename(k_temporary_directory_prefix, "", seed)});
    TRY(CreateDirectory(result,
                        {
                            .create_intermediate_directories = false,
                            .fail_if_exists = true,
                            .win32_hide_dirs_starting_with_dot = true,
                        }));
    return result;
}

// uses Rename() to move a file or folder into a given destination folder
ErrorCodeOr<void> MoveIntoFolder(String from, String destination_folder) {
    ArenaStartingFixed<2000> path_allocator {Malloc::Instance()};
    auto new_name = path::Join(path_allocator, Array {destination_folder, path::Filename(from)});
    return Rename(from, new_name);
}

ErrorCodeOr<Span<dir_iterator::Entry>>
FindEntriesInFolder(Arena& a, String folder, FindEntriesInFolderOptions options) {
    ArrayList<dir_iterator::Entry> result {};

    ArenaStartingFixed<4000> scratch_arena {Malloc::Instance()};

    auto iterate = [&](auto create_function) -> ErrorCodeOr<void> {
        auto it = TRY(create_function(scratch_arena, folder, options.options));
        DEFER { dir_iterator::Destroy(it); };
        while (auto const entry = TRY(dir_iterator::Next(it, a)))
            if (!options.only_file_type || *options.only_file_type == entry->type) Append(result, a, *entry);
        return k_success;
    };

    if (options.recursive)
        TRY(iterate(dir_iterator::RecursiveCreate));
    else
        TRY(iterate(dir_iterator::Create));

    return ToOwnedSpan(result, a);
}

namespace dir_iterator {

static ErrorCodeOr<Iterator> CreateSubIterator(Arena& a, String path, Options options) {
    // We do not pass the wildcard into the sub iterators because we need to get the folders, not just paths
    // that match the pattern.
    options.wildcard = "*";
    return Create(a, path, options);
}

ErrorCodeOr<RecursiveIterator> RecursiveCreate(Arena& a, String path, Options options) {
    auto it = TRY(CreateSubIterator(a, path, options));
    RecursiveIterator result {
        .arena = a,
        .stack = {},
        .dir_path_to_iterate = {},
        .base_path = a.Clone(it.base_path),
        .options = options,
    };
    result.stack.Prepend(result.arena, it);
    result.options.wildcard = a.Clone(options.wildcard);
    Reserve(result.dir_path_to_iterate, a, 240);
    return result;
}

void Destroy(RecursiveIterator& it) {
    for (auto& i : it.stack)
        Destroy(i);
}

ErrorCodeOr<Optional<Entry>> Next(RecursiveIterator& it, Arena& result_arena) {
    do {
        if (it.dir_path_to_iterate.size) {
            auto sub_iterator = TRY(CreateSubIterator(result_arena, it.dir_path_to_iterate, it.options));
            Clear(it.dir_path_to_iterate);

            // The stack is the chain of ancestors of the new directory. If the new directory is one of them,
            // a symlink has created a loop and descending would never end.
            auto const is_loop = ({
                bool loop = false;
                if (sub_iterator.identity)
                    for (auto const& ancestor : it.stack)
                        if (ancestor.identity == *sub_iterator.identity) loop = true;
                loop;
            });

            if (is_loop)
                Destroy(sub_iterator);
            else
                it.stack.Prepend(it.arena, sub_iterator);
        }

        while (!it.stack.Empty()) {
            // Break to outer loop because we need to add another iterator to the stack. If we don't break, we
            // might overwrite dir_path_to_iterate (since we just use a single string rather than a queue).
            if (it.dir_path_to_iterate.size) break;

            auto& first = it.stack.First();

            auto entry_outcome = Next(first, result_arena);
            if (entry_outcome.HasValue()) {
                auto& opt_entry = entry_outcome.Value();
                if (opt_entry) {
                    auto& entry = *opt_entry;

                    // If it's a directory we will queue it up to be iterated next time. We don't do this here
                    // because if creating the subiterator fails, we have lost this current entry.
                    if (entry.type == FileType::Directory) {
                        Assign(it.dir_path_to_iterate, it.arena, first.base_path);
                        path::JoinAppend(it.dir_path_to_iterate, it.arena, entry.subpath);
                    }

                    if (!MatchWildcard(it.options.wildcard, path::Filename(entry.subpath)) ||
                        (it.options.skip_dot_files && entry.subpath.size && entry.subpath[0] == '.')) {
                        continue;
                    }

                    // Each entry's subpath is relative to the base path of the iterator that created it. We
                    // need convert the subpath relative from each iterator to the base path of this recursive
                    // iterator.
                    if (auto subiterator_path_delta = first.base_path.SubSpan(it.base_path.size);
                        subiterator_path_delta.size) {
                        subiterator_path_delta.RemovePrefix(1); // remove the '/'

                        auto subpath =
                            result_arena.Alloc<char>(subiterator_path_delta.size + 1 + entry.subpath.size);
                        usize write_pos = 0;
                        WriteAdvance(write_pos, subpath, subiterator_path_delta);
                        WriteAdvance(write_pos, subpath, path::k_dir_separator);
                        WriteAdvance(write_pos, subpath, entry.subpath);
                        entry.subpath = subpath;
                    }

                    return entry;
                } else {
                    ASSERT_EQ(first.reached_end, true);
                    Destroy(first);
                    it.stack.RemoveFirst();
                    continue;
                }
            } else {
                Destroy(first);
                it.stack.RemoveFirst();
                return entry_outcome.Error();
            }
        }
    } while (it.dir_path_to_iterate.size);

    ASSERT(it.stack.Empty());
    return k_nullopt;
}

} // namespace dir_iterator

#ifndef __APPLE__
ErrorCodeOr<bool> DeleteDirectoryIfMacBundle(String) { return false; }
#endif

File::~File() {
    CloseFile();
    handle = File::k_invalid_file_handle;
}

ErrorCodeOr<usize> WriteFile(String filename, Span<u8 const> data) {
    auto file = OpenFile(filename, FileMode::Write());
    if (file.HasError()) return file.Error();
    return file.Value().Write(data);
}

ErrorCodeOr<void> WriteFileAtomically(String path, Span<u8 const> data, WriteFileAtomicallyOptions options) {
    ArenaStartingFixed<1000> scratch {PageAllocator::Instance()};
    auto seed = RandomSeed();
    auto const temp_path =
        path::Join(scratch,
                   Array {*path::Directory(path), UniqueFilename(k_temporary_directory_prefix, "", seed)});

    bool success = false;
    DEFER {
        if (!success)
            auto _ = Delete(temp_path, {.type = DeleteOptions::Type::File, .fail_if_not_exists = false});
    };

    {
        auto file = TRY(OpenFile(temp_path,
                                 {
                                     .capability = FileMode::Capability::Write,
                                     .creation = FileMode::Creation::CreateNew,
                                     .everyone_read_write = options.everyone_read_write,
                                 }));

        TRY(file.Write(data));
        TRY(file.Flush());

        // Rename preserves the modified time.
        if (options.set_last_modified_ns)
            TRY(file.SetLastModifiedTimeNsSinceEpoch(*options.set_last_modified_ns));

        // Close before renaming: an open handle blocks rename on Windows.
    }

    // On Windows, replacing a file fails while another process has it open without allowing renames:
    // typically a scanner or indexer that lets go within moments.
    constexpr u8 k_rename_attempts = IS_WINDOWS ? 5 : 1;
    for (auto const attempt_index : Range(k_rename_attempts)) {
        auto const outcome = Rename(temp_path, path);
        if (outcome.Succeeded()) break;
        auto const holder_may_let_go = outcome.Error() == FilesystemError::AccessDenied ||
                                       outcome.Error() == FilesystemError::UsedByAnotherProcess;
        if (!holder_may_let_go || attempt_index == k_rename_attempts - 1) return outcome.Error();
        SleepThisThread(20);
    }
    success = true;

    return k_success;
}

ErrorCodeOr<usize> AppendFile(String filename, Span<u8 const> data) {
    auto file = OpenFile(filename, FileMode::Append());
    if (file.HasError()) return file.Error();
    return file.Value().Write(data);
}

ErrorCodeOr<MutableString> ReadEntireFile(String filename, Allocator& a) {
    auto file = TRY(OpenFile(filename, FileMode::Read()));
    return file.ReadWholeFile(a);
}

ErrorCodeOr<MutableString> ReadSectionOfFile(String filename,
                                             usize const bytes_offset_from_file_start,
                                             usize const size_in_bytes,
                                             Allocator& a) {
    auto file = TRY(OpenFile(filename, FileMode::Read()));
    return file.ReadSectionOfFile(bytes_offset_from_file_start, size_in_bytes, a);
}

ErrorCodeOr<u64> FileSize(String filename) { return TRY(OpenFile(filename, FileMode::Read())).FileSize(); }

ErrorCodeOr<s128> LastModifiedTimeNsSinceEpoch(String filename) {
    return TRY(OpenFile(filename, FileMode::Read())).LastModifiedTimeNsSinceEpoch();
}

ErrorCodeOr<void> SetLastModifiedTimeNsSinceEpoch(String filename, s128 time) {
    return TRY(OpenFile(filename,
                        {
                            .capability = FileMode::Capability::Write,
                            .win32_share = FileMode::Share::ReadWrite | FileMode::Share::DeleteRename,
                            .creation = FileMode::Creation::OpenExisting,
                        }))
        .SetLastModifiedTimeNsSinceEpoch(time);
}

ErrorCodeOr<MutableString>
File::ReadSectionOfFile(usize const bytes_offset_from_file_start, usize const size_in_bytes, Allocator& a) {
    TRY(Seek((s64)bytes_offset_from_file_start, SeekOrigin::Start));
    auto result = a.Alloc<u8>(size_in_bytes);
    auto const num_read = TRY(Read(result.data, size_in_bytes));
    result = a.ShrinkTo(result, num_read);
    return MutableString {(char*)result.data, result.size};
}

ErrorCodeOr<MutableString> File::ReadWholeFile(Allocator& a) {
    auto const file_size = TRY(FileSize());
    return ReadSectionOfFile(0, (usize)file_size, a);
}

ErrorCodeOr<void> ReadSectionOfFileAndWriteToOtherFile(File& file_to_read_from,
                                                       usize const section_start,
                                                       usize const section_size,
                                                       String const filename_to_write_to) {
    ASSERT(section_size);

    auto out_file = TRY(OpenFile(filename_to_write_to, FileMode::Write()));
    TRY(file_to_read_from.Seek((s64)section_start, File::SeekOrigin::Start));

    constexpr usize k_four_mb = Mb(4);
    usize const buffer_size = Min(section_size, k_four_mb);
    auto const buffer = PageAllocator::Instance().Alloc<u8>(buffer_size);
    DEFER { PageAllocator::Instance().Free(buffer); };
    usize size_remaining = section_size;
    while (size_remaining != 0) {
        usize const chunk = Min(size_remaining, k_four_mb);
        auto const buffer_span = Span<u8> {buffer.data, chunk};
        TRY(file_to_read_from.Read(buffer_span.data, buffer_span.size));
        TRY(out_file.Write(buffer_span));
        size_remaining -= chunk;
    }
    return k_success;
}

Optional<String>
SearchForExistingFolderUpwards(String dir, String folder_name_to_find, Allocator& allocator) {
    ArenaStartingFixed<4000> scratch_arena {Malloc::Instance()};
    ArrayList<char> buf {};
    Assign(buf, scratch_arena, dir);
    AppendSpan(buf, scratch_arena, "/."_s);

    constexpr usize k_max_folder_heirarchy = 20;
    for (auto _ : Range(k_max_folder_heirarchy)) {
        auto const opt_dir = path::Directory(dir);
        if (!opt_dir.HasValue()) break;
        ASSERT(dir.size != opt_dir->size);
        dir = *opt_dir;

        Resize(buf, scratch_arena, dir.size);
        path::JoinAppend(buf, scratch_arena, folder_name_to_find);
        if (auto const o = GetFileType(buf); o.HasValue() && o.Value() == FileType::Directory)
            return Optional<String> {allocator.Clone(buf)};
    }

    return k_nullopt;
}

TEST_CASE(TestDirectoryWatcher) {
    auto& a = tester.scratch_arena;

    for (auto const recursive : Array {true, false}) {
        CAPTURE(recursive);

        auto const dir = tests::TempFolderUnique(tester);

        struct TestPath {
            static TestPath Create(Arena& a, String root_dir, String subpath) {
                auto const full = path::Join(a, Array {root_dir, subpath});
                return TestPath {
                    .full_path = full,
                    .subpath = full.SubSpan(full.size - subpath.size, subpath.size),
                };
            }
            String full_path;
            String subpath;
        };

        auto const file = TestPath::Create(a, dir, "file1.txt");
        TRY(WriteFile(file.full_path, "data"));

        auto const subdir = TestPath::Create(a, dir, "subdir");
        TRY(CreateDirectory(subdir.full_path,
                            {.create_intermediate_directories = false, .fail_if_exists = true}));

        auto const subfile = TestPath::Create(a, dir, path::Join(a, Array {subdir.subpath, "file2.txt"}));
        TRY(WriteFile(subfile.full_path, "data"));

        auto watcher = TRY(CreateDirectoryWatcher(a));
        DEFER { DestoryDirectoryWatcher(watcher); };

        auto const dirs_to_watch = Array {DirectoryToWatch {
            .path = dir,
            .recursive = recursive,
        }};
        auto const args = PollDirectoryChangesArgs {
            .dirs_to_watch = dirs_to_watch,
            .retry_failed_directories = false,
            .result_arena = a,
            .scratch_arena = a,
        };

        if (auto const dir_changes_span = TRY(PollDirectoryChanges(watcher, args)); dir_changes_span.size) {
            // macOS FSEvents may report file creation operations as changes to the watcher, even when they
            // occurred during test setup before monitoring began.
            tester.log.Debug("Unexpected result");
            for (auto const& dir_changes : dir_changes_span) {
                tester.log.Debug("  {}", dir_changes.linked_dir_to_watch->path);
                tester.log.Debug("  {}", dir_changes.error);
                for (auto const& subpath_changeset : dir_changes.subpath_changesets)
                    tester.log.Debug("    {} {}",
                                     subpath_changeset.subpath,
                                     DirectoryWatcher::ChangeType::ToString(subpath_changeset.changes));
            }
            if constexpr (!IS_MACOS) REQUIRE(false);
        }

        auto check = [&](Span<DirectoryWatcher::DirectoryChanges::Change const> expected_changes)
            -> ErrorCodeOr<void> {
            auto found_expected = a.NewMultiple<bool>(expected_changes.size);

            // we give the watcher some time and a few attempts to detect the changes
            for (auto const _ : Range(100)) {
                SleepThisThread(2);
                auto const directory_changes_span = TRY(PollDirectoryChanges(watcher, args));

                for (auto const& directory_changes : directory_changes_span) {
                    auto const& path = directory_changes.linked_dir_to_watch->path;

                    CHECK(path::Equal(path, dir));
                    if (directory_changes.error) {
                        tester.log.Debug("Error in {}: {}", path, *directory_changes.error);
                        continue;
                    }
                    CHECK(!directory_changes.error.HasValue());

                    for (auto const& subpath_changeset : directory_changes.subpath_changesets) {
                        if (subpath_changeset.changes & DirectoryWatcher::ChangeType::ManualRescanNeeded) {
                            tester.log.Error("Manual rescan needed for {}", path);
                            continue;
                        }

                        bool was_expected = false;
                        for (auto const [index, expected] : Enumerate(expected_changes)) {
                            if (path::Equal(subpath_changeset.subpath, expected.subpath) &&
                                (!subpath_changeset.file_type.HasValue() ||
                                 subpath_changeset.file_type.Value() == expected.file_type)) {
                                if (expected.changes & subpath_changeset.changes) {
                                    was_expected = true;
                                    found_expected[index] = true;
                                    break;
                                }
                            }
                        }

                        tester.log.Debug("{} change: \"{}\" {{ {} }} in \"{}\"",
                                         was_expected ? "Expected" : "Unexpected",
                                         subpath_changeset.subpath,
                                         DirectoryWatcher::ChangeType::ToString(subpath_changeset.changes),
                                         path);
                    }
                }

                if (ContainsOnly(found_expected, true)) break;
            }

            for (auto const [index, expected] : Enumerate(expected_changes)) {
                CAPTURE(expected.subpath);
                CAPTURE(DirectoryWatcher::ChangeType::ToString(expected.changes));
                if (!found_expected[index]) {
                    tester.log.Debug("Expected change not found: {} {}",
                                     expected.subpath,
                                     DirectoryWatcher::ChangeType::ToString(expected.changes));
                }
                CHECK(found_expected[index]);
            }

            return k_success;
        };

        SUBCASE(recursive ? "recursive"_s : "non-recursive"_s) {
            SUBCASE("delete is detected") {
                TRY(Delete(file.full_path, {}));
                TRY(check(Array {DirectoryWatcher::DirectoryChanges::Change {
                    file.subpath,
                    FileType::File,
                    DirectoryWatcher::ChangeType::Deleted,
                }}));
            }

            SUBCASE("modify is detected") {
                TRY(WriteFile(file.full_path, "new data"));
                TRY(check(Array {DirectoryWatcher::DirectoryChanges::Change {
                    file.subpath,
                    FileType::File,
                    DirectoryWatcher::ChangeType::Modified,
                }}));
            }

            SUBCASE("rename is detected") {
                auto const new_file = TestPath::Create(a, dir, "file1_renamed.txt");
                TRY(Rename(file.full_path, new_file.full_path));
                TRY(check(Array {
                    DirectoryWatcher::DirectoryChanges::Change {
                        file.subpath,
                        FileType::File,
                        IS_MACOS ? DirectoryWatcher::ChangeType::RenamedOldOrNewName
                                 : DirectoryWatcher::ChangeType::RenamedOldName,
                    },
                    DirectoryWatcher::DirectoryChanges::Change {
                        new_file.subpath,
                        FileType::File,
                        IS_MACOS ? DirectoryWatcher::ChangeType::RenamedOldOrNewName
                                 : DirectoryWatcher::ChangeType::RenamedNewName,
                    },
                }));
            }

            // On Windows, the root folder does not receive events
            if constexpr (!IS_WINDOWS) {
                SUBCASE("deleting root is detected") {
                    auto const delete_outcome =
                        Delete(dir, {.type = DeleteOptions::Type::DirectoryRecursively});
                    if (!delete_outcome.HasError()) {
                        auto args2 = args;
                        bool found_delete_self = false;
                        for (auto const _ : Range(4)) {
                            SleepThisThread(5);
                            auto const directory_changes_span = TRY(PollDirectoryChanges(watcher, args2));
                            for (auto const& directory_changes : directory_changes_span) {
                                for (auto const& subpath_changeset : directory_changes.subpath_changesets) {
                                    if (subpath_changeset.subpath.size == 0 &&
                                        subpath_changeset.changes & DirectoryWatcher::ChangeType::Deleted) {
                                        CHECK(subpath_changeset.file_type == FileType::Directory);
                                        found_delete_self = true;
                                        args2.dirs_to_watch = {};
                                        break;
                                    }
                                }
                            }
                            if (found_delete_self) break;
                        }
                        CHECK(found_delete_self);
                    } else {
                        tester.log.Debug(
                            "Failed to delete root watched dir: {}. This is probably normal behaviour",
                            delete_outcome.Error());
                    }
                }
            }

            SUBCASE("no crash moving root dir") {
                auto const dir_name = Format(a, "{}-moved", dir);
                auto const move_outcome = Rename(dir, dir_name);
                if (!move_outcome.HasError()) {
                    DEFER { auto _ = Delete(dir_name, {.type = DeleteOptions::Type::DirectoryRecursively}); };
                    // On Linux, we don't get any events. Perhaps a MOVE only triggers when the underlying
                    // file object really moves and perhaps a rename like this doesn't do that. Either way I
                    // think we just need to check nothing bad happens in this case and that will do.
                } else {
                    tester.log.Debug("Failed to move root watched dir: {}. This is probably normal behaviour",
                                     move_outcome.Error());
                }
            }

            // Wine seems to have trouble with recursive watching
            static auto const recursive_supported = !IsRunningUnderWine();

            if (recursive && recursive_supported) {
                SUBCASE("delete in subfolder is detected") {
                    TRY(Delete(subfile.full_path, {}));
                    TRY(check(Array {DirectoryWatcher::DirectoryChanges::Change {
                        subfile.subpath,
                        FileType::File,
                        DirectoryWatcher::ChangeType::Deleted,
                    }}));
                }

                SUBCASE("modify is detected") {
                    TRY(WriteFile(subfile.full_path, "new data"));
                    TRY(check(Array {DirectoryWatcher::DirectoryChanges::Change {
                        subfile.subpath,
                        FileType::File,
                        DirectoryWatcher::ChangeType::Modified,
                    }}));
                }

                SUBCASE("rename is detected") {
                    auto const new_subfile =
                        TestPath::Create(a, dir, path::Join(a, Array {subdir.subpath, "file2_renamed.txt"}));
                    TRY(Rename(subfile.full_path, new_subfile.full_path));
                    TRY(check(Array {
                        DirectoryWatcher::DirectoryChanges::Change {
                            subfile.subpath,
                            FileType::File,
                            IS_MACOS ? DirectoryWatcher::ChangeType::RenamedOldOrNewName
                                     : DirectoryWatcher::ChangeType::RenamedOldName,
                        },
                        DirectoryWatcher::DirectoryChanges::Change {
                            new_subfile.subpath,
                            FileType::File,
                            IS_MACOS ? DirectoryWatcher::ChangeType::RenamedOldOrNewName
                                     : DirectoryWatcher::ChangeType::RenamedNewName,
                        },
                    }));
                }

                SUBCASE("deleting subfolder is detected") {
                    TRY(Delete(subdir.full_path, {.type = DeleteOptions::Type::DirectoryRecursively}));
                    TRY(check(Array {DirectoryWatcher::DirectoryChanges::Change {
                        subdir.subpath,
                        FileType::Directory,
                        DirectoryWatcher::ChangeType::Deleted,
                    }}));
                }

                SUBCASE("newly created subfolder is watched") {
                    // create a new subdir
                    auto const subdir2 = TestPath::Create(a, dir, "subdir2");
                    TRY(CreateDirectory(subdir2.full_path,
                                        {.create_intermediate_directories = false, .fail_if_exists = true}));

                    // create a file within it
                    auto const subfile2 =
                        TestPath::Create(a, dir, path::Join(a, Array {subdir2.subpath, "file2.txt"}));
                    TRY(WriteFile(subfile2.full_path, "data"));

                    if constexpr (IS_WINDOWS) {
                        // Windows doesn't seem to give us the subdir2 'added' event
                        TRY(check(Array {
                            DirectoryWatcher::DirectoryChanges::Change {
                                subfile2.subpath,
                                FileType::File,
                                DirectoryWatcher::ChangeType::Added,
                            },
                        }));
                    } else {
                        TRY(check(Array {
                            DirectoryWatcher::DirectoryChanges::Change {
                                subdir2.subpath,
                                FileType::Directory,
                                DirectoryWatcher::ChangeType::Added,
                            },
                            DirectoryWatcher::DirectoryChanges::Change {
                                subfile2.subpath,
                                FileType::File,
                                DirectoryWatcher::ChangeType::Added,
                            },
                        }));
                    }
                }

                SUBCASE("moved subfolder is still watched") {
                    auto const subdir_moved = TestPath::Create(a, dir, "subdir-moved");
                    TRY(Rename(subdir.full_path, subdir_moved.full_path));

                    auto const subfile2 =
                        TestPath::Create(a,
                                         dir,
                                         path::Join(a, Array {subdir_moved.subpath, "file-in-moved.txt"}));
                    TRY(WriteFile(subfile2.full_path, "data"));

                    if constexpr (IS_WINDOWS) {
                        TRY(check(Array {
                            DirectoryWatcher::DirectoryChanges::Change {
                                subfile2.subpath,
                                FileType::File,
                                DirectoryWatcher::ChangeType::Added,
                            },
                        }));
                    } else {
                        TRY(check(Array {
                            DirectoryWatcher::DirectoryChanges::Change {
                                subdir.subpath,
                                FileType::Directory,
                                IS_MACOS ? DirectoryWatcher::ChangeType::RenamedOldOrNewName
                                         : DirectoryWatcher::ChangeType::RenamedOldName,
                            },
                            DirectoryWatcher::DirectoryChanges::Change {
                                subdir_moved.subpath,
                                FileType::Directory,
                                IS_MACOS ? DirectoryWatcher::ChangeType::RenamedOldOrNewName
                                         : DirectoryWatcher::ChangeType::RenamedNewName,
                            },
                            DirectoryWatcher::DirectoryChanges::Change {
                                subfile2.subpath,
                                FileType::File,
                                DirectoryWatcher::ChangeType::Added,
                            },
                        }));
                    }
                }
            } else {
                SUBCASE("delete in subfolder is not detected") {
                    TRY(Delete(subfile.full_path, {}));

                    for (auto const _ : Range(2)) {
                        SleepThisThread(2);
                        auto const directory_changes_span = TRY(PollDirectoryChanges(watcher, args));
                        for (auto const& directory_changes : directory_changes_span)
                            for (auto const& subpath_changeset : directory_changes.subpath_changesets)
                                CHECK(!path::Equal(subpath_changeset.subpath, subfile.subpath));
                    }
                }
            }
        }
    }

    return k_success;
}

TEST_CASE(TestDirectoryWatcherErrors) {
    auto& a = tester.scratch_arena;

    auto const non_existent_dir = tests::TempFilename(tester);

    auto watcher = TRY(CreateDirectoryWatcher(a));
    DEFER { DestoryDirectoryWatcher(watcher); };

    {
        auto const outcome = PollDirectoryChanges(watcher,
                                                  PollDirectoryChangesArgs {
                                                      .dirs_to_watch = Array {DirectoryToWatch {
                                                          .path = non_existent_dir,
                                                          .recursive = false,
                                                      }},
                                                      .retry_failed_directories = false,
                                                      .result_arena = a,
                                                      .scratch_arena = a,
                                                  });

        // we're not expecting a top-level error, that should only be for if the whole watching system fails
        REQUIRE(outcome.HasValue());

        auto const directory_changes_span = outcome.Value();
        REQUIRE_EQ(directory_changes_span.size, 1u);
        auto const& directory_changes = directory_changes_span[0];
        REQUIRE(directory_changes.error.HasValue());
        CHECK(directory_changes.error.Value() == FilesystemError::PathDoesNotExist);
    }

    // retrying should not repeat the error unless retry_failed_directories is set
    {
        auto const outcome = PollDirectoryChanges(watcher,
                                                  PollDirectoryChangesArgs {
                                                      .dirs_to_watch = Array {DirectoryToWatch {
                                                          .path = non_existent_dir,
                                                          .recursive = false,
                                                      }},
                                                      .retry_failed_directories = false,
                                                      .result_arena = a,
                                                      .scratch_arena = a,
                                                  });

        CHECK(outcome.HasValue());
        CHECK(outcome.Value().size == 0);
    }

    // the error should repeat if retry_failed_directories is set
    {
        auto const outcome = PollDirectoryChanges(watcher,
                                                  PollDirectoryChangesArgs {
                                                      .dirs_to_watch = Array {DirectoryToWatch {
                                                          .path = non_existent_dir,
                                                          .recursive = false,
                                                      }},
                                                      .retry_failed_directories = true,
                                                      .result_arena = a,
                                                      .scratch_arena = a,
                                                  });

        CHECK(outcome.HasValue());
        auto const directory_changes_span = outcome.Value();
        REQUIRE_EQ(directory_changes_span.size, 1u);
        auto const& directory_changes = directory_changes_span[0];
        REQUIRE(directory_changes.error.HasValue());
        CHECK(directory_changes.error.Value() == FilesystemError::PathDoesNotExist);
    }

    return k_success;
}

TEST_CASE(TestFileApi) {
    auto& scratch_arena = tester.scratch_arena;
    auto const dir = tests::TempFolderUnique(tester);
    auto const filename1 = path::Join(scratch_arena, Array {dir, "filename1"});
    auto const filename2 = path::Join(scratch_arena, Array {dir, "filename2"});
    constexpr auto k_data = "data"_s;

    SUBCASE("Write and read") {
        SUBCASE("Open API") {
            {
                auto f = TRY(OpenFile(filename1, FileMode::Write()));
                CHECK(f.Write(k_data.ToByteSpan()).HasValue());
            }
            {
                auto f = TRY(OpenFile(filename1, FileMode::Read()));
                CHECK_EQ(TRY(f.FileSize()), k_data.size);
                CHECK_EQ(TRY(f.ReadWholeFile(scratch_arena)), k_data);
            }
        }
        SUBCASE("read-all API") {
            TRY(WriteFile(filename1, k_data.ToByteSpan()));
            CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), k_data);
        }
    }

    SUBCASE("Append") {
        TRY(AppendFile(filename1, "one"_s));
        CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), "one"_s);
        TRY(AppendFile(filename1, "two"_s));
        CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), "onetwo"_s);
    }

    SUBCASE("Seek") {
        TRY(WriteFile(filename1, k_data.ToByteSpan()));
        auto f = TRY(OpenFile(filename1, FileMode::Read()));
        TRY(f.Seek(2, File::SeekOrigin::Start));
        char buffer[2];
        CHECK_EQ(TRY(f.Read(buffer, 2)), 2u);
        CHECK_EQ(String(buffer, 2), k_data.SubSpan(2));
    }

    SUBCASE("Lock a file") {
        for (auto const type : Array {FileLockOptions::Type::Exclusive, FileLockOptions::Type::Shared}) {
            for (auto const non_blocking : Array {true, false}) {
                auto f = TRY(OpenFile(filename1, FileMode::Write()));
                auto locked = TRY(f.Lock({.type = type, .non_blocking = non_blocking}));
                CHECK(locked);
                if (locked) TRY(f.Unlock());
            }
        }
    }

    SUBCASE("Move a File object") {
        auto f = OpenFile(filename1, FileMode::Read());
        auto f2 = Move(f);
    }

    SUBCASE("Read from one large file and write to another") {
        auto buffer = tester.scratch_arena.Alloc<u8>(Mb(8));
        {
            auto f = TRY(OpenFile(filename1, FileMode::Write()));
            FillMemory(buffer, 'a');
            TRY(f.Write(buffer));
            FillMemory(buffer, 'b');
            TRY(f.Write(buffer));
        }

        {
            auto f = TRY(OpenFile(filename1, FileMode::Read()));

            {
                TRY(ReadSectionOfFileAndWriteToOtherFile(f, 0, buffer.size, filename2));
                auto f2 = TRY(ReadEntireFile(filename2, tester.scratch_arena));
                FillMemory(buffer, 'a');
                CHECK(f2.ToByteSpan() == buffer);
            }

            {
                TRY(ReadSectionOfFileAndWriteToOtherFile(f, buffer.size, 8, filename2));
                auto f2 = TRY(ReadEntireFile(filename2, tester.scratch_arena));
                FillMemory({buffer.data, 8}, 'b');
                CHECK(f2.ToByteSpan() == Span<u8> {buffer.data, 8});
            }
        }
    }

    SUBCASE("Last modified time") {
        auto time = NanosecondsSinceEpoch();
        {
            auto f = TRY(OpenFile(filename1, FileMode::Write()));
            TRY(f.Write(k_data.ToByteSpan()));
            TRY(f.Flush());
            TRY(f.SetLastModifiedTimeNsSinceEpoch(time));
        }
        {
            auto f = TRY(OpenFile(filename1, FileMode::Read()));
            auto last_modified = TRY(f.LastModifiedTimeNsSinceEpoch());
            CHECK_EQ(last_modified, time);
        }
    }

    SUBCASE("Write atomically") {
        auto const folder_has_only_this_file = [&]() -> ErrorCodeOr<bool> {
            auto const entries =
                TRY(FindEntriesInFolder(scratch_arena, dir, {.options {.skip_dot_files = false}}));
            return entries.size == 1 && entries[0].subpath == path::Filename(filename1);
        };

        TRY(WriteFileAtomically(filename1, k_data));
        CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), k_data);
        CHECK(TRY(folder_has_only_this_file()));

        // Replaces existing content, including when it was longer.
        TRY(WriteFile(filename1, "much longer existing content"_s));
        s128 const modified_time = 1234567890000000000;
        TRY(WriteFileAtomically(filename1, "new"_s, {.set_last_modified_ns = modified_time}));
        CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), "new"_s);
        CHECK_EQ(TRY(LastModifiedTimeNsSinceEpoch(filename1)), modified_time);
        CHECK(TRY(folder_has_only_this_file()));

        // A reader that already has the file open keeps the old contents.
        {
            auto reader =
                TRY(OpenFile(filename1,
                             {
                                 .capability = FileMode::Capability::Read,
                                 .win32_share = FileMode::Share::ReadWrite | FileMode::Share::DeleteRename,
                                 .creation = FileMode::Creation::OpenExisting,
                             }));
            TRY(reader.Lock({.type = FileLockOptions::Type::Shared}));
            DEFER { auto _ = reader.Unlock(); };
            TRY(WriteFileAtomically(filename1, "newer"_s));
            CHECK_EQ(TRY(reader.ReadWholeFile(scratch_arena)), "new"_s);
        }
        CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), "newer"_s);
        CHECK(TRY(folder_has_only_this_file()));

        // The same goes for a reader that opened it in the default way.
        {
            auto reader = TRY(OpenFile(filename1, FileMode::Read()));
            TRY(WriteFileAtomically(filename1, "newest"_s));
            CHECK_EQ(TRY(reader.ReadWholeFile(scratch_arena)), "newer"_s);
        }
        CHECK_EQ(TRY(ReadEntireFile(filename1, scratch_arena)), "newest"_s);
        CHECK(TRY(folder_has_only_this_file()));

        // Nothing is left behind on failure.
        auto const missing_folder_file = path::Join(scratch_arena, Array {dir, "missing-folder", "file"});
        CHECK(WriteFileAtomically(missing_folder_file, k_data).HasError());
        CHECK(TRY(folder_has_only_this_file()));
    }

    SUBCASE("Try opening a file that does not exist") {
        auto const f = OpenFile("foo", FileMode::Read());
        REQUIRE(f.HasError());
    }

    SUBCASE("Try reading an entire file that does not exist") {
        auto const data = ReadEntireFile("foo", tester.scratch_arena);
        REQUIRE(data.HasError());
    }
    return k_success;
}

TEST_CASE(TestFilesystemApi) {
    auto& a = tester.scratch_arena;

    SUBCASE("DirectoryIteratorV2") {
        auto const dir = tests::TempFolderUnique(tester);

        SUBCASE("empty dir") {
            SUBCASE("non-recursive") {
                auto it = REQUIRE_UNWRAP(dir_iterator::Create(a, dir, {}));
                DEFER { dir_iterator::Destroy(it); };
                auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a));
                CHECK(!opt_entry.HasValue());
            }
            SUBCASE("recursive") {
                auto it = REQUIRE_UNWRAP(dir_iterator::RecursiveCreate(a, dir, {}));
                DEFER { dir_iterator::Destroy(it); };
                auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a));
                CHECK(!opt_entry.HasValue());
            }
        }

        SUBCASE("dir with files") {
            auto const file1 = path::Join(a, Array {dir, "file1.txt"_s});
            auto const file2 = path::Join(a, Array {dir, "file2.txt"_s});
            auto const file3 = path::Join(a, Array {dir, ".file3.wav"_s});
            auto const subdir1 = String(path::Join(a, Array {dir, "subdir1"_s}));
            auto const subdir1_file1 = path::Join(a, Array {subdir1, "subdir1_file1.txt"_s});
            auto const subdir2 = String(path::Join(a, Array {dir, "subdir2"_s}));
            auto const subdir2_file1 = path::Join(a, Array {subdir2, "subdir2_file1.txt"_s});
            auto const subdir2_subdir = String(path::Join(a, Array {subdir2, "subdir2_subdir"_s}));

            TRY(CreateDirectory(subdir1, {.create_intermediate_directories = false}));
            TRY(CreateDirectory(subdir2, {.create_intermediate_directories = false}));
            TRY(CreateDirectory(subdir2_subdir, {.create_intermediate_directories = false}));

            TRY(WriteFile(file1, "data"_s.ToByteSpan()));
            TRY(WriteFile(file2, "data"_s.ToByteSpan()));
            TRY(WriteFile(file3, "data"_s.ToByteSpan()));
            TRY(WriteFile(subdir1_file1, "data"_s.ToByteSpan()));
            TRY(WriteFile(subdir2_file1, "data"_s.ToByteSpan()));

            auto contains = [](Span<dir_iterator::Entry const> entries, dir_iterator::Entry entry) {
                for (auto const& e : entries)
                    if (e.subpath == entry.subpath && e.type == entry.type) return true;
                return false;
            };
            BoundedArray<dir_iterator::Entry, 10> entries;

            SUBCASE("non-recursive") {
                SUBCASE("standard options") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::Create(a,
                                                                  dir,
                                                                  {
                                                                      .wildcard = "*",
                                                                      .get_file_size = false,
                                                                      .skip_dot_files = false,
                                                                  }));
                    DEFER { dir_iterator::Destroy(it); };

                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        Append(entries, opt_entry.Value());

                    CHECK_EQ(entries.size, 5u);
                    CHECK(contains(entries, {.subpath = a.Clone("file1.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("file2.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone(".file3.wav"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir1"_s), .type = FileType::Directory}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir2"_s), .type = FileType::Directory}));
                }

                SUBCASE("skip dot files") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::Create(a,
                                                                  dir,
                                                                  {
                                                                      .wildcard = "*",
                                                                      .get_file_size = false,
                                                                      .skip_dot_files = true,
                                                                  }));
                    DEFER { dir_iterator::Destroy(it); };

                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        Append(entries, opt_entry.Value());

                    CHECK_EQ(entries.size, 4u);
                    CHECK(contains(entries, {.subpath = a.Clone("file1.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("file2.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir1"_s), .type = FileType::Directory}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir2"_s), .type = FileType::Directory}));
                }

                SUBCASE("only .txt files") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::Create(a,
                                                                  dir,
                                                                  {
                                                                      .wildcard = "*.txt",
                                                                      .get_file_size = false,
                                                                      .skip_dot_files = false,
                                                                  }));
                    DEFER { dir_iterator::Destroy(it); };

                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        Append(entries, opt_entry.Value());

                    CHECK_EQ(entries.size, 2u);
                    CHECK(contains(entries, {.subpath = a.Clone("file1.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("file2.txt"_s), .type = FileType::File}));
                }

                SUBCASE("get file size") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::Create(a,
                                                                  dir,
                                                                  {
                                                                      .wildcard = "*",
                                                                      .get_file_size = true,
                                                                      .skip_dot_files = false,
                                                                  }));
                    DEFER { dir_iterator::Destroy(it); };
                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        if (opt_entry->type == FileType::File) CHECK_EQ(opt_entry->file_size, 4u);
                }

                SUBCASE("no files matching pattern") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::Create(a,
                                                                  dir,
                                                                  {
                                                                      .wildcard = "sef9823ksdjf39s*",
                                                                      .get_file_size = false,
                                                                  }));
                    DEFER { dir_iterator::Destroy(it); };
                    auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a));
                    CHECK(!opt_entry.HasValue());
                }

                SUBCASE("non existent dir") {
                    auto it = dir_iterator::Create(a,
                                                   IS_WINDOWS ? "C:/seflskflks"_s : "/aoidlkdsf"_s,
                                                   {
                                                       .wildcard = "*",
                                                       .get_file_size = false,
                                                   });
                    // Create is allow to succeed even if the path does not exist.
                    if (it.HasValue()) {
                        auto const next = dir_iterator::Next(it.Value(), a);
                        CHECK(next.HasError() && next.Error() == FilesystemError::PathDoesNotExist);
                    } else {
                        CHECK(it.Error() == FilesystemError::PathDoesNotExist);
                    }
                }
            }

            SUBCASE("recursive") {
                SUBCASE("standard options") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::RecursiveCreate(a,
                                                                           dir,
                                                                           {
                                                                               .wildcard = "*",
                                                                               .get_file_size = false,
                                                                               .skip_dot_files = false,
                                                                           }));
                    DEFER { dir_iterator::Destroy(it); };

                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        Append(entries, opt_entry.Value());

                    CHECK_EQ(entries.size, 8u);
                    CHECK(contains(entries, {.subpath = a.Clone("file1.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("file2.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone(".file3.wav"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir1"_s), .type = FileType::Directory}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir2"_s), .type = FileType::Directory}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir2"_s, "subdir2_subdir"_s}),
                                    .type = FileType::Directory}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir1"_s, "subdir1_file1.txt"_s}),
                                    .type = FileType::File}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir2"_s, "subdir2_file1.txt"_s}),
                                    .type = FileType::File}));
                }

                SUBCASE("skip dot files") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::RecursiveCreate(a,
                                                                           dir,
                                                                           {
                                                                               .wildcard = "*",
                                                                               .get_file_size = false,
                                                                               .skip_dot_files = true,
                                                                           }));
                    DEFER { dir_iterator::Destroy(it); };

                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        Append(entries, opt_entry.Value());

                    CHECK_EQ(entries.size, 7u);
                    CHECK(contains(entries, {.subpath = a.Clone("file1.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("file2.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir1"_s), .type = FileType::Directory}));
                    CHECK(contains(entries, {.subpath = a.Clone("subdir2"_s), .type = FileType::Directory}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir2"_s, "subdir2_subdir"_s}),
                                    .type = FileType::Directory}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir1"_s, "subdir1_file1.txt"_s}),
                                    .type = FileType::File}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir2"_s, "subdir2_file1.txt"_s}),
                                    .type = FileType::File}));
                }

                SUBCASE("only .txt files") {
                    auto it = REQUIRE_UNWRAP(dir_iterator::RecursiveCreate(a,
                                                                           dir,
                                                                           {
                                                                               .wildcard = "*.txt",
                                                                               .get_file_size = false,
                                                                               .skip_dot_files = false,
                                                                           }));
                    DEFER { dir_iterator::Destroy(it); };

                    while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                        Append(entries, opt_entry.Value());

                    CHECK_EQ(entries.size, 4u);
                    CHECK(contains(entries, {.subpath = a.Clone("file1.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries, {.subpath = a.Clone("file2.txt"_s), .type = FileType::File}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir1"_s, "subdir1_file1.txt"_s}),
                                    .type = FileType::File}));
                    CHECK(contains(entries,
                                   {.subpath = path::Join(a, Array {"subdir2"_s, "subdir2_file1.txt"_s}),
                                    .type = FileType::File}));
                }
            }
        }

#if !IS_WINDOWS
        SUBCASE("symlinked directory") {
            auto const real_dir = String(path::Join(a, Array {dir, "real_dir"_s}));
            auto const real_file = path::Join(a, Array {real_dir, "file.txt"_s});
            auto const link = path::Join(a, Array {dir, "link_to_real_dir"_s});

            TRY(CreateDirectory(real_dir, {.create_intermediate_directories = false}));
            TRY(WriteFile(real_file, "data"_s.ToByteSpan()));
            REQUIRE(::symlink(NullTerminated(real_dir, a), NullTerminated(link, a)) == 0);

            SUBCASE("non-recursive") {
                auto it = REQUIRE_UNWRAP(dir_iterator::Create(a, dir, {.skip_dot_files = false}));
                DEFER { dir_iterator::Destroy(it); };

                Optional<dir_iterator::Entry> link_entry {};
                while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                    if (opt_entry->subpath == "link_to_real_dir"_s) link_entry = opt_entry;

                REQUIRE(link_entry.HasValue());
                CHECK(link_entry->type == FileType::Directory);
            }

            SUBCASE("recursive descends through the symlink") {
                auto it = REQUIRE_UNWRAP(dir_iterator::RecursiveCreate(a, dir, {.skip_dot_files = false}));
                DEFER { dir_iterator::Destroy(it); };

                bool found_file_through_link = false;
                while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                    if (opt_entry->subpath == path::Join(a, Array {"link_to_real_dir"_s, "file.txt"_s}))
                        found_file_through_link = true;

                CHECK(found_file_through_link);
            }
        }

        SUBCASE("symlink loop") {
            auto const subdir = String(path::Join(a, Array {dir, "subdir"_s}));
            auto const link_to_parent = path::Join(a, Array {subdir, "link_to_parent"_s});

            TRY(CreateDirectory(subdir, {.create_intermediate_directories = false}));
            TRY(WriteFile(path::Join(a, Array {subdir, "file.txt"_s}), "data"_s.ToByteSpan()));
            REQUIRE(::symlink(NullTerminated(dir, a), NullTerminated(link_to_parent, a)) == 0);

            auto it = REQUIRE_UNWRAP(dir_iterator::RecursiveCreate(a, dir, {}));
            DEFER { dir_iterator::Destroy(it); };

            BoundedArray<String, 10> subpaths;
            while (auto opt_entry = REQUIRE_UNWRAP(dir_iterator::Next(it, a)))
                REQUIRE(TryAppend(subpaths, opt_entry->subpath));

            CHECK_EQ(subpaths.size, 3u);
            CHECK(Contains(subpaths, "subdir"_s));
            CHECK(Contains(subpaths, (String)path::Join(a, Array {"subdir"_s, "file.txt"_s})));
            CHECK(Contains(subpaths, (String)path::Join(a, Array {"subdir"_s, "link_to_parent"_s})));
        }
#endif
    }

    SUBCASE("GetFileIdentity") {
        auto const dir = tests::TempFolderUnique(tester);
        auto const subdir_a = String(path::Join(a, Array {dir, "a"_s}));
        auto const subdir_b = String(path::Join(a, Array {dir, "b"_s}));
        auto const file = String(path::Join(a, Array {dir, "file.txt"_s}));
        TRY(CreateDirectory(subdir_a, {.create_intermediate_directories = false}));
        TRY(CreateDirectory(subdir_b, {.create_intermediate_directories = false}));
        TRY(WriteFile(file, "data"_s.ToByteSpan()));

        auto const identity_a = REQUIRE_UNWRAP(GetFileIdentity(subdir_a));
        CHECK(identity_a == REQUIRE_UNWRAP(GetFileIdentity(subdir_a)));
        CHECK(identity_a != REQUIRE_UNWRAP(GetFileIdentity(subdir_b)));
        CHECK(identity_a != REQUIRE_UNWRAP(GetFileIdentity(file)));
        CHECK(GetFileIdentity(path::Join(a, Array {dir, "missing"_s})).HasError());
    }

    SUBCASE("Absolute") {
        auto check = [&](String str, bool expecting_success) {
            CAPTURE(str);
            CAPTURE(expecting_success);
            auto o = AbsolutePath(a, str);
            if (!expecting_success) {
                REQUIRE(o.HasError());
                return;
            }
            if (o.HasError()) {
                LOG_WARNING("Failed to AbsolutePath: {}", o.Error());
                return;
            }
            REQUIRE(o.HasValue());
            tester.log.Debug(o.Value());
            REQUIRE(path::IsAbsolute(o.Value()));
        };

        check("foo", true);
        check("something/foo.bar", true);
        check("/something/foo.bar", true);

        auto const nonexistent_relative = path::Join(a, Array {"nonexistent_a"_s, "nonexistent_b"});
        {
            auto const o = AbsolutePath(a, nonexistent_relative);
            REQUIRE(o.HasValue());
            CHECK(EndsWithSpan(o.Value(), nonexistent_relative));
        }

        if constexpr (!IS_WINDOWS) {
            for (auto const input :
                 Array {"/nonexistent_a/nonexistent_b"_s, "/nonexistent_a/nonexistent_b/"}) {
                CAPTURE(input);
                auto const o = AbsolutePath(a, input);
                REQUIRE(o.HasValue());
                CHECK_EQ(o.Value(), "/nonexistent_a/nonexistent_b"_s);
            }

            CHECK(CanonicalizePath(a, "/nonexistent_a/nonexistent_b").HasError());

            {
                auto const o = AbsolutePath(a, "~root/foo");
                REQUIRE(o.HasValue());
                CHECK_EQ(o.Value(), IS_MACOS ? "/var/root/foo"_s : "/root/foo"_s);
            }

            {
                auto const o = AbsolutePath(a, "~nonexistent_user_floe/foo");
                REQUIRE(o.HasValue());
                CHECK(EndsWithSpan(o.Value(), "/~nonexistent_user_floe/foo"_s));
            }
        }

        if constexpr (IS_LINUX) {
            if (auto const home = GetEnvironmentVariable("HOME", a); home && home->size) {
                auto const o = AbsolutePath(a, "~");
                REQUIRE(o.HasValue());
                CHECK_EQ(o.Value(), path::TrimDirectorySeparatorsEnd(*home));

                auto const o2 = AbsolutePath(a, "~/foo");
                REQUIRE(o2.HasValue());
                CHECK_EQ(o2.Value(), path::Join(a, Array {(String)*home, "foo"}));
            }
        }
    }

    SUBCASE("KnownDirectory") {
        Array<u8, Kb(4)> buffer;
        auto error_writer = StdWriter(StdStream::Err, buffer);
        DEFER { error_writer.FlushOrDiscard(); };
        for (auto const i : Range(ToInt(KnownDirectoryType::Count))) {
            auto type = (KnownDirectoryType)i;
            auto known_folder = KnownDirectory(a, type, {.create = false, .error_log = &error_writer});
            String type_name = EnumToString(type);
            tester.log.Debug("Found {} dir: {} ", type_name, known_folder);
            CHECK(path::IsAbsolute(known_folder));
        }
    }

    SUBCASE("TemporaryDirectoryOnSameFilesystemAs") {
        auto const abs_path = KnownDirectory(tester.arena, KnownDirectoryType::GlobalData, {.create = true});
        auto temp_dir = TRY(TemporaryDirectoryOnSameFilesystemAs(abs_path, a));
        tester.log.Debug("Temporary directory on same filesystem: {}", temp_dir);
        CHECK(path::IsAbsolute(temp_dir));
        CHECK(GetFileType(temp_dir).HasValue());
    }

    SUBCASE("DeleteDirectory") {
        auto test_delete_directory = [&a, &tester]() -> ErrorCodeOr<void> {
            auto const dir = tests::TempFolderUnique(tester);

            // create files and folders within the dir
            {
                ArrayList<char> file {};
                Assign(file, a, dir);
                path::JoinAppend(file, a, "test_file1.txt"_s);
                TRY(WriteFile(file, "data"_s.ToByteSpan()));

                Resize(file, a, dir.size);
                path::JoinAppend(file, a, "test_file2.txt"_s);
                TRY(WriteFile(file, "data"_s.ToByteSpan()));

                Resize(file, a, dir.size);
                path::JoinAppend(file, a, "folder"_s);
                TRY(CreateDirectory(file));
            }

            TRY(Delete(dir, {}));
            CHECK(GetFileType(dir).HasError());
            return k_success;
        };

        if (auto o = test_delete_directory(); o.HasError())
            LOG_WARNING("Failed to test DeleteDirectory: {}", o.Error());
    }

    SUBCASE("CreateDirectory") {
        auto const dir = tests::TempFilename(tester);
        TRY(CreateDirectory(dir, {.create_intermediate_directories = false}));
        CHECK(TRY(GetFileType(dir)) == FileType::Directory);
        TRY(Delete(dir, {}));
    }

    SUBCASE("relocate files") {
        auto const dir = tests::TempFolderUnique(tester);
        auto const path1 = (String)path::Join(a, Array {dir, "test-path1"});
        auto const path2 = (String)path::Join(a, Array {dir, "test-path2"});

        SUBCASE("Rename") {
            SUBCASE("basic file rename") {
                TRY(WriteFile(path1, "data"_s.ToByteSpan()));
                TRY(Rename(path1, path2));
                CHECK(TRY(GetFileType(path2)) == FileType::File);
                CHECK(GetFileType(path1).HasError());
            }

            SUBCASE("file rename replaces existing") {
                TRY(WriteFile(path1, "data1"_s.ToByteSpan()));
                TRY(WriteFile(path2, "data2"_s.ToByteSpan()));
                TRY(Rename(path1, path2));
                CHECK(TRY(ReadEntireFile(path2, a)) == "data1"_s);
                CHECK(GetFileType(path1).HasError());
            }

            SUBCASE("move dir") {
                TRY(CreateDirectory(path1, {.create_intermediate_directories = false}));
                TRY(Rename(path1, path2));
                CHECK(TRY(GetFileType(path2)) == FileType::Directory);
                CHECK(GetFileType(path1).HasError());
            }

            SUBCASE("move dir ok if new_name exists but is empty") {
                TRY(CreateDirectory(path1, {.create_intermediate_directories = false}));
                TRY(CreateDirectory(path2, {.create_intermediate_directories = false}));
                TRY(Rename(path1, path2));
                CHECK(TRY(GetFileType(path2)) == FileType::Directory);
                CHECK(GetFileType(path1).HasError());
            }

            SUBCASE("error cases") {
                SUBCASE("rename file to existing directory fails") {
                    TRY(WriteFile(path1, "data"_s.ToByteSpan()));
                    TRY(CreateDirectory(path2, {.create_intermediate_directories = false}));

                    auto const result = Rename(path1, path2);
                    REQUIRE(result.HasError());
                    CHECK(result.Error() == FilesystemError::PathIsAsDirectory);

                    // Verify source unchanged
                    CHECK(TRY(GetFileType(path1)) == FileType::File);
                    // Verify destination unchanged
                    CHECK(TRY(GetFileType(path2)) == FileType::Directory);
                }

                SUBCASE("rename directory to existing file fails") {
                    TRY(CreateDirectory(path1, {.create_intermediate_directories = false}));
                    TRY(WriteFile(path2, "data"_s.ToByteSpan()));

                    auto const result = Rename(path1, path2);
                    REQUIRE(result.HasError());
                    CHECK(result.Error() == FilesystemError::PathIsAFile);

                    // Verify source unchanged
                    CHECK(TRY(GetFileType(path1)) == FileType::Directory);
                    // Verify destination unchanged
                    CHECK(TRY(GetFileType(path2)) == FileType::File);
                }

                SUBCASE("rename directory to non-empty directory fails") {
                    TRY(CreateDirectory(path1, {.create_intermediate_directories = false}));
                    TRY(CreateDirectory(path2, {.create_intermediate_directories = false}));

                    // Make path2 non-empty
                    auto const file_in_dest = (String)path::Join(a, Array {path2, "file.txt"});
                    TRY(WriteFile(file_in_dest, "data"_s.ToByteSpan()));

                    auto const result = Rename(path1, path2);
                    REQUIRE(result.HasError());
                    CHECK(result.Error() == FilesystemError::NotEmpty);

                    // Verify both unchanged
                    CHECK(TRY(GetFileType(path1)) == FileType::Directory);
                    CHECK(TRY(GetFileType(path2)) == FileType::Directory);
                    CHECK(TRY(GetFileType(file_in_dest)) == FileType::File);
                }

                SUBCASE("rename non-existent source fails") {
                    auto const result = Rename(path1, path2);
                    REQUIRE(result.HasError());
                    CHECK(result.Error() == FilesystemError::PathDoesNotExist);
                }

                SUBCASE("rename to non-existent parent directory fails") {
                    TRY(WriteFile(path1, "data"_s.ToByteSpan()));

                    auto const non_existent_parent =
                        (String)path::Join(a, Array {dir, "nonexistent", "file.txt"});
                    auto const result = Rename(path1, non_existent_parent);

                    REQUIRE(result.HasError());
                    CHECK(result.Error() == FilesystemError::PathDoesNotExist);

                    // Source should remain unchanged
                    CHECK(TRY(GetFileType(path1)) == FileType::File);
                }
            }

            SUBCASE("edge cases") {
                SUBCASE("identity rename succeeds") {
                    TRY(WriteFile(path1, "data"_s.ToByteSpan()));

                    // Rename to itself
                    TRY(Rename(path1, path1));

                    // Should still exist with same content
                    CHECK(TRY(GetFileType(path1)) == FileType::File);
                    CHECK(TRY(ReadEntireFile(path1, a)) == "data"_s);
                }

                SUBCASE("directory rename moves contents") {
                    TRY(CreateDirectory(path1, {.create_intermediate_directories = false}));

                    auto const file_in_dir = (String)path::Join(a, Array {path1, "file.txt"});
                    auto const subdir = (String)path::Join(a, Array {path1, "subdir"});
                    TRY(WriteFile(file_in_dir, "test data"_s.ToByteSpan()));
                    TRY(CreateDirectory(subdir, {.create_intermediate_directories = false}));

                    TRY(Rename(path1, path2));

                    // Verify old location gone
                    CHECK(GetFileType(path1).HasError());
                    CHECK(GetFileType(file_in_dir).HasError());
                    CHECK(GetFileType(subdir).HasError());

                    // Verify new location contains everything
                    CHECK(TRY(GetFileType(path2)) == FileType::Directory);
                    auto const new_file = (String)path::Join(a, Array {path2, "file.txt"});
                    auto const new_subdir = (String)path::Join(a, Array {path2, "subdir"});
                    CHECK(TRY(GetFileType(new_file)) == FileType::File);
                    CHECK(TRY(ReadEntireFile(new_file, a)) == "test data"_s);
                    CHECK(TRY(GetFileType(new_subdir)) == FileType::Directory);
                }
            }
        }

        SUBCASE("CopyFile") {
            SUBCASE("basic file copy") {
                TRY(WriteFile(path1, "data"_s.ToByteSpan()));
                TRY(CopyFile(path1, path2, ExistingDestinationHandling::Fail));
            }

            SUBCASE("ExistingDesinationHandling") {
                TRY(WriteFile(path1, "data1"_s.ToByteSpan()));
                TRY(WriteFile(path2, "data2"_s.ToByteSpan()));

                SUBCASE("ExistingDestinationHandling::Fail works") {
                    auto const o = CopyFile(path1, path2, ExistingDestinationHandling::Fail);
                    REQUIRE(o.HasError());
                    CHECK(o.Error() == FilesystemError::PathAlreadyExists);
                }

                SUBCASE("ExistingDestinationHandling::Overwrite works") {
                    TRY(CopyFile(path1, path2, ExistingDestinationHandling::Overwrite));
                    CHECK(TRY(ReadEntireFile(path2, a)) == "data1"_s);
                }

                SUBCASE("ExistingDestinationHandling::Skip works") {
                    TRY(CopyFile(path1, path2, ExistingDestinationHandling::Skip));
                    CHECK(TRY(ReadEntireFile(path2, a)) == "data2"_s);
                }

                SUBCASE("Overwrite a hidden file") {
                    TRY(WindowsSetFileAttributes(path2, WindowsFileAttributes {.hidden = true}));
                    TRY(CopyFile(path1, path2, ExistingDestinationHandling::Overwrite));
                    CHECK(TRY(ReadEntireFile(path2, a)) == "data1"_s);
                }
            }
        }
    }

    SUBCASE("Trash") {
        SUBCASE("file") {
            auto const filename = tests::TempFilename(tester);
            TRY(WriteFile(filename, "data"_s));
            auto const o = TrashFileOrDirectory(filename, tester.scratch_arena);
            if (o.HasError() && o.Error() == FilesystemError::NotSupported) {
                tester.log.Info("Trash not supported on this platform, skipping test");
                return k_success;
            }
            auto const trashed_file = o.Value();
            tester.log.Debug("File in trash: {}", trashed_file);
            CHECK(GetFileType(filename).HasError());
        }

        SUBCASE("folder") {
            auto const folder = tests::TempFilename(tester);
            TRY(CreateDirectory(folder, {.create_intermediate_directories = false}));
            auto const subfile = path::Join(tester.scratch_arena, Array {folder, "subfile.txt"});
            TRY(WriteFile(subfile, "data"_s));
            auto const o = TrashFileOrDirectory(folder, tester.scratch_arena);
            if (o.HasError() && o.Error() == FilesystemError::NotSupported) {
                tester.log.Info("Trash not supported on this platform, skipping test");
                return k_success;
            }
            auto const trashed_folder = o.Value();
            tester.log.Debug("Folder in trash: {}", trashed_folder);
        }

        // /dev/shm is tmpfs, so typically a different filesystem from the home trash.
        if constexpr (IS_LINUX) {
            SUBCASE("from a different filesystem") {
                auto const shm_type = GetFileType("/dev/shm"_s);
                if (shm_type.HasError() || shm_type.Value() != FileType::Directory) {
                    tester.log.Info("/dev/shm not available, skipping test");
                    return k_success;
                }

                auto const unique_name = path::Filename(tests::TempFilename(tester));

                // We expect the trash at the top of /dev/shm rather than a copy into the home trash. The
                // .trashinfo Path must be relative to /dev/shm.
                auto const check_top_directory_trash = [&](String trashed_path) {
                    auto const trash_dir = *path::Directory(*path::Directory(trashed_path));
                    CHECK(path::IsWithinDirectory(trash_dir, "/dev/shm"_s));
                    auto const info_path = Format(tester.scratch_arena,
                                                  "{}/info/{}.trashinfo",
                                                  trash_dir,
                                                  path::Filename(trashed_path));
                    DEFER { auto _ = Delete(info_path, {}); };
                    auto const info = ReadEntireFile(info_path, tester.scratch_arena);
                    CHECK(info.HasValue());
                    if (info.HasValue())
                        CHECK(ContainsSpan(info.Value(),
                                           Format(tester.scratch_arena, "\nPath={}\n", unique_name)));
                };

                SUBCASE("file") {
                    auto const filename =
                        (String)path::Join(tester.scratch_arena, Array {"/dev/shm"_s, unique_name});
                    TRY(WriteFile(filename, "data"_s));
                    auto const o = TrashFileOrDirectory(filename, tester.scratch_arena);
                    if (o.HasError() && o.Error() == FilesystemError::NotSupported) {
                        tester.log.Info("Trash not supported, skipping test");
                        return k_success;
                    }
                    auto const trashed_file = o.Value();
                    DEFER { auto _ = Delete(trashed_file, {}); };
                    CHECK(GetFileType(filename).HasError());
                    CHECK_EQ(TRY(ReadEntireFile(trashed_file, tester.scratch_arena)), "data"_s);
                    check_top_directory_trash(trashed_file);
                }

                SUBCASE("folder") {
                    auto const folder =
                        (String)path::Join(tester.scratch_arena, Array {"/dev/shm"_s, unique_name});
                    TRY(CreateDirectory(folder, {.create_intermediate_directories = false}));
                    auto const subfile = path::Join(tester.scratch_arena, Array {folder, "subfile.txt"});
                    TRY(WriteFile(subfile, "data"_s));
                    auto const o = TrashFileOrDirectory(folder, tester.scratch_arena);
                    if (o.HasError() && o.Error() == FilesystemError::NotSupported) {
                        tester.log.Info("Trash not supported, skipping test");
                        return k_success;
                    }
                    auto const trashed_folder = o.Value();
                    DEFER {
                        auto _ = Delete(trashed_folder, {.type = DeleteOptions::Type::DirectoryRecursively});
                    };
                    CHECK(GetFileType(folder).HasError());
                    check_top_directory_trash(trashed_folder);
                    auto const trashed_subfile =
                        path::Join(tester.scratch_arena, Array {trashed_folder, "subfile.txt"});
                    CHECK_EQ(TRY(ReadEntireFile(trashed_subfile, tester.scratch_arena)), "data"_s);
                }
            }
        }
    }

    return k_success;
}

#if IS_LINUX
TEST_CASE(TestMappedFilePath) {
    auto const folder = tests::TempFilename(tester);
    TRY(CreateDirectory(folder));
    // Resolved because the temporary folder could be a symlink.
    auto const path =
        path::Join(tester.scratch_arena,
                   Array {(String)TRY(CanonicalizePath(tester.scratch_arena, folder)), "has a space.txt"_s});
    TRY(WriteFile(path, "data"_s));

    auto const fd = open(NullTerminated(path, tester.scratch_arena), O_RDONLY | O_CLOEXEC);
    REQUIRE(fd != -1);
    auto const mapping = mmap(nullptr, 4, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    REQUIRE(mapping != MAP_FAILED);
    DEFER { munmap(mapping, 4); };

    CHECK_EQ(TRY(MappedFilePath(mapping, tester.scratch_arena)), path);

    TRY(Delete(path, {.type = DeleteOptions::Type::File}));
    CHECK_EQ(TRY(MappedFilePath(mapping, tester.scratch_arena)), path);

    int on_stack = 0;
    CHECK(MappedFilePath(&on_stack, tester.scratch_arena).HasError());
    CHECK(MappedFilePath(nullptr, tester.scratch_arena).HasError());

    static constexpr int k_in_this_binary = 1;
    CHECK_EQ(path::Filename(TRY(MappedFilePath(&k_in_this_binary, tester.scratch_arena))),
             path::Filename(TRY(CurrentBinaryPath(tester.scratch_arena))));

    return k_success;
}
#endif

TEST_CASE(TestPathStackBuffers) {
    auto& scratch_arena = tester.scratch_arena;

#if IS_WINDOWS
    Win32PathBuffer buffer;

    SUBCASE("no prefix") {
        auto const result = TRY(MakePathForWin32("C:/foo/bar"_s, buffer, false));
        CHECK(result.path == L"C:\\foo\\bar"_s);
        CHECK_EQ(result.prefix_size, 0uz);
        CHECK(result.path.data[result.path.size] == L'\0');
    }

    SUBCASE("long path prefix") {
        auto const result = TRY(MakePathForWin32("C:\\foo/bar"_s, buffer, true));
        CHECK(result.path == L"\\\\?\\C:\\foo\\bar"_s);
        CHECK_EQ(result.prefix_size, 4uz);
    }

    SUBCASE("network share") {
        auto const result = TRY(MakePathForWin32("//server/share/foo"_s, buffer, true));
        CHECK(result.path == L"\\\\?\\UNC\\server\\share\\foo"_s);
        CHECK_EQ(result.prefix_size, 8uz);

        auto const no_prefix = TRY(MakePathForWin32("\\\\server\\share\\foo"_s, buffer, false));
        CHECK(no_prefix.path == L"\\\\server\\share\\foo"_s);
    }

    SUBCASE("parts") {
        auto const result = TRY(MakePathForWin32(Array {"C:\\foo"_s, "/bar/"_s, ""_s, "*"_s}, buffer, true));
        CHECK(result.path == L"\\\\?\\C:\\foo\\bar\\*"_s);
    }

    SUBCASE("non-ascii") {
        auto const result = TRY(MakePathForWin32("C:\\caf\xc3\xa9"_s, buffer, false));
        CHECK(result.path == L"C:\\caf\u00e9"_s);
    }

    SUBCASE("empty") {
        auto const result = TRY(MakePathForWin32(Span<String const> {}, buffer, true));
        CHECK_EQ(result.path.size, 0uz);
    }

    SUBCASE("too long") {
        auto const long_path = scratch_arena.Alloc<char>(32767);
        FillMemory(long_path.ToByteSpan(), 'a');
        CopyMemory(long_path.data, "C:\\", 3);
        CHECK(MakePathForWin32(long_path, buffer, true).HasError());
        CHECK(OpenFile(long_path, FileMode::Read()).HasError());

        auto const fits = TRY(MakePathForWin32(long_path.SubSpan(0, 32767 - 4), buffer, true));
        CHECK_EQ(fits.path.size, 32767uz);
    }
#else
    NullTerminatedPathBuffer buffer;

    SUBCASE("fits") {
        auto const result = TRY(NullTerminatedPath("/foo/bar"_s, buffer));
        CHECK_EQ(FromNullTerminated(result), "/foo/bar"_s);
    }

    SUBCASE("too long") {
        auto const long_path = scratch_arena.Alloc<char>(buffer.size);
        FillMemory(long_path.ToByteSpan(), 'a');
        long_path[0] = '/';
        CHECK(NullTerminatedPath(long_path, buffer).HasError());
        CHECK(OpenFile(long_path, FileMode::Read()).HasError());
        CHECK(GetFileType(long_path).HasError());

        auto const fits = TRY(NullTerminatedPath(long_path.SubSpan(0, buffer.size - 1), buffer));
        CHECK_EQ(NullTerminatedSize(fits), buffer.size - 1);
    }
#endif

    return k_success;
}

TEST_REGISTRATION(RegisterFilesystemTests) {
    REGISTER_TEST(TestDirectoryWatcher);
    REGISTER_TEST(TestDirectoryWatcherErrors);
    REGISTER_TEST(TestFileApi);
    REGISTER_TEST(TestFilesystemApi);
#if IS_LINUX
    REGISTER_TEST(TestMappedFilePath);
#endif
    REGISTER_TEST(TestPathStackBuffers);
}
