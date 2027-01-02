// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "audio_file.hpp"

#include <FLAC/ordinals.h>
#include <FLAC/stream_decoder.h>
#include <dr_mp3.h>
#include <dr_wav.h>
#include <xxhash.h>
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_COMMENTS
#include <stb_vorbis.c>

#include "base/foundation/foundation.hpp"
#include "base/testing/benchmark_framework.hpp"
#include "base/testing/test_framework.hpp"

ErrorCodeCategory const audio_file_error_category {
    .category_id = "AUD",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        String str {};
        switch ((AudioFileError)code.code) {
            case AudioFileError::FileHasInvalidData: str = "file does not contain valid data"; break;
            case AudioFileError::UnsupportedFormat: str = "file must be FLAC, WAV, AIFF, MP3 or OGG"; break;
            case AudioFileError::NotMonoOrStereo: str = "file must be mono or stereo"; break;
            case AudioFileError::ApiError: str = "bug in audio decoder"; break;
            case AudioFileError::OggIsNotVorbis:
                str = "OGG file must contain Vorbis audio, not Opus or another codec";
                break;
        }
        return writer.WriteChars(str);
    },
};

// Integer sources up to 24 bits are stored as integers of the smallest format that holds them. Everything
// else is stored as float.
static AudioSampleFormat FormatForIntegerBitDepth(u32 bits_per_sample) {
    if (!k_store_samples_at_native_bit_depth) return AudioSampleFormat::Float32;
    if (bits_per_sample <= 16) return AudioSampleFormat::Int16;
    if (bits_per_sample <= 24) return AudioSampleFormat::Int24;
    return AudioSampleFormat::Float32;
}

static u32 IntegerBits(AudioSampleFormat format) {
    switch (format) {
        case AudioSampleFormat::Int16: return 16;
        case AudioSampleFormat::Int24: return 24;
        case AudioSampleFormat::Float32:
        case AudioSampleFormat::Count: break;
    }
    PanicIfReached();
}

static Span<u8> AllocateSampleStorage(Allocator& allocator, usize num_samples, AudioSampleFormat format) {
    auto const sample_bytes = num_samples * BytesPerSample(format);
    auto const storage = allocator.AllocBytes(sample_bytes + k_audio_data_padding_bytes, alignof(f32));
    ZeroMemory(storage.SubSpan(sample_bytes));
    return storage;
}

ALWAYS_INLINE static void WriteInt24(u8* destination, s32 value) {
    destination[0] = (u8)value;
    destination[1] = (u8)(value >> 8);
    destination[2] = (u8)(value >> 16);
}

static bool IsAllZeros(Span<u8 const> bytes) {
    for (auto const byte : bytes)
        if (byte) return false;
    return true;
}

