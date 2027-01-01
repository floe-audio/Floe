// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <lua.h>

#include "base/cli/cli_arg_parse.hpp"
#include "base/diagnostics/logger.hpp"
#include "base/foundation/foundation.hpp"
#include "base/json/json_reader.hpp"
#include "base/json/json_writer.hpp"
#include "base/os/misc.hpp"
#include "base/os/web.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/app/global.hpp"
#include "shared/app/performance_profile.hpp"
#include "shared/descriptors/effect_descriptors.hpp"
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/descriptors/preference_descriptors.hpp"
#include "shared/sample_library/sample_library.hpp"
#include "shared/sample_library/tags.hpp"

#include "config.h"
#include "tools/library_inspector/library_inspector.hpp"
#include "tools/packager/packager.hpp"

static ErrorCodeOr<void>
WriteLuaSectionValues(json::WriteContext& ctx, String lua, String identifier_prefix, Arena& allocator) {
    Optional<String> current_section_name {};
    char const* section_start {};
    char const* section_end {};
    constexpr String k_anchor_prefix = "-- SECTION: ";
    constexpr String k_anchor_end_prefix = "-- SECTION_END: ";
    for (auto const line : SplitIterator {lua, '\n'}) {
        if (StartsWithSpan(WhitespaceStrippedStart(line), k_anchor_prefix)) {
            current_section_name = line.SubSpan(k_anchor_prefix.size);
            section_start = End(line) + 1;
        } else if (StartsWithSpan(WhitespaceStrippedStart(line), k_anchor_end_prefix)) {
            section_end = line.data;
            auto const section =
                WhitespaceStripped(String {section_start, (usize)(section_end - section_start)});
            auto const key = Format(allocator, "{}:{}", identifier_prefix, *current_section_name);
            TRY(json::WriteKeyValue(ctx, key, section));
        }
    }
    return k_success;
}

static ErrorCodeOr<void> WriteLuaData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};
    AllocatingWriter lua {scratch};

    // Lua examples with sections
    {
        lua.Clear();
        MUST(sample_lib::WriteDocumentedLuaExample(lua.writer, true));
        TRY(WriteLuaSectionValues(ctx, lua.WrittenString(), "sample-library-example-lua", scratch));
    }

    // Lua LSP definitions
    {
        lua.Clear();
        MUST(sample_lib::WriteLuaLspDefintionsFile(lua.writer));
        TRY(json::WriteKeyValue(ctx, "floe-lua-lsp-defs", lua.WrittenString()));
    }

    // Lua example without comments
    {
        lua.Clear();
        MUST(sample_lib::WriteDocumentedLuaExample(lua.writer, false));
        TRY(json::WriteKeyValue(ctx, "sample-library-example-lua-no-comments", lua.WrittenString()));
    }

    return k_success;
}

