// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "package_installation.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/app/error_reporting.hpp"
#include "shared/packages/encrypted_package.hpp"
#include "shared/packages/license.hpp"
#include "shared/state/state_coding.hpp"

static ErrorCodeOr<void>
CustomValueToString(Writer& writer, package::ExistingInstalledComponent value, FormatOptions) {
    return FormatToWriter(writer, "{}", DumpStruct(value));
}

static ErrorCodeOr<void>
CustomValueToString(Writer& writer, package::InstallJob::State state, FormatOptions o) {
    String s = {"Unknown"};
    switch (state) {
        case package::InstallJob::State::Installing: s = "Installing"; break;
        case package::InstallJob::State::AwaitingUserInput: s = "AwaitingUserInput"; break;
        case package::InstallJob::State::AwaitingLicenseKey: s = "AwaitingLicenseKey"; break;
        case package::InstallJob::State::DoneSuccess: s = "DoneSuccess"; break;
        case package::InstallJob::State::DoneError: s = "DoneError"; break;
        case package::InstallJob::State::DoneCancelled: s = "DoneCancelled"; break;
    }
    return ValueToString(writer, s, o);
}

namespace package {

bool32 UserInputIsRequired(ExistingInstalledComponent status) {
    return status.installed && status.modified_since_installed != ModifiedSinceInstalled::Unmodified &&
           !NoInstallationRequired(status);
}

InstallJob::UserDecision DefaultUserDecision(InstallJob::Component const& component) {
    ASSERT(UserInputIsRequired(component.existing_installation_status));
    if (component.install_config.allow_overwrite &&
        component.existing_installation_status.version_difference == VersionDifference::InstalledIsOlder)
        return InstallJob::UserDecision::Overwrite;
    return InstallJob::UserDecision::Skip;
}

bool32 NoInstallationRequired(ExistingInstalledComponent status) {
    return status.installed &&
           (status.modified_since_installed == ModifiedSinceInstalled::Unmodified ||
            status.modified_since_installed == ModifiedSinceInstalled::UnmodifiedButFilesAdded) &&
           (status.version_difference == VersionDifference::Equal ||
            status.version_difference == VersionDifference::InstalledIsNewer);
}

static ErrorCodeOr<ExistingInstalledComponent>
LibraryCheckExistingInstallation(Component const& component,
                                 sample_lib::Library const* existing_matching_library,
                                 Arena& scratch_arena) {
    ASSERT_EQ(component.type, ComponentType::Library);
    ASSERT(component.library);

    if (!existing_matching_library) return ExistingInstalledComponent {.installed = false};

    if (existing_matching_library->file_format_specifics.tag == sample_lib::FileFormat::Mdata) {
        if (component.library->file_format_specifics.tag == sample_lib::FileFormat::Lua) {
            // MDATAs are a legacy format so a Lua library with the same ID must be newer.
            return ExistingInstalledComponent {
                .installed = true,
                .version_difference = VersionDifference::InstalledIsOlder,
                .modified_since_installed = ModifiedSinceInstalled::Unmodified,
            };
        } else {
            // We just assume that if the package MDATA is different from the installed MDATA, then it should
            // overwrite the existing. While MDATAs had versions, they were never used.
            return ExistingInstalledComponent {
                .installed = true,
                .version_difference = TRY(ChecksumForFile(existing_matching_library->path, scratch_arena)) ==
                                              *component.mdata_checksum
                                          ? VersionDifference::Equal
                                          : VersionDifference::InstalledIsOlder,
                .modified_since_installed = ModifiedSinceInstalled::Unmodified,
            };
        }
    }

    auto const existing_folder = *path::Directory(existing_matching_library->path);
    ASSERT_EQ(existing_matching_library->id, component.library->id);

    auto actual_checksums = TRY(ChecksumsForFolder(existing_folder, scratch_arena, scratch_arena));
    actual_checksums.RemoveIf([](auto const& key, auto const&) { return key == k_checksums_file; });

    if (CompareChecksums(component.checksum_values,
                         actual_checksums,
                         {.test_table_allowed_extra_files = true}) != CompareChecksumsResult::Differ)
        return ExistingInstalledComponent {
            .installed = true,
            .version_difference = VersionDifference::Equal,
            .modified_since_installed = ModifiedSinceInstalled::Unmodified,
        };

    return ExistingInstalledComponent {
        .installed = true,
        .version_difference = ({
            VersionDifference v {};
            if (existing_matching_library->revision < component.library->revision)
                v = VersionDifference::InstalledIsOlder;
            else if (existing_matching_library->revision > component.library->revision)
                v = VersionDifference::InstalledIsNewer;
            else
                v = VersionDifference::Equal;
            v;
        }),
        .modified_since_installed = ({
            ModifiedSinceInstalled m {};

            if (auto const o =
                    ReadEntireFile(path::Join(scratch_arena, Array {existing_folder, k_checksums_file}),
                                   scratch_arena);
                !o.HasError()) {
                if (auto const stored_checksums = ParseChecksumFile(o.Value(), scratch_arena);
                    stored_checksums.HasValue()) {
                    switch (CompareChecksums(stored_checksums.Value(),
                                             actual_checksums,
                                             {
                                                 .test_table_allowed_extra_files = true,
                                             })) {
                        case CompareChecksumsResult::Same: {
                            m = ModifiedSinceInstalled::Unmodified;
                            break;
                        }
                        case CompareChecksumsResult::SameButHasExtraFiles: {
                            m = ModifiedSinceInstalled::UnmodifiedButFilesAdded;
                            break;
                        }
                        case CompareChecksumsResult::Differ: {
                            m = ModifiedSinceInstalled::Modified;
                            break;
                        }
                    }
                } else {
                    // The checksum file is badly formatted, which presumably means it was modified.
                    m = ModifiedSinceInstalled::Modified;
                }
            } else {
                // We couldn't read the existing checksum (maybe it doesn't exist).
                m = ModifiedSinceInstalled::MaybeModified;
            }
            m;
        }),
    };
}

struct ParsedFilename {
    String filename_no_ext; // Filename without extension or suffix
    String ext; // File extension including the dot
    Optional<usize> suffix_num; // The numeric suffix found in " (N)" format, or nullopt if none
};

// Parses a filename to extract the base name (without extension), extension, and any existing numeric
// suffix in the form " (N)". For example:
// - "file.txt" -> {filename_no_ext: "file", ext: ".txt", suffix_num: nullopt}
// - "file (3).txt" -> {filename_no_ext: "file", ext: ".txt", suffix_num: 3}
// - "file (invalid).txt" -> {filename_no_ext: "file (invalid)", ext: ".txt", suffix_num: nullopt}
static ParsedFilename ParseFilenameWithSuffix(String filename) {
    auto const ext = path::Extension(filename);
    auto filename_no_ext = WhitespaceStrippedEnd(filename.SubSpan(0, filename.size - ext.size));
    Optional<usize> suffix_num {};

    if (filename_no_ext.size && Last(filename_no_ext) == ')') {
        if (auto const open_paren = FindLast(filename_no_ext, '(')) {
            auto const num_str =
                filename_no_ext.SubSpan(*open_paren + 1, (filename_no_ext.size - 1) - (*open_paren + 1));
            if (num_str.size) {
                auto const num = ParseInt(num_str, ParseIntBase::Decimal, nullptr);
                if (num && *num >= 0) {
                    suffix_num = (usize)*num;

                    // We have found a valid suffix, so remove the whole () part.
                    filename_no_ext.size = *open_paren;
                    filename_no_ext = WhitespaceStrippedEnd(filename_no_ext);
                }
            }
        }
    }

    return ParsedFilename {
        .filename_no_ext = filename_no_ext,
        .ext = ext,
        .suffix_num = suffix_num,
    };
}

// Writes a filename with a numeric suffix into a buffer. The buffer must have enough space for the
// filename, suffix, and extension. Returns the number of bytes written.
// For example: WriteFilenameWithSuffix("file", ".txt", 3, buffer) writes "file (3).txt" to buffer.
static usize
WriteFilenameWithSuffix(String filename_no_ext, String ext, usize suffix_num, Span<char> buffer) {
    usize pos = 0;
    WriteAdvance(pos, buffer, filename_no_ext);
    if (filename_no_ext.size) WriteAdvance(pos, buffer, ' ');
    WriteAdvance(pos, buffer, '(');
    pos += IntToString(suffix_num, buffer.data + pos, {.base = IntToStringOptions::Base::Decimal});
    WriteAdvance(pos, buffer, ')');
    WriteAdvance(pos, buffer, ext);
    return pos;
}

// Returns the filename that doesn't conflict.
static ErrorCodeOr<String> FindNextNonExistentFilename(String folder, String filename, Arena& arena) {
    auto const does_not_exist = [&](String path) -> ErrorCodeOr<bool> {
        auto o = GetFileType(path);
        if (o.HasError()) {
            if (o.Error() == FilesystemError::PathDoesNotExist) return true;
            return o.Error();
        }
        return false;
    };

    folder = path::TrimDirectorySeparatorsEnd(folder);
    filename = path::TrimDirectorySeparatorsStart(filename);

    constexpr usize k_max_suffix_number = 999;
    constexpr usize k_max_suffix_str_size = " (999)"_s.size;

    auto buffer = arena.Alloc<char>(folder.size + 1 + filename.size + k_max_suffix_str_size);
    usize pos = 0;
    WriteAdvance(pos, buffer, folder);
    WriteAdvance(pos, buffer, path::k_dir_separator);
    auto const filename_start_pos = pos;

    // First try the filename as-is.
    {
        WriteAdvance(pos, buffer, filename);
        if (TRY(does_not_exist({buffer.data, pos}))) return filename;
    }

    // Next, try with suffixes.
    auto const parsed = ParseFilenameWithSuffix(filename);
    usize suffix_num = parsed.suffix_num.ValueOr(1) + 1;

    Optional<ErrorCode> error {};

    for (; suffix_num <= k_max_suffix_number; ++suffix_num) {
        auto const filename_size = WriteFilenameWithSuffix(parsed.filename_no_ext,
                                                           parsed.ext,
                                                           suffix_num,
                                                           buffer.SubSpan(filename_start_pos));
        auto const full_path_size = filename_start_pos + filename_size;

        if (TRY(does_not_exist({buffer.data, full_path_size})))
            return String {buffer.data + filename_start_pos, filename_size};
    }

    return error ? *error : ErrorCode {FilesystemError::FolderContainsTooManyFiles};
}

static ErrorCodeOr<void> ExtractFile(PackageReader& package, String file_path, String destination_path) {
    auto const find_file = [&](String file_path) -> ErrorCodeOr<mz_zip_archive_file_stat> {
        for (auto const file_index : Range(mz_zip_reader_get_num_files(&package.zip))) {
            auto const file_stat = TRY(FileStat(package, file_index));
            if (FromNullTerminated(file_stat.m_filename) == file_path) return file_stat;
        }
        PanicIfReached();
        return ErrorCode {CommonError::NotFound};
    };

    auto const file_stat = find_file(file_path).Value();
    LogDebug(ModuleName::Package, "Extracting file: {} to {}", file_path, destination_path);
    auto out_file = TRY(OpenFile(destination_path, FileMode::WriteNoOverwrite()));
    return ExtractFileToFile(package, file_stat, out_file);
}

static ErrorCodeOr<void> ExtractFolder(PackageReader& package,
                                       String dir_in_zip,
                                       String destination_folder,
                                       Arena& scratch_arena,
                                       HashTable<String, ChecksumValues> destination_checksums) {
    LogInfo(ModuleName::Package, "extracting folder");
    for (auto const file_index : Range(mz_zip_reader_get_num_files(&package.zip))) {
        auto const file_stat = TRY(FileStat(package, file_index));
        if (file_stat.m_is_directory) continue;
        auto const path = PathWithoutTrailingSlash(file_stat.m_filename);
        auto const relative_path = RelativePathIfInFolder(path, dir_in_zip);
        if (!relative_path) continue;

        auto const out_path = path::Join(scratch_arena, Array {destination_folder, *relative_path});
        DEFER { scratch_arena.Free(out_path.ToByteSpan()); };
        TRY(CreateDirectory(*path::Directory(out_path),
                            {
                                .create_intermediate_directories = true,
                                .fail_if_exists = false,
                            }));
        auto out_file = TRY(OpenFile(out_path, FileMode::WriteNoOverwrite()));
        TRY(ExtractFileToFile(package, file_stat, out_file));
    }

    {
        auto const checksum_file_path =
            path::Join(scratch_arena, Array {destination_folder, k_checksums_file});
        TRY(CreateDirectory(*path::Directory(checksum_file_path),
                            {
                                .create_intermediate_directories = true,
                                .fail_if_exists = false,
                            }));
        TRY(WriteChecksumsValuesToFile(checksum_file_path, destination_checksums, "Generated by Floe"));
    }

    return k_success;
}

// Windows refuses to move a folder while anything inside it is open, whatever sharing was allowed. The holder
// is typically one of our own folder scans, another instance of Floe, or a virus scanner: they let go soon.
static auto RetryWhileHeldOpen(auto&& operation) {
    constexpr u32 k_attempts = IS_WINDOWS ? 30 : 1;
    constexpr int k_retry_delay_ms = 50;
    for (auto const _ : Range(k_attempts - 1)) {
        auto outcome = operation();
        if (!outcome.HasError()) return outcome;
        if (outcome.Error() != FilesystemError::AccessDenied &&
            outcome.Error() != FilesystemError::UsedByAnotherProcess)
            return outcome;
        SleepThisThread(k_retry_delay_ms);
    }
    return operation();
}

// Returns the absolute path of the installed file or folder, allocated in scratch_arena.
static ErrorCodeOr<String> ReaderInstallComponent(PackageReader& package,
                                                  package::Component const& component,
                                                  ComponentInstallConfig const& config,
                                                  Arena& scratch_arena) {
    TRY(CreateDirectory(config.folder, {.create_intermediate_directories = true}));

    // Try to get a folder on the same filesystem so that we can atomic-rename.
    auto const temp_folder = ({
        String s {};
        if (auto const o = TemporaryDirectoryOnSameFilesystemAs(config.folder, scratch_arena); o.HasValue()) {
            s = o.Value();
        } else {
            // If we can't get a temporary directory on the same filesystem, we shall try to use a
            // standard directory - it might work. If not, then we will fail later.
            s = KnownDirectoryWithSubdirectories(scratch_arena,
                                                 KnownDirectoryType::Temporary,
                                                 Array {"Floe-Package-Install"_s},
                                                 k_nullopt,
                                                 {.create = true});
        }
        s;
    });
    DEFER {
        auto _ = Delete(temp_folder,
                        {
                            .type = DeleteOptions::Type::DirectoryRecursively,
                            .fail_if_not_exists = false,
                        });
    };

    auto const install_type = component.InstallFileType();

    // We extract to a temp folder than then rename to the final location. This ensures we either fail or
    // succeed, without any in-between cases where the folder is partially extracted. Additionally, it doesn't
    // generate lots of filesystem-change notifications which Floe might try to process and fail on.

    auto const temp_path = ({
        auto s = temp_folder;
        // Files need a filename, whereas folders can just use the temp folder directly, there's no need to
        // create a subfolder for them.
        if (install_type == FileType::File) s = path::Join(scratch_arena, Array {s, config.filename});
        s;
    });

    if (install_type == FileType::File)
        TRY(ExtractFile(package, component.path, temp_path));
    else
        TRY(ExtractFolder(package, component.path, temp_path, scratch_arena, component.checksum_values));

    auto installed_name = config.filename;
    auto allow_overwrite = config.allow_overwrite;

    // If we've been requested to not overwrite _files_, we need to handle that before because Rename() always
    // overwrites files automatically. Doing this before is not ideal as it introduces a tiny window where
    // another process could create the file after we check and before we rename.
    if (!allow_overwrite && install_type == FileType::File)
        installed_name = TRY(FindNextNonExistentFilename(config.folder, installed_name, scratch_arena));

    ArrayList<char> full_dest {};
    Assign(full_dest, scratch_arena, config.folder);
    for (auto const _ : Range(50)) {
        Resize(full_dest, scratch_arena, config.folder.size);
        path::JoinAppend(full_dest, scratch_arena, installed_name);
        if (auto const rename_o = RetryWhileHeldOpen([&]() { return Rename(temp_path, full_dest); });
            rename_o.Succeeded()) {
            break;
        } else if (rename_o.Error() == FilesystemError::NotEmpty) {
            // The destination is a non-empty folder.
            if (allow_overwrite) {
                // Rather than overwrite files one-by-one (which will cause lots of filesystem events, and
                // potentially leave things in an incomplete state), we put the existing folder to one side
                // for a moment, install the new folder, and finally if that succeeds, move the old folder to
                // the Trash.

                // For moving aside the existing folder, we generate a unique, recognizable filename that will
                // be easy to spot in the Trash.
                String const existing_folder_path = ({
                    auto n = scratch_arena.Alloc<char>(full_dest.size + " (old-)"_s.size + 13);
                    usize pos = 0;
                    WriteAdvance(pos, n, full_dest);
                    WriteAdvance(pos, n, " (old-"_s);
                    auto const chars_written = IntToString(RandomU64(package.seed),
                                                           n.data + pos,
                                                           {.base = IntToStringOptions::Base::Base32});
                    ASSERT(chars_written <= 13);
                    pos += chars_written;
                    WriteAdvance(pos, n, ')');
                    n.size = pos;

                    n;
                });

                // Move the existing folder out of the way.
                TRY(RetryWhileHeldOpen([&]() { return Rename(full_dest, existing_folder_path); }));

                // The old folder is out of the way so we can now install the new component.
                if (auto const rename2_o = RetryWhileHeldOpen([&]() { return Rename(temp_path, full_dest); });
                    rename2_o.HasError()) {
                    // We failed to install the new files, try to restore the old files.
                    auto const _ =
                        RetryWhileHeldOpen([&]() { return Rename(existing_folder_path, full_dest); });

                    return rename2_o.Error();
                }

                // The new component is installed, let's try to trash the existing folder.
                if (auto const o = RetryWhileHeldOpen(
                        [&]() { return TrashFileOrDirectory(existing_folder_path, scratch_arena); });
                    o.HasError()) {
                    ErrorCodeOr<void> error = o.Error();

                    if (o.Error() == FilesystemError::NotSupported) {
                        // Trash is not supported, so just delete the existing folder.
                        if (auto const delete_outcome =
                                Delete(existing_folder_path,
                                       {
                                           .type = DeleteOptions::Type::DirectoryRecursively,
                                           .fail_if_not_exists = false,
                                       });
                            delete_outcome.HasError())
                            error = delete_outcome.Error();
                        else
                            error = k_success;
                    }

                    if (error.HasError()) {
                        // Try to restore the existing folder.
                        auto const _ =
                            RetryWhileHeldOpen([&]() { return Rename(existing_folder_path, full_dest); });

                        return error.Error();
                    }
                }

                break;
            } else {
                // Try a new name.
                installed_name =
                    TRY(FindNextNonExistentFilename(config.folder, installed_name, scratch_arena));
                continue;
            }
        } else if (rename_o.Error() == FilesystemError::PathIsAFile) {
            // The destination exists as a file. This can only happen with folder-to-file installs since
            // Rename() handles file-to-file overwrites automatically.

            if (allow_overwrite) {
                if (auto const trash_o = TrashFileOrDirectory(full_dest, scratch_arena);
                    trash_o.HasError() && trash_o.Error() == FilesystemError::NotSupported) {
                    TRY(Delete(full_dest,
                               {
                                   .type = DeleteOptions::Type::File,
                                   .fail_if_not_exists = false,
                               }));
                }

                // We have handled the overwrite case now, we don't want the next step to overwrite something
                // unrelated.
                allow_overwrite = false;
            }

            // We know this is a folder-to-file case, and we therefore don't want the final folder to have the
            // same name as original file (it would be strange to have a file extension for a folder).
            installed_name = path::Filename(component.path);

            continue;
        } else {
            // Other error.
            return rename_o.Error();
        }
    }

    // remove hidden
    TRY(WindowsSetFileAttributes(full_dest, k_nullopt));

    return ToOwnedSpan(full_dest, scratch_arena);
}

#define TRY_J(expression)                                                                                    \
    TRY_OR(expression, {                                                                                     \
        FormatAppend(job.error_buffer, job.arena, "{u}\n", error);                                           \
        return InstallJob::State::DoneError;                                                                 \
    })

static bool MirageIsInstalled() {
    if constexpr (IS_LINUX) return false; // Mirage wasn't available for Linux.

    Span<String const> possible_paths {};

    if constexpr (IS_MACOS) {
        static constexpr auto k_paths = Array {
            "/Library/Audio/Plug-Ins/VST/Mirage.vst"_s,
            "/Library/Audio/Plug-Ins/Components/FrozenPlain Mirage.component"_s,
        };
        possible_paths = k_paths;
    }

    if constexpr (IS_WINDOWS) {
        static constexpr auto k_paths = Array {
            "C:\\Program Files\\VSTPlugins\\mirage64.dll"_s,
            "C:\\Program Files\\Steinberg\\VSTPlugins\\mirage64.dll",
            "C:\\Program Files\\Common Files\\VST2\\mirage64.dll",
            "C:\\Program Files\\Common Files\\Steinberg\\VST2\\mirage64.dll",
        };
        possible_paths = k_paths;
    }

    for (auto const p : possible_paths)
        if (GetFileType(p).HasValue()) return true;

    return false;
}

// Roughly where a file is, without revealing the user's name or folder structure.
static String MacosFileLocationCategory(String path) {
    if (StartsWithSpan(path, "/Volumes/"_s)) return "external-volume"_s;

    constexpr auto k_users_prefix = "/Users/"_s;
    if (!StartsWithSpan(path, k_users_prefix)) return "outside-home"_s;
    auto const after_users = path.SubSpan(k_users_prefix.size);
    auto const username_size = Find(after_users, '/');
    if (!username_size) return "outside-home"_s;
    auto const within_home = after_users.SubSpan(*username_size + 1);

    struct Location {
        String prefix;
        String category;
    };
    static constexpr auto k_locations = ArrayT<Location>({
        {"Downloads/"_s, "downloads"_s},
        {"Desktop/"_s, "desktop"_s},
        {"Documents/"_s, "documents"_s},
        {"Music/"_s, "music"_s},
        {"Library/Mobile Documents/"_s, "icloud-drive"_s},
        {"Library/CloudStorage/"_s, "cloud-storage"_s},
    });
    for (auto const& location : k_locations)
        if (StartsWithSpan(within_home, location.prefix)) return location.category;

    return "home-other"_s;
}

[[maybe_unused]] static void HandleMacosPackageFileOpenError(InstallJob& job, ErrorCode error) {
    String cause {};
    if (error == FilesystemError::NotPermittedBySystem) {
        cause = "EPERM"_s;
        AppendSpan(job.error_buffer,
                   job.arena,
                   "macOS is stopping your DAW from opening files in this folder. Move the file to the "
                   "Music folder in your home folder, then try again.\n"_s);
    } else if (error == FilesystemError::AccessDenied) {
        cause = "EACCES"_s;
        AppendSpan(job.error_buffer,
                   job.arena,
                   "Your Mac user account isn't allowed to open this file. Try downloading it "
                   "again.\n"_s);
    } else {
        return;
    }

    auto const binary_path = CurrentBinaryPath(job.arena);
    ReportError(ErrorLevel::Warning,
                SourceLocationHash() + (u64)error.code,
                "macOS blocked opening a picked package file: {}, location: {}, process: {}",
                cause,
                MacosFileLocationCategory(job.path),
                binary_path.HasValue() ? path::Filename(binary_path.Value()) : "unknown"_s);
}

static InstallJob::State OpenPackageFile(InstallJob& job) {
    job.file_reader = TRY_OR(Reader::FromFile(job.path), {
        FormatAppend(job.error_buffer, job.arena, "Couldn't read file: {u}\n", error);
        if constexpr (IS_MACOS) HandleMacosPackageFileOpenError(job, error);
        return InstallJob::State::DoneError;
    });

    if (encrypted_package::HasEncryptedPackageExtension(job.path)) {
        job.is_encrypted = true;
        job.encrypted_header = TRY_OR(encrypted_package::ReadHeader(*job.file_reader), {
            FormatAppend(job.error_buffer, job.arena, "Couldn't open this package: {u}\n", error);
            return InstallJob::State::DoneError;
        });
        return InstallJob::State::AwaitingLicenseKey;
    }

    return InstallJob::State::Installing;
}

static InstallJob::State DoJobPhase1Impl(InstallJob& job) {
    job.reader = PackageReader {.zip_file_reader = *job.file_reader};

    TRY_J(ReaderInit(*job.reader));

    PackageComponentIndex it {};
    bool user_input_needed = false;
    u32 num_components = 0;
    constexpr u32 k_max_components = 4000;
    for (; num_components < k_max_components; ++num_components) {
        if (job.abort.Load(LoadMemoryOrder::Acquire)) {
            AppendSpan(job.error_buffer, job.arena, "aborted\n");
            return InstallJob::State::DoneError;
        }

        auto const component = TRY_J(IteratePackageComponents(*job.reader, it, job.arena));
        if (!component) break; // No more folders.

        ComponentInstallConfig install_config {};
        ExistingInstalledComponent existing_check {};

        switch (component->type) {
            case package::ComponentType::Library: {
                ASSERT(component->library);
                sample_lib_server::RequestScanningOfUnscannedFolders(job.sample_lib_server);

                auto const succeed =
                    sample_lib_server::WaitIfLibrariesAreScanning(job.sample_lib_server, 120u * 1000);
                if (!succeed) {
                    ReportError(ErrorLevel::Error,
                                SourceLocationHash(),
                                "timed out waiting for sample libraries to be scanned");
                    return InstallJob::State::DoneError;
                }

                auto existing_lib =
                    sample_lib_server::FindLibraryRetained(job.sample_lib_server, component->library->id);
                DEFER { existing_lib.Release(); };
                LogDebug(ModuleName::Package,
                         "Checking existing installation of library {}, server returned {}",
                         component->library->id,
                         existing_lib ? "true" : "false");

                existing_check =
                    TRY_J(LibraryCheckExistingInstallation(*component,
                                                           existing_lib ? &*existing_lib : nullptr,
                                                           job.arena));
                LogDebug(ModuleName::Package,
                         "Existing installation status: installed={}, version_difference={}, "
                         "modified_since_installed={}",
                         existing_check.installed,
                         existing_check.version_difference,
                         existing_check.modified_since_installed);

                if (existing_lib) {
                    auto const path = existing_lib->file_format_specifics.tag == sample_lib::FileFormat::Mdata
                                          ? existing_lib->path
                                          : *path::Directory(existing_lib->path);
                    install_config = {
                        .filename = job.arena.Clone(path::Filename(path)),
                        .folder = job.arena.Clone(*path::Directory(path)),
                        .allow_overwrite = ({
                            bool allow = true; // Should we need to update, we allow overwriting.

                            if (existing_lib->file_format_specifics.tag == sample_lib::FileFormat::Mdata &&
                                component->library->file_format_specifics.tag ==
                                    sample_lib::FileFormat::Lua) {
                                // When upgrading from a Mirage library to a Lua library, we don't want to
                                // overwrite it if Mirage is still installed because it would break Mirage's
                                // usage of the library.
                                if (MirageIsInstalled()) allow = false;
                            }

                            allow;
                        }),
                    };
                } else {
                    install_config = {
                        .filename = path::Filename(component->path),
                        .folder = job.install_folders[ToInt(ComponentType::Library)],
                        .allow_overwrite = false,
                    };
                }

                break;
            }
            case package::ComponentType::Presets: {
                StartScanningIfNeeded(job.preset_server);
                auto const succeed = WaitIfFoldersAreScanning(job.preset_server, 120u * 1000);
                if (!succeed) {
                    ReportError(ErrorLevel::Error,
                                SourceLocationHash(),
                                "timed out waiting for presets folders to be scanned");
                    return InstallJob::State::DoneError;
                }

                ArenaStartingFixed<4000> scratch_arena {PageAllocator::Instance()};

                auto const [snapshot, handle] = BeginReadFolders(job.preset_server, scratch_arena);
                DEFER { EndReadFolders(job.preset_server, handle); };

                bool matched = false;

                if (component->preset_bank) {
                    ASSERT(component->preset_bank->id != k_misc_bank_id);

                    for (auto const [index, listing] : Enumerate(snapshot.banks)) {
                        auto const existing_bank = PresetBankAtNode(listing->node);
                        ASSERT(existing_bank);
                        auto const path = *FolderPath(&listing->node, scratch_arena);

                        if (existing_bank->id == component->preset_bank->id) {
                            existing_check = {
                                .installed = true,
                                .version_difference = ({
                                    VersionDifference d {};
                                    if (existing_bank->revision == component->preset_bank->revision)
                                        d = VersionDifference::Equal;
                                    else if (existing_bank->revision < component->preset_bank->revision)
                                        d = VersionDifference::InstalledIsOlder;
                                    else
                                        d = VersionDifference::InstalledIsNewer;
                                    d;
                                }),
                                .modified_since_installed = ({
                                    ModifiedSinceInstalled m {};

                                    if (auto const o = ReadEntireFile(
                                            path::Join(scratch_arena, Array {path, k_checksums_file}),
                                            scratch_arena);
                                        !o.HasError()) {
                                        if (auto const stored_checksums =
                                                ParseChecksumFile(o.Value(), scratch_arena);
                                            stored_checksums.HasValue()) {

                                            auto actual_checksums =
                                                TRY_J(ChecksumsForFolder(path, scratch_arena, scratch_arena));
                                            actual_checksums.RemoveIf([](auto const& key, auto const&) {
                                                return key == k_checksums_file;
                                            });

                                            switch (
                                                CompareChecksums(stored_checksums.Value(),
                                                                 actual_checksums,
                                                                 {
                                                                     .test_table_allowed_extra_files = true,
                                                                 })) {
                                                case CompareChecksumsResult::Same: {
                                                    m = ModifiedSinceInstalled::Unmodified;
                                                    break;
                                                }
                                                case CompareChecksumsResult::SameButHasExtraFiles: {
                                                    m = ModifiedSinceInstalled::UnmodifiedButFilesAdded;
                                                    break;
                                                }
                                                case CompareChecksumsResult::Differ: {
                                                    m = ModifiedSinceInstalled::Modified;
                                                    break;
                                                }
                                            }
                                        } else {
                                            // The checksum file is badly formatted, which presumably means it
                                            // was modified.
                                            m = ModifiedSinceInstalled::Modified;
                                        }
                                    } else {
                                        // We couldn't read the existing checksum (maybe it doesn't exist).
                                        m = ModifiedSinceInstalled::MaybeModified;
                                    }
                                    m;
                                }),
                            };
                            install_config = {
                                .filename = job.arena.Clone(path::Filename(path)),
                                .folder = job.arena.Clone(*path::Directory(path)),
                                .allow_overwrite = ({
                                    bool allow = true;

                                    if (HasNestedBank(listing->node))
                                        allow = false;
                                    else if (MirageIsInstalled())
                                        // Disallow overwriting Mirage presets if Mirage is in use.
                                        ForEachNode(
                                            const_cast<FolderNode*>(&listing->node),
                                            [&allow](FolderNode* n) {
                                                if (!allow) return;
                                                if (auto l = n->user_data.As<PresetFolderListing const>()) {
                                                    if (l->folder) {
                                                        for (auto const& p : l->folder->presets) {
                                                            if (p.file_format == PresetFormat::Mirage) {
                                                                allow = false;
                                                                break;
                                                            }
                                                        }
                                                    }
                                                }
                                            });

                                    allow;
                                }),
                            };
                            matched = true;
                            break;
                        }
                    }
                } else {
                    // The incoming presets are not a bank. Let's just scan the currently installed banks to
                    // find an exact match of the files (ignoring folder structure), in which case we can say
                    // it's already installed.
                    for (auto const [index, listing] : Enumerate(snapshot.banks)) {
                        auto const existing_bank = PresetBankAtNode(listing->node);
                        ASSERT(existing_bank);
                        auto const path = *FolderPath(&listing->node, scratch_arena);

                        if (CompareChecksums(component->checksum_values,
                                             TRY_J(ChecksumsForFolder(path, scratch_arena, scratch_arena)),
                                             {
                                                 .ignore_path_nesting = true,
                                                 .test_table_allowed_extra_files = true,
                                             }) != CompareChecksumsResult::Differ) {
                            // We have found all the component's files exactly. They might have a different
                            // folder nesting structure, and it might contain more folders but we still say
                            // the component is fully installed.
                            existing_check = {
                                .installed = true,
                                .version_difference = VersionDifference::Equal,
                                .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                            };
                            install_config = {}; // Irrelevant.
                            matched = true;
                            break;
                        }
                    }
                }

                if (!matched) {
                    // We cannot find an installed bank matching our existing one.
                    existing_check = {
                        .installed = false,
                    };
                    install_config = {
                        .filename = path::Filename(component->path),
                        .folder = job.install_folders[ToInt(ComponentType::Presets)],
                        .allow_overwrite = false,
                    };
                }

                break;
            }
            case package::ComponentType::Count: PanicIfReached();
        }

        if (UserInputIsRequired(existing_check)) user_input_needed = true;

        auto& job_component =
            *PLACEMENT_NEW(job.components.PrependUninitialised(job.arena)) InstallJob::Component {
                .component = *component,
                .existing_installation_status = existing_check,
                .user_decision = InstallJob::UserDecision::Unknown,
                .install_config = install_config,
            };
        if (UserInputIsRequired(existing_check))
            job_component.user_decision = DefaultUserDecision(job_component);
    }

    if (num_components == k_max_components) {
        AppendSpan(job.error_buffer, job.arena, "too many components in package\n");
        return InstallJob::State::DoneError;
    }

    if (user_input_needed) return InstallJob::State::AwaitingUserInput;

    return InstallJob::State::Installing;
}

static String FirstPresetAlphabetically(Component const& component) {
    String first {};
    for (auto const& [relative_path, _, _] : component.checksum_values) {
        if (!PresetFormatFromPath(relative_path)) continue;
        if (!first.size || CompareCaseInsensitiveAscii(relative_path, first) < 0) first = relative_path;
    }
    return first;
}

static InstallJob::State DoJobPhase2Impl(InstallJob& job) {
    for (auto& component : job.components) {
        if (job.abort.Load(LoadMemoryOrder::Acquire)) {
            AppendSpan(job.error_buffer, job.arena, "aborted\n");
            return InstallJob::State::DoneError;
        }

        if (NoInstallationRequired(component.existing_installation_status)) continue;

        if (UserInputIsRequired(component.existing_installation_status)) {
            switch (component.user_decision) {
                case InstallJob::UserDecision::Skip: continue;
                case InstallJob::UserDecision::InstallCopy:
                    component.install_config.allow_overwrite = false;
                    component.install_config.folder = job.install_folders[ToInt(component.component.type)];
                    break;
                case InstallJob::UserDecision::Overwrite:
                    component.install_config.allow_overwrite = true;
                    break;
                case InstallJob::UserDecision::Unknown: PanicIfReached();
            }
        }

        {
            auto install_outcome =
                ReaderInstallComponent(*job.reader, component.component, component.install_config, job.arena);

            auto const default_folder = job.install_folders[ToInt(component.component.type)];
            if (install_outcome.HasError() &&
                (install_outcome.Error() == FilesystemError::AccessDenied ||
                 install_outcome.Error() == FilesystemError::NotPermittedBySystem) &&
                !path::Equal(component.install_config.folder, default_folder)) {
                // We were probably trying to update an existing installation in-place in a folder we don't
                // have permission to write to - such as Mirage's old admin-created libraries folder. Install
                // to the configured location instead; the servers will prefer the higher-revision version.
                component.install_config = {
                    .filename = path::Filename(component.component.path),
                    .folder = default_folder,
                    .allow_overwrite = false,
                };
                component.installed_to_fallback_folder = true;
                install_outcome = ReaderInstallComponent(*job.reader,
                                                         component.component,
                                                         component.install_config,
                                                         job.arena);
            }

            component.installed_path = TRY_J(install_outcome);
        }

        switch (component.component.type) {
            case ComponentType::Library: {
                // The sample library server should receive filesystem-events about the move and rescan
                // automatically. But the timing of filesystem events is not reliable. As we already know that
                // the folder has changed, we can issue a rescan immediately. This way, the changes will be
                // reflected sooner.
                sample_lib_server::RescanFolder(job.sample_lib_server, component.install_config.folder);
                break;
            }
            case ComponentType::Presets: {
                RescanFolder(job.preset_server, component.install_config.folder);

                if (auto const& bank = component.component.preset_bank) {
                    auto const default_preset = bank->default_preset.size
                                                    ? bank->default_preset
                                                    : FirstPresetAlphabetically(component.component);
                    if (default_preset.size) {
                        auto const path =
                            path::Join(job.arena, Array {component.installed_path, default_preset});
                        if (GetFileType(path).ValueOr(FileType::Directory) == FileType::File)
                            component.suggested_default_preset_path = path;
                    }
                }
                break;
            }
            case ComponentType::Count: PanicIfReached();
        }
    }

    return InstallJob::State::DoneSuccess;
}

#undef TRY_J

// ==========================================================================================================
//
//       _       _                _____ _____
//      | |     | |         /\   |  __ \_   _|
//      | | ___ | |__      /  \  | |__) || |
//  _   | |/ _ \| '_ \    / /\ \ |  ___/ | |
// | |__| | (_) | |_) |  / ____ \| |    _| |_
//  \____/ \___/|_.__/  /_/    \_\_|   |_____|
//
//
// ==========================================================================================================

InstallJob* CreateInstallJob(Arena& arena, CreateJobOptions opts) {
    ASSERT(path::IsAbsolute(opts.package_path));
    for (auto const& f : opts.install_folders)
        ASSERT(path::IsAbsolute(f));
    auto j = arena.NewUninitialised<InstallJob>();
    PLACEMENT_NEW(j)
    InstallJob {
        .arena = arena,
        .path = arena.Clone(opts.package_path),
        .install_folders = ({
            Array<String, ToInt(ComponentType::Count)> f;
            for (auto const i : Range(ToInt(ComponentType::Count)))
                f[i] = arena.Clone(opts.install_folders[i]);
            f;
        }),
        .sample_lib_server = opts.sample_lib_server,
        .preset_server = opts.preset_server,
        .error_buffer = {},
        .components = {},
    };
    return j;
}

void DestroyInstallJob(InstallJob* job) {
    ASSERT(job);
    ASSERT(job->state.Load(LoadMemoryOrder::Acquire) != InstallJob::State::Installing);
    if (job->thread.Joinable()) job->thread.Join(); // It has set the state, so it's about to return.
    if (job->reader) package::ReaderDeinit(*job->reader);
    if (job->decrypting_reader) encrypted_package::DestroyDecryptingReader(*job->decrypting_reader);
    job->~InstallJob();
}

void DoJobPhase2(InstallJob& job);

// The rest of phase 1, then phase 2 if nothing is needed from the user.
static void DoJobFromOpenedPackage(InstallJob& job) {
    auto const result = DoJobPhase1Impl(job);
    LogDebug(ModuleName::Package, "DoJobPhase1 finished with state: {}", result);
    if (result != InstallJob::State::Installing) {
        job.state.Store(result, StoreMemoryOrder::Release);
        return;
    }

    DoJobPhase2(job);
}

// The whole of a job runs on its own thread rather than on the thread pool: it waits for folder scans, which
// themselves need the pool's workers.
// [main thread]
static void RunOnJobThread(InstallJob& job, void (*work)(InstallJob& job)) {
    ASSERT_EQ(job.state.Load(LoadMemoryOrder::Acquire), InstallJob::State::Installing);
    if (job.thread.Joinable()) job.thread.Join(); // It has set the state, so it's about to return.
    job.thread.Start(
        [&job, work]() {
            try {
                work(job);
            } catch (PanicException) {
                AppendSpan(job.error_buffer, job.arena, "fatal error\n");
                job.state.Store(InstallJob::State::DoneError, StoreMemoryOrder::Release);
            }
        },
        "pkg-instll-job");
}

// Run this and then check the 'state' variable. You might need to ask the user a question on the main thread
// and then call OnAllUserInputReceived or OnLicenseKeyReceived.
// [worker thread (probably)]
void DoJobPhase1(InstallJob& job) {
    ASSERT_EQ(job.state.Load(LoadMemoryOrder::Acquire), InstallJob::State::Installing);

    // Open the file and detect encryption. This may return AwaitingLicenseKey.
    auto result = OpenPackageFile(job);
    if (result != InstallJob::State::Installing) {
        LogDebug(ModuleName::Package, "DoJobPhase1 finished with state: {}", result);
        job.state.Store(result, StoreMemoryOrder::Release);
        return;
    }

    DoJobFromOpenedPackage(job);
}

// [worker thread (probably)]
void DoJobPhase2(InstallJob& job) {
    ASSERT_EQ(job.state.Load(LoadMemoryOrder::Acquire), InstallJob::State::Installing);
    auto const result = DoJobPhase2Impl(job);
    job.state.Store(result, StoreMemoryOrder::Release);
}

// Complete a job that was started but needed user input.
// [main thread]
void OnAllUserInputReceived(InstallJob& job) {
    ASSERT_EQ(job.state.Load(LoadMemoryOrder::Acquire), InstallJob::State::AwaitingUserInput);
    for (auto& component : job.components)
        if (UserInputIsRequired(component.existing_installation_status))
            ASSERT(component.user_decision != InstallJob::UserDecision::Unknown);

    job.state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);
    RunOnJobThread(job, DoJobPhase2);
}