static ErrorCodeOr<AudioData> DecodeFlac(Reader& reader, Allocator& allocator) {
    auto decoder = FLAC__stream_decoder_new();
    if (decoder == nullptr) Panic("out of memory");
    DEFER { FLAC__stream_decoder_delete(decoder); };

    struct Context {
        Reader& reader;
        Allocator& allocator;
        Optional<u64> hash {};
        u8 channels {};
        f32 sample_rate {};
        u32 num_frames {};
        AudioSampleFormat format {};
        Span<u8> interleaved_samples {};
        usize samples_pos {};
        u32 bits_per_sample {};
        Optional<FLAC__StreamDecoderErrorStatus> flac_error {};
        Optional<ErrorCode> error_code {};
    } context {
        .reader = reader,
        .allocator = allocator,
    };

    auto const init_status = FLAC__stream_decoder_init_stream(
        decoder,
        [](FLAC__StreamDecoder const*, FLAC__byte buffer[], usize* bytes, void* user_data)
            -> FLAC__StreamDecoderReadStatus {
            ZoneScopedN("reading file");
            // Read callback
            if (!user_data) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
            auto& context = *((Context*)user_data);

            if (!bytes) {
                context.error_code = AudioFileError::ApiError;
                return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
            }
            auto const requested_bytes = *bytes;

            auto outcome = context.reader.Read({buffer, *bytes});
            if (outcome.HasError()) {
                context.error_code = outcome.Error();
                return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
            }
            *bytes = outcome.Value();

            if (*bytes != requested_bytes) return FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;

            return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
        },
        [](FLAC__StreamDecoder const*,
           FLAC__uint64 absolute_byte_offset,
           void* user_data) -> FLAC__StreamDecoderSeekStatus {
            // Seek callback
            if (!user_data) return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
            auto& context = *((Context*)user_data);
            if (absolute_byte_offset > context.reader.size) return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
            context.reader.pos = (usize)absolute_byte_offset;
            return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
        },
        [](FLAC__StreamDecoder const*,
           FLAC__uint64* absolute_byte_offset,
           void* user_data) -> FLAC__StreamDecoderTellStatus {
            // Tell callback
            if (!user_data) return FLAC__STREAM_DECODER_TELL_STATUS_ERROR;
            auto& context = *((Context*)user_data);
            if (!absolute_byte_offset) {
                context.error_code = AudioFileError::ApiError;
                return FLAC__STREAM_DECODER_TELL_STATUS_ERROR;
            }
            *absolute_byte_offset = context.reader.pos;
            return FLAC__STREAM_DECODER_TELL_STATUS_OK;
        },
        [](FLAC__StreamDecoder const*,
           FLAC__uint64* stream_length,
           void* user_data) -> FLAC__StreamDecoderLengthStatus {
            // Length callback
            if (!user_data) return FLAC__STREAM_DECODER_LENGTH_STATUS_ERROR;
            auto& context = *((Context*)user_data);
            if (!stream_length) {
                context.error_code = AudioFileError::ApiError;
                return FLAC__STREAM_DECODER_LENGTH_STATUS_ERROR;
            }
            *stream_length = context.reader.size;
            return FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
        },
        [](FLAC__StreamDecoder const*, void* user_data) -> FLAC__bool {
            // Is end-of-file callback
            if (!user_data) return false;
            auto& context = *((Context*)user_data);
            return context.reader.pos == context.reader.size;
        },
        [](FLAC__StreamDecoder const*,
           FLAC__Frame const* frame,
           FLAC__int32 const* const buffer[],
           void* user_data) -> FLAC__StreamDecoderWriteStatus {
            ZoneScopedN("writing");
            // Write callback
            if (!user_data) return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
            auto& context = *((Context*)user_data);

            if (!frame || !buffer) {
                context.error_code = AudioFileError::ApiError;
                return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
            }

            auto const start_pos = context.samples_pos;

            if (frame->header.channels == 0 || frame->header.channels > 2) {
                context.error_code = AudioFileError::NotMonoOrStereo;
                return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
            }

            if (frame->header.channels != context.channels) {
                context.error_code = ErrorCode(AudioFileError::FileHasInvalidData,
                                               "FLAC frame channels differ from STREAMINFO");
                return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
            }

            if ((u64)start_pos + ((u64)frame->header.blocksize * frame->header.channels) >
                (u64)context.num_frames * context.channels) {
                context.error_code = ErrorCode(AudioFileError::FileHasInvalidData,
                                               "FLAC has more samples than STREAMINFO states");
                return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
            }

            u32 bits_per_sample = frame->header.bits_per_sample;
            if (!bits_per_sample) bits_per_sample = context.bits_per_sample;
            if (!bits_per_sample) return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;

            // Everything the loops need is copied into locals: the byte writes could otherwise alias the
            // context, forcing it to be reloaded for every sample.
            auto const num_frames = frame->header.blocksize;
            auto const format = context.format;
            u8* __restrict const out =
                context.interleaved_samples.data + (start_pos * BytesPerSample(format));
            auto const first_channel = buffer[0];
            auto const second_channel = frame->header.channels == 2 ? buffer[1] : nullptr;

            auto const write_interleaved = [=](auto write_sample) ALWAYS_INLINE {
                if (second_channel) {
                    for (auto const frame_index : Range((usize)num_frames)) {
                        write_sample(out, frame_index * 2, first_channel[frame_index]);
                        write_sample(out, (frame_index * 2) + 1, second_channel[frame_index]);
                    }
                } else {
                    for (auto const frame_index : Range((usize)num_frames))
                        write_sample(out, frame_index, first_channel[frame_index]);
                }
            };

            switch (format) {
                case AudioSampleFormat::Int16:
                case AudioSampleFormat::Int24: {
                    if (bits_per_sample > IntegerBits(format)) {
                        context.error_code =
                            ErrorCode(AudioFileError::FileHasInvalidData,
                                      "FLAC frame bit depth is larger than STREAMINFO states");
                        return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
                    }

                    // Shifting up to the storage's bit depth gives exactly the same float value when it's
                    // later scaled by the storage's range.
                    auto const shift = IntegerBits(format) - bits_per_sample;

                    if (format == AudioSampleFormat::Int16) {
                        write_interleaved(
                            [shift](u8* destination, usize sample_index, s32 value) ALWAYS_INLINE {
                                auto const val16 = (s16)((u32)value << shift);
                                __builtin_memcpy_inline(destination + (sample_index * sizeof(s16)),
                                                        &val16,
                                                        sizeof(val16));
                            });
                    } else {
                        write_interleaved(
                            [shift](u8* destination, usize sample_index, s32 value) ALWAYS_INLINE {
                                WriteInt24(destination + (sample_index * 3), (s32)((u32)value << shift));
                            });
                    }
                    break;
                }
                case AudioSampleFormat::Float32: {
                    auto const divisor = (f32)(1ull << (bits_per_sample - 1));
                    write_interleaved(
                        [divisor](u8* destination, usize sample_index, s32 value) ALWAYS_INLINE {
                            auto const val = (f32)value / divisor;
                            __builtin_memcpy_inline(destination + (sample_index * sizeof(f32)),
                                                    &val,
                                                    sizeof(val));
                        });
                    break;
                }
                case AudioSampleFormat::Count: PanicIfReached();
            }
            context.samples_pos += frame->header.blocksize * frame->header.channels;

            return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
        },
        [](FLAC__StreamDecoder const*, FLAC__StreamMetadata const* metadata, void* user_data) {
            ZoneScopedN("metadata");
            // Metadata callback
            // The StreamInfo block will always be before the stream
            if (!user_data) return;
            auto& context = *((Context*)user_data);
            if (!metadata) return;
            if (metadata->type != FLAC__METADATA_TYPE_STREAMINFO) return;
            auto const& info = metadata->data.stream_info;

            if (info.channels == 0 || info.channels > 2) {
                context.error_code = AudioFileError::NotMonoOrStereo;
                return;
            }

            if (info.total_samples == 0 || info.total_samples > LargestRepresentableValue<u32>()) {
                context.error_code = ErrorCode(AudioFileError::FileHasInvalidData,
                                               "FLAC STREAMINFO has unsupported total samples");
                return;
            }

            ASSERT_EQ(context.bits_per_sample, 0u);

            context.bits_per_sample = info.bits_per_sample;

            // The MD5 is optional: it's all zeros when the encoder didn't write one.
            if (!IsAllZeros({info.md5sum, sizeof(info.md5sum)}))
                context.hash = Hash(Span<u8 const> {info.md5sum, sizeof(info.md5sum)});
            context.sample_rate = (f32)info.sample_rate;
            context.channels = CheckedCast<u8>(info.channels);
            context.num_frames = CheckedCast<u32>(info.total_samples);
            context.format = FormatForIntegerBitDepth(info.bits_per_sample);
            context.interleaved_samples = AllocateSampleStorage(context.allocator,
                                                                (usize)info.total_samples * info.channels,
                                                                context.format);
        },
        [](FLAC__StreamDecoder const*, FLAC__StreamDecoderErrorStatus status, void* user_data) {
            // Error callback
            if (!user_data) return;
            auto& context = *((Context*)user_data);
            context.flac_error = status;
        },
        &context);

    if (init_status != FLAC__STREAM_DECODER_INIT_STATUS_OK) {
        switch (init_status) {
            case FLAC__STREAM_DECODER_INIT_STATUS_OK: break;
            case FLAC__STREAM_DECODER_INIT_STATUS_UNSUPPORTED_CONTAINER: PanicIfReached(); break;
            case FLAC__STREAM_DECODER_INIT_STATUS_INVALID_CALLBACKS: PanicIfReached(); break;
            case FLAC__STREAM_DECODER_INIT_STATUS_MEMORY_ALLOCATION_ERROR: PanicIfReached(); break;
            case FLAC__STREAM_DECODER_INIT_STATUS_ERROR_OPENING_FILE: PanicIfReached(); break;
            case FLAC__STREAM_DECODER_INIT_STATUS_ALREADY_INITIALIZED: PanicIfReached(); break;
        }
        return ErrorCode(AudioFileError::FileHasInvalidData,
                         FLAC__StreamDecoderInitStatusString[init_status]);
    }
    DEFER { FLAC__stream_decoder_finish(decoder); };

    auto const process_success = FLAC__stream_decoder_process_until_end_of_stream(decoder);

    if (!process_success || context.flac_error || context.error_code) {
        if (context.interleaved_samples.size) allocator.Free(context.interleaved_samples);
        if (context.error_code) return *context.error_code;
        if (context.flac_error)
            return ErrorCode(AudioFileError::FileHasInvalidData,
                             FLAC__StreamDecoderErrorStatusString[*context.flac_error]);
        return ErrorCode(AudioFileError::FileHasInvalidData,
                         "FLAC__stream_decoder_process_until_end_of_stream");
    }

    auto const num_sample_bytes =
        (usize)context.num_frames * context.channels * BytesPerSample(context.format);
    return AudioData {
        .hash = context.hash.ValueOr(XXH3_64bits(context.interleaved_samples.data, num_sample_bytes)),
        .channels = context.channels,
        .sample_rate = context.sample_rate,
        .num_frames = context.num_frames,
        .format = context.format,
        .interleaved_samples = context.interleaved_samples,
    };
}

