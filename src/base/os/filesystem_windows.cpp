// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>
//
#include <aclapi.h>
#include <dbghelp.h>
#include <fileapi.h>
#include <lmcons.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <winnt.h>

//
#include "base/os/undef_windows_macros.h"
//

#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"
#include "base/os/misc_windows.hpp"

#include "filesystem.hpp"

static constexpr Optional<FilesystemError> TranslateWin32Code(DWORD win32_code) {
    switch (win32_code) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND: return FilesystemError::PathDoesNotExist;
        case ERROR_TOO_MANY_OPEN_FILES: return FilesystemError::TooManyFilesOpen;
        case ERROR_ACCESS_DENIED: return FilesystemError::AccessDenied;
        case ERROR_SHARING_VIOLATION: return FilesystemError::UsedByAnotherProcess;
        case ERROR_ALREADY_EXISTS: return FilesystemError::PathAlreadyExists;
        case ERROR_FILE_EXISTS: return FilesystemError::PathAlreadyExists;
        case ERROR_NOT_SAME_DEVICE: return FilesystemError::DifferentFilesystems;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL: return FilesystemError::DiskFull;
        case ERROR_PATH_BUSY: return FilesystemError::FilesystemBusy;
        case ERROR_DIR_NOT_EMPTY: return FilesystemError::NotEmpty;
    }
    return {};
}

static ErrorCode FilesystemWin32ErrorCode(DWORD win32_code,
                                          char const* extra_debug_info = nullptr,
                                          SourceLocation loc = SourceLocation::Current()) {
    if (auto code = TranslateWin32Code(win32_code)) return ErrorCode(code.Value(), extra_debug_info, loc);
    return Win32ErrorCode(win32_code, extra_debug_info, loc);
}

ErrorCodeOr<path::Win32Path>
MakePathForWin32(Span<String const> parts, Win32PathBuffer& buffer, bool long_path_prefix) {
    constexpr WString k_network_long_path_prefix = L"\\\\?\\UNC\\";
    static_assert(buffer.size == 32767 + 1 + k_network_long_path_prefix.size);

    if (!parts.size) {
        buffer[0] = L'\0';
        return path::Win32Path {.path = {buffer.data, 0}, .prefix_size = 0};
    }

    // The path is written after a gap so that whichever prefix turns out to be needed can be put in front.
    auto start = k_network_long_path_prefix.size;
    auto end = start;
    usize root_size = 0;

    for (auto const [part_index, whole_part] : Enumerate(parts)) {
        auto part = whole_part;
        if (part_index != 0) {
            while (part.size && (Last(part) == '\\' || Last(part) == '/'))
                part.RemoveSuffix(1);
            while (part.size && (part[0] == '\\' || part[0] == '/'))
                part.RemovePrefix(1);
            if (!part.size) continue;
        }

        // Room for a separator and the null terminator. UTF-8 never widens to more units than it has bytes.
        if (end + part.size + 2 > buffer.size) return FilesystemWin32ErrorCode(ERROR_FILENAME_EXCED_RANGE);

        if (part_index != 0) buffer[end++] = L'\\';
        end += WidenToBuffer(buffer.data + end, part).Value();
        if (part_index == 0) root_size = end - start;
    }

    usize prefix_size = 0;
    if (long_path_prefix) {
        auto prefix = path::k_win32_long_path_prefix;
        if (path::IsNetworkShare(WString {buffer.data + start, root_size})) {
            prefix = k_network_long_path_prefix;
            start += 2; // The prefix replaces the share's 2 leading slashes.
        }
        start -= prefix.size;
        CopyMemory(buffer.data + start, prefix.data, prefix.size * sizeof(wchar_t));
        prefix_size = prefix.size;
    }

    auto const result = MutableWString {buffer.data + start, end - start};
    for (auto& c : result)
        if (c == L'/') c = L'\\';
    buffer[end] = L'\0';

    return path::Win32Path {.path = result, .prefix_size = prefix_size};
}

ErrorCodeOr<path::Win32Path> MakePathForWin32(String path, Win32PathBuffer& buffer, bool long_path_prefix) {
    return MakePathForWin32(ArrayT<String>({path}), buffer, long_path_prefix);
}

ErrorCodeOr<bool> File::Lock(FileLockOptions options) {
    DWORD flags = 0;
    switch (options.type) {
        case FileLockOptions::Type::Exclusive: flags = LOCKFILE_EXCLUSIVE_LOCK; break;
        case FileLockOptions::Type::Shared: flags = 0; break;
    }
    if (options.non_blocking) flags |= LOCKFILE_FAIL_IMMEDIATELY;

    OVERLAPPED overlapped {};
    if (!LockFileEx(handle, flags, 0, MAXDWORD, MAXDWORD, &overlapped)) {
        auto const error = GetLastError();
        if (options.non_blocking && (error == ERROR_LOCK_VIOLATION || error == ERROR_SHARING_VIOLATION))
            return false;
        return FilesystemWin32ErrorCode(error, "LockFileEx");
    }
    return true;
}

ErrorCodeOr<void> File::Unlock() {
    OVERLAPPED overlapped {};
    if (!UnlockFileEx(handle, 0, MAXDWORD, MAXDWORD, &overlapped))
        return FilesystemWin32ErrorCode(GetLastError(), "UnlockFileEx");
    return k_success;
}

ErrorCodeOr<void> File::Truncate(u64 new_size) {
    if (!SetFilePointerEx(handle, {.QuadPart = (LONGLONG)new_size}, nullptr, FILE_BEGIN))
        return FilesystemWin32ErrorCode(GetLastError(), "SetFilePointerEx");
    if (!SetEndOfFile(handle)) return FilesystemWin32ErrorCode(GetLastError(), "SetEndOfFile");
    return k_success;
}