// Set up decryption from a license payload whose key has already been verified against this package
// (via VerifyContentKey) and resume installation on the job's thread. Returns false and fills
// error_buffer if the decrypting reader could not be created.
// [main thread]
static bool ResumeWithMatchedLicense(InstallJob& job, license::LicensePayload const& payload) {
    CopyMemory(job.package_key.data, payload.package_key.data, encrypted_package::k_key_size);
    AssignTruncating(job.license_email, payload.email);

    // Move the raw file reader aside (DecryptingReader needs it to stay alive)
    job.encrypted_file_reader = Move(job.file_reader);

    // Set up the decrypting reader and a transparent Reader wrapper
    auto dr_result = encrypted_package::CreateDecryptingReader(*job.encrypted_file_reader,
                                                               *job.encrypted_header,
                                                               job.package_key,
                                                               job.arena);
    if (dr_result.HasError()) {
        job.file_reader = Move(job.encrypted_file_reader);
        Clear(job.error_buffer);
        FormatAppend(job.error_buffer, job.arena, "Couldn't unlock this package: {u}", dr_result.Error());
        return false;
    }
    job.decrypting_reader = dr_result.Value();

    // Replace file_reader with a decrypting wrapper so Phase 1 reads decrypted ZIP data
    job.file_reader = encrypted_package::ReaderFromDecryptingReader(*job.decrypting_reader);

    // Resume: component iteration then extraction.
    job.state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);
    RunOnJobThread(job, DoJobFromOpenedPackage);
    return true;
}