static ErrorCodeOr<void> WriteVersionData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};

    // Lua version
    TRY(json::WriteKeyValue(ctx, "lua-version", String {LUA_VERSION_MAJOR "." LUA_VERSION_MINOR}));

    // Windows version
    {
        String windows_version = {};

        // From public domain https://github.com/reactos/reactos/blob/master/sdk/include/psdk/sdkddkver.h
        switch (MIN_WINDOWS_NTDDI_VERSION) {
            case 0x0A000000: windows_version = "Windows 10"; break; // 10240 / 1507 / Threshold 1
            case 0x0A000001: windows_version = "Windows 10 (Build 10586)"; break; // 1511 / Threshold 2
            case 0x0A000002: windows_version = "Windows 10 (Build 14393)"; break; // 1607 / Redstone 1
            case 0x0A000003: windows_version = "Windows 10 (Build 15063)"; break; // 1703 / Redstone 2
            case 0x0A000004: windows_version = "Windows 10 (Build 16299)"; break; // 1709 / Redstone 3
            case 0x0A000005: windows_version = "Windows 10 (Build 17134)"; break; // 1803 / Redstone 4
            case 0x0A000006: windows_version = "Windows 10 (Build 17763)"; break; // 1809 / Redstone 5
            case 0x0A000007: windows_version = "Windows 10 (Build 18362)"; break; // 1903 / 19H1 "Titanium"
            case 0x0A000008: windows_version = "Windows 10 (Build 19041)"; break; // 2004 / Vibranium
            case 0x0A000009: windows_version = "Windows 10 (Build 19042)"; break; // 20H2 / Manganese
            case 0x0A00000A: windows_version = "Windows 10 (Build 19043)"; break; // 21H1 / Ferrum
            case 0x0A00000B: windows_version = "Windows 11"; break; // 22000 / 21H2 / Cobalt
            case 0x0A00000C: windows_version = "Windows 11 (Build 22621)"; break; // 22H2 / Nickel
            case 0x0A00000D: windows_version = "Windows 11 (Build 22621)"; break; // 22H2 / Copper
            default: PanicIfReached();
        }

        TRY(json::WriteKeyValue(ctx, "min-windows-version", windows_version));
    }

    // macOS version
    {
        auto const macos_version = ParseVersionString(MIN_MACOS_VERSION).Value();
        Array<char, 64> macos_version_storage;
        FixedWriter macos_version_str {macos_version_storage};
        ASSERT(macos_version.major != 0);
        FormatAppend(macos_version_str, "macOS {}", macos_version.major);
        if (macos_version.minor != 0) FormatAppend(macos_version_str, ".{}", macos_version.minor);
        if (macos_version.patch != 0) FormatAppend(macos_version_str, ".{}", macos_version.patch);

        String release_name = {};
        switch (macos_version.major) {
            case 11: release_name = "Big Sur"; break;
            case 12: release_name = "Monterey"; break;
            case 13: release_name = "Ventura"; break;
            case 14: release_name = "Sonoma"; break;
            case 15: release_name = "Sequoia"; break;
            default: PanicIfReached();
        }
        FormatAppend(macos_version_str, " ({})", release_name);

        TRY(json::WriteKeyValue(ctx, "min-macos-version", macos_version_str.WrittenString()));
    }

    return k_success;
}

struct GithubRelease {
    struct Asset {
        String name;
        usize size;
        String url;
    };

    String version_string {};
    Optional<Version> version {};
    ArenaList<Asset> assets {};
};

static VoidOrError<json::ReadError>
ReadGithubReleases(String list_json_data, ArrayList<GithubRelease>& releases, Arena& arena) {
    json::ReadContext ctx {.text = list_json_data, .scratch = arena};

    TRY(json::BeginArray(ctx));
    while (TRY(json::NextElement(ctx))) {
        Append(releases, arena, {});
        auto& release = Last(releases);

        TRY(json::BeginObject(ctx));
        while (auto const key = TRY(json::NextKey(ctx))) {
            if (*key == "tag_name"_s) {
                release.version_string = TrimStartIfMatches(TRY(json::ReadString(ctx)), "v"_s);
                release.version = ParseVersionString(release.version_string);
            } else if (*key == "assets"_s) {
                TRY(json::BeginArray(ctx));
                while (TRY(json::NextElement(ctx))) {
                    release.assets.Prepend(arena);
                    auto& asset = release.assets.First();

                    TRY(json::BeginObject(ctx));
                    while (auto const asset_key = TRY(json::NextKey(ctx)))
                        if (*asset_key == "name"_s)
                            asset.name = TRY(json::ReadString(ctx));
                        else if (*asset_key == "size"_s)
                            asset.size = (usize)Max<s64>(0, TRY(json::ReadInt(ctx)));
                        else if (*asset_key == "browser_download_url"_s)
                            asset.url = TRY(json::ReadString(ctx));
                        else
                            TRY(json::SkipValue(ctx));
                }
            } else {
                TRY(json::SkipValue(ctx));
            }
        }
    }
    TRY(json::ExpectEnd(ctx));

    return k_success;
}

