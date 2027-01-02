// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/reader.hpp"

#include "shared/audio/audio_data.hpp"

constexpr String k_raw_16_bit_stereo_44100_format_ext = ".r16";

enum class AudioFileError : u8 {
    FileHasInvalidData,
    UnsupportedFormat,
    NotMonoOrStereo,
    ApiError,
    OggIsNotVorbis,
};
extern ErrorCodeCategory const audio_file_error_category;
inline ErrorCodeCategory const& ErrorCategoryForEnum(AudioFileError) { return audio_file_error_category; }

enum class AudioFileFormat : u8 { Wav, Flac, Aiff, Mp3, Ogg };

// Uses the file extension.
Optional<AudioFileFormat> AudioFileFormatFromPath(String path);

// A loop stored in a WAV file's sampler ("smpl") chunk, as the file states it: it might not be valid.
struct WavFileLoop {
    enum class Type : u8 { Forward, PingPong, Backward };
    u64 start_frame;
    u64 end_frame; // Exclusive.
    Type type;
};

struct WavFileLoopInfo {
    u64 num_frames;
    Optional<WavFileLoop> first_loop;
};

// Only reads the file's headers, not its audio.
ErrorCodeOr<WavFileLoopInfo> ReadWavFileLoopInfo(Reader& reader);

// reader is used to get the file data, not the path argument
ErrorCodeOr<AudioData> DecodeAudioFile(Reader& reader, String filepath_for_id, Allocator& allocator);

namespace tests {
// A silent 16-bit mono WAV. Like in a real file, the last frame of each loop is inclusive.
struct WavLoopChunkEntry {
    u32 type;
    u32 first_frame;
    u32 last_frame;
};
Span<u8 const> MakeWav(u32 num_frames, Span<WavLoopChunkEntry const> loops, Arena& arena);
} // namespace tests