bool OnLicenseKeyReceived(InstallJob& job) {
    ASSERT_EQ(job.state.Load(LoadMemoryOrder::Acquire), InstallJob::State::AwaitingLicenseKey);
    ASSERT(job.encrypted_header.HasValue());

    // Verify the license
    auto const license_result = license::ParseAndVerify(job.pasted_license_text);
    if (license_result.HasError()) {
        LogInfo(ModuleName::Package, "license key rejected: {}", license_result.Error());
        Clear(job.error_buffer);
        FormatAppend(job.error_buffer,
                     job.arena,
                     "This license key isn't valid. Check that it was copied in full.");
        return false;
    }

    auto const& payload = license_result.Value();

    // Verify the content key matches this package
    if (encrypted_package::VerifyContentKey(*job.file_reader, *job.encrypted_header, payload.package_key)
            .HasError()) {
        Clear(job.error_buffer);
        FormatAppend(job.error_buffer, job.arena, "This license key isn't for this package.");
        return false;
    }

    return ResumeWithMatchedLicense(job, payload);
}

u32 ApplyCombinedLicenseKeys(InstallJobs& jobs, String combined_license_text) {
    ArenaStartingFixed<8192> arena {PageAllocator::Instance()};
    auto const payloads = license::ParseAndVerifyAll(combined_license_text, arena);

    u32 num_activated = 0;
    for (auto& managed : jobs) {
        auto& job = *managed.job;
        if (job.state.Load(LoadMemoryOrder::Acquire) != InstallJob::State::AwaitingLicenseKey) continue;

        bool matched = false;
        for (auto const& payload : payloads) {
            if (encrypted_package::VerifyContentKey(*job.file_reader,
                                                    *job.encrypted_header,
                                                    payload.package_key)
                    .HasError())
                continue;
            Clear(job.error_buffer);
            if (ResumeWithMatchedLicense(job, payload)) ++num_activated;
            matched = true;
            break;
        }

        if (!matched) {
            Clear(job.error_buffer);
            if (payloads.size == 0)
                FormatAppend(job.error_buffer, job.arena, "That file doesn't contain a valid license key.");
            else
                FormatAppend(job.error_buffer, job.arena, "That license file isn't for this package.");
        }
    }

    return num_activated;
}