ErrorCodeOr<s128> File::LastModifiedTimeNsSinceEpoch() {
    FILETIME file_time;
    if (!GetFileTime(handle, nullptr, nullptr, &file_time))
        return FilesystemWin32ErrorCode(GetLastError(), "GetFileTime");

    ULARGE_INTEGER file_time_int;
    file_time_int.LowPart = file_time.dwLowDateTime;
    file_time_int.HighPart = file_time.dwHighDateTime;

    // The windows epoch starts 1601-01-01T00:00:00Z. It's 11644473600 seconds before the Unix/Linux epoch
    // (1970-01-01T00:00:00Z). Windows ticks are in 100 nanoseconds.
    return ((s128)file_time_int.QuadPart * (s128)100) - ((s128)11644473600ull * (s128)1'000'000'000ull);
}

ErrorCodeOr<void> File::SetLastModifiedTimeNsSinceEpoch(s128 time) {
    ULARGE_INTEGER file_time_int;

    // The windows epoch starts 1601-01-01T00:00:00Z. It's 11644473600 seconds before the Unix/Linux epoch
    // (1970-01-01T00:00:00Z). Windows ticks are in 100 nanoseconds.
    file_time_int.QuadPart =
        (ULONGLONG)((time + ((s128)11644473600ull * (s128)1'000'000'000ull)) / (s128)100);

    FILETIME file_time;
    file_time.dwLowDateTime = file_time_int.LowPart;
    file_time.dwHighDateTime = file_time_int.HighPart;

    if (!SetFileTime(handle, nullptr, nullptr, &file_time))
        return FilesystemWin32ErrorCode(GetLastError(), "SetFileTime");
    return k_success;
}

void File::CloseFile() {
    if (handle) CloseHandle(handle);
}

ErrorCodeOr<void> File::Flush() {
    if (!FlushFileBuffers(handle)) return FilesystemWin32ErrorCode(GetLastError(), "Flush");
    return k_success;
}

ErrorCodeOr<u64> File::CurrentPosition() {
    LARGE_INTEGER pos;
    if (!SetFilePointerEx(handle, {.QuadPart = 0}, &pos, FILE_CURRENT))
        return FilesystemWin32ErrorCode(GetLastError(), "SetFilePointerEx");
    return (u64)pos.QuadPart;
}

ErrorCodeOr<void> File::Seek(int64_t offset, SeekOrigin origin) {
    auto const move_method = ({
        DWORD m;
        switch (origin) {
            case SeekOrigin::Start: m = FILE_BEGIN; break;
            case SeekOrigin::End: m = FILE_END; break;
            case SeekOrigin::Current: m = FILE_CURRENT; break;
        }
        m;
    });
    if (!SetFilePointerEx(handle, {.QuadPart = offset}, nullptr, move_method))
        return FilesystemWin32ErrorCode(GetLastError(), "SetFilePointerEx");
    return k_success;
}

ErrorCodeOr<usize> File::Write(Span<u8 const> data) {
    DWORD num_written;
    if (!WriteFile(handle, data.data, CheckedCast<DWORD>(data.size), &num_written, nullptr))
        return FilesystemWin32ErrorCode(GetLastError(), "WriteFile");
    return CheckedCast<usize>(num_written);
}

ErrorCodeOr<usize> File::Read(void* data, usize num_bytes) {
    DWORD num_read;
    if (!ReadFile(handle, data, CheckedCast<DWORD>(num_bytes), &num_read, nullptr))
        return FilesystemWin32ErrorCode(GetLastError(), "ReadFile");
    return CheckedCast<usize>(num_read);
}

ErrorCodeOr<u64> File::FileSize() {
    LARGE_INTEGER size;
    if (!GetFileSizeEx(handle, &size)) return FilesystemWin32ErrorCode(GetLastError(), "GetFileSize");
    return CheckedCast<u64>(size.QuadPart);
}

ErrorCodeOr<File> OpenFile(String filename, FileMode mode) {
    ASSERT(IsValidUtf8(filename));
    Win32PathBuffer path_buffer;
    auto const w_path = TRY(MakePathForWin32(filename, path_buffer, path::IsAbsolute(filename))).path;

    auto const access = ({
        DWORD a {};
        auto const cap = ToInt(mode.capability);
        if ((cap & ToInt(FileMode::Capability::ReadWrite)) == ToInt(FileMode::Capability::ReadWrite))
            a = GENERIC_READ | GENERIC_WRITE;
        else if (cap & ToInt(FileMode::Capability::Write))
            a = GENERIC_WRITE;
        else if (cap & ToInt(FileMode::Capability::Read))
            a = GENERIC_READ;

        if (cap & ToInt(FileMode::Capability::Append)) {
            // Writes only go to the end of the file if we don't have FILE_WRITE_DATA. GENERIC_WRITE includes
            // it, so we have to request the specific rights instead.
            a &= ~(DWORD)GENERIC_WRITE;
            a |= (DWORD)FILE_GENERIC_WRITE & ~(DWORD)FILE_WRITE_DATA;
        }
        a;
    });

    auto const share = ({
        DWORD s {};
        auto const share_flags = ToInt(mode.win32_share);
        if (share_flags & ToInt(FileMode::Share::Read)) s |= FILE_SHARE_READ;
        if (share_flags & ToInt(FileMode::Share::Write)) s |= FILE_SHARE_WRITE;
        if (share_flags & ToInt(FileMode::Share::DeleteRename)) s |= FILE_SHARE_DELETE;
        s;
    });

    auto const creation = ({
        DWORD c {};
        switch (mode.creation) {
            case FileMode::Creation::OpenExisting: c = OPEN_EXISTING; break;
            case FileMode::Creation::OpenAlways: c = OPEN_ALWAYS; break;
            case FileMode::Creation::CreateNew: c = CREATE_NEW; break;
            case FileMode::Creation::CreateAlways: c = CREATE_ALWAYS; break;
            case FileMode::Creation::TruncateExisting: c = TRUNCATE_EXISTING; break;
        }
        c;
    });

    PSID everyone_sid = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DEFER {
        if (everyone_sid) FreeSid(everyone_sid);
        if (acl) LocalFree(acl);
        if (sd) LocalFree(sd);
    };
    SECURITY_ATTRIBUTES sa {};

    if (mode.everyone_read_write) {
        SID_IDENTIFIER_AUTHORITY sid_auth_world = SECURITY_WORLD_SID_AUTHORITY;
        if (AllocateAndInitializeSid(&sid_auth_world,
                                     1,
                                     SECURITY_WORLD_RID,
                                     0,
                                     0,
                                     0,
                                     0,
                                     0,
                                     0,
                                     0,
                                     &everyone_sid) == 0)
            return Win32ErrorCode(GetLastError(), "AllocateAndInitializeSid");

        EXPLICIT_ACCESSW ea {
            .grfAccessPermissions = SPECIFIC_RIGHTS_ALL | STANDARD_RIGHTS_ALL,
            .grfAccessMode = SET_ACCESS,
            .grfInheritance = NO_INHERITANCE,
            .Trustee {
                .TrusteeForm = TRUSTEE_IS_SID,
                .TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP,
                .ptstrName = (LPWSTR)everyone_sid,
            },
        };

        if (auto const r = SetEntriesInAclW(1, &ea, nullptr, &acl); r != ERROR_SUCCESS)
            return Win32ErrorCode(r, "SetEntriesInAcl");

        sd = (PSECURITY_DESCRIPTOR)LocalAlloc(LPTR, SECURITY_DESCRIPTOR_MIN_LENGTH);
        if (!sd) return Win32ErrorCode(GetLastError(), "LocalAlloc");
        if (InitializeSecurityDescriptor(sd, SECURITY_DESCRIPTOR_REVISION) == 0)
            return Win32ErrorCode(GetLastError());
        if (SetSecurityDescriptorDacl(sd, TRUE, acl, FALSE) == 0) return Win32ErrorCode(GetLastError());

        sa = {
            .nLength = sizeof(SECURITY_ATTRIBUTES),
            .lpSecurityDescriptor = sd,
            .bInheritHandle = FALSE,
        };
    }

    auto handle = CreateFileW(w_path.data,
                              access,
                              share,
                              sa.nLength ? &sa : nullptr,
                              creation,
                              FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (handle == INVALID_HANDLE_VALUE) return FilesystemWin32ErrorCode(GetLastError(), "CreateFileW");

    return File {handle};
}

EXTERN_C IMAGE_DOS_HEADER __ImageBase; // NOLINT(readability-identifier-naming, bugprone-reserved-identifier)

// Not implemented on Windows.
ErrorCodeOr<bool> IsOwnedByCurrentUserAndNotLink(String) { return true; }
ErrorCodeOr<void> MakePrivateToCurrentUser(String) { return k_success; }
ErrorCodeOr<void> SetModifiedTimeToNow(String) { return ErrorCode {FilesystemError::NotSupported}; }

ErrorCodeOr<void> WindowsSetFileAttributes(String path, Optional<WindowsFileAttributes> attributes) {
    ASSERT(path::IsAbsolute(path));

    DWORD attribute_flags = FILE_ATTRIBUTE_NORMAL;
    if (attributes) {
        attribute_flags = 0;
        if (attributes->hidden) attribute_flags |= FILE_ATTRIBUTE_HIDDEN;
    }

    Win32PathBuffer path_buffer;
    if (!SetFileAttributesW(TRY(MakePathForWin32(path, path_buffer, true)).path.data, attribute_flags))
        return FilesystemWin32ErrorCode(GetLastError(), "SetFileAttributesW");
    return k_success;
}

static bool CreateDirectoryWithAttributes(WCHAR* path, DWORD attributes) {
    if (!CreateDirectoryW(path, nullptr)) return false;
    SetFileAttributesW(path, attributes);
    return true;
}

static DWORD AttributesForDir(WCHAR const* path, usize path_size, CreateDirectoryOptions options) {
    ASSERT(path_size);
    ASSERT(path);
    ASSERT_EQ(path[path_size], L'\0');

    DWORD attributes = 0;
    if (options.win32_hide_dirs_starting_with_dot) {
        usize last_slash = 0;
        for (usize i = path_size - 1; i != usize(-1); --i)
            if (path[i] == L'\\') {
                last_slash = i;
                break;
            }
        if (last_slash + 1 < path_size && path[last_slash + 1] == L'.') attributes |= FILE_ATTRIBUTE_HIDDEN;
    }

    return attributes ? attributes : FILE_ATTRIBUTE_NORMAL;
}

ErrorCodeOr<void> CreateDirectory(String path, CreateDirectoryOptions options) {
    ASSERT(IsValidUtf8(path));
    ASSERT(path::IsAbsolute(path));

    Win32PathBuffer path_buffer;
    auto const wide_path = TRY(MakePathForWin32(path, path_buffer, true));

    if (CreateDirectoryW(wide_path.path.data, nullptr) != 0)
        return k_success;
    else {
        auto const err = GetLastError();
        if (err == ERROR_ALREADY_EXISTS && !options.fail_if_exists) return k_success;

        // if intermeiates do not exist, create them
        if (err == ERROR_PATH_NOT_FOUND && options.create_intermediate_directories) {
            // skip the drive (C:\) or network drive (\\server\)
            auto const skipped_root = PathSkipRootW(wide_path.path.data + wide_path.prefix_size);
            usize offset = 0;
            if (skipped_root)
                offset = (usize)(skipped_root - wide_path.path.data);
            else
                return ErrorCode(FilesystemError::PathDoesNotExist);
            while (offset < wide_path.path.size && wide_path.path[offset] == L'\\')
                ++offset;

            while (offset < wide_path.path.size) {
                auto slash_pos = Find(wide_path.path, L'\\', offset);
                usize path_size = 0;
                if (slash_pos) {
                    path_size = *slash_pos;
                    offset = *slash_pos + 1;
                    wide_path.path[*slash_pos] = L'\0';
                } else {
                    path_size = wide_path.path.size;
                    offset = wide_path.path.size;
                }

                if (!CreateDirectoryWithAttributes(
                        wide_path.path.data,
                        AttributesForDir(wide_path.path.data, path_size, options))) {
                    auto const err_inner = GetLastError();
                    if (err_inner != ERROR_ALREADY_EXISTS)
                        return FilesystemWin32ErrorCode(err_inner, "CreateDirectoryW");
                }

                if (slash_pos) wide_path.path[*slash_pos] = L'\\';
            }

            return k_success;
        }

        return FilesystemWin32ErrorCode(err, "CreateDirectoryW");
    }
}

ErrorCodeOr<MutableString> CurrentBinaryPath(Allocator& a) {
    Win32PathBuffer buffer;
    auto const path_len =
        GetModuleFileNameW(CheckedPointerCast<HINSTANCE>(&__ImageBase), buffer.data, (DWORD)buffer.size);
    if (path_len == 0) return FilesystemWin32ErrorCode(GetLastError(), "GetModuleFileNameW");
    if (path_len == buffer.size) Panic("GetModuleFileNameW path exceeds the long path limit");
    auto const result = Narrow(a, WString {buffer.data, (usize)path_len}).Value();
    ASSERT(IsValidUtf8(result));
    return result;
}

static ErrorCodeOr<WString> VolumeName(const WCHAR* path, Arena& arena) {
    auto buffer = arena.Alloc<WCHAR>(100);
    if (!GetVolumePathNameW(path, buffer.data, (DWORD)buffer.size))
        return FilesystemWin32ErrorCode(GetLastError(), "GetVolumePathNameW");
    return WString {buffer.data, wcslen(buffer.data)};
}

ErrorCodeOr<MutableString> TemporaryDirectoryOnSameFilesystemAs(String path, Allocator& a) {
    ASSERT(path::IsAbsolute(path));
    ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};

    // standard temporary directory
    Array<WCHAR, MAX_PATH + 1> standard_temp_dir_buffer;
    auto size = GetTempPathW((DWORD)standard_temp_dir_buffer.size, standard_temp_dir_buffer.data);
    WString standard_temp_dir {};
    if (size && size < standard_temp_dir_buffer.size) {
        standard_temp_dir_buffer[size] = L'\0';
        standard_temp_dir = {standard_temp_dir_buffer.data, (usize)size};
    } else {
        standard_temp_dir = L"C:\\Windows\\Temp\\"_s;
    }
    auto const standard_temp_dir_volume = TRY(VolumeName(standard_temp_dir.data, temp_path_arena));

    //
    auto wide_path = WidenAllocNullTerm(temp_path_arena, path).Value();
    for (auto& c : wide_path)
        if (c == L'/') c = L'\\';
    auto const volume_name = TRY(VolumeName(wide_path.data, temp_path_arena));

    WString base_path {};
    if (volume_name == standard_temp_dir_volume)
        base_path = standard_temp_dir;
    else
        base_path = volume_name;

    WString wide_result {};
    {
        auto random_seed = RandomSeed();
        auto const filename =
            Widen(temp_path_arena, UniqueFilename(k_temporary_directory_prefix, "", random_seed)).Value();

        auto wide_result_buffer = temp_path_arena.Alloc<WCHAR>(base_path.size + filename.size + 1);
        usize pos = 0;
        ASSERT_EQ(base_path[base_path.size - 1], L'\\');
        WriteAdvance(pos, wide_result_buffer, base_path);
        WriteAdvance(pos, wide_result_buffer, filename);
        WriteAdvance(pos, wide_result_buffer, L'\0');
        pos -= 1;
        if (!CreateDirectoryW(wide_result_buffer.data, nullptr))
            return FilesystemWin32ErrorCode(GetLastError(), "CreateDirectoryW");
        wide_result = {wide_result_buffer.data, pos};
    }

    auto const result = Narrow(a, wide_result).Value();
    ASSERT(path::IsAbsolute(result));
    ASSERT(IsValidUtf8(result));
    return result;
}

MutableString KnownDirectory(Allocator& a, KnownDirectoryType type, KnownDirectoryOptions options) {
    if (type == KnownDirectoryType::Temporary) {
        WCHAR buffer[MAX_PATH + 1];
        auto size = GetTempPathW((DWORD)ArraySize(buffer), buffer);
        WString wide_path {};
        if (size && size < ArraySize(buffer)) {
            if (auto const last = buffer[size - 1]; last == L'\\' || last == L'/') --size;
            buffer[size] = L'\0';
            wide_path = {buffer, (usize)size};
        } else {
            if (options.error_log) {
                if (size) {
                    auto _ = FormatToWriter(*options.error_log, "Temp path is too long");
                } else {
                    auto _ = FormatToWriter(*options.error_log,
                                            "Failed to get temp path: {}",
                                            FilesystemWin32ErrorCode(GetLastError(), "GetTempPathW"));
                }
            }
            wide_path = L"C:\\Windows\\Temp"_s;
        }

        if (options.create) {
            if (!CreateDirectoryW(wide_path.data, nullptr)) {
                auto const err = GetLastError();
                if (err != ERROR_ALREADY_EXISTS) {
                    if (options.error_log) {
                        auto _ = FormatToWriter(*options.error_log,
                                                "Failed to create temp directory: {}",
                                                FilesystemWin32ErrorCode(err, "CreateDirectoryW"));
                    }
                }
            }
        }

        auto result = Narrow(a, wide_path).Value();
        ASSERT(!path::IsDirectorySeparator(Last(result)));
        ASSERT(path::IsAbsolute(result));
        ASSERT(IsValidUtf8(result));
        return result;
    }

    struct KnownDirectoryConfig {
        GUID folder_id;
        Span<WString const> subfolders {};
        String fallback_absolute {};
        String fallback_user {};
    };

    KnownDirectoryConfig config {};
    switch (type) {
        case KnownDirectoryType::Temporary: {
            PanicIfReached();
        }
        case KnownDirectoryType::Logs:
            config.folder_id = FOLDERID_LocalAppData;
            config.fallback_user = "AppData\\Local";
            break;
        case KnownDirectoryType::Documents:
            config.folder_id = FOLDERID_Documents;
            config.fallback_user = "Documents";
            break;
        case KnownDirectoryType::Downloads:
            config.folder_id = FOLDERID_Downloads;
            config.fallback_user = "Downloads";
            break;
        case KnownDirectoryType::GlobalData:
            config.folder_id = FOLDERID_Public;
            config.fallback_absolute = "C:\\Users\\Public";
            break;
        case KnownDirectoryType::UserData:
            config.folder_id = FOLDERID_RoamingAppData;
            config.fallback_user = "AppData\\Roaming";
            break;

        case KnownDirectoryType::GlobalClapPlugins: {
            config.folder_id = FOLDERID_ProgramFilesCommon;
            static constexpr auto k_dirs = Array {L"CLAP"_s};
            config.subfolders = k_dirs;
            config.fallback_absolute = "C:\\Program Files\\Common Files\\CLAP";
            break;
        }
        case KnownDirectoryType::UserClapPlugins: {
            config.folder_id = FOLDERID_LocalAppData;
            static constexpr auto k_dirs = Array {L"CLAP"_s};
            config.subfolders = k_dirs;
            config.fallback_user = "AppData\\Local\\CLAP";
            break;
        }
        case KnownDirectoryType::GlobalVst3Plugins: {
            config.folder_id = FOLDERID_ProgramFilesCommon;
            static constexpr auto k_dirs = Array {L"VST3"_s};
            config.subfolders = k_dirs;
            config.fallback_absolute = "C:\\Program Files\\Common Files\\VST3";
            break;
        }
        case KnownDirectoryType::UserVst3Plugins: {
            config.folder_id = FOLDERID_UserProgramFilesCommon;
            config.fallback_user = "AppData\\Local\\Programs\\Common";
            static constexpr auto k_dirs = Array {L"VST3"_s};
            config.subfolders = k_dirs;
            break;
        }

        case KnownDirectoryType::MirageGlobalPreferences:
            config.folder_id = FOLDERID_ProgramData;
            config.fallback_absolute = "C:\\ProgramData";
            break;
        case KnownDirectoryType::MiragePreferences:
            config.folder_id = FOLDERID_LocalAppData;
            config.fallback_user = "AppData\\Local";
            break;
        case KnownDirectoryType::MiragePreferencesAlternate:
            config.folder_id = FOLDERID_RoamingAppData;
            config.fallback_user = "AppData\\Roaming";
            break;
        case KnownDirectoryType::MirageGlobalData:
            config.folder_id = FOLDERID_Public;
            config.fallback_absolute = "C:\\Users\\Public";
            break;

        case KnownDirectoryType::Count: PanicIfReached(); break;
    }

    PWSTR wide_file_path_null_term = nullptr;
    auto hr = SHGetKnownFolderPath(config.folder_id,
                                   options.create ? KF_FLAG_CREATE : KF_FLAG_DEFAULT,
                                   nullptr,
                                   &wide_file_path_null_term);
    // The API says it should be freed regardless of if SHGetKnownFolderPath succeeded
    DEFER { CoTaskMemFree(wide_file_path_null_term); };

    if (hr != S_OK) {
        if (options.error_log) {
            auto _ = FormatToWriter(
                *options.error_log,
                "Failed to get known directory {{{08X}-{04X}-{04X}-{02X}{02X}-{02X}{02X}{02X}{02X}{02X}{02X}}}: {}",
                config.folder_id.Data1,
                config.folder_id.Data2,
                config.folder_id.Data3,
                config.folder_id.Data4[0],
                config.folder_id.Data4[1],
                config.folder_id.Data4[2],
                config.folder_id.Data4[3],
                config.folder_id.Data4[4],
                config.folder_id.Data4[5],
                config.folder_id.Data4[6],
                config.folder_id.Data4[7],
                FilesystemWin32ErrorCode(HresultToWin32(hr), "SHGetKnownFolderPath"));
        }
        auto const fallback = ({
            MutableString f {};
            if (config.fallback_absolute.size) {
                f = a.Clone(config.fallback_absolute);
                ASSERT(path::IsAbsolute(f));
                ASSERT(IsValidUtf8(f));
            } else {
                ASSERT(config.fallback_user.size);
                Array<WCHAR, UNLEN + 1> wbuffer {};
                Array<char, MaxNarrowedStringSize(wbuffer.size)> buffer {};
                String username = "User";
                auto size = (DWORD)wbuffer.size;
                if (GetUserNameW(wbuffer.data, &size)) {
                    if (size > 0) {
                        auto const narrow_size = NarrowToBuffer(buffer.data, {wbuffer.data, size - 1});
                        if (narrow_size) username = String {buffer.data, *narrow_size};
                    }
                } else if (options.error_log) {
                    auto _ = FormatToWriter(*options.error_log,
                                            "Failed to get username: {}",
                                            FilesystemWin32ErrorCode(GetLastError(), "GetUserNameW"));
                }

                f = FormatJoin(a,
                               Array {
                                   "C:\\Users\\"_s,
                                   username,
                                   "\\"_s,
                                   config.fallback_user,
                               });
                ASSERT(path::IsAbsolute(f));
                ASSERT(IsValidUtf8(f));
            }
            f;
        });
        if (options.create) {
            auto _ = CreateDirectory(fallback,
                                     {
                                         .create_intermediate_directories = true,
                                         .fail_if_exists = false,
                                         .win32_hide_dirs_starting_with_dot = false,
                                     });
        }
        return fallback;
    }

    auto const wide_path = WString {wide_file_path_null_term, wcslen(wide_file_path_null_term)};

    MutableString result;
    if (config.subfolders.size) {
        ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};
        ArrayList<wchar_t> wide_result {};
        Assign(wide_result, temp_path_arena, wide_path);
        for (auto const subfolder : config.subfolders) {
            Append(wide_result, temp_path_arena, L'\\');
            AppendSpan(wide_result, temp_path_arena, subfolder);
            if (options.create) {
                Append(wide_result, temp_path_arena, L'\0');
                DEFER { Pop(wide_result); };
                if (!CreateDirectoryW(wide_result.data, nullptr)) {
                    auto const err = GetLastError();
                    if (err != ERROR_ALREADY_EXISTS) {
                        if (options.error_log) {
                            auto _ = FormatToWriter(*options.error_log,
                                                    "Failed to create directory '{}': {}",
                                                    Narrow(temp_path_arena, subfolder),
                                                    FilesystemWin32ErrorCode(err, "CreateDirectoryW"));
                        }
                    }
                }
            }
        }
        result = Narrow(a, wide_result.Items()).Value();
    } else {
        result = Narrow(a, wide_path).Value();
    }

    // It seems possible that we can get a path with a trailing separator here:
    // https://github.com/floe-audio/Floe/issues/197
    result.size = path::TrimDirectorySeparatorsEnd(result).size;

    ASSERT(path::IsAbsolute(result));
    ASSERT(IsValidUtf8(result));

    return result;
}

ErrorCodeOr<FileType> GetFileType(String absolute_path) {
    ASSERT(path::IsAbsolute(absolute_path));
    ASSERT(IsValidUtf8(absolute_path));

    Win32PathBuffer path_buffer;
    auto const attributes =
        GetFileAttributesW(TRY(MakePathForWin32(absolute_path, path_buffer, true)).path.data);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return FilesystemWin32ErrorCode(GetLastError(), "GetFileAttributesW");

    if (attributes & FILE_ATTRIBUTE_DIRECTORY) return FileType::Directory;
    return FileType::File;
}

ErrorCodeOr<FileIdentity> GetFileIdentity(String absolute_path) {
    ASSERT(path::IsAbsolute(absolute_path));
    ASSERT(IsValidUtf8(absolute_path));

    Win32PathBuffer path_buffer;

    // Zero access rights is enough to query metadata. Directories can only be opened with
    // FILE_FLAG_BACKUP_SEMANTICS. Without FILE_FLAG_OPEN_REPARSE_POINT, symlinks and junctions are followed.
    auto const handle = CreateFileW(TRY(MakePathForWin32(absolute_path, path_buffer, true)).path.data,
                                    0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS,
                                    nullptr);
    if (handle == INVALID_HANDLE_VALUE) return FilesystemWin32ErrorCode(GetLastError(), "CreateFileW");
    DEFER { CloseHandle(handle); };

    FILE_ID_INFO info {};
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof(info)))
        return FilesystemWin32ErrorCode(GetLastError(), "GetFileInformationByHandleEx");

    FileIdentity result {.device = info.VolumeSerialNumber};
    static_assert(sizeof(info.FileId.Identifier) == sizeof(result.file_id));
    __builtin_memcpy_inline(result.file_id, info.FileId.Identifier, sizeof(result.file_id));
    return result;
}

ErrorCodeOr<MutableString> AbsolutePath(Allocator& a, String path) {
    ASSERT(path.size);
    ASSERT(IsValidUtf8(path));

    Win32PathBuffer path_buffer;
    // Relative paths cannot start with the long-path prefix: //?/
    auto const wide_path = TRY(MakePathForWin32(path, path_buffer, false));

    Win32PathBuffer wide_buffer;
    auto const path_len =
        GetFullPathNameW(wide_path.path.data, (DWORD)wide_buffer.size, wide_buffer.data, nullptr);
    if (path_len == 0) return FilesystemWin32ErrorCode(GetLastError(), "GetFullPathNameW");
    if (path_len >= wide_buffer.size) return FilesystemWin32ErrorCode(ERROR_FILENAME_EXCED_RANGE);

    auto result = Narrow(a, WString {wide_buffer.data, (usize)path_len}).Value();

    // It's possible that we can have a path ending with a directory separator here (Sentry #cefed9eb). Unsure
    // under what conditions it's possible. Let's just be safe for now.
    result.size = path::TrimDirectorySeparatorsEnd(result).size;

    ASSERT(path::IsAbsolute(result));
    return result;
}

ErrorCodeOr<MutableString> CanonicalizePath(Allocator& a, String path) {
    ASSERT(IsValidUtf8(path));
    auto result = TRY(AbsolutePath(a, path));
    for (auto& c : result)
        if (c == '/') c = '\\';
    return result;
}

static ErrorCodeOr<void> Win32DeleteDirectory(WString windows_path, Arena& arena) {
    ArrayList<wchar_t> path_buffer {};
    Assign(path_buffer, arena, windows_path);
    AppendSpan(path_buffer, arena, L"\\*");

    WIN32_FIND_DATAW data {};
    auto handle = FindFirstFileW(NullTerminated(path_buffer, arena), &data);
    if (handle == INVALID_HANDLE_VALUE) return FilesystemWin32ErrorCode(GetLastError(), "FindFirstFileW");
    DEFER { FindClose(handle); };

    bool keep_iterating = true;

    do {
        auto const file_name = FromNullTerminated(data.cFileName);

        if (file_name != L"."_s && file_name != L".."_s) {
            Resize(path_buffer, arena, windows_path.size);
            Append(path_buffer, arena, L'\\');
            AppendSpan(path_buffer, arena, file_name);

            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                TRY(Win32DeleteDirectory(WString(path_buffer), arena));
            else if (!DeleteFileW(NullTerminated(path_buffer, arena)))
                return FilesystemWin32ErrorCode(GetLastError(), "DeleteFileW");
        }

        if (!FindNextFileW(handle, &data)) {
            if (GetLastError() == ERROR_NO_MORE_FILES)
                keep_iterating = false;
            else
                return FilesystemWin32ErrorCode(GetLastError(), "FindNextFileW");
        }

    } while (keep_iterating);

    {
        Resize(path_buffer, arena, windows_path.size);
        if (!RemoveDirectoryW(NullTerminated(path_buffer, arena)))
            return FilesystemWin32ErrorCode(GetLastError(), "RemoveDirectoryW");
    }

    return k_success;
}

ErrorCodeOr<String> TrashFileOrDirectory(String path, Allocator&) {
    ASSERT(IsValidUtf8(path));
    ASSERT(path::IsAbsolute(path));

    ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};
    ArrayList<WCHAR> wide_path {};
    auto const widened = WidenAppend(wide_path, temp_path_arena, path);
    ASSERT(widened);
    AppendSpan(wide_path, temp_path_arena, L"\0\0"); // double null terminated
    Replace(wide_path, L'/', L'\\');

    SHFILEOPSTRUCTW file_op {
        .hwnd = nullptr,
        .wFunc = FO_DELETE,
        .pFrom = wide_path.data,
        .pTo = nullptr,
        .fFlags = FOF_ALLOWUNDO | FOF_NO_UI | FOF_WANTNUKEWARNING,
    };

    if (auto const r = SHFileOperationW(&file_op); r != 0)
        return FilesystemWin32ErrorCode((DWORD)r, "SHFileOperationW");

    return path;
}

