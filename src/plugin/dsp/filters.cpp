// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "filters.hpp"

namespace sv_filter {

static consteval auto CreateLinearSpaceLookupTable() {
    using namespace detail;

    Array<f32, 256> result {};
    constexpr auto k_max_index = result.size - 1;

    for (auto const i : Range(result.size)) {
        auto t = (f64)i / (f64)k_max_index;
        result[i] = (f32)((constexpr_math::Pow(t, (f64)k_projection_exponent) * (f64)k_projection_range) +
                          (f64)k_projection_min);
    }

    return result;
}

constexpr Array<f32, 256> k_linear_space_lookup_table = CreateLinearSpaceLookupTable();

} // namespace sv_filter