// [threadsafe]
String TypeOfActionTaken(ExistingInstalledComponent existing_installation_status,
                         InstallJob::UserDecision user_decision) {
    if (!existing_installation_status.installed) return "installed";

    if (UserInputIsRequired(existing_installation_status)) {
        switch (user_decision) {
            case InstallJob::UserDecision::Unknown: PanicIfReached();
            case InstallJob::UserDecision::Overwrite: {
                if (existing_installation_status.version_difference == VersionDifference::InstalledIsOlder)
                    return "updated";
                else
                    return "replaced";
            }
            case InstallJob::UserDecision::InstallCopy: return "installed as copy";
            case InstallJob::UserDecision::Skip: return "skipped";
        }
    }

    if (NoInstallationRequired(existing_installation_status)) {
        if (existing_installation_status.version_difference == VersionDifference::InstalledIsNewer) {
            return "newer version already installed";
        } else {
            ASSERT(existing_installation_status.installed);
            return "already installed";
        }
    }

    if (existing_installation_status.installed &&
        existing_installation_status.version_difference == VersionDifference::InstalledIsOlder &&
        existing_installation_status.modified_since_installed == ModifiedSinceInstalled::Unmodified) {
        return "updated";
    }

    PanicIfReached();
}

// [main-thread]
String TypeOfActionTaken(InstallJob::Component const& component) {
    if (component.installed_to_fallback_folder)
        return "installed as copy (existing version's folder was not writable)";
    return TypeOfActionTaken(component.existing_installation_status, component.user_decision);
}

// ==========================================================================================================
//
//       _       _       _      _     _              _____ _____
//      | |     | |     | |    (_)   | |       /\   |  __ \_   _|
//      | | ___ | |__   | |     _ ___| |_     /  \  | |__) || |
//  _   | |/ _ \| '_ \  | |    | / __| __|   / /\ \ |  ___/ | |
// | |__| | (_) | |_) | | |____| \__ \ |_   / ____ \| |    _| |_
//  \____/ \___/|_.__/  |______|_|___\__| /_/    \_\_|   |_____|
//
// ==========================================================================================================

// [main thread]
void AddJob(InstallJobs& jobs, CreateJobOptions const& options) {
    ASSERT(!jobs.Full());
    ASSERT(g_is_logical_main_thread);

    auto job = jobs.AppendUninitialised();
    PLACEMENT_NEW(job) ManagedInstallJob();
    job->job = CreateInstallJob(job->arena, options);

    RunOnJobThread(*job->job, DoJobPhase1);
}