ErrorCodeOr<void> Delete(String path, DeleteOptions options) {
    ASSERT(IsValidUtf8(path));
    ASSERT(path::IsAbsolute(path));

    Win32PathBuffer path_buffer;
    auto const wide_path = TRY(MakePathForWin32(path, path_buffer, true));

    auto const is_error_ok = [&options](DWORD error) {
        if (options.fail_if_not_exists) return false;
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;
        return false;
    };

    if (options.type == DeleteOptions::Type::Any) {
        if (DeleteFileW(wide_path.path.data) != 0)
            return k_success;
        else if (is_error_ok(GetLastError()))
            return k_success;
        else if (GetLastError() == ERROR_ACCESS_DENIED) // it's probably a directory
            options.type = DeleteOptions::Type::DirectoryRecursively;
        else
            return FilesystemWin32ErrorCode(GetLastError(), "RemoveDirectoryW");
    }

    switch (options.type) {
        case DeleteOptions::Type::File: {
            if (DeleteFileW(wide_path.path.data) != 0) {
                return k_success;
            } else {
                if (is_error_ok(GetLastError())) return k_success;
                return FilesystemWin32ErrorCode(GetLastError(), "DeleteW");
            }
            break;
        }
        case DeleteOptions::Type::DirectoryOnlyIfEmpty: {
            if (RemoveDirectoryW(wide_path.path.data) != 0) {
                return k_success;
            } else {
                if (is_error_ok(GetLastError())) return k_success;
                return FilesystemWin32ErrorCode(GetLastError(), "RemoveDirectoryW");
            }
            break;
        }
        case DeleteOptions::Type::Any: {
            PanicIfReached();
            break;
        }
        case DeleteOptions::Type::DirectoryRecursively: {
            if (RemoveDirectoryW(wide_path.path.data) != 0) {
                return k_success;
            } else {
                if (is_error_ok(GetLastError())) return k_success;
                if (GetLastError() == ERROR_DIR_NOT_EMPTY) {
                    ArenaStartingFixed<2000> temp_path_arena {Malloc::Instance()};
                    return Win32DeleteDirectory(wide_path.path, temp_path_arena);
                }
                return FilesystemWin32ErrorCode(GetLastError(), "RemoveDirectoryW");
            }
            break;
        }
    }
}