struct DecoderReader {
    Reader& reader;
    Optional<ErrorCode> error_code {};
};

static usize ReadForDecoder(DecoderReader& context, void* buffer_out, usize bytes_to_read) {
    ZoneScopedN("reading file");
    auto outcome = context.reader.Read({(u8*)buffer_out, bytes_to_read});
    if (outcome.HasError()) {
        context.error_code = outcome.Error();
        return 0;
    }
    return outcome.Value();
}

static bool SeekForDecoder(DecoderReader& context, s64 new_pos) {
    if (new_pos < 0 || (u64)new_pos > context.reader.size) return false;
    context.reader.pos = (usize)new_pos;
    return true;
}

enum class WavMetadata : u8 { Skip, Read };

// Call drwav_uninit if this succeeds.
static ErrorCodeOr<void> InitWavOrAiff(drwav& wav, DecoderReader& context, WavMetadata metadata) {
    auto const on_read = [](void* user_data, void* buffer_out, size_t bytes_to_read) -> size_t {
        return ReadForDecoder(*(DecoderReader*)user_data, buffer_out, bytes_to_read);
    };
    auto const on_seek = [](void* user_data, int offset, drwav_seek_origin origin) -> drwav_bool32 {
        auto& context = *(DecoderReader*)user_data;
        auto const new_pos = ({
            s64 pos {};
            switch (origin) {
                case DRWAV_SEEK_SET: pos = offset; break;
                case DRWAV_SEEK_CUR: pos = (s64)context.reader.pos + offset; break;
                case DRWAV_SEEK_END: pos = (s64)context.reader.size + offset; break;
            }
            pos;
        });
        return SeekForDecoder(context, new_pos);
    };
    auto const on_tell = [](void* user_data, drwav_int64* cursor) -> drwav_bool32 {
        auto& context = *(DecoderReader*)user_data;
        *cursor = (drwav_int64)context.reader.pos;
        return DRWAV_TRUE;
    };

    auto const success = ({
        drwav_bool32 s {};
        switch (metadata) {
            case WavMetadata::Skip: s = drwav_init(&wav, on_read, on_seek, on_tell, &context, nullptr); break;
            case WavMetadata::Read:
                s = drwav_init_with_metadata(&wav, on_read, on_seek, on_tell, &context, 0, nullptr);
                break;
        }
        s;
    });
    if (!success) {
        if (context.error_code) return *context.error_code;
        return ErrorCode {AudioFileError::FileHasInvalidData};
    }
    return k_success;
}

ErrorCodeOr<WavFileLoopInfo> ReadWavFileLoopInfo(Reader& reader) {
    DecoderReader context {.reader = reader};
    drwav wav;
    TRY(InitWavOrAiff(wav, context, WavMetadata::Read));
    DEFER { drwav_uninit(&wav); };
    if (context.error_code) return *context.error_code;

    WavFileLoopInfo result {.num_frames = wav.totalPCMFrameCount};
    for (auto const& metadata : Span {wav.pMetadata, wav.metadataCount}) {
        if (metadata.type != drwav_metadata_type_smpl || !metadata.data.smpl.sampleLoopCount) continue;
        auto const& loop = metadata.data.smpl.pLoops[0];
        result.first_loop = WavFileLoop {
            .start_frame = loop.firstSampleOffset,
            .end_frame = (u64)loop.lastSampleOffset + 1,
            .type = ({
                auto t = WavFileLoop::Type::Forward; // Manufacturers can define their own types.
                if (loop.type == drwav_smpl_loop_type_pingpong) t = WavFileLoop::Type::PingPong;
                if (loop.type == drwav_smpl_loop_type_backward) t = WavFileLoop::Type::Backward;
                t;
            }),
        };
        break;
    }
    return result;
}

