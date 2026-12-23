// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "section_preset.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/app/common_errors.hpp"
#include "shared/state/state_coding.hpp"

constexpr u32 k_section_preset_magic = 0x53504c46; // "FLPS"

static SectionPresetType EffectPresetType(EffectType type) {
    switch (type) {
        case EffectType::Distortion: return {"effect-distortion"_s, "Effect Distortion"_s};
        case EffectType::BitCrush: return {"effect-bitcrush"_s, "Effect Bit Crush"_s};
        case EffectType::Compressor: return {"effect-compressor"_s, "Effect Compressor"_s};
        case EffectType::FilterEffect: return {"effect-filter"_s, "Effect Filter"_s};
        case EffectType::StereoWiden: return {"effect-stereo-widen"_s, "Effect Stereo Widen"_s};
        case EffectType::Chorus: return {"effect-chorus"_s, "Effect Chorus"_s};
        case EffectType::Reverb: return {"effect-reverb"_s, "Effect Reverb"_s};
        case EffectType::Delay: return {"effect-delay"_s, "Effect Delay"_s};
        case EffectType::ConvolutionReverb:
            return {"effect-convolution-reverb"_s, "Effect Convolution Reverb"_s};
        case EffectType::Phaser: return {"effect-phaser"_s, "Effect Phaser"_s};
        case EffectType::Eq: return {"effect-eq"_s, "Effect EQ"_s};
        case EffectType::Limiter: return {"effect-limiter"_s, "Effect Limiter"_s};
        case EffectType::Count: break;
    }
    PanicIfReached();
}

Optional<SectionPresetType> SectionPresetTypeForSection(StateSnapshotSection const& section) {
    switch (section.tag) {
        case StateSnapshotSectionKind::Param:
        case StateSnapshotSectionKind::Macro:
        case StateSnapshotSectionKind::MacroDestination:
        case StateSnapshotSectionKind::Instrument:
        case StateSnapshotSectionKind::VelocityCurve:
        case StateSnapshotSectionKind::Envelope:
        case StateSnapshotSectionKind::EqBand: return k_nullopt;
        case StateSnapshotSectionKind::Layer: return SectionPresetType {"layer"_s, "Layer"_s};
        case StateSnapshotSectionKind::AllLayers: return SectionPresetType {"all-layers"_s, "All Layers"_s};
        case StateSnapshotSectionKind::AllMacros: return SectionPresetType {"macros"_s, "Macros"_s};
        case StateSnapshotSectionKind::FxRack: return SectionPresetType {"effects-rack"_s, "Effects Rack"_s};
        case StateSnapshotSectionKind::Effect: return EffectPresetType(section.Get<EffectSection>().type);
        case StateSnapshotSectionKind::ModuleTab: {
            auto const tab = section.Get<ModuleTabSection>();
            if (!LayerIndexFromModule(tab.scope)) return k_nullopt;
            switch (tab.subtab) {
                case ParameterModule::Main: return SectionPresetType {"layer-main"_s, "Layer Main"_s};
                case ParameterModule::Playback:
                    return SectionPresetType {"layer-playback"_s, "Layer Playback"_s};
                case ParameterModule::Lfo: return SectionPresetType {"layer-lfo"_s, "Layer LFO"_s};
                case ParameterModule::Eq: return SectionPresetType {"layer-eq"_s, "Layer EQ"_s};
                case ParameterModule::Config: return SectionPresetType {"layer-config"_s, "Layer Config"_s};
                case ParameterModule::Arp: return SectionPresetType {"layer-arp"_s, "Layer Arp"_s};
                default: return k_nullopt;
            }
        }
    }
    PanicIfReached();
}

StateSnapshotSection StoredSectionFor(StateSnapshotSection const& section) {
    if (section.tag == StateSnapshotSectionKind::Layer) return LayerSection {0};
    if (section.tag == StateSnapshotSectionKind::ModuleTab) {
        auto const tab = section.Get<ModuleTabSection>();
        if (LayerIndexFromModule(tab.scope)) return ModuleTabSection {LayerModuleFromIndex(0), tab.subtab};
    }
    return section;
}

StateSnapshot SectionPresetState(StateSnapshot const& source, StateSnapshotSection const& section) {
    auto result = DefaultStateSnapshot();
    CopySection(result, source, section, StoredSectionFor(section));

    // Someone loading an effect preset wants to hear the effect, whatever its state was when saving.
    if (section.tag == StateSnapshotSectionKind::Effect) {
        auto const type = section.Get<EffectSection>().type;
        result.LinearParam(k_effect_info[ToInt(type)].on_param_index) = 1;
        result.fx_visible.Set(ToInt(type));
    }

    return result;
}