static ErrorCodeOr<String> GetGitHubReleaseJson(Arena& arena) {
    // The GitHub API has rate limiting that we can sometimes hit during documentation generation. We
    // work-around this by using a cached response if available.

    auto const cached_response_path =
        path::Join(arena, Array {String(FLOE_PROJECT_CACHE_PATH), "list-releases.json"});

    auto const cached_response = ({
        Optional<String> response = {};
        auto const o = ReadEntireFile(cached_response_path, arena);
        if (o.HasError()) {
            if (o.Error() != FilesystemError::PathDoesNotExist) return o.Error();
        } else
            response = o.Value();
        response;
    });

    String json_data {};
    if (cached_response) {
        json_data = *cached_response;
    } else {
        BoundedArray<String, 1> headers {};

        // If we have a GitHub token in the environment, use it to increase our rate limit.
        if (auto const token = GetEnvironmentVariable("GITHUB_TOKEN"_s, arena))
            Append(headers, Format(arena, "Authorization: Bearer {}", *token));

        AllocatingWriter response {arena};
        TRY(HttpsGet("https://api.github.com/repos/floe-audio/Floe/releases",
                     response.writer,
                     {.headers = headers}));
        json_data = response.ToOwnedString();
        TRY(WriteFile(cached_response_path, json_data));
    }

    return json_data;
}

static ErrorCodeOr<void>
WriteGithubReleaseData(json::WriteContext& ctx, GithubRelease const& release, Arena& scratch) {
    ArrayList<char> name {};
    for (auto& asset : release.assets) {
        // Generate base key name
        Assign(name, scratch, asset.name);
        ReplaceSpan(name, scratch, FormatJoin(scratch, Array {"-v"_s, release.version_string}), ""_s);
        name.size -= path::Extension(name).size;

        // Write as object with name, url, and size fields
        TRY(json::WriteKeyObjectBegin(ctx, String(name)));
        TRY(json::WriteKeyValue(ctx, "name", asset.name));
        TRY(json::WriteKeyValue(ctx, "url", asset.url));
        TRY(json::WriteKeyValue(ctx, "size", Format(scratch, "{} MB", Max(1uz, asset.size / 1024 / 1024))));
        TRY(json::WriteObjectEnd(ctx));
    }

    return k_success;
}

static ErrorCodeOr<void> WriteGithubReleaseData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};

    // Get all releases from the list endpoint
    auto const list_json_data = TRY(GetGitHubReleaseJson(scratch));

    ArrayList<GithubRelease> releases {};
    if (ReadGithubReleases(list_json_data, releases, scratch).HasError())
        return ErrorCode {CommonError::InvalidFileFormat};
    if (releases.size == 0) {
        LogError(ModuleName::Main, "No releases found in github releases: {}\n", list_json_data);
        return ErrorCode {CommonError::InvalidFileFormat};
    }

    // Find the latest release (first in the list, whether beta or stable)
    Optional<GithubRelease> latest_any_release {};
    for (auto const& r : releases) {
        if (r.version) {
            latest_any_release = r;
            break;
        }
    }
    if (!latest_any_release) {
        LogError(ModuleName::Main,
                 "Failed to find any valid release in github releases: {}\n",
                 list_json_data);
        return ErrorCode {CommonError::InvalidFileFormat};
    }

    TRY(json::WriteKeyValue(ctx, "latest-any-release-version", latest_any_release->version_string));

    // If the latest release is a beta, write it as the latest beta
    if (latest_any_release->version->beta) {
        TRY(json::WriteKeyObjectBegin(ctx, "latest-beta-release-version"));
        TRY(json::WriteKeyValue(ctx, "version", latest_any_release->version_string));
        TRY(WriteGithubReleaseData(ctx, *latest_any_release, scratch));
        TRY(json::WriteObjectEnd(ctx));
    }

    // Find the latest stable (non-beta) release
    Optional<GithubRelease> latest_stable_release {};
    for (auto const& r : releases) {
        if (r.version && !r.version->beta) {
            latest_stable_release = r;
            break;
        }
    }
    if (!latest_stable_release) {
        LogError(ModuleName::Main,
                 "Failed to find non-beta release in github releases: {}\n",
                 list_json_data);
        return ErrorCode {CommonError::InvalidFileFormat};
    }

    {
        TRY(json::WriteKeyValue(ctx, "latest-stable-release-version", latest_stable_release->version_string));
        TRY(WriteGithubReleaseData(ctx, *latest_stable_release, scratch));
    }

    return k_success;
}