// [main thread]
void AddJob(InstallJobs& jobs,
            String package_path,
            prefs::Preferences& prefs,
            FloePaths const& paths,
            sample_lib_server::Server& sample_library_server,
            PresetServer& preset_server) {
    AddJob(jobs,
           CreateJobOptions {
               .package_path = package_path,
               .install_folders = ({
                   Array<String, ToInt(ComponentType::Count)> fs;
                   fs[ToInt(ComponentType::Library)] =
                       prefs::GetString(prefs,
                                        InstallLocationDescriptor(paths, prefs, ScanFolderType::Libraries));
                   fs[ToInt(ComponentType::Presets)] =
                       prefs::GetString(prefs,
                                        InstallLocationDescriptor(paths, prefs, ScanFolderType::Presets));
                   fs;
               }),
               .sample_lib_server = sample_library_server,
               .preset_server = preset_server,
           });
}

// [main thread]
InstallJobs::Iterator RemoveJob(InstallJobs& jobs, InstallJobs::Iterator it) {
    ASSERT(g_is_logical_main_thread);
    auto const state = it->job->state.Load(LoadMemoryOrder::Acquire);
    ASSERT(state == InstallJob::State::DoneError || state == InstallJob::State::DoneSuccess ||
           state == InstallJob::State::DoneCancelled);

    return jobs.Remove(it);
}

// Stalls until all jobs are done.
// [main thread]
void ShutdownJobs(InstallJobs& jobs) {
    ASSERT(g_is_logical_main_thread);
    if (jobs.Empty()) return;

    for (auto& j : jobs)
        j.job->abort.Store(true, StoreMemoryOrder::Release);

    for (auto& j : jobs)
        if (j.job->thread.Joinable()) j.job->thread.Join();

    jobs.RemoveAll();
}

// ==========================================================================================================
// Tests
// ==========================================================================================================

enum class LibFolder : u8 { Regular, Extra };

static MutableString FullTestLibraryPath(tests::Tester& tester, LibFolder folder, String lib_folder_name) {
    return path::Join(tester.scratch_arena,
                      Array {tests::TestFilesFolder(tester),
                             ({
                                 String f;
                                 switch (folder) {
                                     case LibFolder::Regular: f = tests::k_libraries_test_files_subdir; break;
                                     case LibFolder::Extra:
                                         f = tests::k_extra_libraries_test_files_subdir;
                                         break;
                                 }
                                 f;
                             }),
                             lib_folder_name});
}

static String TestPresetsFolder(tests::Tester& tester) {
    return path::Join(tester.scratch_arena,
                      Array {tests::TestFilesFolder(tester), tests::k_preset_test_files_subdir});
}

static ErrorCodeOr<sample_lib::Library*>
LoadTestLibrary(tests::Tester& tester, LibFolder folder, String lib_subpath) {
    auto const format = sample_lib::DetermineFileFormat(lib_subpath);
    if (!format.HasValue()) {
        tester.log.Error("Unknown file format for '{}'", lib_subpath);
        return ErrorCode {PackageError::InvalidLibrary};
    }

    auto const path = FullTestLibraryPath(tester, folder, lib_subpath);
    auto reader = TRY(Reader::FromFile(path));
    auto lib_outcome =
        sample_lib::Read(reader, format.Value(), path, tester.scratch_arena, tester.scratch_arena);

    if (lib_outcome.HasError()) {
        tester.log.Error("Failed to read library from test lua file: {}", lib_outcome.Error().message);
        return lib_outcome.Error().code;
    }
    auto lib = lib_outcome.ReleaseValue();
    return lib;
}

static ErrorCodeOr<Span<u8 const>>
CreateValidTestPackage(tests::Tester& tester, LibFolder folder, String lib_subpath, bool include_presets) {
    AllocatingWriter zip_data {tester.scratch_arena};
    auto package = WriterCreate(zip_data.writer);
    DEFER { WriterDestroy(package); };

    auto lib = TRY(LoadTestLibrary(tester, folder, lib_subpath));
    TRY(WriterAddLibrary(package, *lib, tester.scratch_arena, "tester"));

    if (include_presets)
        TRY(WriterAddPresetsFolder(package, TestPresetsFolder(tester), tester.scratch_arena, "tester"));

    WriterFinalise(package);
    return zip_data.ToOwnedSpan();
}

static ErrorCodeOr<void> PrintDirectory(tests::Tester& tester, String dir, String heading) {
    auto it = TRY(dir_iterator::RecursiveCreate(tester.scratch_arena, dir, {}));
    DEFER { dir_iterator::Destroy(it); };

    tester.log.Debug("{} Contents of '{}':", heading, dir);
    while (auto const entry = TRY(dir_iterator::Next(it, tester.scratch_arena)))
        tester.log.Debug("  {}", entry->subpath);

    return k_success;
}

struct TestOptions {
    String test_name;
    String destination_folder;
    String package_path;
    sample_lib_server::Server& sample_lib_server;
    PresetServer& preset_server;

    InstallJob::State expected_state;

    ExistingInstalledComponent expected_library_status;
    String expected_library_action;
    Optional<InstallJob::UserDecision> library_user_decision;

    ExistingInstalledComponent expected_presets_status;
    String expected_presets_action;
};

static ErrorCodeOr<void> Test(tests::Tester& tester, TestOptions options) {
    CAPTURE(options.test_name);

    auto job =
        CreateInstallJob(tester.scratch_arena,
                         {
                             .package_path = options.package_path,
                             .install_folders = {options.destination_folder, options.destination_folder},
                             .sample_lib_server = options.sample_lib_server,
                             .preset_server = options.preset_server,
                         });
    DEFER { DestroyInstallJob(job); };

    DoJobPhase1(*job);

    CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), options.expected_state);

    for (auto& comp : job->components) {
        switch (comp.component.type) {
            case ComponentType::Library:
                CHECK_EQ(comp.existing_installation_status, options.expected_library_status);

                if (options.library_user_decision) {
                    CHECK(UserInputIsRequired(comp.existing_installation_status));
                    comp.user_decision = *options.library_user_decision;
                }

                break;

            case ComponentType::Presets:
                CHECK_EQ(comp.existing_installation_status, options.expected_presets_status);
                break;

            case ComponentType::Count: PanicIfReached();
        }
    }

    if (options.expected_state == InstallJob::State::AwaitingUserInput) {
        job->state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);
        DoJobPhase2(*job);

        for (auto& comp : job->components)
            if (comp.component.type == ComponentType::Library)
                CHECK_EQ(TypeOfActionTaken(comp), options.expected_library_action);
            else
                CHECK_EQ(TypeOfActionTaken(comp), options.expected_presets_action);
    }

    if (options.expected_state != InstallJob::State::DoneError) {
        CHECK(job->error_buffer.size == 0);
        if (job->error_buffer.size > 0) tester.log.Error("Unexpected errors: {}", job->error_buffer);
    }

    TRY(PrintDirectory(tester,
                       options.destination_folder,
                       Format(tester.scratch_arena, "Post {}", options.test_name)));

    return k_success;
}

String
CreatePackageZipFile(tests::Tester& tester, LibFolder folder, String lib_subpath, bool include_presets) {
    auto const zip_data = ({
        auto o = package::CreateValidTestPackage(tester, folder, lib_subpath, include_presets);
        REQUIRE(!o.HasError());
        o.ReleaseValue();
    });
    CHECK_NEQ(zip_data.size, 0uz);

    auto const zip_path = tests::TempFilename(tester);
    REQUIRE(!WriteFile(zip_path, zip_data).HasError());

    return zip_path;
}

TEST_CASE(TestPackageInstallationUpdatePresets) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});
    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server server {thread_pool, destination_folder, error_notif};
    PresetServer preset_server {
        .error_notifications = error_notif,
    };

    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    constexpr String k_presets_folder_name = "my-presets";

    auto const create_zip_file =
        [&](String filename, u32 version, String default_preset = {}) -> ErrorCodeOr<String> {
        AllocatingWriter data {tester.scratch_arena};
        auto package = WriterCreate(data.writer);
        DEFER { WriterDestroy(package); };

        auto const folder =
            (String)path::Join(tester.scratch_arena,
                               Array {tests::TempFolderUnique(tester), k_presets_folder_name});
        TRY(CreateDirectory(folder, {.create_intermediate_directories = false}));
        TRY(CopyFile(
            path::Join(tester.scratch_arena,
                       Array {tests::TestFilesFolder(tester), tests::k_preset_test_files_subdir, filename}),
            path::Join(tester.scratch_arena, Array {folder, filename}),
            ExistingDestinationHandling::Fail));
        TRY(WriteFile(
            path::Join(tester.scratch_arena, Array {folder, k_preset_bank_filename}),
            Format(tester.scratch_arena,
                   "revision = {}\n"_s
                   "id = org.floe-audio.test\n"
                   "{}",
                   version,
                   default_preset.size
                       ? (String)Format(tester.scratch_arena, "default_preset = {}\n", default_preset)
                       : ""_s)));
        TRY(WriterAddPresetsFolder(package, folder, tester.scratch_arena, "tester"));

        WriterFinalise(package);

        auto const zip = tests::TempFilename(tester);
        TRY(WriteFile(zip, data.Written()));
        return zip;
    };

    constexpr String k_preset_filename_v1 = "sine.floe-preset";
    constexpr String k_preset_filename_v2 = "generic-test-1.mirage-phoenix";
    auto const zip_path_v1 = TRY(create_zip_file(k_preset_filename_v1, 1));
    auto const zip_path_v2 = TRY(create_zip_file(k_preset_filename_v2, 2));

    CreateJobOptions job_opts {
        .package_path = zip_path_v1,
        .install_folders = {destination_folder, destination_folder},
        .sample_lib_server = server,
        .preset_server = preset_server,
    };

    auto const installed_dir =
        (String)path::Join(tester.scratch_arena, Array {destination_folder, k_presets_folder_name});
    auto const installed_file_v1 =
        path::Join(tester.scratch_arena, Array {installed_dir, k_preset_filename_v1});
    auto const installed_file_v2 =
        path::Join(tester.scratch_arena, Array {installed_dir, k_preset_filename_v2});

    // Install version 1.
    {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(!comp.existing_installation_status.installed);

        CHECK_EQ(TRY(GetFileType(installed_dir)), FileType::Directory);
        CHECK_EQ(TRY(GetFileType(installed_file_v1)), FileType::File);
    }

    SUBCASE("same bank does nothing") {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);
        CHECK_EQ(comp.existing_installation_status.modified_since_installed,
                 ModifiedSinceInstalled::Unmodified);
        CHECK_EQ(comp.existing_installation_status.version_difference, VersionDifference::Equal);

        CHECK_EQ(TRY(GetFileType(installed_file_v1)), FileType::File);
    }

    // Now we test the various cases of installing verison 2.
    job_opts.package_path = zip_path_v2;

    SUBCASE("updates automatically when unmodified") {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);

        CHECK_EQ(TRY(GetFileType(installed_dir)), FileType::Directory);
        CHECK_EQ(TRY(GetFileType(installed_file_v2)), FileType::File);
        CHECK(GetFileType(installed_file_v1).HasError());
    }

    SUBCASE("modified file requires user input") {
        auto state = TRY(LoadPresetFile(installed_file_v1, tester.scratch_arena));
        state.inst_ids[0] =
            sample_lib::InstrumentId {.library = sample_lib::HashLibraryIdStringWithoutRegistration("foo"_s),
                                      .inst_id = "bar"};
        TRY(SavePresetFile(installed_file_v1, state, false));

        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);

        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::AwaitingUserInput);
        auto& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);
        CHECK_EQ(comp.existing_installation_status.modified_since_installed,
                 ModifiedSinceInstalled::Modified);
        CHECK_EQ(comp.existing_installation_status.version_difference, VersionDifference::InstalledIsOlder);

        comp.user_decision = InstallJob::UserDecision::Skip;
        job->state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);
        DoJobPhase2(*job);
    }

    SUBCASE("extra file added requires user input") {
        auto const extra_file = path::Join(tester.scratch_arena, Array {installed_dir, "file.txt"});
        TRY(WriteFile(extra_file, ""_s));
        RescanFolder(preset_server, installed_dir);

        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::AwaitingUserInput);
        auto& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);
        CHECK_EQ(comp.existing_installation_status.modified_since_installed,
                 ModifiedSinceInstalled::UnmodifiedButFilesAdded);
        CHECK_EQ(comp.existing_installation_status.version_difference, VersionDifference::InstalledIsOlder);

        SUBCASE("overwrite") { comp.user_decision = InstallJob::UserDecision::Overwrite; }
        SUBCASE("skip") { comp.user_decision = InstallJob::UserDecision::Skip; }
        SUBCASE("install copy") { comp.user_decision = InstallJob::UserDecision::InstallCopy; }

        job->state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);
        DoJobPhase2(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        CHECK_EQ(TRY(GetFileType(installed_dir)), FileType::Directory);

        TRY(PrintDirectory(tester, destination_folder, "installed"));

        switch (comp.user_decision) {
            case InstallJob::UserDecision::Unknown: PanicIfReached();
            case InstallJob::UserDecision::Overwrite: {
                CHECK_EQ(TRY(GetFileType(installed_file_v2)), FileType::File);
                CHECK(GetFileType(installed_file_v1).HasError());
                CHECK(GetFileType(extra_file).HasError());
                break;
            }
            case InstallJob::UserDecision::Skip: {
                CHECK_EQ(TRY(GetFileType(installed_file_v1)), FileType::File);
                CHECK_EQ(TRY(GetFileType(extra_file)), FileType::File);
                break;
            }
            case InstallJob::UserDecision::InstallCopy: {
                CHECK_EQ(TRY(GetFileType(installed_file_v1)), FileType::File);
                CHECK_EQ(TRY(GetFileType(extra_file)), FileType::File);

                auto const separate_dir = (String)Format(tester.scratch_arena, "{} (2)", installed_dir);
                auto const separate_file =
                    path::Join(tester.scratch_arena, Array {separate_dir, k_preset_filename_v2});
                CHECK_EQ(TRY(GetFileType(separate_dir)), FileType::Directory);
                CHECK_EQ(TRY(GetFileType(separate_file)), FileType::File);
                break;
            }
        }
    }

    return k_success;
}