ErrorCodeOr<void> CopyFile(String from, String to, ExistingDestinationHandling existing) {
    ASSERT(IsValidUtf8(from));
    ASSERT(IsValidUtf8(to));
    ASSERT(path::IsAbsolute(from));
    ASSERT(path::IsAbsolute(to));
    Win32PathBuffer from_buffer;
    Win32PathBuffer to_buffer;

    auto const fail_if_exists = ({
        BOOL f = TRUE;
        switch (existing) {
            case ExistingDestinationHandling::Fail: f = TRUE; break;
            case ExistingDestinationHandling::Overwrite: f = FALSE; break;
            case ExistingDestinationHandling::Skip: f = TRUE; break;
        }
        f;
    });
    auto const from_wide = TRY(MakePathForWin32(from, from_buffer, true)).path.data;
    auto const to_wide = TRY(MakePathForWin32(to, to_buffer, true)).path.data;
    if (!CopyFileW(from_wide, to_wide, fail_if_exists)) {
        auto err = GetLastError();
        if (err == ERROR_ACCESS_DENIED && existing == ExistingDestinationHandling::Overwrite) {
            // "This function fails with ERROR_ACCESS_DENIED if the destination file already exists and has
            // the FILE_ATTRIBUTE_HIDDEN or FILE_ATTRIBUTE_READONLY attribute set."
            if (SetFileAttributesW(to_wide, FILE_ATTRIBUTE_NORMAL)) {
                if (CopyFileW(from_wide, to_wide, fail_if_exists)) return k_success;
                err = GetLastError();
            }
        }
        if (err == ERROR_FILE_EXISTS && existing == ExistingDestinationHandling::Skip) return k_success;
        return FilesystemWin32ErrorCode(err, "CopyFileW");
    }
    return k_success;
}

