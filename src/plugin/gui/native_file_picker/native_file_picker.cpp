// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "native_file_picker.hpp"

FilePickerDialogOptions::FileFilter FilePickerDialogOptions::FileFilter::Clone(Allocator& a) const {
    return {
        .description = description.Clone(a),
        .wildcard_filters = a.CloneEach(wildcard_filters),
    };
}

FilePickerDialogOptions FilePickerDialogOptions::Clone(Allocator& a) const {
    return {
        .type = type,
        .title = title.Clone(a),
        .default_folder = default_folder.Clone(a),
        .default_filename = default_filename.Clone(a),
        .filters = a.CloneEach(filters),
        .allow_multiple_selection = allow_multiple_selection,
        .force_default_folder = force_default_folder,
    };
}