TEST_CASE(TestPackageInstallationDefaultPresetSuggestion) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});
    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server server {thread_pool, destination_folder, error_notif};
    PresetServer preset_server {
        .error_notifications = error_notif,
    };

    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    constexpr String k_presets_folder_name = "suggesting-presets";
    constexpr String k_preset_filename = "sine.floe-preset";

    auto const create_zip_file = [&](String default_preset,
                                     bool with_bank_ini = true) -> ErrorCodeOr<String> {
        AllocatingWriter data {tester.scratch_arena};
        auto package = WriterCreate(data.writer);
        DEFER { WriterDestroy(package); };

        auto const folder =
            (String)path::Join(tester.scratch_arena,
                               Array {tests::TempFolderUnique(tester), k_presets_folder_name});
        TRY(CreateDirectory(folder, {.create_intermediate_directories = false}));
        auto const source_preset = path::Join(
            tester.scratch_arena,
            Array {tests::TestFilesFolder(tester), tests::k_preset_test_files_subdir, k_preset_filename});
        TRY(CopyFile(source_preset,
                     path::Join(tester.scratch_arena, Array {folder, k_preset_filename}),
                     ExistingDestinationHandling::Fail));
        TRY(CreateDirectory(path::Join(tester.scratch_arena, Array {folder, "Bass"_s}),
                            {.create_intermediate_directories = false}));
        TRY(CopyFile(source_preset,
                     path::Join(tester.scratch_arena, Array {folder, "Bass"_s, "zeta.floe-preset"_s}),
                     ExistingDestinationHandling::Fail));
        TRY(WriteFile(path::Join(tester.scratch_arena, Array {folder, "Alpha.txt"_s}), "not a preset"_s));
        if (with_bank_ini) {
            TRY(WriteFile(
                path::Join(tester.scratch_arena, Array {folder, k_preset_bank_filename}),
                Format(tester.scratch_arena,
                       "revision = 1\n"_s
                       "id = org.floe-audio.test-default-preset\n"
                       "{}",
                       default_preset.size
                           ? (String)Format(tester.scratch_arena, "default_preset = {}\n", default_preset)
                           : ""_s)));
        }
        TRY(WriterAddPresetsFolder(package, folder, tester.scratch_arena, "tester"));

        WriterFinalise(package);

        auto const zip = tests::TempFilename(tester);
        TRY(WriteFile(zip, data.Written()));
        return zip;
    };

    SUBCASE("the suggestion resolves to the installed file") {
        CreateJobOptions job_opts {
            .package_path = TRY(create_zip_file(k_preset_filename)),
            .install_folders = {destination_folder, destination_folder},
            .sample_lib_server = server,
            .preset_server = preset_server,
        };

        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);

        auto const& comp = job->components.First();
        REQUIRE(comp.suggested_default_preset_path.size);
        CHECK_EQ(TRY(GetFileType(comp.suggested_default_preset_path)), FileType::File);
        CHECK(path::IsWithinDirectory(comp.suggested_default_preset_path, destination_folder));
    }

    SUBCASE("without a default_preset, the first preset alphabetically is suggested") {
        CreateJobOptions job_opts {
            .package_path = TRY(create_zip_file({})),
            .install_folders = {destination_folder, destination_folder},
            .sample_lib_server = server,
            .preset_server = preset_server,
        };

        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);

        auto const& comp = job->components.First();
        REQUIRE(comp.suggested_default_preset_path.size);
        CHECK_EQ(TRY(GetFileType(comp.suggested_default_preset_path)), FileType::File);
        CHECK(path::Equal(path::Filename(comp.suggested_default_preset_path), "zeta.floe-preset"_s));
    }

    SUBCASE("without a preset bank ini, nothing is suggested") {
        CreateJobOptions job_opts {
            .package_path = TRY(create_zip_file({}, false)),
            .install_folders = {destination_folder, destination_folder},
            .sample_lib_server = server,
            .preset_server = preset_server,
        };

        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);

        auto const& comp = job->components.First();
        CHECK_EQ(comp.suggested_default_preset_path.size, 0uz);
    }

    SUBCASE("a suggestion naming a missing file is ignored") {
        CreateJobOptions job_opts {
            .package_path = TRY(create_zip_file("does-not-exist.floe-preset"_s)),
            .install_folders = {destination_folder, destination_folder},
            .sample_lib_server = server,
            .preset_server = preset_server,
        };

        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);

        auto const& comp = job->components.First();
        CHECK_EQ(comp.suggested_default_preset_path.size, 0uz);
    }

    return k_success;
}

TEST_CASE(TestPackageInstallationMdataToLua) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});
    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server server {thread_pool, destination_folder, error_notif};
    PresetServer preset_server {
        .error_notifications = error_notif,
    };

    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    auto const lua_package = CreatePackageZipFile(tester, LibFolder::Extra, "Mdata-To-Lua/floe.lua", false);
    auto const mdata_package =
        CreatePackageZipFile(tester, LibFolder::Regular, "shared_files_test_lib.mdata", false);

    CreateJobOptions job_opts {
        .package_path = mdata_package,
        .install_folders = {destination_folder, destination_folder},
        .sample_lib_server = server,
        .preset_server = preset_server,
    };

    auto const expected_final_mdata_path =
        path::Join(tester.scratch_arena, Array {destination_folder, "FrozenPlain - SharedFilesMdata.mdata"});

    // Install the MDATA.
    {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(!comp.existing_installation_status.installed);

        CHECK(TRY(GetFileType(expected_final_mdata_path)) == FileType::File);
    }

    // Installing the Lua should automatically replace the existing since the Lua is the same ID but newer.
    job_opts.package_path = lua_package;
    {
        CHECK(!MirageIsInstalled());
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);
        CHECK_EQ(comp.existing_installation_status.version_difference, VersionDifference::InstalledIsOlder);
        CHECK_EQ(comp.existing_installation_status.modified_since_installed,
                 ModifiedSinceInstalled::Unmodified);

        {
            auto const o = GetFileType(expected_final_mdata_path);
            REQUIRE(o.HasError());
            CHECK_EQ(o.Error(), FilesystemError::PathDoesNotExist);
        }

        {
            auto const o =
                GetFileType(path::Join(tester.scratch_arena, Array {destination_folder, "Tester - Foo"}));
            REQUIRE(o.HasValue());
            CHECK_EQ(o.Value(), FileType::Directory);
        }
    }

    return k_success;
}

TEST_CASE(TestPackageInstallationExtraFiles) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});
    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server server {thread_pool, destination_folder, error_notif};
    PresetServer preset_server {
        .error_notifications = error_notif,
    };

    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    auto const zip_path_v1 = CreatePackageZipFile(tester, LibFolder::Regular, "Test-Lib-1/floe.lua", false);
    auto const zip_path_v2 =
        CreatePackageZipFile(tester, LibFolder::Regular, "Test-Lib-1-v2/floe.lua", false);

    CreateJobOptions job_opts {
        .package_path = zip_path_v1,
        .install_folders = {destination_folder, destination_folder},
        .sample_lib_server = server,
        .preset_server = preset_server,
    };

    // Install the library.
    {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job); // Should do both phases.
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(!comp.existing_installation_status.installed);
    }

    auto const extra_file_path =
        path::Join(tester.scratch_arena,
                   Array {destination_folder, "Tester - Test Lua", "my-extra-file.txt"});
    // Add an additional, unrelated file to the folder.
    {
        TRY(WriteFile(extra_file_path, "Extra file content"_s));
        sample_lib_server::RescanFolder(server, destination_folder);
    }

    // Trying to install again should do nothing; it's already installed exactly, it just has an extra
    // file.
    {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);
        auto const& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);
        CHECK_EQ(comp.existing_installation_status.version_difference, VersionDifference::Equal);
        CHECK_EQ(comp.existing_installation_status.modified_since_installed,
                 ModifiedSinceInstalled::Unmodified);

        // The file should still exist.
        auto const type = REQUIRE_UNWRAP(GetFileType(extra_file_path));
        CHECK_EQ(type, FileType::File);
    }

    // Update to a new version - this should prompt user input because overwriting the existing folder
    // would delete the extra file that was added - we should be asking permission before doing that.
    job_opts.package_path = zip_path_v2;
    {
        auto const job = CreateInstallJob(tester.scratch_arena, job_opts);
        DEFER { DestroyInstallJob(job); };
        DoJobPhase1(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::AwaitingUserInput);
        auto& comp = job->components.First();
        CHECK(comp.existing_installation_status.installed);
        CHECK_EQ(comp.existing_installation_status.version_difference, VersionDifference::InstalledIsOlder);
        CHECK_EQ(comp.existing_installation_status.modified_since_installed,
                 ModifiedSinceInstalled::UnmodifiedButFilesAdded);

        // Let's say to overwrite.
        comp.user_decision = InstallJob::UserDecision::Overwrite;
        job->state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);

        DoJobPhase2(*job);
        CHECK_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::DoneSuccess);

        // The extra file should no longer exist because we chose to overwrite.
        auto const o = GetFileType(extra_file_path);
        REQUIRE(o.HasError());
        CHECK(o.Error() == FilesystemError::PathDoesNotExist);
    }

    return k_success;
}

TEST_CASE(TestMacosFileLocationCategory) {
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Downloads/pack.floe-pkg"_s), "downloads"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Desktop/folder/pack.zip"_s), "desktop"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Documents/pack.zip"_s), "documents"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Music/pack.zip"_s), "music"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Library/Mobile Documents/com~apple~CloudDocs/pack.zip"_s),
             "icloud-drive"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Library/CloudStorage/Dropbox/pack.zip"_s),
             "cloud-storage"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/Samples/pack.zip"_s), "home-other"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/name/pack.zip"_s), "home-other"_s);
    CHECK_EQ(MacosFileLocationCategory("/Volumes/Drive/pack.zip"_s), "external-volume"_s);
    CHECK_EQ(MacosFileLocationCategory("/Users/pack.zip"_s), "outside-home"_s);
    CHECK_EQ(MacosFileLocationCategory("/tmp/pack.zip"_s), "outside-home"_s);
    return k_success;
}

