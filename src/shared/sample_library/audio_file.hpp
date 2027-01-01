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

// reader is used to get the file data, not the path argument
ErrorCodeOr<AudioData> DecodeAudioFile(Reader& reader, String filepath_for_id, Allocator& allocator);
