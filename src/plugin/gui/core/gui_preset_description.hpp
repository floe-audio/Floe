// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/foundation/utils/string.hpp"

#include "shared/state/preset_description.hpp"

#include "gui/framework/fonts.hpp"

struct PresetDescriptionDisplay {
    String top_text {};
    String bottom_text {};
    LongDescriptionKind kind = LongDescriptionKind::Auto;
};

// A description is stored as one string. When editing, it's 2 parts that match where each is displayed: the
// headline beside the preset name, and the details on the perform panel.
struct DescriptionParts {
    String headline {};
    String details {};
};

PUBLIC constexpr DescriptionParts SplitDescriptionIntoParts(String description) {
    auto const newline_index = Find(description, '\n');
    if (!newline_index) return {.headline = WhitespaceStripped(description)};
    return {
        .headline = WhitespaceStripped(description.SubSpan(0, *newline_index)),
        .details = WhitespaceStripped(description.SubSpan(*newline_index)),
    };
}

constexpr usize k_description_parts_separator_size = 1;

PUBLIC constexpr usize JoinedDescriptionSize(DescriptionParts const& parts) {
    if (!parts.headline.size) return parts.details.size;
    if (!parts.details.size) return parts.headline.size;
    return parts.headline.size + k_description_parts_separator_size + parts.details.size;
}

// Details without a headline are stored on their own, because a description that starts with a line break
// has no first line to show beside the preset name.
PUBLIC constexpr void JoinDescriptionParts(BoundedString<k_max_preset_description_size>& description,
                                           DescriptionParts const& parts) {
    ASSERT(JoinedDescriptionSize(parts) <= k_max_preset_description_size);
    description.size = 0;
    WriteAdvanceTruncating(description, parts.headline);
    if (parts.headline.size && parts.details.size) WriteAdvanceTruncating(description, "\n"_s);
    WriteAdvanceTruncating(description, parts.details);
}

// The longest prefix of text that fits in the given number of bytes without splitting a UTF-8 codepoint.
PUBLIC constexpr String PrefixFittingInBytes(String text, usize max_bytes) {
    if (text.size <= max_bytes) return text;
    auto size = max_bytes;
    while (size && ((u8)text[size] & 0b11000000) == 0b10000000)
        --size;
    return text.SubSpan(0, size);
}

struct AutoDescriptionTexts {
    String headline {};
    String full_block {};
    String detail {};
};

// Computes how to split user_text / auto-description between the single-line top panel and the
// wrapping perform-panel column. If user_text is non-empty it takes the top slot (whole if it fits,
// otherwise split at '\n', sentence boundary, or word boundary) and the auto full block fills the
// bottom; if user_text is empty, the auto headline takes the top and the auto detail fills the bottom.
PresetDescriptionDisplay SplitPresetDescriptionForDisplay(String user_text,
                                                          AutoDescriptionTexts const& auto_texts,
                                                          Font const& font,
                                                          f32 max_top_width);