TEST_CASE(TestPackageInstallation) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});

    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server sample_lib_server {thread_pool, destination_folder, error_notif};
    // Disable file watching so that the directory watcher doesn't trigger additional scans that race with
    // the explicit rescans in this test.
    sample_lib_server.disable_file_watching.Store(true, StoreMemoryOrder::Relaxed);
    PresetServer preset_server {
        .error_notifications = error_notif,
    };
    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    auto const zip_path = CreatePackageZipFile(tester, LibFolder::Regular, "Test-Lib-1/floe.lua", true);

    // Initially we're expecting success without any user input because the package is valid, it's not
    // installed anywhere else, and the destination folder is empty.
    TRY(Test(tester,
             {
                 .test_name = "Initial installation succeeds",
                 .destination_folder = destination_folder,
                 .package_path = zip_path,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::DoneSuccess,
                 .expected_library_status = {.installed = false},
                 .expected_library_action = "installed"_s,
                 .expected_presets_status = {.installed = false},
                 .expected_presets_action = "installed"_s,
             }));

    // If we try to install the exact same package again, it should notice that and do nothing.
    TRY(Test(tester,
             {
                 .test_name = "Reinstalling the same package does nothing",
                 .destination_folder = destination_folder,
                 .package_path = zip_path,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::DoneSuccess,
                 .expected_library_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_library_action = "already installed"_s,
                 .expected_presets_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_presets_action = "already installed"_s,
             }));

    // Setup for the next tests.
    // Rename the installed components to prompt checksum failure. If this fails then it might mean the
    // test files have moved.
    auto const floe_lua_path =
        path::Join(tester.scratch_arena, Array {destination_folder, "Tester - Test Lua", "floe.lua"});
    auto const preset_path =
        path::Join(tester.scratch_arena, Array {destination_folder, "presets", "sine.floe-preset"});
    {
        REQUIRE(sample_lib_server::WaitIfLibrariesAreScanning(sample_lib_server, 30u * 1000));
        TRY(Rename(
            floe_lua_path,
            path::Join(tester.scratch_arena, Array {*path::Directory(floe_lua_path), "renamed.floe.lua"})));
        TRY(Rename(preset_path,
                   path::Join(tester.scratch_arena,
                              Array {*path::Directory(preset_path), "renamed-sine.floe-preset"})));

        TRY(PrintDirectory(tester, destination_folder, "Files renamed"));

        // Tell the server to rename so it notices the changes. It probably does this automatically via
        // file watchers but it's not guaranteed.
        sample_lib_server::RescanFolder(sample_lib_server, destination_folder);
        RescanFolder(preset_server, destination_folder);
    }

    // If the components are modified and we set to Skip, it should skip them.
    TRY(Test(tester,
             {
                 .test_name = "Skipping modified-by-rename components",
                 .destination_folder = destination_folder,
                 .package_path = zip_path,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::AwaitingUserInput,

                 .expected_library_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Modified,
                 },
                 .expected_library_action = "skipped"_s,
                 .library_user_decision = InstallJob::UserDecision::Skip,

                 .expected_presets_status {.installed = false},
                 .expected_presets_action = "installed"_s,
             }));

    // If the components are modified and we set to Overwrite, it should overwrite them.
    TRY(Test(tester,
             {
                 .test_name = "Overwriting modified-by-rename components",
                 .destination_folder = destination_folder,
                 .package_path = zip_path,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::AwaitingUserInput,

                 .expected_library_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Modified,
                 },
                 .expected_library_action = "replaced"_s,
                 .library_user_decision = InstallJob::UserDecision::Overwrite,

                 // In our previous 'skip' case, the presets we reinstalled. They would be put in a
                 // separate folder, name appended with a number. So we expect the system to have found
                 // this installation.
                 .expected_presets_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_presets_action = "already installed"_s,
             }));

    // Setup for the next tests.
    // Modify files this time rather than just rename. The install's own rescan may still be reading these
    // files; on Windows, modifying them concurrently can fail the read with a sharing violation.
    REQUIRE(sample_lib_server::WaitIfLibrariesAreScanning(sample_lib_server, 30u * 1000));
    TRY(AppendFile(floe_lua_path, "\n"));

    // Tell the server to rescan so it notices the changes. It probably does this automatically via
    // file watchers but it's not guaranteed.
    sample_lib_server::RescanFolder(sample_lib_server, destination_folder);

    // If the components are modified and we set to Overwrite, it should overwrite them.
    TRY(Test(tester,
             {
                 .test_name = "Overwriting modified-by-edit components",
                 .destination_folder = destination_folder,
                 .package_path = zip_path,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::AwaitingUserInput,

                 .expected_library_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Modified,
                 },
                 .expected_library_action = "replaced"_s,
                 .library_user_decision = InstallJob::UserDecision::Overwrite,

                 // In our previous 'skip' case, the presets we reinstalled. They would be put in a
                 // separate folder, name appended with a number. So we expect the system to have found
                 // this installation.
                 .expected_presets_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_presets_action = "already installed"_s,
             }));

    // Try updating a library to a newer version.
    TRY(Test(
        tester,
        {
            .test_name = "Updating library to newer version",
            .destination_folder = destination_folder,
            .package_path = CreatePackageZipFile(tester, LibFolder::Regular, "Test-Lib-1-v2/floe.lua", true),
            .sample_lib_server = sample_lib_server,
            .preset_server = preset_server,
            .expected_state = InstallJob::State::DoneSuccess,

            .expected_library_status {
                .installed = true,
                .version_difference = VersionDifference::InstalledIsOlder,
                .modified_since_installed = ModifiedSinceInstalled::Unmodified,
            },
            .expected_library_action = "updated"_s,

            .expected_presets_status {
                .installed = true,
                .version_difference = VersionDifference::Equal,
                .modified_since_installed = ModifiedSinceInstalled::Unmodified,
            },
            .expected_presets_action = "already installed"_s,
        }));

    // Do nothing if we now try to downgrade a library
    TRY(Test(tester,
             {
                 .test_name = "Downgrading library does nothing",
                 .destination_folder = destination_folder,
                 .package_path = zip_path,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::DoneSuccess,

                 .expected_library_status {
                     .installed = true,
                     .version_difference = VersionDifference::InstalledIsNewer,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_library_action = "newer version already installed"_s,

                 .expected_presets_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_presets_action = "already installed"_s,
             }));

    // Try installing a MDATA library
    auto const mdata_package =
        CreatePackageZipFile(tester, LibFolder::Regular, "shared_files_test_lib.mdata", false);
    TRY(Test(tester,
             {
                 .test_name = "Installing MDATA library",
                 .destination_folder = destination_folder,
                 .package_path = mdata_package,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::DoneSuccess,

                 .expected_library_status {
                     .installed = false,
                 },
                 .expected_library_action = "installed"_s,
             }));

    // Try installing a MDATA library again to see if it skips
    TRY(Test(tester,
             {
                 .test_name = "Installing MDATA library again does nothing",
                 .destination_folder = destination_folder,
                 .package_path = mdata_package,
                 .sample_lib_server = sample_lib_server,
                 .preset_server = preset_server,
                 .expected_state = InstallJob::State::DoneSuccess,

                 .expected_library_status {
                     .installed = true,
                     .version_difference = VersionDifference::Equal,
                     .modified_since_installed = ModifiedSinceInstalled::Unmodified,
                 },
                 .expected_library_action = "already installed"_s,
             }));

    return k_success;
}

TEST_CASE(TestTypeOfActionTaken) {
    for (auto const installed : Array {true, false}) {
        for (auto const version_difference : EnumIterator<VersionDifference>()) {
            for (auto const modified_since_installed : EnumIterator<ModifiedSinceInstalled>()) {
                for (auto const user_decision : Array {InstallJob::UserDecision::Overwrite,
                                                       InstallJob::UserDecision::Skip,
                                                       InstallJob::UserDecision::InstallCopy}) {
                    auto const status = ExistingInstalledComponent {
                        .installed = installed,
                        .version_difference = version_difference,
                        .modified_since_installed = modified_since_installed,
                    };

                    auto const action_taken = TypeOfActionTaken(status, user_decision);

                    CAPTURE(status);
                    CAPTURE(user_decision);
                    CHECK(action_taken != "error"_s);
                }
            }
        }
    }

    return k_success;
}

TEST_CASE(TestUserInputIsRequired) {
    SUBCASE("no question when nothing would be installed anyway") {
        for (auto const version_difference :
             Array {VersionDifference::Equal, VersionDifference::InstalledIsNewer})
            CHECK(!UserInputIsRequired({
                .installed = true,
                .version_difference = version_difference,
                .modified_since_installed = ModifiedSinceInstalled::UnmodifiedButFilesAdded,
            }));
    }

    SUBCASE("question when an update would discard added files") {
        CHECK(UserInputIsRequired({
            .installed = true,
            .version_difference = VersionDifference::InstalledIsOlder,
            .modified_since_installed = ModifiedSinceInstalled::UnmodifiedButFilesAdded,
        }));
    }

    SUBCASE("default decision") {
        InstallJob::Component component {
            .existing_installation_status {
                .installed = true,
                .version_difference = VersionDifference::InstalledIsOlder,
                .modified_since_installed = ModifiedSinceInstalled::Modified,
            },
            .install_config {.allow_overwrite = true},
        };
        CHECK_EQ(DefaultUserDecision(component), InstallJob::UserDecision::Overwrite);

        component.install_config.allow_overwrite = false;
        CHECK_EQ(DefaultUserDecision(component), InstallJob::UserDecision::Skip);

        component.install_config.allow_overwrite = true;
        component.existing_installation_status.version_difference = VersionDifference::Equal;
        CHECK_EQ(DefaultUserDecision(component), InstallJob::UserDecision::Skip);
    }

    return k_success;
}

