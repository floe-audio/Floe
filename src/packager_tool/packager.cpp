// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "packager.hpp"

#include <miniz.h>
#include <pdfgen.h>

#include "foundation/foundation.hpp"
#include "foundation/utils/path.hpp"
#include "os/misc.hpp"
#include "utils/cli_arg_parse.hpp"
#include "utils/json/json_writer.hpp"
#include "utils/logger/logger.hpp"

#include "common_infrastructure/common_errors.hpp"
#include "common_infrastructure/encrypted_package.hpp"
#include "common_infrastructure/global.hpp"
#include "common_infrastructure/license.hpp"
#include "common_infrastructure/package_format.hpp"
#include "common_infrastructure/preset_bank_info.hpp"
#include "common_infrastructure/sample_library/sample_library.hpp"
#include "common_infrastructure/state/state_coding.hpp"

#include "build_resources/embedded_files.h"

// Library packager CLI tool - see packager.hpp for more info

struct Paths {
    String lua;
    String license;
};

ErrorCodeOr<Paths> ScanLibraryFolder(ArenaAllocator& arena, String library_folder) {
    library_folder = path::TrimDirectorySeparatorsEnd(library_folder);

    Paths result {};

    auto it = TRY(dir_iterator::Create(arena,
                                       library_folder,
                                       {
                                           .wildcard = "*",
                                           .get_file_size = false,
                                       }));
    DEFER { dir_iterator::Destroy(it); };
    while (auto const entry = TRY(dir_iterator::Next(it, arena)))
        if (sample_lib::FilenameIsFloeLuaFile(entry->subpath))
            result.lua = dir_iterator::FullPath(it, *entry, arena);
        else if (sample_lib::FilenameIsLibraryLicenseFile(entry->subpath))
            result.license = dir_iterator::FullPath(it, *entry, arena);

    if (!result.lua.size) {
        StdPrintF(StdStream::Err, "Error: no Floe Lua file found in {}\n", library_folder);
        return ErrorCode {CommonError::NotFound};
    }

    if (!result.license.size) {
        StdPrintF(StdStream::Err, "Error: no license file found in {}\n", library_folder);
        StdPrintF(
            StdStream::Err,
            "Expected a file called licence (or license) to be present. Any file extension is allowed.\n");
        return ErrorCode {CommonError::NotFound};
    }

    return result;
}

static bool ParseHexBytes(String hex, Span<u8> out) {
    if (hex.size != out.size * 2) return false;
    for (usize i = 0; i < out.size; i++) {
        auto const hi_char = hex[i * 2];
        auto const lo_char = hex[(i * 2) + 1];
        auto const to_nibble = [](char c) -> Optional<u8> {
            if (c >= '0' && c <= '9') return (u8)(c - '0');
            if (c >= 'a' && c <= 'f') return (u8)(c - 'a' + 10);
            if (c >= 'A' && c <= 'F') return (u8)(c - 'A' + 10);
            return k_nullopt;
        };
        auto const hi = to_nibble(hi_char);
        auto const lo = to_nibble(lo_char);
        if (!hi || !lo) return false;
        out[i] = (u8)(*hi << 4 | *lo);
    }
    return true;
}

static bool IsLibraryFileReferenced(String subpath, Set<String> const& referenced) {
    if (path::Extension(subpath) == ".lua") return true;
    return referenced.Find(subpath) != nullptr;
}

static bool IsPresetFolderFileNeeded(String subpath) {
    if (PresetFormatFromPath(subpath)) return true;
    return path::Filename(subpath) == k_preset_bank_filename;
}

static Set<String>
BuildLibraryReferencedSet(sample_lib::Library const& lib, Paths const& paths, ArenaAllocator& arena) {
    Set<String> referenced;
    auto add = [&](String s) {
        auto r = referenced.FindOrInsertGrowIfNeeded(arena, s);
        if (r.inserted) r.element.key = arena.Clone(s);
    };
    add(path::Filename(paths.lua));
    add(path::Filename(paths.license));
    sample_lib::ForEachReferencedFile(lib, [&](sample_lib::LibraryPath p) { add(p.str); });
    return referenced;
}

static ErrorCodeOr<void> ReportUnreferencedLibraryFiles(sample_lib::Library const& lib,
                                                        String library_folder,
                                                        Set<String> const& referenced,
                                                        bool omit,
                                                        ArenaAllocator& scratch) {
    auto it = TRY(dir_iterator::RecursiveCreate(scratch,
                                                library_folder,
                                                {
                                                    .wildcard = "*",
                                                    .get_file_size = false,
                                                    .skip_dot_files = true,
                                                }));
    DEFER { dir_iterator::Destroy(it); };
    while (auto const entry = TRY(dir_iterator::Next(it, scratch))) {
        if (entry->type != FileType::File) continue;
        if (entry->subpath == package::k_checksums_file) continue;
        if (path::IgnorableSystemFile(entry->subpath)) continue;
        if (IsLibraryFileReferenced(entry->subpath, referenced)) continue;
        StdPrintF(StdStream::Err,
                  "{}: unreferenced file in library '{}': {}\n",
                  omit ? "Omitting"_s : "Warning"_s,
                  lib.name,
                  entry->subpath);
    }
    return k_success;
}