// MoveFileExW can't replace a file that anyone has open, whatever sharing they allow. A POSIX-semantics
// rename can, so long as they allow deleting: they keep reading the old contents. It needs Windows 10 1607
// and a filesystem that supports it, such as NTFS.
static bool ReplaceFileWithPosixSemantics(WString from, WString to) {
    struct RenameInfo {
        DWORD flags;
        HANDLE root_directory;
        DWORD file_name_num_bytes;
        wchar_t file_name[1];
    };
    constexpr DWORD k_replace_if_exists = 0x1;
    constexpr DWORD k_posix_semantics = 0x2;
    constexpr auto k_file_rename_info_ex = (FILE_INFO_BY_HANDLE_CLASS)22;

    auto const from_handle = CreateFileW(from.data,
                                         DELETE | SYNCHRONIZE,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr,
                                         OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL,
                                         nullptr);
    if (from_handle == INVALID_HANDLE_VALUE) return false;
    DEFER { CloseHandle(from_handle); };

    auto const file_name_num_bytes = to.size * sizeof(wchar_t);
    auto const info_buffer = PageAllocator::Instance().Alloc<u8>(offsetof(RenameInfo, file_name) +
                                                                 file_name_num_bytes + sizeof(wchar_t));
    DEFER { PageAllocator::Instance().Free(info_buffer); };

    auto& info = *(RenameInfo*)(void*)info_buffer.data;
    info.flags = k_replace_if_exists | k_posix_semantics;
    info.root_directory = nullptr;
    info.file_name_num_bytes = (DWORD)file_name_num_bytes;
    CopyMemory(info.file_name, to.data, file_name_num_bytes);
    info.file_name[to.size] = L'\0';

    return SetFileInformationByHandle(from_handle,
                                      k_file_rename_info_ex,
                                      info_buffer.data,
                                      (DWORD)info_buffer.size) != 0;
}