static ErrorCodeOr<AudioData> DecodeWavOrAiff(Reader& reader, Allocator& allocator) {
    DecoderReader context {.reader = reader};

    drwav wav;
    TRY(InitWavOrAiff(wav, context, WavMetadata::Skip));
    DEFER { drwav_uninit(&wav); };

    if (wav.channels == 0 || wav.channels > 2) return ErrorCode {AudioFileError::NotMonoOrStereo};

    // dr_wav trusts the frame count in an AIFF's header, but the file could be cut short or corrupt.
    auto const num_frames = ({
        auto n = wav.totalPCMFrameCount;
        if (wav.container == drwav_container_aiff) {
            auto const bytes_present = reader.size - Min<u64>(reader.size, wav.dataChunkDataPos);
            n = Min<u64>(n, Min<u64>(bytes_present, wav.dataChunkDataSize) / wav.fmt.blockAlign);
            if (!n) return ErrorCode {AudioFileError::FileHasInvalidData};
        }
        n;
    });

    auto const format =
        wav.translatedFormatTag == DR_WAVE_FORMAT_PCM && (wav.bitsPerSample == 16 || wav.bitsPerSample == 24)
            ? FormatForIntegerBitDepth(wav.bitsPerSample)
            : AudioSampleFormat::Float32;

    auto const num_samples = (usize)num_frames * wav.channels;
    auto const storage = AllocateSampleStorage(allocator, num_samples, format);

    auto const num_frames_read = ({
        u64 n = 0;
        switch (format) {
            case AudioSampleFormat::Int16:
                n = drwav_read_pcm_frames_s16(&wav,
                                              num_frames,
                                              CheckedPointerCast<drwav_int16*>(storage.data));
                break;
            case AudioSampleFormat::Int24: {
                // 24-bit samples are given in the top 3 bytes of each s32.
                drwav_int32 chunk[2048];
                auto const frames_per_chunk = ArraySize(chunk) / wav.channels;
                while (n != num_frames) {
                    auto const frames_read =
                        drwav_read_pcm_frames_s32(&wav, Min<u64>(frames_per_chunk, num_frames - n), chunk);
                    if (!frames_read) break;
                    auto const out = storage.data + (n * wav.channels * 3);
                    for (auto const sample_index : Range((usize)frames_read * wav.channels))
                        WriteInt24(out + (sample_index * 3), chunk[sample_index] >> 8);
                    n += frames_read;
                }
                break;
            }
            case AudioSampleFormat::Float32:
                n = drwav_read_pcm_frames_f32(&wav, num_frames, CheckedPointerCast<f32*>(storage.data));
                break;
            case AudioSampleFormat::Count: PanicIfReached();
        }
        n;
    });

    if (num_frames_read != num_frames) {
        allocator.Free(storage);
        if (context.error_code) return *context.error_code;
        return ErrorCode {AudioFileError::FileHasInvalidData};
    }

    return AudioData {
        .hash = XXH3_64bits(storage.data, num_samples * BytesPerSample(format)),
        .channels = (u8)wav.channels,
        .sample_rate = (f32)wav.sampleRate,
        .num_frames = (u32)num_frames,
        .format = format,
        .interleaved_samples = storage,
    };
}

// For formats where the frame count comes from the file's header, which might be wrong. Rather than trusting
// it for the size of the allocation, the storage grows as frames are actually decoded. Having fewer frames
// than claimed is fine: the file might be cut short.
static ErrorCodeOr<AudioData> DecodeLossyFrames(Allocator& allocator,
                                                DecoderReader const& context,
                                                u64 claimed_num_frames,
                                                u32 channels,
                                                u32 sample_rate,
                                                auto read_frames) {
    if (!claimed_num_frames || claimed_num_frames > LargestRepresentableValue<u32>())
        return ErrorCode {AudioFileError::FileHasInvalidData};

    auto const bytes_per_frame = channels * sizeof(f32);

    // Typical files have well under 16 frames per byte, so growing is rare.
    auto capacity_frames = Min<u64>(claimed_num_frames, Max<u64>(context.reader.size * 16, 4096));
    auto storage =
        AllocateSampleStorage(allocator, (usize)capacity_frames * channels, AudioSampleFormat::Float32);

    u64 num_frames = 0;
    while (num_frames != claimed_num_frames) {
        if (num_frames == capacity_frames) {
            capacity_frames = Min<u64>(claimed_num_frames, capacity_frames * 2);
            auto const new_size = ((usize)capacity_frames * bytes_per_frame) + k_audio_data_padding_bytes;
            storage = allocator.Realloc<u8>(storage, (usize)num_frames * bytes_per_frame, new_size);
        }
        constexpr u64 k_max_frames_per_read = 1 << 16;
        auto const frames_read =
            read_frames(CheckedPointerCast<f32*>(storage.data + (num_frames * bytes_per_frame)),
                        (u32)Min(capacity_frames - num_frames, k_max_frames_per_read));
        if (!frames_read) break;
        num_frames += frames_read;
    }

    if (!num_frames || context.error_code) {
        allocator.Free(storage);
        if (context.error_code) return *context.error_code;
        return ErrorCode {AudioFileError::FileHasInvalidData};
    }

    auto const sample_bytes = (usize)num_frames * bytes_per_frame;
    storage = allocator.ShrinkTo(storage, sample_bytes + k_audio_data_padding_bytes);
    ZeroMemory(storage.SubSpan(sample_bytes));

    return AudioData {
        .hash = XXH3_64bits(storage.data, sample_bytes),
        .channels = (u8)channels,
        .sample_rate = (f32)sample_rate,
        .num_frames = (u32)num_frames,
        .format = AudioSampleFormat::Float32,
        .interleaved_samples = storage,
    };
}

