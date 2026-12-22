// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "foundation/foundation.hpp"
#include "tests/framework.hpp"
#include "utils/json/json_reader.hpp"

#include "common_infrastructure/common_errors.hpp"
#include "common_infrastructure/constants.hpp"

#include "audio_file.hpp"
#include "sample_library.hpp"

namespace sample_lib {

static String GetString(Library const& library, mdata::StringInPool s) {
    return mdata::StringFromStringPool(library.file_format_specifics.Get<MdataSpecifics>().string_pool.data,
                                       s);
}

static ErrorCodeOr<Reader> CreateMdataFileReader(Library const& library, LibraryPath library_file_path) {
    auto const mdata_info = library.file_format_specifics.Get<MdataSpecifics>();
    auto f = mdata_info.files_by_path.Find(library_file_path.str);
    if (!f) return ErrorCode {FilesystemError::PathDoesNotExist};
    auto& file = **f;

    auto const read_pos = mdata_info.file_data_pool_offset + file.offset_in_file_data_pool;
    ASSERT(file.size_bytes > 0);

    if (mdata_info.file_data.size) {
        ASSERT(mdata_info.file_data.size);
        return Reader::FromMemory(mdata_info.file_data.SubSpan((usize)read_pos, (usize)file.size_bytes));
    } else {
        return Reader::FromFileSection(library.path, read_pos, file.size_bytes);
    }
}

static ErrorCodeOr<Library*>
ReadMdataFile(ArenaAllocator& arena, ArenaAllocator& scratch_arena, Reader& reader) {
    static_assert(k_endianness == Endianness::Little);
    reader.pos = 0;

    auto library_ptr = arena.NewUninitialised<Library>();
    PLACEMENT_NEW(library_ptr)
    Library {
        .create_file_reader = CreateMdataFileReader,
        .file_format_specifics = MdataSpecifics {},
    };
    auto& library = *library_ptr;
    auto& mdata_info = library.file_format_specifics.Get<MdataSpecifics>();

    {
        mdata::MasterHeader header;
        TRY(reader.Read(&header, sizeof(mdata::MasterHeader)));
        if (header.id_magic != mdata::HeaderIdMasterMagic) return ErrorCode(CommonError::InvalidFileFormat);
        library.name = arena.Clone(header.Name());
        library.revision = header.version;
        library.author = "FrozenPlain";
        library.id_string = IdStringForMdataLibraryAlloc(library.name, arena);
        library.id = HashLibraryIdString(library.id_string);
    }

    {
        mdata::ChunkHeader info_header;
        TRY(reader.Read(&info_header, sizeof(mdata::ChunkHeader)));
        if (info_header.size_bytes_of_following_data == 0) return ErrorCode(CommonError::InvalidFileFormat);
        if (info_header.id != mdata::HeaderIdInfoJson) return ErrorCode(CommonError::InvalidFileFormat);

        auto const json_string = scratch_arena.AllocateExactSizeUninitialised<char>(
            (usize)info_header.size_bytes_of_following_data);
        TRY(reader.Read(json_string.data, json_string.size));

        using namespace json;

        auto parsed = Parse(json_string,
                            [&](EventHandlerStack&, Event const& event) {
                                {
                                    String tagline {};
                                    if (SetIfMatchingRef(event, "description", tagline)) {
                                        library.tagline = fmt::Format(arena, "{} (Mirage library)", tagline);
                                        return true;
                                    }
                                }

                                String url {};
                                if (SetIfMatching(event, "url", url, arena)) {
                                    library.library_url = url;
                                    return true;
                                }

                                if constexpr (false) {
                                    String s;
                                    if (SetIfMatching(event, "default_inst_relative_folder", s, arena))
                                        return true;
                                }

                                if constexpr (false) {
                                    String file_extension {};
                                    if (SetIfMatching(event, "file_extension", file_extension, arena))
                                        return true;
                                }

                                if constexpr (false) {
                                    u32 major;
                                    u32 minor;
                                    u32 patch;
                                    if (SetIfMatching(event, "required_floe_version_major", major))
                                        return true;
                                    if (SetIfMatching(event, "required_floe_version_minor", minor))
                                        return true;
                                    if (SetIfMatching(event, "required_floe_version_patch", patch))
                                        return true;
                                }

                                return false;
                            },
                            scratch_arena,
                            {});
        if (parsed.HasError()) return ErrorCode(CommonError::CorruptFile);
    }

    Span<mdata::ExtendedInstrumentInfo> ex_inst_infos {};
    Span<mdata::InstrumentInfo> inst_infos {};
    Span<mdata::SamplerRegionInfo> sampler_region_infos {};
    u32 num_instrument_samples = 0;
    u32 num_regions = 0;

    while (reader.pos < reader.size) {
        mdata::ChunkHeader header;
        TRY(reader.Read(&header, sizeof(mdata::ChunkHeader)));
        if (header.size_bytes_of_following_data <= 0) continue;
        auto const size_bytes_of_following_data = (u64)header.size_bytes_of_following_data;

        switch (header.id) {
            case mdata::HeaderIdInfoJson: {
                PanicIfReached(); // should be handled above
                break;
            }

            case mdata::HeaderIdStringPool: {
                mdata_info.string_pool =
                    arena.AllocateExactSizeUninitialised<char>(size_bytes_of_following_data);
                TRY(reader.Read((char*)mdata_info.string_pool.data, size_bytes_of_following_data));
                break;
            }

            case mdata::HeaderIdFileDataPool: {
                mdata_info.file_data_pool_offset = reader.pos;
                break;
            }

            case mdata::HeaderIdInstrumentInfoArray: {
                ASSERT(mdata_info.string_pool.size != 0); // string pool must be first
                auto num_insts = size_bytes_of_following_data / sizeof(mdata::InstrumentInfo);
                inst_infos = scratch_arena.AllocateExactSizeUninitialised<mdata::InstrumentInfo>(num_insts);
                TRY(reader.Read(inst_infos.data, size_bytes_of_following_data));
                break;
            }

            case mdata::HeaderIdExtendedInstrumentInfoArray: {
                auto num_insts = size_bytes_of_following_data / sizeof(mdata::ExtendedInstrumentInfo);
                ex_inst_infos =
                    scratch_arena.AllocateExactSizeUninitialised<mdata::ExtendedInstrumentInfo>(num_insts);
                TRY(reader.Read(ex_inst_infos.data, size_bytes_of_following_data));
                break;
            }

            case mdata::HeaderIdSamplerRegionInfoArray: {
                ASSERT(mdata_info.string_pool.size != 0); // string pool must be first
                auto num_samples = size_bytes_of_following_data / sizeof(mdata::SamplerRegionInfo);

                sampler_region_infos =
                    scratch_arena.AllocateExactSizeUninitialised<mdata::SamplerRegionInfo>(num_samples);
                TRY(reader.Read(sampler_region_infos.data, size_bytes_of_following_data));
                break;
            }

            case mdata::HeaderIdFileInfoArray: {
                auto num_files = size_bytes_of_following_data / sizeof(mdata::FileInfo);

                mdata_info.file_infos = arena.AllocateExactSizeUninitialised<mdata::FileInfo>(num_files);
                TRY(reader.Read(mdata_info.file_infos.data, size_bytes_of_following_data));

                for (auto& f : mdata_info.file_infos) {
                    if (f.file_type == mdata::FileTypeRawAudioSamples) {
                        // Confusingly, the file extension of raw audio samples was still wav, we amend that
                        // here. There could be various forms of raw samples, but in reality only 1 type was
                        // used.
                        auto const ext = path::Extension(GetString(library, f.virtual_filepath));
                        ASSERT_EQ(ext, ".wav"_s);
                        ASSERT_EQ(f.channels, 2);
                        ASSERT_EQ(f.audio_format, mdata::AudioFileTypeRaw16Pcm);
                        ASSERT_EQ(RoundPositiveFloat(f.sample_rate), 44100);

                        // We sneakily change the extension inside the string so that we can identify this
                        // file type later.
                        static_assert(".wav"_s.size == k_raw_16_bit_stereo_44100_format_ext.size);
                        CopyMemory((void*)ext.data, k_raw_16_bit_stereo_44100_format_ext.data, ext.size);
                    }
                }

                for (auto const& f : mdata_info.file_infos) {
                    if (f.folder_type != mdata::FolderTypeFiles) continue;
                    auto const name = GetString(library, f.name);
                    if (name == "icon.png" || name == "icon.jpg")
                        library.icon_image_path = GetString(library, f.virtual_filepath);
                    if (name == "background.png" || name == "background.jpg")
                        library.background_image_path = GetString(library, f.virtual_filepath);
                }

                mdata_info.files_by_path =
                    HashTable<String, mdata::FileInfo const*>::Create(arena, mdata_info.file_infos.size);
                for (auto& f : mdata_info.file_infos) {
                    if (f.file_type == mdata::FileTypeSpecialAudioData) continue;
                    auto const path = GetString(library, f.virtual_filepath);
                    bool const inserted = mdata_info.files_by_path.InsertGrowIfNeeded(arena, path, &f);
                    ASSERT(inserted);
                }

                for (auto const& f : mdata_info.file_infos) {
                    if (f.folder_type != mdata::FolderTypeIRs) continue;
                    auto const name = GetString(library, f.name_no_ext);
                    auto const path = GetString(library, f.virtual_filepath);
                    ASSERT(name.size <= k_max_ir_name_size);

                    auto ir = arena.NewUninitialised<ImpulseResponse>();
                    PLACEMENT_NEW(ir)
                    ImpulseResponse {
                        .library = library,
                        .name = name,
                        .path = {path},
                    };
                    library.irs_by_id.InsertGrowIfNeeded(arena, name, ir);
                }

                for (auto const& f : mdata_info.file_infos)
                    if (f.folder_type == mdata::FolderTypeSampler) ++num_instrument_samples;

                break;
            }

            case mdata::HeaderIdDirectoryEntryArray:
            case mdata::HeaderIdDirectoryEntryTreeRoots:
            default: {
                reader.pos += size_bytes_of_following_data;
                break;
            }
        }
    }

    library.insts_by_id = decltype(library.insts_by_id)::Create(arena, inst_infos.size);

    PathPool folders_path_pool;
    detail::InitialiseRootFolders(library, arena);

    for (auto& i : inst_infos) {
        auto const path = GetString(library, i.virtual_filepath);

        if (mdata::SpecialAudioDataFromInstPath(path) != mdata::SpecialAudioDataTypeNone) continue;

        auto const id = ({
            auto ident = path::Filename(path);
            if (library.insts_by_id.Find(ident)) {
                // The MDATA format didn't require instrument names to be unique, but we need uniqueness for
                // IDs now. Most instrument names were unique anyways in the available MDATA libraries.
                // However, the few conflicts that existed must be handled when we read old presets.
                // Therefore, be careful changing this renaming algorithm, it will effect the
                // conflict-resolution code used when parsing old presets.
                int num = 2;
                AllocatingWriter buf {arena};
                do {
                    buf.Clear();
                    fmt::Append(buf, "{} {}", ident, num++);
                } while (library.insts_by_id.Find(buf.WrittenString()));
                ident = buf.ToOwnedString();
            } else {
                ident = arena.Clone(ident);
            }
            ASSERT(ident.size <= k_max_instrument_id_size);
            ident;
        });

        auto folders = path::Directory(path).ValueOr({});
        folders = TrimStartIfMatches(folders, "sampler"_s);
        while (EndsWith(folders, '/'))
            folders.RemoveSuffix(1);
        while (StartsWith(folders, '/'))
            folders.RemovePrefix(1);

        auto inst = arena.NewUninitialised<Instrument>();
        PLACEMENT_NEW(inst)
        Instrument {
            .library = library,
            .name = id,
            .id = id,
            .folder =
                FindOrInsertFolderNode(&library.root_folders[ToInt(sample_lib::ResourceType::Instrument)],
                                       folders,
                                       6,
                                       {
                                           .node_allocator = arena,
                                           .name_allocator =
                                               FolderNodeAllocators::NameAllocator {
                                                   .path_pool = folders_path_pool,
                                                   .path_pool_arena = arena,
                                               },
                                       }),
        };

        bool velocity_layers_are_feathered =
            false; // velocity layer feathering used to be instrument wide rather than per-region
        auto trigger_event = TriggerEvent::NoteOn;
        auto groups_are_xfade_layers = false;
        for (auto const& i_ex : ex_inst_infos) {
            if (i_ex.inst_index == i.index) {
                if (i_ex.flags & mdata::InstExtendedFlagsGroupsAreXfadeLayers) groups_are_xfade_layers = true;
                if (i_ex.flags & mdata::InstExtendedFlagsFeatherVelocityLayers)
                    velocity_layers_are_feathered = true;
                if (i_ex.flags & mdata::InstExtendedFlagsTriggerOnRelease)
                    trigger_event = TriggerEvent::NoteOff;
            }
        }

        u32 max_rr_pos = 0;
        bool discard_inst = false;

        inst->regions = arena.NewMultiple<Region>(CheckedCast<usize>(i.total_num_regions));
        usize regions_span_index = 0;
        for (auto [group_index, group_info] : Enumerate(i.Groups())) {
            ASSERT_EQ(group_index, (usize)group_info.index);

            for (auto [region_index, region_info] : Enumerate<mdata::Index>(sampler_region_infos)) {
                if (region_info.inst_info_index != i.index) continue;
                if (region_info.group_index != group_info.index) continue;

                auto const file_info = mdata_info.file_infos[CheckedCast<usize>(region_info.file_info_index)];

                // Mirage had 'special' files that were used as markers for sine or white noise oscillators.
                // This functionality wasn't widely used. Floe has more advanced oscillator types so we
                // discard these special types. When loading Mirage presets we use Floe's new types instead.
                if (file_info.file_type == mdata::FileTypeSpecialAudioData) {
                    LogDebug(ModuleName::SampleLibrary, "Discarding special audio data '{}'", path);
                    ASSERT(regions_span_index == 0, "expecting special audio data to be on their own");
                    discard_inst = true;
                    break;
                }

                ASSERT(region_info.loop_end <= (s32)file_info.num_frames);

                auto const file_path = GetString(library, file_info.virtual_filepath);

                if (group_info.round_robin_or_xfade_index > (s32)max_rr_pos)
                    max_rr_pos = CheckedCast<u32>(group_info.round_robin_or_xfade_index);

                if (regions_span_index == inst->regions.size)
                    return ErrorCode(CommonError::InvalidFileFormat);
                inst->regions[regions_span_index++] = Region {
                    .path = {file_path},
                    .root_key = CheckedCast<u8>(region_info.root_note),
                    .loop =
                        {
                            .builtin_loop = ({
                                Optional<BuiltinLoop> l {};
                                if (region_info.looping_mode == mdata::SampleLoopingModeAlwaysLoopAnyRegion ||
                                    region_info.looping_mode == mdata::SampleLoopingModeAlwaysLoopSetRegion) {
                                    l = BuiltinLoop {
                                        .start_frame = region_info.loop_start,
                                        .end_frame = region_info.loop_end,
                                        .crossfade_frames = CheckedCast<u32>(region_info.loop_crossfade),
                                        .mode = LoopMode::Standard,
                                        .lock_loop_points = region_info.looping_mode ==
                                                            mdata::SampleLoopingModeAlwaysLoopSetRegion,
                                        .lock_mode = false,
                                    };
                                } else if (region_info.looping_mode ==
                                           mdata::SampleLoopingModeAlwaysLoopWholeRegion)
                                    l = BuiltinLoop {
                                        .start_frame = 0,
                                        .end_frame = file_info.num_frames,
                                        .crossfade_frames = 0,
                                        .mode = LoopMode::Standard,
                                        .lock_loop_points = true,
                                        .lock_mode = false,
                                    };
                                l;
                            }),
                            .loop_requirement = (region_info.looping_mode != mdata::SampleLoopingModeDefault)
                                                    ? LoopRequirement::AlwaysLoop
                                                    : LoopRequirement::Default,
                        },
                    .trigger =
                        {
                            .trigger_event = trigger_event,
                            .key_range = {CheckedCast<u8>(region_info.low_note),
                                          CheckedCast<u8>((int)region_info.high_note + 1)},
                            .velocity_range =
                                detail::MapMidiVelocityRangeToNewRange<u16>(region_info.low_velo,
                                                                            region_info.high_velo),
                            .round_robin_index = ({
                                Optional<u8> rr {};
                                if (!groups_are_xfade_layers &&
                                    group_info.round_robin_or_xfade_index != mdata::k_no_round_robin_or_xfade)
                                    rr = CheckedCast<u8>(group_info.round_robin_or_xfade_index);
                                rr;
                            }),
                            .feather_overlapping_velocity_layers = velocity_layers_are_feathered,
                        },
                    .audio_props =
                        {
                            // In Mirage, we would always apply a 10dB gain taper to the timbre knob. We don't
                            // do that in Floe. Since Mirage only ever had 2 xfade layers, we can recreate
                            // this behaviour by reducing the volume of the lower layer by 10dB.
                            .gain_db = (groups_are_xfade_layers && group_info.round_robin_or_xfade_index == 0)
                                           ? -10.0f
                                           : 0.0f,
                        },
                    .timbre_layering =
                        {
                            .layer_range = ({
                                Optional<Range<u8>> r {};
                                if (groups_are_xfade_layers) {
                                    switch (group_info.round_robin_or_xfade_index) {
                                        case 0: r = Range<u8> {0, 90}; break;
                                        case 1: r = Range<u8> {10, 100}; break;
                                        default: PanicIfReached();
                                    }
                                }
                                r;
                            }),
                        },
                };

                ++num_regions;
            }

            if (discard_inst) break;
        }

        if (discard_inst) continue;

        ASSERT_EQ((mdata::Index)inst->regions.size, i.total_num_regions);

        // The MDATA format does have a value to tell us what audio file to use for the GUI waveform but for
        // whatever reason I can't extract the value correctly. It's really not important though, just taking
        // the region closest to the middle of the keyboard works great.
        {
            int closest_to_mid = 1000;
            for (auto const& region : inst->regions) {
                auto const distance = Abs(region.root_key - 60);
                if (distance < closest_to_mid) {
                    closest_to_mid = distance;
                    inst->audio_file_path_for_waveform = region.path;
                }
            }
        }

        auto const inserted = library.insts_by_id.InsertWithoutGrowing(id, inst);
        ASSERT(inserted);
    }

    library_ptr->num_regions = num_regions;
    library_ptr->num_instrument_samples = num_instrument_samples;

    return library_ptr;
}

ErrorCodeOr<u64> MdataHash(String, Reader& reader) {
    reader.pos = 0;
    mdata::MasterHeader header;
    TRY(reader.Read(&header, sizeof(mdata::MasterHeader)));
    if (header.id_magic != mdata::HeaderIdMasterMagic) return ErrorCode(CommonError::InvalidFileFormat);
    return Hash(header.Name());
}

LibraryPtrOrError
ReadMdata(Reader& reader, String filepath, ArenaAllocator& result_arena, ArenaAllocator& scratch_arena) {
    auto library = ({
        auto o = ReadMdataFile(result_arena, scratch_arena, reader);
        if (o.HasError()) {
            LogDebug(ModuleName::SampleLibrary, "Failed to read mdata file: {}", o.Error());
            return Error {o.Error(), {}};
        }
        o.Value();
    });

    library->path = filepath.Clone(result_arena);
    if (reader.memory)
        library->file_format_specifics.Get<MdataSpecifics>().file_data = {reader.memory, reader.size};

    MUST(detail::PostReadBookkeeping(*library, result_arena, scratch_arena));

    // The PERFORM page didn't used to exist. We need to utilise some vignette on old libraries.
    if (IsAnyOf(HashFnv1a(library->name),
                Array {
                    HashFnv1a("Feedback Loops"),
                    HashFnv1a("Isolated Signals"),
                    HashFnv1a("Music Box Suite"),
                    HashFnv1a("Music Box Suite Free"),
                    HashFnv1a("Paranormal"),
                })) {
        library->background_overlay.vignette.colour = 0x66000000;
        library->background_overlay.panel_tint.colour = 0x0D000000;
    }

    // In the MDATA format when velocity-feathering was enabled for an instrument, adjacent velocity layers
    // were automatically made to overlap. We recreate that old behaviour here, taking into account that now
    // velocity feathering is a per-region setting.
    for (auto [key, inst_ptr, _] : library->insts_by_id) {
        auto& inst = *inst_ptr;

        // With MDATA, the velocity feathering feature was instrument-wide rather then per-region so we can
        // just check that first.
        if (!inst.regions.size || !inst.regions[0].trigger.feather_overlapping_velocity_layers) continue;

        Sort(inst.regions, [](Region const& a, Region const& b) {
            return a.trigger.velocity_range.start < b.trigger.velocity_range.start;
        });

        for (auto const trigger_event_index : ::Range(ToInt(TriggerEvent::Count))) {
            for (auto const rr_group : inst.round_robin_sequence_groups[trigger_event_index]) {
                for (auto const rr_index : ::Range(rr_group.max_rr_pos + 1)) {
                    auto const group = ({
                        auto buffer =
                            scratch_arena.AllocateExactSizeUninitialised<Region*>(inst.regions.size);
                        usize num_in_group = 0;
                        for (auto& region : inst.regions)
                            if (!region.trigger.round_robin_index ||
                                region.trigger.round_robin_index.Value() == rr_index)
                                buffer[num_in_group++] = &region;
                        buffer.SubSpan(0, num_in_group);
                    });

                    ArrayList<ArrayList<Region*>*> key_range_bins {};
                    for (auto& region : group) {
                        bool was_put_in_bin = false;
                        for (auto const bin : key_range_bins) {
                            if (region->trigger.key_range == (*bin)[0]->trigger.key_range) {
                                Append(*bin, scratch_arena, region);
                                was_put_in_bin = true;
                                break;
                            }
                        }
                        if (!was_put_in_bin) {
                            auto const bin = scratch_arena.New<ArrayList<Region*>>();
                            Append(*bin, scratch_arena, region);
                            Append(key_range_bins, scratch_arena, bin);
                        }
                    }

                    constexpr f32 k_overlap_percent = 0.33f;
                    for (auto const bin : key_range_bins) {
                        auto& regions = *bin;
                        if (regions.size == 1) continue;

                        // I don't know why this is the case, but some in-development MDATAs have this region
                        // range, let's just skip it for now because library development will transition to
                        // the Lua format anyways.
                        if (regions[0]->trigger.key_range == Range<u8> {1, 2}) continue;

                        auto const new_ranges =
                            scratch_arena.AllocateExactSizeUninitialised<Range<u16>>(regions.size);

                        for (auto const i : ::Range(regions.size)) {
                            auto& region = regions[i];

                            Range<u16> new_range {region->trigger.velocity_range.start,
                                                  region->trigger.velocity_range.end};

                            if (i != 0) {
                                auto const& prev_region = regions[i - 1];
                                if (prev_region->trigger.velocity_range.end ==
                                    region->trigger.velocity_range.start) {
                                    auto const delta =
                                        (s16)(prev_region->trigger.velocity_range.Size() * k_overlap_percent);
                                    ASSERT(new_range.start > delta);
                                    new_range.start -= delta;
                                }
                            }

                            if (i != (regions.size - 1)) {
                                auto const& next_region = regions[i + 1];
                                if (next_region->trigger.velocity_range.start ==
                                    region->trigger.velocity_range.end) {
                                    auto const delta =
                                        (s16)(next_region->trigger.velocity_range.Size() * k_overlap_percent);
                                    ASSERT(new_range.end < 1000);
                                    new_range.end += delta;
                                }
                            }

                            new_ranges[i] = new_range;
                        }

                        for (auto const i : ::Range(regions.size))
                            regions[i]->trigger.velocity_range = new_ranges[i];

                        for (auto const vel : ::Range<u16>(1000)) {
                            int num = 0;
                            for (auto region : regions)
                                if (region->trigger.velocity_range.Contains(vel)) ++num;
                            ASSERT(num <= 2);
                        }
                    }
                }
            }
        }
    }

    return library;
}

} // namespace sample_lib

TEST_REGISTRATION(RegisterLibraryMdataTests) {}