TEST_CASE(TestParseFilenameWithSuffix) {
    SUBCASE("no suffix") {
        auto const result = ParseFilenameWithSuffix("file.txt"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        CHECK(!result.suffix_num.HasValue());
    }

    SUBCASE("with valid suffix") {
        auto const result = ParseFilenameWithSuffix("file (3).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 3u);
    }

    SUBCASE("with zero suffix") {
        auto const result = ParseFilenameWithSuffix("file (0).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 0u);
    }

    SUBCASE("with large suffix") {
        auto const result = ParseFilenameWithSuffix("file (999).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 999u);
    }

    SUBCASE("with invalid suffix text") {
        auto const result = ParseFilenameWithSuffix("file (abc).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file (abc)"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        CHECK(!result.suffix_num.HasValue());
    }

    SUBCASE("with negative number") {
        auto const result = ParseFilenameWithSuffix("file (-5).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file (-5)"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        CHECK(!result.suffix_num.HasValue());
    }

    SUBCASE("with empty parentheses") {
        auto const result = ParseFilenameWithSuffix("file ().txt"_s);
        CHECK_EQ(result.filename_no_ext, "file ()"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        CHECK(!result.suffix_num.HasValue());
    }

    SUBCASE("with space before suffix") {
        auto const result = ParseFilenameWithSuffix("file (5).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 5u);
    }

    SUBCASE("with trailing spaces") {
        auto const result = ParseFilenameWithSuffix("file   (5).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 5u);
    }

    SUBCASE("without extension") {
        auto const result = ParseFilenameWithSuffix("file"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ""_s);
        CHECK(!result.suffix_num.HasValue());
    }

    SUBCASE("without extension but with suffix") {
        auto const result = ParseFilenameWithSuffix("file (7)"_s);
        CHECK_EQ(result.filename_no_ext, "file"_s);
        CHECK_EQ(result.ext, ""_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 7u);
    }

    SUBCASE("complex filename") {
        auto const result = ParseFilenameWithSuffix("my-file_v2.final.txt"_s);
        CHECK_EQ(result.filename_no_ext, "my-file_v2"_s);
        CHECK_EQ(result.ext, ".final.txt"_s);
        CHECK(!result.suffix_num.HasValue());
    }

    SUBCASE("parentheses in middle") {
        auto const result = ParseFilenameWithSuffix("file (note) (5).txt"_s);
        CHECK_EQ(result.filename_no_ext, "file (note)"_s);
        CHECK_EQ(result.ext, ".txt"_s);
        REQUIRE(result.suffix_num.HasValue());
        CHECK_EQ(*result.suffix_num, 5u);
    }

    return k_success;
}

TEST_CASE(TestWriteFilenameWithSuffix) {
    Array<char, 128> buffer;

    SUBCASE("basic filename") {
        auto const size = WriteFilenameWithSuffix("file"_s, ".txt"_s, 1, buffer);
        CHECK_EQ(String(buffer.data, size), "file (1).txt"_s);
    }

    SUBCASE("with larger suffix") {
        auto const size = WriteFilenameWithSuffix("file"_s, ".txt"_s, 999, buffer);
        CHECK_EQ(String(buffer.data, size), "file (999).txt"_s);
    }

    SUBCASE("with zero suffix") {
        auto const size = WriteFilenameWithSuffix("file"_s, ".txt"_s, 0, buffer);
        CHECK_EQ(String(buffer.data, size), "file (0).txt"_s);
    }

    SUBCASE("without extension") {
        auto const size = WriteFilenameWithSuffix("file"_s, ""_s, 5, buffer);
        CHECK_EQ(String(buffer.data, size), "file (5)"_s);
    }

    SUBCASE("empty filename") {
        auto const size = WriteFilenameWithSuffix(""_s, ".txt"_s, 3, buffer);
        CHECK_EQ(String(buffer.data, size), "(3).txt"_s);
    }

    SUBCASE("complex filename") {
        auto const size = WriteFilenameWithSuffix("my-file_v2.final"_s, ".txt"_s, 42, buffer);
        CHECK_EQ(String(buffer.data, size), "my-file_v2.final (42).txt"_s);
    }

    SUBCASE("long extension") {
        auto const size = WriteFilenameWithSuffix("file"_s, ".tar.gz"_s, 10, buffer);
        CHECK_EQ(String(buffer.data, size), "file (10).tar.gz"_s);
    }

    return k_success;
}

TEST_CASE(TestFindNextNonExistentFilename) {
    auto const folder = tests::TempFolderUnique(tester);

    SUBCASE("file doesn't exist") {
        auto const result = TRY(FindNextNonExistentFilename(folder, "test.txt"_s, tester.scratch_arena));
        CHECK_EQ(result, "test.txt"_s);
    }

    SUBCASE("file exists, returns (2)") {
        auto const path = path::Join(tester.scratch_arena, Array {folder, "file.txt"_s});
        TRY(WriteFile(path, ""_s));

        auto const result = TRY(FindNextNonExistentFilename(folder, "file.txt"_s, tester.scratch_arena));
        CHECK_EQ(result, "file (2).txt"_s);
    }

    SUBCASE("file and (2) exist, returns (3)") {
        auto const path1 = path::Join(tester.scratch_arena, Array {folder, "foo.txt"_s});
        auto const path2 = path::Join(tester.scratch_arena, Array {folder, "foo (2).txt"_s});
        TRY(WriteFile(path1, ""_s));
        TRY(WriteFile(path2, ""_s));

        auto const result = TRY(FindNextNonExistentFilename(folder, "foo.txt"_s, tester.scratch_arena));
        CHECK_EQ(result, "foo (3).txt"_s);
    }

    SUBCASE("filename with existing suffix") {
        auto const path = path::Join(tester.scratch_arena, Array {folder, "bar (5).txt"_s});
        TRY(WriteFile(path, ""_s));

        auto const result = TRY(FindNextNonExistentFilename(folder, "bar (5).txt"_s, tester.scratch_arena));
        CHECK_EQ(result, "bar (6).txt"_s);
    }

    return k_success;
}

TEST_CASE(TestEncryptedPackageInstallation) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});

    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server sample_lib_server {thread_pool, destination_folder, error_notif};
    sample_lib_server.disable_file_watching.Store(true, StoreMemoryOrder::Relaxed);
    PresetServer preset_server {
        .error_notifications = error_notif,
    };
    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    // Create a normal package
    auto const zip_data =
        REQUIRE_UNWRAP(CreateValidTestPackage(tester, LibFolder::Regular, "Test-Lib-1/floe.lua", true));

    // Generate a random content key
    Array<u8, encrypted_package::k_key_size> package_key;
    CryptoRandomBytes(package_key.data, encrypted_package::k_key_size);

    // Encrypt the package
    auto const encrypted =
        REQUIRE_UNWRAP(encrypted_package::Encrypt(zip_data, package_key, tester.scratch_arena));

    // Write encrypted package to a .floe-pkg-enc file
    auto const enc_path = Format(tester.scratch_arena,
                                 "{}{}",
                                 tests::TempFilename(tester),
                                 encrypted_package::k_file_extension);
    REQUIRE_UNWRAP(WriteFile(enc_path, encrypted));

    // Create the install job
    auto job = CreateInstallJob(tester.scratch_arena,
                                {
                                    .package_path = enc_path,
                                    .install_folders = {destination_folder, destination_folder},
                                    .sample_lib_server = sample_lib_server,
                                    .preset_server = preset_server,
                                });
    DEFER { DestroyInstallJob(job); };

    // Phase 1 should detect the encrypted package and request a license key
    DoJobPhase1(*job);
    REQUIRE_EQ(job->state.Load(LoadMemoryOrder::Acquire), InstallJob::State::AwaitingLicenseKey);
    CHECK(job->is_encrypted);
    CHECK(job->encrypted_header.HasValue());

    SUBCASE("wrong key fails verification") {
        Array<u8, encrypted_package::k_key_size> wrong_key;
        CryptoRandomBytes(wrong_key.data, encrypted_package::k_key_size);
        CHECK(encrypted_package::VerifyContentKey(*job->file_reader, *job->encrypted_header, wrong_key)
                  .HasError());
    }

    SUBCASE("correct key installs successfully") {
        // Verify the content key matches
        REQUIRE_UNWRAP(
            encrypted_package::VerifyContentKey(*job->file_reader, *job->encrypted_header, package_key));

        // Set up decryption (mirrors what OnLicenseKeyReceived does after license verification)
        CopyMemory(job->package_key.data, package_key.data, encrypted_package::k_key_size);
        AssignTruncating(job->license_email, "test@example.com"_s);

        job->encrypted_file_reader = Move(job->file_reader);
        job->decrypting_reader =
            REQUIRE_UNWRAP(encrypted_package::CreateDecryptingReader(*job->encrypted_file_reader,
                                                                     *job->encrypted_header,
                                                                     job->package_key,
                                                                     job->arena));
        job->file_reader = encrypted_package::ReaderFromDecryptingReader(*job->decrypting_reader);

        // Run Phase 1 (component iteration) and Phase 2 (extraction) synchronously
        job->state.Store(InstallJob::State::Installing, StoreMemoryOrder::Release);
        auto const phase1_result = DoJobPhase1Impl(*job);
        if (phase1_result == InstallJob::State::DoneError)
            tester.log.Error("Phase 1 failed: {}", job->error_buffer);
        REQUIRE_EQ(phase1_result, InstallJob::State::Installing);

        DoJobPhase2(*job);

        auto const final_state = job->state.Load(LoadMemoryOrder::Acquire);
        if (final_state == InstallJob::State::DoneError)
            tester.log.Error("Installation failed: {}", job->error_buffer);

        CHECK_EQ(final_state, InstallJob::State::DoneSuccess);
        CHECK_EQ(job->license_email, "test@example.com"_s);
    }

    return k_success;
}

TEST_CASE(TestPackageInstallationJobThread) {
    auto const destination_folder = tests::TempFolderUnique(tester);

    ThreadPool thread_pool;
    thread_pool.Init("pkg-install", {});

    ThreadsafeErrorNotifications error_notif;
    sample_lib_server::Server sample_lib_server {thread_pool, destination_folder, error_notif};
    sample_lib_server.disable_file_watching.Store(true, StoreMemoryOrder::Relaxed);
    PresetServer preset_server {
        .error_notifications = error_notif,
    };
    InitPresetServer(preset_server, destination_folder);
    DEFER { ShutdownPresetServer(preset_server); };

    auto const zip_path = CreatePackageZipFile(tester, LibFolder::Regular, "Test-Lib-1/floe.lua", true);

    InstallJobs jobs;
    DEFER { ShutdownJobs(jobs); };

    auto const add_job = [&]() -> InstallJob& {
        AddJob(jobs,
               CreateJobOptions {
                   .package_path = zip_path,
                   .install_folders = {destination_folder, destination_folder},
                   .sample_lib_server = sample_lib_server,
                   .preset_server = preset_server,
               });
        return *jobs.Last().job;
    };

    auto const state_once_not_installing = [&](InstallJob& job) {
        auto const start = TimePoint::Now();
        while (job.state.Load(LoadMemoryOrder::Acquire) == InstallJob::State::Installing &&
               start.SecondsFromNow() < 60)
            SleepThisThread(1);
        return job.state.Load(LoadMemoryOrder::Acquire);
    };

    SUBCASE("a job runs to completion on its thread") {
        auto& job = add_job();
        CHECK_EQ(state_once_not_installing(job), InstallJob::State::DoneSuccess);
        RemoveJob(jobs, jobs.begin());
        CHECK(jobs.Empty());
    }

    SUBCASE("shutting down waits for a job that's still installing") {
        add_job();
        ShutdownJobs(jobs);
        CHECK(jobs.Empty());
    }

    SUBCASE("a job resumes on its thread once the user has decided") {
        {
            auto& job = add_job();
            REQUIRE_EQ(state_once_not_installing(job), InstallJob::State::DoneSuccess);
            RemoveJob(jobs, jobs.begin());
        }

        REQUIRE(sample_lib_server::WaitIfLibrariesAreScanning(sample_lib_server, 30u * 1000));
        TRY(AppendFile(
            path::Join(tester.scratch_arena, Array {destination_folder, "Tester - Test Lua", "floe.lua"}),
            "\n"));
        sample_lib_server::RescanFolder(sample_lib_server, destination_folder);

        auto& job = add_job();
        REQUIRE_EQ(state_once_not_installing(job), InstallJob::State::AwaitingUserInput);
        for (auto& component : job.components)
            if (UserInputIsRequired(component.existing_installation_status))
                component.user_decision = InstallJob::UserDecision::Overwrite;

        Optional<File> open_library_file {};
        SUBCASE("with nothing else using the library") {}
        SUBCASE("while a file in the library is briefly open") {
            open_library_file = TRY(OpenFile(
                path::Join(tester.scratch_arena, Array {destination_folder, "Tester - Test Lua", "floe.lua"}),
                FileMode::Read()));
        }

        OnAllUserInputReceived(job);
        if (open_library_file) {
            SleepThisThread(200);
            open_library_file = k_nullopt;
        }
        CHECK_EQ(state_once_not_installing(job), InstallJob::State::DoneSuccess);
        if (job.error_buffer.size) tester.log.Error("Unexpected errors: {}", job.error_buffer);
    }

    return k_success;
}

} // namespace package

TEST_REGISTRATION(RegisterPackageInstallationTests) {
    REGISTER_TEST(package::TestPackageInstallationJobThread);
    REGISTER_TEST(package::TestPackageInstallationExtraFiles);
    REGISTER_TEST(package::TestMacosFileLocationCategory);
    REGISTER_TEST(package::TestPackageInstallation);
    REGISTER_TEST(package::TestTypeOfActionTaken);
    REGISTER_TEST(package::TestUserInputIsRequired);
    REGISTER_TEST(package::TestParseFilenameWithSuffix);
    REGISTER_TEST(package::TestWriteFilenameWithSuffix);
    REGISTER_TEST(package::TestFindNextNonExistentFilename);
    REGISTER_TEST(package::TestPackageInstallationUpdatePresets);
    REGISTER_TEST(package::TestPackageInstallationDefaultPresetSuggestion);
    REGISTER_TEST(package::TestPackageInstallationMdataToLua);
    REGISTER_TEST(package::TestEncryptedPackageInstallation);
}