static ErrorCodeOr<void>
ReportNonPresetFilesInPresetFolder(String preset_folder, bool omit, ArenaAllocator& scratch) {
    auto it = TRY(dir_iterator::RecursiveCreate(scratch,
                                                preset_folder,
                                                {
                                                    .wildcard = "*",
                                                    .get_file_size = false,
                                                    .skip_dot_files = true,
                                                }));
    DEFER { dir_iterator::Destroy(it); };
    while (auto const entry = TRY(dir_iterator::Next(it, scratch))) {
        if (entry->type != FileType::File) continue;
        if (path::IgnorableSystemFile(entry->subpath)) continue;
        if (IsPresetFolderFileNeeded(entry->subpath)) continue;
        StdPrintF(StdStream::Err,
                  "{}: non-preset file in preset folder '{}': {}\n",
                  omit ? "Omitting"_s : "Warning"_s,
                  path::Filename(preset_folder),
                  entry->subpath);
    }
    return k_success;
}

static ErrorCodeOr<bool> ValidateSourcePathsPortability(String folder, ArenaAllocator& scratch) {
    auto it = TRY(dir_iterator::RecursiveCreate(scratch,
                                                folder,
                                                {
                                                    .wildcard = "*",
                                                    .get_file_size = false,
                                                    .skip_dot_files = true,
                                                }));
    DEFER { dir_iterator::Destroy(it); };
    bool all_valid = true;
    Array<u8, Kb(4)> buffer;
    auto stderr_writer = StdWriter(StdStream::Err, buffer);
    DEFER { stderr_writer.FlushOrDiscard(); };
    while (auto const entry = TRY(dir_iterator::Next(it, scratch))) {
        if (entry->type != FileType::File) continue;
        if (path::IgnorableSystemFile(entry->subpath)) continue;
        if (!path::IsPortableAcrossOs(entry->subpath, stderr_writer)) all_valid = false;
    }
    return all_valid;
}

static ErrorCodeOr<sample_lib::Library*> ReadLua(String lua_path, ArenaAllocator& arena) {
    auto const lua_data = TRY(ReadEntireFile(lua_path, arena));
    auto reader {Reader::FromMemory(lua_data)};
    ArenaAllocator scratch_arena {PageAllocator::Instance()};
    auto const outcome = sample_lib::ReadLua(reader, lua_path, arena, scratch_arena, {});
    if (outcome.HasError()) {
        StdPrintF(StdStream::Err,
                  "Error: failed to read {}: {}, {}\n",
                  lua_path,
                  outcome.Error().message,
                  outcome.Error().code);
        return outcome.Error().code;
    }

    return outcome.Get<sample_lib::Library*>();
}

struct AboutLibraryDocument {
    String filename_in_zip;
    String file_data;
};

static ErrorCodeOr<AboutLibraryDocument> WriteAboutLibraryDocument(sample_lib::Library const& lib,
                                                                   ArenaAllocator& arena,
                                                                   Paths paths,
                                                                   String library_folder_in_zip) {
    ASSERT(lib.file_format_specifics.tag == sample_lib::FileFormat::Lua);

    auto pdf = pdf_create(PDF_A4_WIDTH, PDF_A4_HEIGHT, nullptr);
    ASSERT(pdf);
    DEFER { pdf_destroy(pdf); };
    pdf_append_page(pdf);

    constexpr f32 k_margin = 56;
    auto y = PDF_A4_HEIGHT - k_margin;

    auto const add_text = [&](char const* font, f32 size, String text) {
        pdf_set_font(pdf, font);
        f32 height = 0;
        pdf_add_text_wrap(pdf,
                          nullptr,
                          NullTerminated(text, arena),
                          size,
                          k_margin,
                          y - size,
                          0,
                          PDF_BLACK,
                          PDF_A4_WIDTH - (2 * k_margin),
                          PDF_ALIGN_LEFT,
                          &height);
        y -= height + (size * 0.6f);
    };
    auto const add_heading = [&](String text) {
        y -= 10;
        add_text("Helvetica-Bold", 15, text);
    };
    auto const add_paragraph = [&](String text) { add_text("Helvetica", 11, text); };
    auto const add_link = [&](String text, String url) {
        pdf_set_font(pdf, "Helvetica");
        pdf_add_bbcode(pdf,
                       nullptr,
                       NullTerminated(fmt::Format(arena, "[url={}]{}[/url]", url, text), arena),
                       11,
                       k_margin,
                       y - 11,
                       PDF_RGB(0x1a, 0x5f, 0xb4));
        y -= 11 * 1.6f;
    };

    add_text("Helvetica-Bold", 24, fmt::Format(arena, "About {}", lib.name));
    add_text("Helvetica-Oblique", 12, "What this folder is, and how to use it.");
    if (lib.description) add_paragraph(*lib.description);

    add_heading("What is this folder?");
    add_paragraph("This is a sample library for Floe, a free and open source sample library plugin.");
    add_link("Download Floe", FLOE_DOWNLOAD_URL);
    add_paragraph("You can move, back up, or copy this whole folder to another computer.");
    add_paragraph(fmt::Format(arena,
                              "The file called {} tells Floe how to load the samples in this folder, so "
                              "it's best not to rearrange, rename or delete the files inside it.",
                              path::Filename(paths.lua)));

    add_heading("Using these sounds outside Floe");
    add_paragraph("The samples in this folder are ordinary audio files, so you can open them in other "
                  "software too.");

    add_heading("License");
    add_paragraph(fmt::Format(arena,
                              "The license for this library is in {}, in this folder.",
                              path::Filename(paths.license)));

    if (lib.manual_path) {
        add_heading("User manual");
        add_paragraph(fmt::Format(arena,
                                  "The user manual for {} is {}, in this folder. You can also open it from "
                                  "Floe's Help menu.",
                                  lib.name,
                                  lib.manual_path->str));
    }

    add_heading("Learn more");
    add_link("Floe User Manual", FLOE_MANUAL_URL);

    // PDFGen can only save to a file.
    auto const temp_path = ({
        auto const temp_dir = KnownDirectory(arena, KnownDirectoryType::Temporary, {.create = true});
        auto seed = RandomSeed();
        path::Join(arena, Array {String(temp_dir), String(UniqueFilename("about-", ".pdf", seed))});
    });
    pdf_save(pdf, NullTerminated(temp_path, arena));
    DEFER { auto _ = Delete(temp_path, {.type = DeleteOptions::Type::File, .fail_if_not_exists = false}); };

    int pdf_error = 0;
    if (auto const message = pdf_get_err(pdf, &pdf_error)) {
        StdPrintF(StdStream::Err, "Error: failed to create PDF: {}\n", FromNullTerminated(message));
        return ErrnoErrorCode(-pdf_error);
    }

    return AboutLibraryDocument {
        .filename_in_zip = path::Join(
            arena,
            Array {library_folder_in_zip,
                   fmt::Format(arena, "About {}.pdf"_s, path::MakeSafeForFilename(lib.name, arena))},
            path::Format::Posix),
        .file_data = TRY(ReadEntireFile(temp_path, arena)),
    };
}