static ErrorCodeOr<void> WritePackagerData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};
    AllocatingWriter packager_help {scratch};
    MUST(PrintSubcommandsUsage(packager_help.writer,
                               "floe-packager",
                               k_packager_description,
                               k_packager_subcommands,
                               k_implicit_arg_defs));
    for (auto const& sub : k_packager_subcommands) {
        packager_help.AppendChar('\n');
        auto const sub_name = FormatJoin(scratch, Array {"floe-packager "_s, sub.name});
        MUST(PrintUsage(packager_help.writer, sub_name, sub.description, sub.args, {}, sub.positionals));
    }
    TRY(json::WriteKeyValue(ctx, "packager-help", WhitespaceStrippedEnd(packager_help.WrittenString())));
    return k_success;
}

static ErrorCodeOr<void> WriteLibraryInspectorData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};
    AllocatingWriter help {scratch};
    MUST(PrintUsage(help.writer,
                    "floe-library-inspector",
                    k_library_inspector_description,
                    k_library_inspector_command_line_args_defs,
                    {},
                    k_library_inspector_positionals));
    TRY(json::WriteKeyValue(ctx, "library-inspector-help", WhitespaceStrippedEnd(help.WrittenString())));
    return k_success;
}

static ErrorCodeOr<void> WriteParameterData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};

    Array<ParamDescriptor const*, k_num_parameters> descriptors;
    for (auto const i : Range(k_num_parameters))
        descriptors[i] = &k_param_descriptors[i];
    Sort(descriptors, [](ParamDescriptor const* a, ParamDescriptor const* b) {
        if (ToInt(a->module_parts[0]) == ToInt(b->module_parts[0])) return a->id < b->id;
        return ToInt(a->module_parts[0]) < ToInt(b->module_parts[0]);
    });

    TRY(json::WriteKeyArrayBegin(ctx, "parameters"));

    for (auto const& p : descriptors) {
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "module", p->ModuleString()));
        TRY(json::WriteKeyValue(ctx, "name", p->name));
        TRY(json::WriteKeyValue(ctx, "id", p->id));
        TRY(json::WriteKeyValue(ctx, "text_id", p->id_string));
        TRY(json::WriteKeyValue(ctx,
                                "abbreviated_name",
                                Format(scratch, "{} {}", p->ModuleString("", true), p->name)));
        TRY(json::WriteKeyValue(ctx, "description", p->tooltip));
        TRY(json::WriteObjectEnd(ctx));
    }

    TRY(json::WriteArrayEnd(ctx));
    return k_success;
}

static ErrorCodeOr<void> WriteEffectsData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};

    TRY(json::WriteKeyArrayBegin(ctx, "effects"));

    for (auto const& e : k_effect_info) {
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "name", e.name));
        TRY(json::WriteKeyValue(ctx, "description", e.description));
        TRY(json::WriteObjectEnd(ctx));
    }

    TRY(json::WriteArrayEnd(ctx));
    TRY(json::WriteKeyValue(ctx, "effects-count", IntToString(k_num_effect_types)));
    return k_success;
}