ErrorCodeOr<void> Rename(String from, String to) {
    ASSERT(IsValidUtf8(from));
    ASSERT(IsValidUtf8(to));
    ASSERT(path::IsAbsolute(from));
    ASSERT(path::IsAbsolute(to));
    Win32PathBuffer from_buffer;
    Win32PathBuffer to_buffer;

    auto to_wide = TRY(MakePathForWin32(to, to_buffer, true)).path;
    auto from_wide = TRY(MakePathForWin32(from, from_buffer, true)).path;

    // We try to follow POSIX rename() rules, and so we don't start off using 'replacing' mode since it
    // behaves strangely in some situations.

    for (auto const flags : Array {(DWORD)0, MOVEFILE_REPLACE_EXISTING}) {
        if (MoveFileExW(from_wide.data, to_wide.data, flags)) break;

        auto const err = GetLastError();

        // Handle cases when destination exists.
        if (auto const to_attributes = GetFileAttributesW(to_wide.data);
            to_attributes != INVALID_FILE_ATTRIBUTES) {
            auto const from_attributes = GetFileAttributesW(from_wide.data);
            if (from_attributes == INVALID_FILE_ATTRIBUTES)
                return FilesystemWin32ErrorCode(err, "MoveFileExW");

            auto const from_is_dir = from_attributes & FILE_ATTRIBUTE_DIRECTORY;
            auto const to_is_dir = to_attributes & FILE_ATTRIBUTE_DIRECTORY;

            // Folder to file, not allowed.
            if (from_is_dir && !to_is_dir) return ErrorCode {FilesystemError::PathIsAFile};

            // File to folder, not allowed.
            if (!from_is_dir && to_is_dir) return ErrorCode {FilesystemError::PathIsAsDirectory};

            // Folder to folder, only allowed for empty directories.
            if (from_is_dir && to_is_dir) {
                // MoveFileExW for directories only succeeds if the destination does not exist. To make
                // Rename consistent across Windows and POSIX rename(), which also accepts the destination
                // as an empty directory, we try to delete the empty directory first.
                if (!(flags & MOVEFILE_REPLACE_EXISTING)) {
                    RemoveDirectoryW(to_wide.data); // Only delete empty directories.
                    continue;
                } else {
                    return ErrorCode {FilesystemError::NotEmpty};
                }
            }

            // File to file, allowed: retry in replacing mode.
            if (!from_is_dir && !to_is_dir && !(flags & MOVEFILE_REPLACE_EXISTING)) continue;

            auto const destination_may_be_open = err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION;
            if (!from_is_dir && !to_is_dir && destination_may_be_open &&
                ReplaceFileWithPosixSemantics(from_wide, to_wide))
                break;
        }

        return FilesystemWin32ErrorCode(err, "MoveFileExW");
    }

    return k_success;
}

//
// ==========================================================================================================