struct VerbInputs {
    Span<String> library_folders;
    Span<String> preset_folders;
    Span<String> input_packages;
    Optional<String> package_name_override;
    Optional<String> package_key_hex;
    bool prune {};
    bool omit_about_doc {};
};

static ErrorCodeOr<void> CheckHasAnyInputSource(VerbInputs const& inputs) {
    if (!inputs.library_folders.size && !inputs.preset_folders.size && !inputs.input_packages.size) {
        StdPrintF(StdStream::Err,
                  "Error: at least one of --library-folder, --preset-folder, or --input-package "
                  "must be provided\n");
        return ErrorCode {CliError::InvalidArguments};
    }
    return k_success;
}

static String
PackageName(ArenaAllocator& arena, sample_lib::Library const* lib, VerbInputs const& inputs, bool encrypted) {
    auto const ext = encrypted ? package::k_encrypted_file_extension : package::k_file_extension;

    if (auto const n = inputs.package_name_override) {
        if (auto const given_ext = path::Extension(*n); given_ext != ext)
            StdPrintF(StdStream::Err, "Warning, non-standard extension \"{}\"", given_ext);
        return path::MakeSafeForFilename(*inputs.package_name_override, arena);
    }

    if (lib)
        return path::MakeSafeForFilename(fmt::Format(arena, "{} - {} Package{}", lib->author, lib->name, ext),
                                         arena);

    if (inputs.input_packages.size) return inputs.input_packages[0];

    return fmt::Format(arena, "Floe Package{}", ext);
}

struct PackageInfo {
    struct Instrument {
        String name;
        Optional<String> description;
        Instrument* next;
    };

    struct Preset {
        String folder; // immediate folder, relative to the presets subdir
        String name; // filename without extension
        String subpath; // filename with extension, relative to the presets subdir
        Preset* next;
    };

    struct Library {
        String name;
        String author;
        u32 revision;
        sample_lib::FileFormat file_format {};
        OrderedHashTable<String, Instrument*> instruments_by_folder;
    };

    struct TagCount {
        TagCategoryGroup group;
        u32 count;
    };

    static bool LibraryLessThan(sample_lib::LibraryId const& a,
                                Library const&,
                                sample_lib::LibraryId const& b,
                                Library const&) {
        return sample_lib::LibraryIdLessThan(a, b);
    }

    OrderedHashTable<sample_lib::LibraryId, Library, NoHash, LibraryLessThan> libraries;
    Preset* presets_head {};
    Preset* presets_tail {};
    OrderedHashTable<String, PresetBank> preset_banks;
    OrderedHashTable<String, TagCount> instrument_tags;
    OrderedHashTable<String, TagCount> preset_tags;
    Set<String> extra_files;
    usize package_size {0};
    String name;
};

static TagCategoryGroup GroupOfTag(TagType t) {
    for (auto const c : EnumIterator<TagCategory>()) {
        auto const info = Tags(c);
        for (auto const tag : info.tags)
            if (tag == t) return info.group;
    }
    PanicIfReached();
}

static String GroupLabel(TagCategoryGroup g) {
    switch (g) {
        case TagCategoryGroup::Source: return "Sources"_s;
        case TagCategoryGroup::Type: return "Sound types"_s;
        case TagCategoryGroup::Mood: return "Moods & genres"_s;
        case TagCategoryGroup::Timbre: return "Timbres"_s;
        case TagCategoryGroup::Count: PanicIfReached();
    }
    return {};
}

