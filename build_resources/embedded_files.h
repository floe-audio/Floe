// SPDX-FileCopyrightText: 2018-2024 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char const* data;
    uint64_t size;
} EmbeddedString;

typedef struct {
    uint8_t const* data;
    uint64_t size;
    EmbeddedString filename;
} BinaryData;

typedef struct {
    BinaryData data;
    EmbeddedString id;
    EmbeddedString folder;
    EmbeddedString tag1;
    EmbeddedString tag2;
    EmbeddedString description;
} EmbeddedIr;

typedef struct {
    EmbeddedIr const* irs;
    uint32_t count;
} EmbeddedIrs;

// The section that each is for is in its data: see section_preset.hpp.
typedef struct {
    BinaryData data;
    EmbeddedString name;
} EmbeddedSectionPreset;

typedef struct {
    EmbeddedSectionPreset const* presets;
    uint32_t count;
} EmbeddedSectionPresets;

BinaryData EmbeddedFontAwesome();
BinaryData EmbeddedCustomIcons();
BinaryData EmbeddedRoboto();
BinaryData EmbeddedRobotoItalic();
BinaryData EmbeddedOutfitSemiBold();
BinaryData EmbeddedDefaultBackground();
BinaryData EmbeddedLogoImage();
BinaryData EmbeddedIconImage();
BinaryData EmbeddedJsonLua();

EmbeddedIrs GetEmbeddedIrs();
EmbeddedSectionPresets GetEmbeddedSectionPresets();

#ifdef __cplusplus
}
#endif