namespace dir_iterator {

static Entry MakeEntry(WIN32_FIND_DATAW const& data, Arena& arena) {
    auto filename = Narrow(arena, FromNullTerminated(data.cFileName)).Value();
    ASSERT(IsValidUtf8(filename));
    filename.size = path::TrimDirectorySeparatorsEnd(filename).size;
    return {
        .subpath = filename,
        .type = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? FileType::Directory : FileType::File,
        .file_size = ((u64)data.nFileSizeHigh << 32) | data.nFileSizeLow,
    };
}

static bool StringIsDot(WString filename) { return filename == L"."_s || filename == L".."_s; }
static bool CharIsDot(WCHAR c) { return c == L'.'; }
static bool CharIsSlash(WCHAR c) { return c == L'\\'; }

static bool ShouldSkipFile(WString filename, bool skip_dot_files) {
    for (auto c : filename)
        ASSERT(!CharIsSlash(c));
    return StringIsDot(filename) || (skip_dot_files && filename.size && CharIsDot(filename[0]));
}

ErrorCodeOr<Iterator> Create(Arena& a, String path, Options options) {
    path = path::TrimDirectorySeparatorsEnd(path);
    auto result = TRY(Iterator::InternalCreate(a, path, options));
    // Errors are left for Next() to report, since Create() doesn't touch the filesystem on Windows.
    if (auto const identity = GetFileIdentity(path); identity.HasValue()) result.identity = identity.Value();
    return result;
}

void Destroy(Iterator& it) {
    if (it.handle) FindClose(it.handle);
}

// Separate so that the path buffer isn't in the frame of Next, which calls itself.
__attribute__((noinline)) static ErrorCodeOr<HANDLE> OpenSearchHandle(Iterator const& it,
                                                                      WIN32_FIND_DATAW& data) {
    Win32PathBuffer path_buffer;
    auto const wpath =
        TRY(MakePathForWin32(Array {it.base_path, it.options.wildcard}, path_buffer, true)).path;
    return FindFirstFileExW(wpath.data,
                            FindExInfoBasic,
                            &data,
                            FindExSearchNameMatch,
                            nullptr,
                            FIND_FIRST_EX_LARGE_FETCH);
}

ErrorCodeOr<Optional<Entry>> Next(Iterator& it, Arena& result_arena) {
    if (it.reached_end) return Optional<Entry> {};

    if (!it.handle) {
        WIN32_FIND_DATAW data {};
        auto handle = TRY(OpenSearchHandle(it, data));
        if (handle == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_NOT_FOUND) {
                // The search could not find any files.
                it.reached_end = true;
                return Optional<Entry> {};
            }
            return FilesystemWin32ErrorCode(GetLastError(), "FindFirstFileW");
        }
        it.handle = handle;
        ASSERT(it.handle != nullptr);

        if (ShouldSkipFile(FromNullTerminated(data.cFileName), it.options.skip_dot_files))
            return Next(it, result_arena);

        return MakeEntry(data, result_arena);
    }

    while (true) {
        WIN32_FIND_DATAW data {};
        if (!FindNextFileW(it.handle, &data)) {
            if (GetLastError() == ERROR_NO_MORE_FILES) {
                it.reached_end = true;
                return Optional<Entry> {};
            } else {
                return FilesystemWin32ErrorCode(GetLastError(), "FindNextFileW");
            }
        }

        if (ShouldSkipFile(FromNullTerminated(data.cFileName), it.options.skip_dot_files)) continue;

        return MakeEntry(data, result_arena);
    }

    return Optional<Entry> {};
}

} // namespace dir_iterator

//
// ==========================================================================================================

// Directory watcher
// Jim Beveridge's excellent blog post on the ReadDirectoryChangesW API:
// https://qualapps.blogspot.com/2010/05/understanding-readdirectorychangesw_19.html

constexpr DWORD k_directory_changes_filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                             FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

constexpr bool k_debug_log_watcher = false && !PRODUCTION_BUILD;

struct WindowsWatchedDirectory {
    alignas(16) Array<u8, Kb(32)> buffer;
    HANDLE handle {};
    OVERLAPPED overlapped {};
};

static void UnwatchDirectory(WindowsWatchedDirectory* windows_dir) {
    if (!windows_dir) return;
    // The kernel may still write into the buffer and OVERLAPPED until a pending read is fully cancelled.
    if (CancelIoEx(windows_dir->handle, &windows_dir->overlapped)) {
        DWORD bytes_transferred {};
        GetOverlappedResult(windows_dir->handle, &windows_dir->overlapped, &bytes_transferred, TRUE);
    }
    CloseHandle(windows_dir->overlapped.hEvent);
    CloseHandle(windows_dir->handle);
    PageAllocator::Instance().Delete(windows_dir);
}

static bool IssueReadDirectoryChanges(WindowsWatchedDirectory& windows_dir, bool recursive) {
    return ReadDirectoryChangesW(windows_dir.handle,
                                 windows_dir.buffer.data,
                                 (DWORD)windows_dir.buffer.size,
                                 recursive,
                                 k_directory_changes_filter,
                                 nullptr,
                                 &windows_dir.overlapped,
                                 nullptr);
}

static void AppendChangesFromNotifyBuffer(Span<u8 const> notify_data,
                                          DirectoryWatcher::DirectoryChanges& directory_changes,
                                          Arena& result_arena) {
    auto const* base = notify_data.data;
    auto const* end = notify_data.end();
    auto const min_chunk_size = sizeof(FILE_NOTIFY_INFORMATION);

    while (true) {
        ASSERT(base < end, "invalid data from ReadDirectoryChangesW");
        ASSERT((usize)(end - base) >= min_chunk_size, "invalid data from ReadDirectoryChangesW");

        DWORD action;
        DWORD next_entry_offset;
        Array<wchar_t, 1000> filename_buf;
        WString filename;

        {
            // I've found that it's possible to receive
            // FILE_NOTIFY_INFORMATION.NextEntryOffset values that result in the next event
            // being misaligned. Reading unaligned memory is not normally a great idea for
            // performance. And if you have UBSan enabled, it will crash. To work around this,
            // we copy the given memory into correctly aligned structures. Another option
            // would be to disable UBSan for this function but I'm not sure of the
            // consequences of misaligned reads so let's play it safe.

            FILE_NOTIFY_INFORMATION event;
            __builtin_memcpy_inline(&event, base, sizeof(event));

            ASSERT((usize)(end - base) - offsetof(FILE_NOTIFY_INFORMATION, FileName) >= event.FileNameLength,
                   "invalid data from ReadDirectoryChangesW");
            constexpr DWORD k_valid_actions = FILE_ACTION_ADDED | FILE_ACTION_REMOVED | FILE_ACTION_MODIFIED |
                                              FILE_ACTION_RENAMED_OLD_NAME | FILE_ACTION_RENAMED_NEW_NAME;
            ASSERT((event.Action & ~k_valid_actions) == 0, "invalid data from ReadDirectoryChangesW");
            ASSERT(event.FileNameLength % sizeof(wchar_t) == 0, "invalid data from ReadDirectoryChangesW");

            auto const num_wchars = event.FileNameLength / sizeof(wchar_t);
            ASSERT(num_wchars <= filename_buf.size);

            CopyMemory(filename_buf.data,
                       base + offsetof(FILE_NOTIFY_INFORMATION, FileName),
                       event.FileNameLength);
            action = event.Action;
            next_entry_offset = event.NextEntryOffset;
            filename = {filename_buf.data, num_wchars};
        }

        DirectoryWatcher::ChangeTypeFlags changes {};
        switch (action) {
            case FILE_ACTION_ADDED: changes |= DirectoryWatcher::ChangeType::Added; break;
            case FILE_ACTION_REMOVED: changes |= DirectoryWatcher::ChangeType::Deleted; break;
            case FILE_ACTION_MODIFIED: changes |= DirectoryWatcher::ChangeType::Modified; break;
            case FILE_ACTION_RENAMED_OLD_NAME: changes |= DirectoryWatcher::ChangeType::RenamedOldName; break;
            case FILE_ACTION_RENAMED_NEW_NAME: changes |= DirectoryWatcher::ChangeType::RenamedNewName; break;
        }
        if (changes) {
            auto const narrowed = Narrow(result_arena, filename);
            if (narrowed.HasValue()) {
                ASSERT(IsValidUtf8(narrowed.Value()));
                if constexpr (k_debug_log_watcher)
                    LogDebug(ModuleName::Filesystem,
                             "ReadDirectoryChanges: {} {}",
                             narrowed.Value(),
                             DirectoryWatcher::ChangeType::ToString(changes));
                directory_changes.Add(
                    {
                        .subpath = narrowed.Value(),
                        .file_type = k_nullopt,
                        .changes = changes,
                    },
                    result_arena);
            }
        }

        if (!next_entry_offset) break; // successfully read all events

        base += next_entry_offset;
    }
}