static void AddLibrary(PackageInfo& info,
                       sample_lib::Library const& lib,
                       ArenaAllocator& arena,
                       ArenaAllocator& scratch) {
    auto lib_result = info.libraries.FindOrInsertGrowIfNeeded(arena, lib.id, {});
    if (lib_result.inserted) {
        lib_result.element.data.name = arena.Clone(lib.name);
        lib_result.element.data.author = arena.Clone(lib.author);
        lib_result.element.data.revision = lib.revision;
        lib_result.element.data.file_format = lib.file_format_specifics.tag;
    }

    auto& insts = lib_result.element.data.instruments_by_folder;
    for (auto const [inst_id, inst, _] : lib.insts_by_id) {
        // Add instrument.
        {
            auto instrument = arena.New<PackageInfo::Instrument>(PackageInfo::Instrument {
                .name = arena.Clone(inst->name),
                .description = inst->description.Clone(arena),
                .next = nullptr,
            });

            ArrayList<char> folder {};
            for (auto f = inst->folder; f; f = f->parent) {
                if (!f->parent) continue; // skip the root folder
                if (folder.size) Prepend(folder, scratch, '/');
                if (f->parent) PrependSpan(folder, scratch, f->name);
            }

            auto inst_result = insts.FindOrInsertGrowIfNeeded(arena, folder, instrument);
            if (inst_result.inserted) inst_result.element.key = arena.Clone((String)folder);
            if (!inst_result.inserted) SinglyLinkedListPrepend(inst_result.element.data, instrument);
        }

        inst->tags.ForEachSetBit([&](usize bit) {
            auto const tag_type = (TagType)bit;
            auto const tag_name = GetTagInfo(tag_type).name;
            auto tag_result = info.instrument_tags.FindOrInsertGrowIfNeeded(
                arena,
                tag_name,
                PackageInfo::TagCount {.group = GroupOfTag(tag_type), .count = 0});
            if (tag_result.inserted) tag_result.element.key = arena.Clone(tag_name);
            ++tag_result.element.data.count;
        });
    }
}

static void ProcessPresetFolderFile(PackageInfo& info,
                                    String path_in_zip,
                                    ArenaAllocator& arena,
                                    Span<u8 const> file_data) {
    if (!StartsWithSpan(path_in_zip, package::k_presets_subdir)) return;

    auto const is_preset = PresetFormatFromPath(path_in_zip).HasValue();
    auto const is_bank = path::Filename(path_in_zip) == k_preset_bank_filename;
    if (!is_preset && !is_bank) return;

    path_in_zip = path_in_zip.SubSpan(package::k_presets_subdir.size);
    path_in_zip = path::TrimDirectorySeparatorsStart(path_in_zip);
    auto const folder = path::Directory(path_in_zip, path::Format::Posix).ValueOr(""_s);

    if (is_bank) {
        auto const bank = ParsePresetBankFile(String {(char const*)file_data.data, file_data.size}, arena);
        auto found = info.preset_banks.FindOrInsertGrowIfNeeded(arena, folder, bank);
        if (found.inserted)
            found.element.key = arena.Clone(folder);
        else
            found.element.data = bank;
        return;
    }

    {
        auto preset = arena.New<PackageInfo::Preset>(PackageInfo::Preset {
            .folder = arena.Clone(folder),
            .name = arena.Clone(path::FilenameWithoutExtension(path_in_zip)),
            .subpath = arena.Clone(path_in_zip),
            .next = nullptr,
        });

        if (info.presets_tail)
            info.presets_tail->next = preset;
        else
            info.presets_head = preset;
        info.presets_tail = preset;
    }

    if (auto const outcome = DecodeFromMemory(file_data, StateSource::PresetFile); outcome.HasValue()) {
        auto const& state = outcome.Value();
        state.metadata.tags.ForEachSetBit([&](usize bit) {
            auto const tag_type = (TagType)bit;
            auto const tag_name = GetTagInfo(tag_type).name;
            auto tag_result = info.preset_tags.FindOrInsertGrowIfNeeded(
                arena,
                tag_name,
                PackageInfo::TagCount {.group = GroupOfTag(tag_type), .count = 0});
            if (tag_result.inserted) tag_result.element.key = arena.Clone(tag_name);
            ++tag_result.element.data.count;
        });
    }
}

// A preset belongs to the nearest ancestor folder (including itself) that has a preset bank, mirroring
// ContainingPresetBank() in preset_server.cpp. Returns k_nullopt if no ancestor folder defines a bank.
static Optional<String> ContainingBankFolder(PackageInfo const& info, String folder) {
    while (true) {
        if (info.preset_banks.Find(folder)) return folder;
        if (folder.size == 0) return k_nullopt;
        auto const slash = FindLast(folder, '/');
        folder = slash ? folder.SubSpan(0, *slash) : ""_s;
    }
}

static String
PresetNameRelativeToBank(String bank_folder, String preset_folder, String name, ArenaAllocator& arena) {
    if (preset_folder == bank_folder) return name;
    auto sub = preset_folder;
    if (bank_folder.size) sub = path::TrimDirectorySeparatorsStart(preset_folder.SubSpan(bank_folder.size));
    if (!sub.size) return name;
    return fmt::Format(arena, "{}/{}", sub, name);
}

static ErrorCodeOr<void> WriteTagGroups(json::WriteContext& json,
                                        String key,
                                        OrderedHashTable<String, PackageInfo::TagCount> const& tags,
                                        ArenaAllocator& scratch) {
    if (tags.size == 0) return k_success;

    struct Entry {
        String name;
        u32 count;
    };

    TRY(json::WriteKeyArrayBegin(json, key));
    for (auto const group : EnumIterator<TagCategoryGroup>()) {
        auto const group_tags = ({
            auto buffer = scratch.AllocateExactSizeUninitialised<Entry>(tags.size);
            usize num_in_group = 0;
            for (auto const& [name, tc, _] : tags)
                if (tc.group == group) buffer[num_in_group++] = Entry {name, tc.count};
            buffer.SubSpan(0, num_in_group);
        });
        if (group_tags.size == 0) continue;

        Sort(group_tags, [](Entry const& a, Entry const& b) { return a.count > b.count; });

        TRY(json::WriteObjectBegin(json));
        TRY(json::WriteKeyValue(json, "label", GroupLabel(group)));
        TRY(json::WriteKeyArrayBegin(json, "tags"));
        for (auto const& t : group_tags) {
            TRY(json::WriteObjectBegin(json));
            TRY(json::WriteKeyValue(json, "name", t.name));
            TRY(json::WriteKeyValue(json, "count", t.count));
            TRY(json::WriteObjectEnd(json));
        }
        TRY(json::WriteArrayEnd(json));
        TRY(json::WriteObjectEnd(json));
    }
    TRY(json::WriteArrayEnd(json));
    return k_success;
}