static ErrorCodeOr<void> WriteCCMappingData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};

    TRY(json::WriteKeyArrayBegin(ctx, "default-cc-mappings"));

    auto const fallback_profile = perf_profile::FallbackProfile();
    for (auto const [param_index, ccs] : Enumerate(fallback_profile.controls.param_learned_ccs)) {
        auto const& desc = k_param_descriptors[param_index];
        for (auto const cc : Range(128uz)) {
            if (!ccs.Get(cc)) continue;
            TRY(json::WriteObjectBegin(ctx));
            TRY(json::WriteKeyValue(ctx, "cc", cc));
            TRY(json::WriteKeyValue(ctx, "name", desc.name));
            TRY(json::WriteKeyValue(ctx, "module", desc.ModuleString(" › ")));
            TRY(json::WriteObjectEnd(ctx));
        }
    }

    TRY(json::WriteArrayEnd(ctx));
    return k_success;
}

static ErrorCodeOr<void> WriteTagsData(json::WriteContext& ctx) {
    Arena scratch {PageAllocator::Instance()};

    TRY(json::WriteKeyArrayBegin(ctx, "tag-categories"));

    u8 category_number = 1;

    for (auto const category : EnumIterator<TagCategory>()) {
        auto const tags = Tags(category);

        // If more than 25% tags have descriptions we use a table rather than notes.
        bool use_table = false;
        {
            u8 num_descriptions = 0;
            for (auto const tag : tags.tags) {
                auto const tag_info = GetTagInfo(tag);
                if (tag_info.description.size) {
                    ++num_descriptions;
                    if (num_descriptions > tags.tags.size / 4) {
                        use_table = true;
                        break;
                    }
                }
            }
        }

        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "number", category_number++));
        TRY(json::WriteKeyValue(ctx, "emoji", tags.emoji));
        TRY(json::WriteKeyValue(ctx, "name", tags.name));
        TRY(json::WriteKeyValue(ctx, "group", ({
                                    String s {};
                                    switch (tags.group) {
                                        case TagCategoryGroup::Source: s = "source"_s; break;
                                        case TagCategoryGroup::Type: s = "type"_s; break;
                                        case TagCategoryGroup::Mood: s = "mood"_s; break;
                                        case TagCategoryGroup::Timbre: s = "timbre"_s; break;
                                        case TagCategoryGroup::Count: PanicIfReached();
                                    }
                                    s;
                                })));
        TRY(json::WriteKeyValue(ctx, "question", tags.question));
        TRY(json::WriteKeyValue(ctx, "use_table", use_table));
        TRY(json::WriteKeyValue(ctx, "recommendation", tags.recommendation));

        TRY(json::WriteKeyArrayBegin(ctx, "tags"));
        for (auto const tag : tags.tags) {
            auto const tag_info = GetTagInfo(tag);
            TRY(json::WriteObjectBegin(ctx));
            TRY(json::WriteKeyValue(ctx, "name", tag_info.name));
            TRY(json::WriteKeyValue(ctx, "description", tag_info.description));
            TRY(json::WriteObjectEnd(ctx));
        }
        TRY(json::WriteArrayEnd(ctx));

        TRY(json::WriteObjectEnd(ctx));
    }

    TRY(json::WriteArrayEnd(ctx));
    return k_success;
}

static String PreferenceGroupName(PreferenceGroup group) {
    switch (group) {
        case PreferenceGroup::Interface: return "Interface";
        case PreferenceGroup::Autosave: return "Autosave";
        case PreferenceGroup::Updates: return "Updates";
        case PreferenceGroup::General: return "General";
        case PreferenceGroup::Folders: return "Folders";
        case PreferenceGroup::Presets: return "Presets";
        case PreferenceGroup::ManagedByFloe: return "Managed by Floe";
        case PreferenceGroup::Obsolete: return "Obsolete";
        case PreferenceGroup::Count: break;
    }
    PanicIfReached();
}