ErrorCodeOr<void> EncodeSectionPreset(Writer& writer,
                                      StateSnapshot const& state,
                                      String type_id,
                                      bool write_experimental_params) {
    ASSERT(type_id.size && type_id.size <= LargestRepresentableValue<u8>());
    auto const magic = k_section_preset_magic;
    auto const type_id_size = (u8)type_id.size;
    TRY(writer.WriteBytes({(u8 const*)&magic, sizeof(magic)}));
    TRY(writer.WriteBytes({&type_id_size, 1}));
    TRY(writer.WriteBytes(type_id.ToByteSpan()));
    return CodeState(const_cast<StateSnapshot&>(state), // Encoding leaves it unchanged.
                     CodeStateArguments {
                         .mode = CodeStateArguments::Mode::Encode,
                         .read_or_write_data = [&writer](void* data, usize bytes) -> ErrorCodeOr<void> {
                             return writer.WriteBytes({(u8 const*)data, bytes});
                         },
                         .source = StateSource::PresetFile,
                         .write_experimental_params = write_experimental_params,
                     });
}

Optional<String> SectionPresetTypeIdOfData(Span<u8 const> data) {
    constexpr usize k_fixed_size = sizeof(k_section_preset_magic) + 1;
    if (data.size < k_fixed_size) return k_nullopt;
    u32 magic;
    CopyMemory(&magic, data.data, sizeof(magic));
    if (magic != k_section_preset_magic) return k_nullopt;
    usize const type_id_size = data[sizeof(magic)];
    if (!type_id_size || data.size < k_fixed_size + type_id_size) return k_nullopt;
    return String {(char const*)data.data + k_fixed_size, type_id_size};
}

ErrorCodeOr<StateSnapshot> DecodeSectionPreset(Span<u8 const> data, String expected_type_id) {
    auto const type_id = SectionPresetTypeIdOfData(data);
    if (!type_id || *type_id != expected_type_id) return ErrorCode(CommonError::InvalidFileFormat);
    auto const header_size = (usize)((u8 const*)End(*type_id) - data.data);
    return DecodeFromMemory(data.SubSpan(header_size), StateSource::PresetFile);
}

Optional<SectionPresetNameError> ValidateSectionPresetName(String name, Span<String const> existing_names) {
    if (!name.size) return SectionPresetNameError::Empty;
    if (name.size > k_max_section_preset_name_size) return SectionPresetNameError::TooLong;
    if (!IsValidUtf8(name) || name[0] == '.') return SectionPresetNameError::InvalidCharacters;
    for (auto const c : name)
        if ((u8)c < 0x20 || Contains(":*?\"<>/\\|"_s, c)) return SectionPresetNameError::InvalidCharacters;
    // Case-insensitive because most Windows and macOS filesystems are.
    for (auto const existing : existing_names)
        if (IsEqualToCaseInsensitiveAscii(existing, name)) return SectionPresetNameError::AlreadyExists;
    return k_nullopt;
}

ErrorCodeOr<Span<String>> ListSectionPresets(String folder, Arena& arena) {
    auto const entries_outcome =
        FindEntriesInFolder(arena,
                            folder,
                            {
                                .options = {.wildcard = "*" FLOE_SECTION_PRESET_FILE_EXTENSION},
                                .only_file_type = FileType::File,
                            });
    if (entries_outcome.HasError()) {
        if (entries_outcome.Error() == FilesystemError::PathDoesNotExist) return Span<String> {};
        return entries_outcome.Error();
    }
    auto const entries = entries_outcome.Value();
    auto names = arena.Alloc<String>(entries.size);
    for (auto const [index, entry] : Enumerate(entries))
        names[index] = path::FilenameWithoutExtension(entry.subpath);
    Sort(names, [](String a, String b) { return CompareCaseInsensitiveAscii(a, b) < 0; });
    return names;
}