static ErrorCodeOr<String> ToJson(PackageInfo const& info, ArenaAllocator& arena) {
    ArenaAllocator scratch {PageAllocator::Instance()};
    AllocatingWriter json_out {arena};
    json::WriteContext json {
        .out = json_out.writer,
    };

    TRY(json::WriteObjectBegin(json));

    TRY(json::WriteKeyValue(json, "schema_version", 3));
    TRY(json::WriteKeyValue(json, "name", info.name));
    TRY(json::WriteKeyValue(json, "size", info.package_size));

    if (info.libraries.size) {
        TRY(json::WriteKeyArrayBegin(json, "libraries"));
        for (auto const& [lib_id, lib, _] : info.libraries) {
            TRY(json::WriteObjectBegin(json));
            TRY(json::WriteKeyValue(json, "name", lib.name));
            TRY(json::WriteKeyValue(json, "revision", lib.revision));
            TRY(json::WriteKeyValue(json, "file_format", ({
                                        String s;
                                        switch (lib.file_format) {
                                            case sample_lib::FileFormat::Lua: s = "Floe"_s; break;
                                            case sample_lib::FileFormat::Mdata: s = "Mirage"_s; break;
                                        }
                                        s;
                                    })));
            if (lib.instruments_by_folder.size) {
                TRY(json::WriteKeyArrayBegin(json, "folders"));
                for (auto const& [folder, inst_list, _] : lib.instruments_by_folder) {
                    TRY(json::WriteObjectBegin(json));
                    TRY(json::WriteKeyValue(json, "name", folder));
                    TRY(json::WriteKeyArrayBegin(json, "instruments"));
                    for (auto i = inst_list; i; i = i->next) {
                        TRY(json::WriteObjectBegin(json));
                        TRY(json::WriteKeyValue(json, "name", i->name));
                        if (i->description && i->description->size)
                            TRY(json::WriteKeyValue(json, "description", *i->description));
                        TRY(json::WriteObjectEnd(json));
                    }
                    TRY(json::WriteArrayEnd(json));
                    TRY(json::WriteObjectEnd(json));
                }
                TRY(json::WriteArrayEnd(json));
            }
            TRY(json::WriteObjectEnd(json));
        }
        TRY(json::WriteArrayEnd(json));
    }

    // Presets are grouped by the bank they belong to (the nearest ancestor folder with a preset bank file).
    // Presets with no such ancestor are grouped by their own folder, without bank metadata.
    {
        ArrayList<String> bank_folders {};
        for (auto const& [folder, bank, _] : info.preset_banks)
            Append(bank_folders, scratch, folder);
        Set<String> seen_bankless;
        for (auto p = info.presets_head; p; p = p->next) {
            if (ContainingBankFolder(info, p->folder)) continue;
            auto r = seen_bankless.FindOrInsertGrowIfNeeded(scratch, p->folder);
            if (r.inserted) {
                r.element.key = p->folder;
                Append(bank_folders, scratch, p->folder);
            }
        }

        if (bank_folders.size) {
            TRY(json::WriteKeyArrayBegin(json, "preset_banks"));
            for (auto const& bank_folder : bank_folders) {
                auto const bank = info.preset_banks.Find(bank_folder);

                TRY(json::WriteObjectBegin(json));
                TRY(json::WriteKeyValue(json, "folder", bank_folder));
                if (bank) {
                    TRY(json::WriteKeyValue(json, "revision", bank->revision));
                    if (bank->subtitle.size) TRY(json::WriteKeyValue(json, "subtitle", bank->subtitle));
                }
                TRY(json::WriteKeyArrayBegin(json, "presets"));
                for (auto p = info.presets_head; p; p = p->next) {
                    if (ContainingBankFolder(info, p->folder).ValueOr(p->folder) != bank_folder) continue;
                    TRY(json::WriteValue(json,
                                         PresetNameRelativeToBank(bank_folder, p->folder, p->name, scratch)));
                }
                TRY(json::WriteArrayEnd(json));
                TRY(json::WriteObjectEnd(json));
            }
            TRY(json::WriteArrayEnd(json));
        }
    }

    TRY(WriteTagGroups(json, "instrument_tags"_s, info.instrument_tags, scratch));
    TRY(WriteTagGroups(json, "preset_tags"_s, info.preset_tags, scratch));

    TRY(json::WriteObjectEnd(json));

    return json_out.ToOwnedString();
}