ErrorCodeOr<DirectoryWatcher> CreateDirectoryWatcher(Allocator& a) {
    ZoneScoped;
    DirectoryWatcher result {
        .allocator = a,
        .watched_dirs = {},
    };
    return result;
}

void DestoryDirectoryWatcher(DirectoryWatcher& watcher) {
    ZoneScoped;

    for (auto const& dir : watcher.watched_dirs) {
        if (dir.state == DirectoryWatcher::WatchedDirectory::State::Watching ||
            dir.state == DirectoryWatcher::WatchedDirectory::State::NeedsUnwatching) {
            UnwatchDirectory((WindowsWatchedDirectory*)dir.native_data.pointer);
        }
    }

    watcher.watched_dirs.Clear();
}

static ErrorCodeOr<WindowsWatchedDirectory*> WatchDirectory(DirectoryWatcher::WatchedDirectory const& dir,
                                                            Arena& scratch_arena) {
    ASSERT(IsValidUtf8(dir.path));
    auto wide_path = TRY(path::MakePathForWin32(dir.path, scratch_arena, true));
    auto handle = CreateFileW(wide_path.path.data,
                              FILE_LIST_DIRECTORY,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr,
                              OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                              nullptr);
    if (handle == INVALID_HANDLE_VALUE) return FilesystemWin32ErrorCode(GetLastError());

    auto windows_dir = PageAllocator::Instance().NewUninitialised<WindowsWatchedDirectory>();
    windows_dir->handle = handle;
    windows_dir->overlapped = {};

    windows_dir->overlapped.hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ASSERT(windows_dir->overlapped.hEvent);

    if (!IssueReadDirectoryChanges(*windows_dir, dir.recursive)) {
        auto const error = GetLastError();
        UnwatchDirectory(windows_dir);
        switch (error) {
            case ERROR_INVALID_FUNCTION: {
                // If the network redirector or the target file system does not support this operation, the
                // function fails with ERROR_INVALID_FUNCTION.
                return ErrorCode {FilesystemError::NotSupported};
            }
            case ERROR_NOACCESS: {
                Panic(
                    "ReadDirectoryChangesW fails with ERROR_NOACCESS when the buffer is not aligned on a DWORD boundary.");
                case ERROR_INVALID_PARAMETER: {
                    Panic(
                        "ReadDirectoryChangesW fails with ERROR_INVALID_PARAMETER when the buffer length is greater than 64 KB and the application is monitoring a directory over the network. This is due to a packet size limitation with the underlying file sharing protocols.");
                }
            }
        }
        return FilesystemWin32ErrorCode(error);
    }

    return windows_dir;
}

ErrorCodeOr<Span<DirectoryWatcher::DirectoryChanges const>>
PollDirectoryChanges(DirectoryWatcher& watcher, PollDirectoryChangesArgs args) {
    auto const any_states_changed =
        watcher.HandleWatchedDirChanges(args.dirs_to_watch, args.retry_failed_directories);

    for (auto& dir : watcher.watched_dirs)
        dir.directory_changes.Clear();

    if (any_states_changed) {
        for (auto& dir : watcher.watched_dirs) {
            switch (dir.state) {
                case DirectoryWatcher::WatchedDirectory::State::NeedsWatching: {
                    auto const outcome = WatchDirectory(dir, args.scratch_arena);
                    if (outcome.HasValue()) {
                        dir.state = DirectoryWatcher::WatchedDirectory::State::Watching;
                        dir.native_data.pointer = outcome.Value();
                    } else {
                        dir.state = DirectoryWatcher::WatchedDirectory::State::WatchingFailed;
                        dir.directory_changes.error = outcome.Error();
                        dir.native_data = {};
                    }
                    break;
                }
                case DirectoryWatcher::WatchedDirectory::State::NeedsUnwatching: {
                    UnwatchDirectory((WindowsWatchedDirectory*)dir.native_data.pointer);
                    dir.native_data = {};
                    dir.state = DirectoryWatcher::WatchedDirectory::State::NotWatching;
                    break;
                }
                case DirectoryWatcher::WatchedDirectory::State::Watching:
                case DirectoryWatcher::WatchedDirectory::State::WatchingFailed:
                case DirectoryWatcher::WatchedDirectory::State::NotWatching: break;
            }
        }
    }

    for (auto& dir : watcher.watched_dirs) {
        if (dir.state != DirectoryWatcher::WatchedDirectory::State::Watching) continue;

        auto& windows_dir = *(WindowsWatchedDirectory*)dir.native_data.pointer;

        auto const wait_result = WaitForSingleObjectEx(windows_dir.overlapped.hEvent, 0, TRUE);

        // For WAIT_IO_COMPLETION, WAIT_ABANDONED, WAIT_TIMEOUT, or any other result just continue to the next
        // directory without processing changes; we'll catch any pending changes in the next poll. We have
        // seen WAIT_IO_COMPLETION in the wild. The read is still pending so we mustn't issue another one
        // using the same buffer and OVERLAPPED.
        if (wait_result != WAIT_OBJECT_0) continue;

        DWORD bytes_transferred {};
        if (GetOverlappedResult(windows_dir.handle, &windows_dir.overlapped, &bytes_transferred, FALSE)) {
            if (bytes_transferred == 0) {
                // Even though this is a result from GetOverlappedResult, I believe this is the relevant docs:
                // "If the buffer overflows, ReadDirectoryChangesW will still return true, but the entire
                // contents of the buffer are discarded and the lpBytesReturned parameter will be zero, which
                // indicates that your buffer was too small to hold all of the changes that occurred."
                dir.directory_changes.Add(
                    {
                        .subpath = {},
                        .file_type = k_nullopt,
                        .changes = DirectoryWatcher::ChangeType::ManualRescanNeeded,
                    },
                    args.result_arena);
            } else {
                AppendChangesFromNotifyBuffer(
                    {windows_dir.buffer.data, Min<usize>(bytes_transferred, windows_dir.buffer.size)},
                    dir.directory_changes,
                    args.result_arena);
            }
        } else {
            dir.directory_changes.error = FilesystemWin32ErrorCode(GetLastError());
        }

        auto const succeeded = ({
            auto issued = IssueReadDirectoryChanges(windows_dir, dir.recursive);
            if (!issued && GetLastError() == ERROR_NOTIFY_ENUM_DIR) {
                dir.directory_changes.Add(
                    {
                        .subpath = {},
                        .file_type = k_nullopt,
                        .changes = DirectoryWatcher::ChangeType::ManualRescanNeeded,
                    },
                    args.result_arena);
                issued = IssueReadDirectoryChanges(windows_dir, dir.recursive);
            }
            issued;
        });

        if (!succeeded) {
            // Without a pending read the event never fires again, so this directory can't stay in the
            // Watching state.
            auto const error = GetLastError();
            ASSERT(error != ERROR_INVALID_PARAMETER);
            ASSERT(error != ERROR_INVALID_FUNCTION);
            dir.directory_changes.error = FilesystemWin32ErrorCode(error);
            UnwatchDirectory(&windows_dir);
            dir.native_data = {};
            dir.state = DirectoryWatcher::WatchedDirectory::State::WatchingFailed;
            continue;
        }
    }

    watcher.RemoveAllNotWatching();

    return watcher.AllDirectoryChanges(args.result_arena);
}