static ErrorCodeOr<AudioData> DecodeMp3(Reader& reader, Allocator& allocator) {
    DecoderReader context {.reader = reader};

    drmp3 mp3;
    auto const init_success = drmp3_init(
        &mp3,
        [](void* user_data, void* buffer_out, size_t bytes_to_read) -> size_t {
            return ReadForDecoder(*(DecoderReader*)user_data, buffer_out, bytes_to_read);
        },
        [](void* user_data, int offset, drmp3_seek_origin origin) -> drmp3_bool32 {
            auto& context = *(DecoderReader*)user_data;
            auto const new_pos = ({
                s64 pos {};
                switch (origin) {
                    case DRMP3_SEEK_SET: pos = offset; break;
                    case DRMP3_SEEK_CUR: pos = (s64)context.reader.pos + offset; break;
                    case DRMP3_SEEK_END: pos = (s64)context.reader.size + offset; break;
                }
                pos;
            });
            return SeekForDecoder(context, new_pos);
        },
        [](void* user_data, drmp3_int64* cursor) -> drmp3_bool32 {
            *cursor = (drmp3_int64)((DecoderReader*)user_data)->reader.pos;
            return DRMP3_TRUE;
        },
        nullptr,
        &context,
        nullptr);
    if (!init_success) {
        if (context.error_code) return *context.error_code;
        return ErrorCode {AudioFileError::FileHasInvalidData};
    }
    DEFER { drmp3_uninit(&mp3); };

    if (mp3.channels == 0 || mp3.channels > 2) return ErrorCode {AudioFileError::NotMonoOrStereo};

    // If the file has a LAME tag, the encoder's delay and padding are already excluded from this, and from
    // the frames that we read. Without a tag there's no way to know them.
    auto const claimed_num_frames = drmp3_get_pcm_frame_count(&mp3);

    return DecodeLossyFrames(
        allocator,
        context,
        claimed_num_frames,
        mp3.channels,
        mp3.sampleRate,
        [&](f32* out, u32 num_frames) { return (u32)drmp3_read_pcm_frames_f32(&mp3, num_frames, out); });
}

static bool FirstOggPacketIsVorbis(Span<u8 const> file_data) {
    constexpr usize k_page_header_size = 27;
    constexpr auto k_vorbis_identification = "\x01vorbis"_s;
    if (file_data.size < k_page_header_size) return false;
    auto const num_segments = file_data[k_page_header_size - 1];
    auto const packet_pos = k_page_header_size + num_segments;
    if (file_data.size < packet_pos + k_vorbis_identification.size) return false;
    return file_data.SubSpan(packet_pos, k_vorbis_identification.size) ==
           k_vorbis_identification.ToConstByteSpan();
}

static ErrorCodeOr<AudioData> DecodeOgg(Reader& reader, Allocator& allocator) {
    DecoderReader context {.reader = reader};

    // stb_vorbis needs the whole file in memory.
    if (reader.size < 4 || reader.size > (usize)LargestRepresentableValue<int>())
        return ErrorCode {AudioFileError::FileHasInvalidData};
    auto& page_allocator = PageAllocator::Instance();
    auto const file_data = page_allocator.AllocBytes(reader.size, 16);
    DEFER { page_allocator.Free(file_data); };
    reader.pos = 0;
    if (TRY(reader.Read(file_data)) != file_data.size) return ErrorCode {AudioFileError::FileHasInvalidData};

    if (file_data.SubSpan(0, 4) != "OggS"_s.ToConstByteSpan())
        return ErrorCode {AudioFileError::FileHasInvalidData};
    if (!FirstOggPacketIsVorbis(file_data)) return ErrorCode {AudioFileError::OggIsNotVorbis};

    // Without a fixed buffer, tiny corrupt files can make stb_vorbis allocate gigabytes. Real files use about
    // 0.2 MB.
    auto const decoder_memory = page_allocator.AllocBytes(Mb(4), 16);
    DEFER { page_allocator.Free(decoder_memory); };
    stb_vorbis_alloc const decoder_allocation {
        .alloc_buffer = (char*)decoder_memory.data,
        .alloc_buffer_length_in_bytes = (int)decoder_memory.size,
    };

    int error = 0;
    auto const vorbis =
        stb_vorbis_open_memory(file_data.data, (int)file_data.size, &error, &decoder_allocation);
    if (!vorbis) return ErrorCode {AudioFileError::FileHasInvalidData};
    DEFER { stb_vorbis_close(vorbis); };

    auto const info = stb_vorbis_get_info(vorbis);
    if (info.channels <= 0 || info.channels > 2) return ErrorCode {AudioFileError::NotMonoOrStereo};

    return DecodeLossyFrames(allocator,
                             context,
                             stb_vorbis_stream_length_in_samples(vorbis),
                             (u32)info.channels,
                             info.sample_rate,
                             [&](f32* out, u32 num_frames) {
                                 auto const frames_read = stb_vorbis_get_samples_float_interleaved(
                                     vorbis,
                                     info.channels,
                                     out,
                                     (int)num_frames * info.channels);
                                 return (u32)Max(frames_read, 0);
                             });
}

Optional<AudioFileFormat> AudioFileFormatFromPath(String path) {
    struct Extension {
        String extension;
        AudioFileFormat format;
    };
    constexpr auto k_extensions = Array {
        Extension {".wav"_s, AudioFileFormat::Wav},
        Extension {".flac"_s, AudioFileFormat::Flac},
        Extension {".aif"_s, AudioFileFormat::Aiff},
        Extension {".aiff"_s, AudioFileFormat::Aiff},
        Extension {".aifc"_s, AudioFileFormat::Aiff},
        Extension {".mp3"_s, AudioFileFormat::Mp3},
        Extension {".ogg"_s, AudioFileFormat::Ogg},
    };
    auto const path_extension = path::Extension(path);
    for (auto const& e : k_extensions)
        if (IsEqualToCaseInsensitiveAscii(path_extension, e.extension)) return e.format;
    return k_nullopt;
}