static void PrintSummary(PackageInfo const& info, ArenaAllocator& arena) {
    auto const out = StdStream::Err;
    StdPrintF(out, "\nPackage: {} ({})\n", info.name, fmt::PrettyFileSize((f64)info.package_size));

    if (info.libraries.size) {
        StdPrintF(out, "  {}/\n", package::k_libraries_subdir);
        for (auto const& [lib_id, lib, _] : info.libraries) {
            usize num_insts = 0;
            for (auto const& [folder, inst_list, _2] : lib.instruments_by_folder)
                for (auto i = inst_list; i; i = i->next)
                    ++num_insts;
            StdPrintF(out, "    {} - {}/ ({} instruments)\n", lib.author, lib.name, num_insts);
        }
    }

    if (info.presets_head || info.preset_banks.size) {
        OrderedHashTable<String, u32> counts;
        for (auto const& [folder, bank, _] : info.preset_banks) {
            auto r = counts.FindOrInsertGrowIfNeeded(arena, folder, 0);
            if (r.inserted) r.element.key = folder;
        }
        for (auto p = info.presets_head; p; p = p->next) {
            auto const bank_folder = ContainingBankFolder(info, p->folder).ValueOr(p->folder);
            auto r = counts.FindOrInsertGrowIfNeeded(arena, bank_folder, 0);
            if (r.inserted) r.element.key = bank_folder;
            ++r.element.data;
        }
        StdPrintF(out, "  {}/\n", package::k_presets_subdir);
        for (auto const& [folder, count, _] : counts)
            if (auto const bank = info.preset_banks.Find(folder))
                StdPrintF(out,
                          "    {}/ ({} presets, preset bank revision {})\n",
                          folder,
                          count,
                          bank->revision);
            else
                StdPrintF(out, "    {}/ ({} presets)\n", folder, count);
    }

    for (auto const& [name, _] : info.extra_files)
        StdPrintF(out, "  {}\n", name);
}

