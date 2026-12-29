// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "curve_map.hpp"

CurveMap::WorkingPoints CurveMap::CreateWorkingPoints(Points const& user_points) {
    WorkingPoints working;

    constexpr WorkingPoint k_origin = {{0.0f, 0.0f, 0.0f, 0}, -1};
    constexpr WorkingPoint k_end = {{1.0f, 1.0f, 0.0f, 1}, -1};

    if (user_points.size) {
        // Add virtual (0,0) if first point isn't at origin
        if (user_points[0].x > 0.0f) Append(working, k_origin); // curve=0 for linear

        // Add all user points
        for (auto const [index, p] : Enumerate<s8>(user_points)) {
            for (auto const& other_p : user_points) {
                if (&p == &other_p) continue;
                ASSERT(other_p.unique_id != p.unique_id);
            }
            Append(working, {p, index});
        }

        // Add virtual (1,1) if last point isn't at end
        if (user_points[user_points.size - 1].x < 1.0f) Append(working, k_end);
    } else {
        AppendSpan(working, Array {k_origin, k_end});
    }

    return working;
}

void CurveMap::SetNewPoints(Points const& new_points) {
    points = new_points;
    for (auto& p : points)
        p.unique_id = id_counter++;
    RenderCurveToLookupTable();
}

void CurveMap::AddPoint(Point p) {
    p.unique_id = id_counter++;
    AppendOrDrop(points, p);
    Sort(points, [](auto const& a, auto const& b) { return a.x < b.x; });
    RenderCurveToLookupTable();
}

void CurveMap::RenderCurveToLookupTable() {
    auto& table = lookup_table.Write();
    DEFER { lookup_table.Publish(); };

    auto const working = CreateWorkingPoints(points);

    for (usize i = 0; i < table.size; ++i) {
        f32 x = (f32)i / (f32)(table.size - 1);
        table[i] = ValueAt(working, x);
    }
}