ErrorCodeOr<AudioData> DecodeAudioFile(Reader& reader, String filepath_for_id, Allocator& allocator) {
    if (path::Extension(filepath_for_id) == k_raw_16_bit_stereo_44100_format_ext) {
        ZoneScopedN("raw");
        auto const num_samples = reader.size / sizeof(s16);
        auto const sample_bytes = num_samples * sizeof(s16);
        auto const storage = AllocateSampleStorage(allocator, num_samples, AudioSampleFormat::Int16);
        usize bytes_pos = 0;
        while (bytes_pos != sample_bytes) {
            auto const outcome = reader.Read({storage.data + bytes_pos, sample_bytes - bytes_pos});
            if (outcome.HasError()) {
                allocator.Free(storage);
                return outcome.Error();
            }
            if (!outcome.Value()) {
                allocator.Free(storage);
                return ErrorCode {AudioFileError::FileHasInvalidData};
            }
            bytes_pos += outcome.Value();
        }
        AudioData audio {
            .hash = XXH3_64bits(storage.data, sample_bytes),
            .channels = 2,
            .sample_rate = 44100,
            .num_frames = (u32)(num_samples / 2),
            .format = AudioSampleFormat::Int16,
            .interleaved_samples = storage,
        };
        if (!k_store_samples_at_native_bit_depth) {
            auto const float_storage =
                AllocateSampleStorage(allocator, num_samples, AudioSampleFormat::Float32);
            CopySamplesAsFloat(audio, {CheckedPointerCast<f32*>(float_storage.data), num_samples});
            allocator.Free(storage);
            audio.format = AudioSampleFormat::Float32;
            audio.interleaved_samples = float_storage;
        }
        return audio;
    }

    auto const format = AudioFileFormatFromPath(filepath_for_id);
    if (!format) return ErrorCode {AudioFileError::UnsupportedFormat};
    switch (*format) {
        case AudioFileFormat::Wav:
        case AudioFileFormat::Aiff: {
            ZoneScopedN("wav/aiff");
            return DecodeWavOrAiff(reader, allocator);
        }
        case AudioFileFormat::Flac: {
            ZoneScopedN("flac");
            return DecodeFlac(reader, allocator);
        }
        case AudioFileFormat::Mp3: {
            ZoneScopedN("mp3");
            return DecodeMp3(reader, allocator);
        }
        case AudioFileFormat::Ogg: {
            ZoneScopedN("ogg");
            return DecodeOgg(reader, allocator);
        }
    }
    PanicIfReached();
}

//=================================================
//  _______        _
// |__   __|      | |
//    | | ___  ___| |_ ___
//    | |/ _ \/ __| __/ __|
//    | |  __/\__ \ |_\__ \
//    |_|\___||___/\__|___/
//
//=================================================