static ErrorCodeOr<int> Main(ArgsCstr args) {
    GlobalInit({
        .init_error_reporting = true,
        .set_main_thread = true,
        .panic_response = PanicResponse::Abort,
    });
    DEFER { GlobalDeinit({.shutdown_error_reporting = true}); };

    ArenaAllocator arena {PageAllocator::Instance()};
    ArenaAllocator scratch {PageAllocator::Instance()};
    auto const program_name = path::Filename(FromNullTerminated(args.args[0]));

    Span<String> pack_positionals {};
    Span<String> info_positionals {};
    auto subcommands = PackagerSubcommands(&pack_positionals, &info_positionals);

    auto const parsed = TRY(ParseCommandLineSubcommandsStandard(arena,
                                                                args,
                                                                subcommands,
                                                                {
                                                                    .description = k_packager_description,
                                                                    .version = FLOE_VERSION_STRING,
                                                                }));

    auto const verb = (PackagerVerb)parsed.id;

    if (verb == PackagerVerb::GenKey) {
        Array<u8, encrypted_package::k_key_size> key {};
        CryptoRandomBytes(key.data, key.size);
        for (auto const byte : key)
            StdPrintF(StdStream::Out, "{02x}", byte);
        StdPrintF(StdStream::Out, "\n");
        return 0;
    }

    VerbInputs inputs {};
    switch (verb) {
        case PackagerVerb::Pack: {
            inputs.library_folders = parsed.args[ToInt(PackArgId::LibraryFolder)].values;
            inputs.preset_folders = parsed.args[ToInt(PackArgId::PresetFolder)].values;
            inputs.input_packages = parsed.args[ToInt(PackArgId::InputPackages)].values;
            inputs.prune = parsed.args[ToInt(PackArgId::Prune)].was_provided;
            inputs.omit_about_doc = parsed.args[ToInt(PackArgId::NoAboutDoc)].was_provided;
            if (parsed.args[ToInt(PackArgId::PackageName)].was_provided)
                inputs.package_name_override = parsed.args[ToInt(PackArgId::PackageName)].values[0];
            if (parsed.args[ToInt(PackArgId::PackageKey)].was_provided)
                inputs.package_key_hex = parsed.args[ToInt(PackArgId::PackageKey)].values[0];
            break;
        }
        case PackagerVerb::Info: {
            inputs.library_folders = parsed.args[ToInt(InfoArgId::LibraryFolder)].values;
            inputs.preset_folders = parsed.args[ToInt(InfoArgId::PresetFolder)].values;
            inputs.input_packages = parsed.args[ToInt(InfoArgId::InputPackages)].values;
            inputs.prune = parsed.args[ToInt(InfoArgId::Prune)].was_provided;
            if (parsed.args[ToInt(InfoArgId::PackageName)].was_provided)
                inputs.package_name_override = parsed.args[ToInt(InfoArgId::PackageName)].values[0];
            break;
        }
        case PackagerVerb::GenKey: PanicIfReached();
        case PackagerVerb::Count: PanicIfReached();
    }
    TRY(CheckHasAnyInputSource(inputs));

    auto const create_package = verb == PackagerVerb::Pack;
    auto const generate_package_info = verb == PackagerVerb::Info;
    auto const omit_unreferenced = inputs.prune;

    AllocatingWriter zip_data {arena};
    auto package = package::WriterCreate(zip_data.writer);
    DEFER { package::WriterDestroy(package); };

    PackageInfo package_info {};

    sample_lib::Library* lib_for_package_name = nullptr;

    for (auto const path : inputs.library_folders) {
        auto const library_path = TRY_OR(CanonicalizePath(scratch, path), {
            StdPrintF(StdStream::Err, "Error: failed to resolve library path '{}'\n", path);
            return error;
        });
        // library_folder can actually be a MDATA file but this is an uncommon legacy case so we don't
        // document it.
        if (path::Extension(library_path) == ".mdata") {
            auto reader = TRY_OR(Reader::FromFile(library_path), {
                StdPrintF(StdStream::Err, "Error: failed to open library file '{}'\n", library_path);
                return error;
            });
            auto outcome = sample_lib::ReadMdata(reader, library_path, arena, scratch);
            if (outcome.HasError()) {
                StdPrintF(StdStream::Err,
                          "Error: failed to read {}: {}, {}\n",
                          library_path,
                          outcome.Error().message,
                          outcome.Error().code);
                return outcome.Error().code;
            }
            auto lib = outcome.Get<sample_lib::Library*>();
            lib_for_package_name = lib;

            AddLibrary(package_info, *lib, arena, scratch);

            TRY_OR(package::WriterAddLibrary(package, *lib, scratch, program_name), {
                StdPrintF(StdStream::Err,
                          "Error: failed to add library {} to package: {}\n",
                          library_path,
                          error);
                return error;
            });

            continue;
        }

        auto const paths = TRY_OR(ScanLibraryFolder(arena, library_path), {
            StdPrintF(StdStream::Err, "Error: failed to scan library folder '{}'\n", library_path);
            return error;
        });

        auto lib = TRY_OR(ReadLua(paths.lua, arena), {
            StdPrintF(StdStream::Err, "Error: failed to read Lua file '{}'\n", paths.lua);
            return error;
        });
        lib_for_package_name = lib;

        AddLibrary(package_info, *lib, arena, scratch);

        auto const all_files_exist = ({
            Array<u8, Kb(4)> buffer;
            auto stderr_writer = StdWriter(StdStream::Err, buffer);
            DEFER { stderr_writer.FlushOrDiscard(); };
            sample_lib::CheckAllReferencedFilesExist(*lib, stderr_writer);
        });
        if (!all_files_exist) {
            StdPrintF(StdStream::Err,
                      "Error: library {} has missing files, cannot create package\n",
                      lib->name);
            return ErrorCode {CommonError::NotFound};
        }

        auto const portable = TRY_OR(ValidateSourcePathsPortability(library_path, scratch), {
            StdPrintF(StdStream::Err,
                      "Error: failed to scan library folder for path validation: {}\n",
                      error);
            return error;
        });
        if (!portable) {
            StdPrintF(StdStream::Err,
                      "Error: library {} contains paths that aren't portable across Windows/macOS/Linux; "
                      "rename the offending files and retry\n",
                      lib->name);
            return ErrorCode {CommonError::InvalidFileFormat};
        }

        auto const referenced = BuildLibraryReferencedSet(*lib, paths, scratch);

        TRY_OR(ReportUnreferencedLibraryFiles(*lib, library_path, referenced, omit_unreferenced, scratch), {
            StdPrintF(StdStream::Err,
                      "Warning: failed to scan library folder for unreferenced files: {}\n",
                      error);
        });

        auto const include_pred = [&](String subpath) {
            return IsLibraryFileReferenced(subpath, referenced);
        };
        auto const library_folder_in_zip =
            TRY_OR(package::WriterAddLibrary(package,
                                             *lib,
                                             scratch,
                                             program_name,
                                             omit_unreferenced ? FunctionRef<bool(String)> {include_pred}
                                                               : FunctionRef<bool(String)> {}),
                   {
                       StdPrintF(StdStream::Err,
                                 "Error: failed to add library {} to package: {}\n",
                                 library_path,
                                 error);
                       return error;
                   });
        if (!inputs.omit_about_doc) {
            auto const about_doc =
                TRY_OR(WriteAboutLibraryDocument(*lib, arena, paths, *library_folder_in_zip), {
                    StdPrintF(StdStream::Err,
                              "Error: failed to write about document for library {}: {}\n",
                              lib->name,
                              error);
                    return error;
                });
            if (!package::WriterAddFile(package,
                                        about_doc.filename_in_zip,
                                        about_doc.file_data.ToByteSpan())) {
                StdPrintF(StdStream::Err,
                          "Error: auto-generated {} already exists - remove it or use --no-about-doc\n",
                          about_doc.filename_in_zip);
                return ErrorCode {FilesystemError::PathAlreadyExists};
            }
        }
    }

    for (auto const p : inputs.preset_folders) {
        auto const preset_folder = TRY_OR(CanonicalizePath(scratch, p), {
            StdPrintF(StdStream::Err, "Error: failed to resolve preset folder '{}'\n", p);
            return error;
        });

        TRY_OR(ReportNonPresetFilesInPresetFolder(preset_folder, omit_unreferenced, scratch), {
            StdPrintF(StdStream::Err, "Warning: failed to scan preset folder for extra files: {}\n", error);
        });

        auto const portable = TRY_OR(ValidateSourcePathsPortability(preset_folder, scratch), {
            StdPrintF(StdStream::Err, "Error: failed to scan preset folder for path validation: {}\n", error);
            return error;
        });
        if (!portable) {
            StdPrintF(StdStream::Err,
                      "Error: preset folder {} contains paths that aren't portable across "
                      "Windows/macOS/Linux; rename the offending files and retry\n",
                      preset_folder);
            return ErrorCode {CommonError::InvalidFileFormat};
        }
        // We add presets to the package even when generating package info only because the ZIP structure
        // is convenient to read the filename from.
        TRY_OR(package::WriterAddPresetsFolder(
                   package,
                   preset_folder,
                   scratch,
                   program_name,
                   [&](String path, Span<u8 const> file_data) {
                       ProcessPresetFolderFile(package_info, path, arena, file_data);
                   },
                   omit_unreferenced ? FunctionRef<bool(String)> {IsPresetFolderFileNeeded}
                                     : FunctionRef<bool(String)> {}),
               {
                   StdPrintF(StdStream::Err,
                             "Error: failed to add presets folder {} to package: {}\n",
                             preset_folder,
                             error);
               });
    }

    // We do input packages last because we prioritise file from libraries/presets. We ignore files from
    // packages if they already exist from the libraries/presets.
    for (auto const path : inputs.input_packages) {
        auto const package_path = TRY_OR(CanonicalizePath(scratch, path), {
            StdPrintF(StdStream::Err, "Error: failed to resolve input package path '{}'\n", path);
            return error;
        });

        auto reader = TRY_OR(Reader::FromFile(package_path), {
            StdPrintF(StdStream::Err, "Error: failed to open input package file '{}'\n", package_path);
            return error;
        });

        package::PackageReader input_package {reader};
        TRY_OR(package::ReaderInit(input_package), {
            StdPrintF(StdStream::Err, "Error: failed to read input package '{}': {}\n", package_path, error);
            return error;
        });
        DEFER { package::ReaderDeinit(input_package); };

        {
            package::PackageComponentIndex iterator = 0;
            while (true) {
                auto const component = ({
                    auto const o = package::IteratePackageComponents(input_package, iterator, arena);
                    if (o.HasError()) {
                        StdPrintF(StdStream::Err,
                                  "Error: failed to read input package component: {}\n",
                                  o.Error());
                        return o.Error();
                    }
                    o.Value();
                });
                if (!component) break;

                if (component->type == package::ComponentType::Library)
                    AddLibrary(package_info, *component->library, arena, scratch);
            }
        }

        TRY_OR(package::WriterAddPackage(package,
                                         input_package,
                                         scratch,
                                         [&](String path, Span<u8 const> file_data) {
                                             ProcessPresetFolderFile(package_info, path, arena, file_data);
                                         }),
               {
                   StdPrintF(StdStream::Err,
                             "Error: failed to add input package {} to output package: {}\n",
                             package_path,
                             error);
                   return error;
               });
    }

    // A bank's suggested default preset must actually be in the package, otherwise it'd silently do nothing
    // when the user installs it.
    for (auto const [bank_folder, bank, _] : package_info.preset_banks) {
        if (!bank.default_preset.size) continue;

        auto const expected_subpath =
            bank_folder.size
                ? (String)path::Join(scratch, Array {bank_folder, bank.default_preset}, path::Format::Posix)
                : bank.default_preset;

        bool found = false;
        for (auto preset = package_info.presets_head; preset; preset = preset->next) {
            if (path::Equal(preset->subpath, expected_subpath, path::Format::Posix)) {
                found = true;
                break;
            }
        }

        if (!found) {
            StdPrintF(StdStream::Err,
                      "Error: preset bank '{}' default_preset '{}' does not exist in the bank\n",
                      bank_folder,
                      bank.default_preset);
            return ErrorCode {CommonError::NotFound};
        }
    }

    {
        package::WriterFinalise(package);

        auto const should_encrypt = inputs.package_key_hex.HasValue();
        Array<u8, encrypted_package::k_key_size> package_key {};
        if (should_encrypt) {
            if (!ParseHexBytes(*inputs.package_key_hex, package_key)) {
                StdPrintF(StdStream::Err,
                          "Error: --package-key must be a {}-character hex string\n",
                          encrypted_package::k_key_size * 2);
                return ErrorCode {CliError::InvalidArguments};
            }
        }

        auto const package_name = PackageName(arena, lib_for_package_name, inputs, should_encrypt);
        package_info.name = package_name;

        if (create_package) {
            ASSERT(pack_positionals.size == 1);
            String const folder = TRY_OR(AbsolutePath(arena, pack_positionals[0]), {
                StdPrintF(StdStream::Err, "Error: failed to resolve output package folder: {}\n", error);
                return error;
            });
            TRY_OR(
                CreateDirectory(folder, {.create_intermediate_directories = true, .fail_if_exists = false}),
                {
                    StdPrintF(StdStream::Err,
                              "Error: failed to create output package folder '{}': {}\n",
                              folder,
                              error);
                    return error;
                });

            if (should_encrypt) {
                auto const encrypted =
                    TRY_OR(encrypted_package::Encrypt(zip_data.Written(), package_key, arena), {
                        StdPrintF(StdStream::Err, "Error: failed to encrypt package: {}\n", error);
                        return error;
                    });

                auto const enc_path = path::Join(arena, Array {folder, package_name});
                TRY_OR(WriteFile(enc_path, encrypted), {
                    StdPrintF(StdStream::Err,
                              "Error: failed to write encrypted package to '{}': {}\n",
                              enc_path,
                              error);
                    return error;
                });
                StdPrintF(StdStream::Err, "Wrote encrypted package: {}\n", enc_path);
            } else {
                auto const package_path = path::Join(arena, Array {folder, package_name});
                TRY_OR(WriteFile(package_path, zip_data.Written()), {
                    StdPrintF(StdStream::Err,
                              "Error: failed to write package file to '{}': {}\n",
                              package_path,
                              error);
                    return error;
                });
                StdPrintF(StdStream::Err, "Wrote package: {}\n", package_path);
            }
        }

        package_info.package_size = zip_data.Written().size;
    }

    if (generate_package_info) {
        auto const json = TRY_OR(ToJson(package_info, arena), {
            StdPrintF(StdStream::Err, "Error: failed to write package info JSON: {}\n", error);
            return error;
        });

        ASSERT(info_positionals.size == 1);
        auto const output_json_path = info_positionals[0];
        if (output_json_path == "-"_s) {
            StdPrintF(StdStream::Out, "{}\n", json);
        } else {
            TRY_OR(WriteFile(output_json_path, json), {
                StdPrintF(StdStream::Err,
                          "Error: failed to write package info JSON file to '{}': {}\n",
                          output_json_path,
                          error);
                return error;
            });
            StdPrintF(StdStream::Err, "Wrote package info JSON: {}\n", output_json_path);
        }
    }

    PrintSummary(package_info, arena);

    return 0;
}

int main(int argc, char** argv) {
    auto _ = EnterLogicalMainThread();
    auto const result = Main({argc, argv});
    if (result.HasError()) return 1;
    return result.Value();
}