static ErrorCodeOr<void> WritePreferenceInfo(json::WriteContext& ctx, PreferenceInfo const& info) {
    Arena scratch {PageAllocator::Instance()};

    TRY(json::WriteObjectBegin(ctx));
    TRY(json::WriteKeyValue(ctx, "key", info.key));
    TRY(json::WriteKeyValue(ctx, "group", PreferenceGroupName(info.group)));
    TRY(json::WriteKeyValue(ctx, "label", info.label));
    TRY(json::WriteKeyValue(ctx, "description", info.description));
    TRY(json::WriteKeyValue(ctx, "multiple_values", info.multiple_values));

    TRY(json::WriteKeyValue(ctx, "value", ({
                                String s {};
                                switch (info.type) {
                                    case PreferenceType::Bool: s = "true or false"; break;
                                    case PreferenceType::Int:
                                        s = Format(scratch, "whole number, {} to {}", info.min, info.max);
                                        break;
                                    case PreferenceType::Text: s = "text"; break;
                                    case PreferenceType::Path: s = "full path"; break;
                                }
                                s;
                            })));

    // For a default that could be written in the file as it is.
    Optional<String> default_value {};
    if (info.default_int)
        default_value = info.type == PreferenceType::Bool ? (*info.default_int ? "true"_s : "false"_s)
                                                          : (String)Format(scratch, "{}", *info.default_int);
    else if (info.default_text.size)
        default_value = info.default_text;
    if (default_value)
        TRY(json::WriteKeyValue(ctx, "default_value", *default_value));
    else
        TRY(json::WriteKeyValue(ctx, "default_description", info.default_description));

    TRY(json::WriteObjectEnd(ctx));
    return k_success;
}

static ErrorCodeOr<void> WritePreferencesData(json::WriteContext& ctx) {
    TRY(json::WriteKeyArrayBegin(ctx, "preferences"));
    for (auto const preference : EnumIterator<Preference>())
        TRY(WritePreferenceInfo(ctx, InfoForPreference(preference)));
    TRY(json::WriteArrayEnd(ctx));

    TRY(json::WriteKeyArrayBegin(ctx, "performance-controls-preferences"));
    for (auto const preference : EnumIterator<PerformanceControlsPreference>())
        TRY(WritePreferenceInfo(ctx, InfoForPreference(preference)));
    TRY(json::WriteArrayEnd(ctx));
    return k_success;
}

static ErrorCodeOr<void> GenerateAllData(json::WriteContext& ctx) {
    TRY(json::WriteObjectBegin(ctx));

    TRY(WriteLuaData(ctx));
    TRY(WriteVersionData(ctx));
    TRY(WriteGithubReleaseData(ctx));
    TRY(WritePackagerData(ctx));
    TRY(WriteLibraryInspectorData(ctx));
    TRY(WriteParameterData(ctx));
    TRY(WriteEffectsData(ctx));
    TRY(WriteCCMappingData(ctx));
    TRY(WriteTagsData(ctx));
    TRY(WritePreferencesData(ctx));

    TRY(json::WriteObjectEnd(ctx));
    return k_success;
}

static ErrorCodeOr<int> Main(ArgsCstr) {
    WebGlobalInit();
    DEFER { WebGlobalCleanup(); };

    AllocatingWriter output {PageAllocator::Instance()};
    json::WriteContext ctx {.out = output.writer, .add_whitespace = true};

    TRY(GenerateAllData(ctx));

    TRY(StdPrint(StdStream::Out, output.WrittenString()));

    return 0;
}

int main(int argc, char** argv) {
    auto _ = EnterLogicalMainThread();
    GlobalInit({
        .init_error_reporting = false,
        .set_main_thread = true,
        .panic_response = PanicResponse::Abort,
    });
    DEFER { GlobalDeinit({.shutdown_error_reporting = false}); };
    auto result = Main({argc, argv});
    if (result.HasError()) {
        StdPrintF(StdStream::Err, "Error: {}", result.Error());
        return 1;
    }
    return result.Value();
}