TEST_CASE(TestAudioFormats) {
    auto& a = tester.scratch_arena;
    auto const dir = String(path::Join(a, Array {TestFilesFolder(tester), "audio"}));

    struct TestFile {
        String name;
        AudioSampleFormat expected_format;
    };

    for (auto const& file : Array {
             TestFile {"16bit-mono.flac"_s, AudioSampleFormat::Int16},
             TestFile {"16bit-stereo.flac"_s, AudioSampleFormat::Int16},
             TestFile {"20bit-mono.flac"_s, AudioSampleFormat::Int24},
             TestFile {"24bit-mono.wav"_s, AudioSampleFormat::Int24},
             TestFile {"24bit-stereo.wav"_s, AudioSampleFormat::Int24},
             TestFile {"raw-pcm-16bit-stereo-44100.r16"_s, AudioSampleFormat::Int16},
         }) {
        CAPTURE(file.name);
        auto p = path::Join(a, Array {dir, file.name});
        auto reader = TRY(Reader::FromFile(p));
        auto audio = TRY(DecodeAudioFile(reader, p, a));
        CHECK(audio.channels);
        CHECK(audio.sample_rate != 0);
        CHECK(audio.num_frames != 0);
        CHECK_EQ(audio.format,
                 k_store_samples_at_native_bit_depth ? file.expected_format : AudioSampleFormat::Float32);
        CHECK_EQ(audio.interleaved_samples.size,
                 (audio.NumSamples() * BytesPerSample(audio.format)) + k_audio_data_padding_bytes);

        bool has_signal = false;
        for (auto const sample_index : Range(audio.NumSamples())) {
            auto const sample = SampleAsFloat(audio, sample_index);
            if (sample != 0) has_signal = true;
            if (sample < -1 || sample > 1) {
                CAPTURE(sample_index);
                CHECK(false);
                break;
            }
        }
        CHECK(has_signal);

        // The stored samples must convert to exactly the floats that a direct conversion gives.
        if (path::Extension(file.name) == ".wav"_s) {
            auto const file_data = TRY(ReadEntireFile(p, a));
            drwav wav;
            REQUIRE(drwav_init_memory(&wav, file_data.data, file_data.size, nullptr));
            DEFER { drwav_uninit(&wav); };
            auto const reference = a.Alloc<f32>(audio.NumSamples());
            REQUIRE_EQ(drwav_read_pcm_frames_f32(&wav, wav.totalPCMFrameCount, reference.data),
                       (u64)audio.num_frames);
            for (auto const sample_index : Range(audio.NumSamples())) {
                if (SampleAsFloat(audio, sample_index) != reference[sample_index]) {
                    CAPTURE(sample_index);
                    CHECK(false);
                    break;
                }
            }
        }
    }

    for (auto const name : Array {
             "8bit-4chan.wav"_s, // 4 channels are not supported
         }) {
        auto p = path::Join(a, Array {dir, name});
        auto reader = TRY(Reader::FromFile(p));
        auto outcome = DecodeAudioFile(reader, p, a);
        CHECK(outcome.HasError());
    }

    SUBCASE("truncated WAV loads the audio that is present") {
        auto const p = path::Join(a, Array {dir, "24bit-stereo.wav"_s});
        auto const file_data = TRY(ReadEntireFile(p, a));

        auto full_reader = Reader::FromMemory(file_data);
        auto const full = TRY(DecodeAudioFile(full_reader, p, a));

        auto truncated_reader = Reader::FromMemory(String(file_data).SubSpan(0, file_data.size / 2));
        auto const truncated = TRY(DecodeAudioFile(truncated_reader, p, a));

        CHECK_EQ(truncated.channels, full.channels);
        CHECK(truncated.num_frames != 0);
        CHECK(truncated.num_frames < full.num_frames);
        for (auto const sample_index : Range(truncated.NumSamples()))
            if (SampleAsFloat(truncated, sample_index) != SampleAsFloat(full, sample_index)) {
                CAPTURE(sample_index);
                CHECK(false);
                break;
            }
    }

    SUBCASE("FLACs without an MD5 are hashed by their audio") {
        auto const hash_without_md5 = [&](String filename) -> ErrorCodeOr<u64> {
            auto const p = path::Join(a, Array {dir, filename});
            auto const file_data = TRY(ReadEntireFile(p, a));
            // The marker, the metadata block header, then the STREAMINFO fields that come before the MD5.
            constexpr usize k_md5_offset = 4 + 4 + 18;
            FillMemory(file_data.SubSpan(k_md5_offset, 16).ToByteSpan(), 0);
            auto reader = Reader::FromMemory(file_data.ToConstByteSpan());
            return TRY(DecodeAudioFile(reader, p, a)).hash;
        };

        auto const mono = TRY(hash_without_md5("16bit-mono.flac"_s));
        CHECK_EQ(mono, TRY(hash_without_md5("16bit-mono.flac"_s)));
        CHECK_NEQ(mono, TRY(hash_without_md5("16bit-stereo.flac"_s)));
    }

    SUBCASE("FLAC with wrong STREAMINFO total samples") {
        auto const p = path::Join(a, Array {dir, "16bit-mono.flac"_s});
        auto const file_data = TRY(ReadEntireFile(p, a));

        // STREAMINFO's 36-bit total samples field occupies the low 4 bits of byte 21 and bytes 22-25.
        for (auto const total_samples : Array {0u, 1u}) {
            auto data = a.Clone(file_data);
            data[21] = (char)(data[21] & 0xF0);
            data[22] = (char)((total_samples >> 24) & 0xFF);
            data[23] = (char)((total_samples >> 16) & 0xFF);
            data[24] = (char)((total_samples >> 8) & 0xFF);
            data[25] = (char)(total_samples & 0xFF);

            auto reader = Reader::FromMemory(data);
            auto outcome = DecodeAudioFile(reader, p, a);
            CHECK(outcome.HasError());
        }
    }

    SUBCASE("AIFF with more frames in its header than in the file") {
        // clang-format off
        constexpr u8 k_aiff[] = {
            'F', 'O', 'R', 'M', 0, 0, 0, 54, 'A', 'I', 'F', 'F',
            'C', 'O', 'M', 'M', 0, 0, 0, 18,
            0, 1,                                     // channels
            0x10, 0, 0, 0,                            // frames
            0, 16,                                    // bits per sample
            0x40, 0x0E, 0xAC, 0x44, 0, 0, 0, 0, 0, 0, // 44100 as an 80-bit float
            'S', 'S', 'N', 'D', 0x20, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0,
            0x40, 0, 0xC0, 0, 0x20, 0,
        };
        // clang-format on
        auto reader = Reader::FromMemory(Span<u8 const> {k_aiff, sizeof(k_aiff)});
        auto const audio = TRY(DecodeAudioFile(reader, "a.AIF"_s, a));
        CHECK_EQ(audio.num_frames, 3u);
        CHECK_EQ(audio.channels, 1);
        CHECK_EQ(audio.sample_rate, 44100.0f);
        CHECK_EQ(SampleAsFloat(audio, 0), 0.5f);
        CHECK_EQ(SampleAsFloat(audio, 1), -0.5f);
        CHECK_EQ(SampleAsFloat(audio, 2), 0.25f);
    }

    SUBCASE("lossy files have the same length as the audio they were made from") {
        for (auto const name : Array {"1000-frames.mp3"_s, "1000-frames.ogg"_s}) {
            CAPTURE(name);
            auto const p = path::Join(a, Array {dir, name});
            auto reader = TRY(Reader::FromFile(p));
            auto const audio = TRY(DecodeAudioFile(reader, p, a));
            CHECK_EQ(audio.num_frames, 1000u);
            CHECK_EQ(audio.interleaved_samples.size,
                     (audio.NumSamples() * sizeof(f32)) + k_audio_data_padding_bytes);
        }
    }

    SUBCASE("MP3 with more frames in its tag than in the file") {
        auto const p = path::Join(a, Array {dir, "1000-frames.mp3"_s});
        auto const file_data = TRY(ReadEntireFile(p, a));
        auto const tag_pos = FindSpan(file_data, "Info"_s);
        REQUIRE(tag_pos);
        file_data[*tag_pos + 8] = 0;
        file_data[*tag_pos + 9] = 0x20;
        auto reader = Reader::FromMemory(file_data);
        auto const audio = TRY(DecodeAudioFile(reader, p, a));
        CHECK(audio.num_frames >= 1000);
        CHECK(audio.num_frames < 10000);
        CHECK_EQ(audio.interleaved_samples.size,
                 (audio.NumSamples() * sizeof(f32)) + k_audio_data_padding_bytes);
    }

    SUBCASE("OGG that isn't Vorbis") {
        u8 ogg[64] = {'O', 'g', 'g', 'S'};
        ogg[26] = 1; // number of segments
        CopyMemory(ogg + 28, "OpusHead", 8);
        auto reader = Reader::FromMemory(Span<u8 const> {ogg, sizeof(ogg)});
        auto const outcome = DecodeAudioFile(reader, "a.ogg"_s, a);
        REQUIRE(outcome.HasError());
        CHECK(outcome.Error() == ErrorCode {AudioFileError::OggIsNotVorbis});
    }

    return k_success;
}