TEST_CASE(TestSectionPresetRoundTrip) {
    auto& arena = tester.scratch_arena;
    auto seed = RandomSeed();

    auto source = DefaultStateSnapshot();
    for (auto const [index, value] : Enumerate(source.param_values)) {
        auto const& desc = k_param_descriptors[index];
        // Legacy parameters are adapted when loading, so they don't necessarily round trip.
        if (desc.flags.legacy || desc.flags.experimental) continue;
        value = desc.default_linear_value == desc.linear_range.max ? desc.linear_range.min
                                                                   : desc.linear_range.max;
    }
    for (auto& intervals : source.harmony_intervals)
        intervals.Set(RandomIntInRange<usize>(seed, 0, k_num_harmony_interval_bits - 1));
    for (auto& id : source.inst_ids)
        id = WaveformType::Sine;
    source.macro_names[1] = "Wobble";
    source.macro_destinations[1].items[0] = {
        .param_index = ParamIndex::ReverbSize,
        .value = 0.5f,
    };

    auto const round_trip = [&](StateSnapshotSection const& section) -> ErrorCodeOr<StateSnapshot> {
        auto const type = SectionPresetTypeForSection(section);
        REQUIRE(type);
        AllocatingWriter writer {arena};
        TRY(EncodeSectionPreset(writer.writer, SectionPresetState(source, section), type->id, false));
        CHECK_EQ(*SectionPresetTypeIdOfData(writer.Written()), type->id);
        CHECK(DecodeSectionPreset(writer.Written(), "something-else"_s).HasError());
        CHECK(
            DecodeSectionPreset(writer.Written().SubSpan(0, writer.Written().size / 2), type->id).HasError());
        return DecodeSectionPreset(writer.Written(), type->id);
    };

    auto const check_section_only = [&](StateSnapshotSection const& section) -> ErrorCodeOr<void> {
        auto const loaded = TRY(round_trip(section));
        CHECK(loaded.Patch() == SectionPresetState(source, section).Patch());

        // Applying it to a default state gives the source's section and nothing else.
        auto expected = DefaultStateSnapshot();
        CopySection(expected, source, section, section);
        auto actual = DefaultStateSnapshot();
        CopySection(actual, loaded, StoredSectionFor(section), section);
        CHECK(actual.Patch() == expected.Patch());
        CHECK(actual.Patch() != DefaultStateSnapshot().Patch());
        return k_success;
    };

    SUBCASE("layer") { TRY(check_section_only(LayerSection {2})); }
    SUBCASE("all layers") { TRY(check_section_only(AllLayersSection {})); }
    SUBCASE("macros") { TRY(check_section_only(AllMacrosSection {})); }
    SUBCASE("layer tabs") {
        for (auto const tab : Array {ParameterModule::Main,
                                     ParameterModule::Playback,
                                     ParameterModule::Lfo,
                                     ParameterModule::Eq,
                                     ParameterModule::Config,
                                     ParameterModule::Arp}) {
            CAPTURE(tab);
            TRY(check_section_only(ModuleTabSection {LayerModuleFromIndex(1), tab}));
        }
    }
    SUBCASE("effects") {
        for (auto const& info : k_effect_info) {
            auto const type = (EffectType)(&info - k_effect_info.data);
            source.LinearParam(info.on_param_index) = 0;
            auto const loaded = TRY(round_trip(EffectSection {type}));
            CHECK_EQ(loaded.LinearParam(info.on_param_index), 1.0f);
            CHECK(loaded.fx_visible.Get(ToInt(type)));
            CHECK_EQ(loaded.fx_visible.NumSet(), 1uz);
        }
    }
    SUBCASE("effects rack") {
        source.fx_visible.Set(ToInt(EffectType::Delay));
        Swap(source.fx_order[0], source.fx_order[3]);
        TRY(check_section_only(FxRackSection {}));
    }

    return k_success;
}

TEST_CASE(TestSectionPresetTypesAreUnique) {
    auto& arena = tester.scratch_arena;
    ArenaAppendList<StateSnapshotSection> sections {};
    sections.Append(arena, LayerSection {0});
    sections.Append(arena, AllLayersSection {});
    sections.Append(arena, AllMacrosSection {});
    sections.Append(arena, FxRackSection {});
    for (auto const type : Range<u8>(k_num_effect_types))
        sections.Append(arena, EffectSection {(EffectType)type});
    for (auto const module : Range(ToInt(ParameterModule::Count))) {
        StateSnapshotSection const section {
            ModuleTabSection {LayerModuleFromIndex(0), (ParameterModule)module}};
        if (SectionPresetTypeForSection(section)) sections.Append(arena, section);
    }

    for (auto const& a : sections)
        for (auto const& b : sections) {
            if (&a == &b) continue;
            CHECK(SectionPresetTypeForSection(a)->id != SectionPresetTypeForSection(b)->id);
            CHECK(SectionPresetTypeForSection(a)->folder_name != SectionPresetTypeForSection(b)->folder_name);
        }

    CHECK(!SectionPresetTypeForSection(ParamSection {ParamIndex::MasterVolume}));
    return k_success;
}

TEST_CASE(TestSectionPresetNames) {
    auto const existing = Array {"Slow Drift"_s};
    CHECK(!ValidateSectionPresetName("Tight Loop"_s, existing));
    CHECK(ValidateSectionPresetName(""_s, existing) == SectionPresetNameError::Empty);
    CHECK(ValidateSectionPresetName("slow drift"_s, existing) == SectionPresetNameError::AlreadyExists);
    CHECK(ValidateSectionPresetName("a/b"_s, existing) == SectionPresetNameError::InvalidCharacters);
    CHECK(ValidateSectionPresetName(".hidden"_s, existing) == SectionPresetNameError::InvalidCharacters);
    return k_success;
}

TEST_CASE(TestListSectionPresets) {
    auto& arena = tester.scratch_arena;
    auto const folder = tests::TempFolderUnique(tester);

    CHECK_EQ(TRY(ListSectionPresets(path::Join(arena, Array {folder, "missing"_s}), arena)).size, 0uz);

    for (auto const filename : Array {"b.floe-section"_s, "A.floe-section"_s, "other.floe-preset"_s})
        TRY(WriteFile(path::Join(arena, Array {folder, filename}), "x"_s));
    auto const names = TRY(ListSectionPresets(folder, arena));
    REQUIRE_EQ(names.size, 2uz);
    CHECK_EQ(names[0], "A"_s);
    CHECK_EQ(names[1], "b"_s);
    return k_success;
}

TEST_REGISTRATION(RegisterSectionPresetTests) {
    REGISTER_TEST(TestSectionPresetRoundTrip);
    REGISTER_TEST(TestSectionPresetTypesAreUnique);
    REGISTER_TEST(TestSectionPresetNames);
    REGISTER_TEST(TestListSectionPresets);
}