Span<u8 const> tests::MakeWav(u32 num_frames, Span<WavLoopChunkEntry const> loops, Arena& arena) {
    ArrayList<u8> wav {};
    auto const add_text = [&](String text) { AppendSpan(wav, arena, text.ToConstByteSpan()); };
    auto const add_u32 = [&](u32 value) { AppendSpan(wav, arena, AsBytes(value)); };
    auto const add_u16 = [&](u16 value) { AppendSpan(wav, arena, AsBytes(value)); };

    constexpr u32 k_sample_rate = 44100;
    auto const data_size = num_frames * (u32)sizeof(s16);
    auto const smpl_size = 36 + ((u32)loops.size * 24);

    add_text("RIFF");
    add_u32(4 + (8 + 16) + (8 + data_size) + (loops.size ? 8 + smpl_size : 0));
    add_text("WAVE");

    add_text("fmt ");
    add_u32(16);
    add_u16(1); // PCM
    add_u16(1); // Channels
    add_u32(k_sample_rate);
    add_u32(k_sample_rate * sizeof(s16));
    add_u16(sizeof(s16));
    add_u16(16);

    add_text("data");
    add_u32(data_size);
    for (auto _ : Range(data_size))
        Append(wav, arena, (u8)0);

    if (loops.size) {
        add_text("smpl");
        add_u32(smpl_size);
        for (auto const header_field_index : Range(9))
            add_u32(header_field_index == 7 ? (u32)loops.size : 0);
        for (auto const& loop : loops) {
            add_u32(0); // Cue point
            add_u32(loop.type);
            add_u32(loop.first_frame);
            add_u32(loop.last_frame);
            add_u32(0); // Fraction
            add_u32(0); // Play count
        }
    }
    return wav.Items();
}

TEST_CASE(TestReadWavFileLoopInfo) {
    auto& a = tester.scratch_arena;
    auto const read = [&](Span<u8 const> wav) {
        auto reader = Reader::FromMemory(wav);
        return ReadWavFileLoopInfo(reader);
    };

    SUBCASE("no loops") {
        auto const info = TRY(read(tests::MakeWav(1000, {}, a)));
        CHECK_EQ(info.num_frames, 1000u);
        CHECK(!info.first_loop);
    }

    SUBCASE("the end is converted from inclusive to exclusive") {
        auto const info = TRY(read(tests::MakeWav(1000, Array {tests::WavLoopChunkEntry {0, 100, 999}}, a)));
        CHECK_EQ(info.num_frames, 1000u);
        REQUIRE(info.first_loop);
        CHECK_EQ(info.first_loop->start_frame, 100u);
        CHECK_EQ(info.first_loop->end_frame, 1000u);
    }

    SUBCASE("types") {
        using Type = WavFileLoop::Type;
        for (auto const [value, expected] : ArrayT<Pair<u32, Type>>({
                 {0, Type::Forward},
                 {1, Type::PingPong},
                 {2, Type::Backward},
                 {1234, Type::Forward},
             })) {
            CAPTURE(value);
            auto const info =
                TRY(read(tests::MakeWav(1000, Array {tests::WavLoopChunkEntry {value, 1, 2}}, a)));
            REQUIRE(info.first_loop);
            CHECK(info.first_loop->type == expected);
        }
    }

    SUBCASE("the first of several loops") {
        auto const info = TRY(read(
            tests::MakeWav(1000,
                           Array {tests::WavLoopChunkEntry {1, 10, 19}, tests::WavLoopChunkEntry {0, 30, 39}},
                           a)));
        REQUIRE(info.first_loop);
        CHECK_EQ(info.first_loop->start_frame, 10u);
        CHECK_EQ(info.first_loop->end_frame, 20u);
    }

    SUBCASE("values are given as they are, without overflowing") {
        auto const info =
            TRY(read(tests::MakeWav(1000, Array {tests::WavLoopChunkEntry {0, 5000, 0xffffffff}}, a)));
        REQUIRE(info.first_loop);
        CHECK_EQ(info.first_loop->start_frame, 5000u);
        CHECK_EQ(info.first_loop->end_frame, 0x100000000ull);
    }

    SUBCASE("every truncation is handled") {
        auto const wav = tests::MakeWav(50, Array {tests::WavLoopChunkEntry {0, 10, 19}}, a);
        for (auto const size : Range(wav.size))
            auto _ = read(wav.SubSpan(0, size));
    }

    SUBCASE("not a WAV") { CHECK(read("this isn't a WAV file"_s.ToConstByteSpan()).HasError()); }

    SUBCASE("a real file without loops") {
        auto const path = path::Join(a, Array {TestFilesFolder(tester), "audio"_s, "24bit-stereo.wav"_s});
        auto reader = TRY(Reader::FromFile(path));
        auto const info = TRY(ReadWavFileLoopInfo(reader));
        CHECK(!info.first_loop);
        auto audio_reader = TRY(Reader::FromFile(path));
        CHECK_EQ(info.num_frames, TRY(DecodeAudioFile(audio_reader, path, a)).num_frames);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterAudioFileTests) {
    REGISTER_TEST(TestAudioFormats);
    REGISTER_TEST(TestReadWavFileLoopInfo);
}

// Args are paths of audio files, each is decoded once in the way that the sample library server does.
BENCHMARK_FN void BenchmarkDecodeAudioFiles(benchmarks::BenchmarkContext const& context) {
    for (auto const path : context.args) {
        auto reader_outcome = Reader::FromFile(path);
        if (reader_outcome.HasError()) {
            StdPrintF(StdStream::Err, "Failed to open {}\n", path);
            return;
        }
        auto audio_outcome = DecodeAudioFile(reader_outcome.Value(), path, PageAllocator::Instance());
        if (audio_outcome.HasError()) {
            StdPrintF(StdStream::Err, "Failed to decode {}\n", path);
            return;
        }
        auto& audio = audio_outcome.Value();
        benchmarks::DoNotOptimise(audio);
        PageAllocator::Instance().Free(audio.interleaved_samples);
    }
}

BENCHMARK_REGISTRATION(RegisterAudioFileBenchmarks) {
    REGISTER_BENCHMARK_NAMED(BenchmarkDecodeAudioFiles, "DecodeAudioFiles");
}
