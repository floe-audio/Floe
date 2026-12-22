// Copyright 2024-2026 Sam Windell
// Copyright (c) 2016 Andrew Richards randrew@gmail.com
// Blendish - Blender 2.5 UI based theming functions for NanoVG
// Copyright (c) 2014 Leonard Ritter leonard.ritter@duangle.com
// SPDX-License-Identifier: MIT

#include "layout.hpp"

#include "os/filesystem.hpp"
#include "tests/framework.hpp"

#include "benchmarks/framework.hpp"

// Performance notes: CalcSize and Arrange are called for every item in the layout tree, so they are hot.
// - NO_UBSAN is used on hot functions because the sanitizer pointer-arithmetic checks are very expensive.
// - 'dim' (0 or 1) is a template parameter rather than a runtime argument so that all rect[dim] accesses
//   resolve to fixed offsets, enabling the compiler to use direct loads instead of scalar element extraction.
// - GetItem uses ASSERT_HOT instead of ASSERT to avoid checks in optimised builds.

namespace layout {

struct Item {
    u32 flags;
    Id first_child;
    Id next_sibling;
    f32x4 margins_ltrb;
    f32x2 size;
    f32x2 contents_gap; // gap between children
    f32x4 container_padding_ltrb; // padding around all children
};

NO_UBSAN Item* GetItem(Context const& ctx, Id id) {
    ASSERT_HOT(id != k_invalid_id && ToInt(id) < ctx.num_items);
    return ctx.items + ToInt(id);
}

Id FirstChild(Context const& ctx, Id id) {
    Item const* item = GetItem(ctx, id);
    return item->first_child;
}

Id NextSibling(Context const& ctx, Id id) {
    Item const* item = GetItem(ctx, id);
    return item->next_sibling;
}

Rect GetRect(Context const& ctx, Id id) {
    ASSERT(id != k_invalid_id && ToInt(id) < ctx.num_items);
    auto const xywh = ctx.rects[ToInt(id)];
    return {.xywh = xywh};
}

f32x2 GetSize(Context& ctx, Id item) { return GetItem(ctx, item)->size; }

static void SetItemSize(Item& item, f32x2 size) {
    item.size = size;

    auto const w = size[0];
    item.flags &= ~flags::FillOrHugHorizontal;
    if (w == k_hug_contents)
        item.flags &= ~flags::HorizontalSizeFixed;
    else if (w == k_fill_parent || w == k_fill_or_hug) {
        item.size[0] = 0;
        item.flags &= ~flags::HorizontalSizeFixed;
        item.flags |= flags::AnchorLeftAndRight;
        if (w == k_fill_or_hug) item.flags |= flags::FillOrHugHorizontal;
    } else {
        ASSERT(w > 0);
        item.flags |= flags::HorizontalSizeFixed;
    }

    auto const h = size[1];
    item.flags &= ~flags::FillOrHugVertical;
    if (h == k_hug_contents)
        item.flags &= ~flags::VerticalSizeFixed;
    else if (h == k_fill_parent || h == k_fill_or_hug) {
        item.size[1] = 0;
        item.flags &= ~flags::VerticalSizeFixed;
        item.flags |= flags::AnchorTopAndBottom;
        if (h == k_fill_or_hug) item.flags |= flags::FillOrHugVertical;
    } else {
        ASSERT(h > 0);
        item.flags |= flags::VerticalSizeFixed;
    }
}

void SetSize(Context& ctx, Id id, f32x2 size) { SetItemSize(*GetItem(ctx, id), size); }

static void SetBehave(Item& item, u32 flags) {
    ASSERT_EQ(flags & flags::ChildBehaviourMask, flags);
    item.flags = (item.flags & ~flags::ChildBehaviourMask) | flags;
}
void SetBehave(Context& ctx, Id id, u32 flags) { SetBehave(*GetItem(ctx, id), flags); }

static void SetContain(Item& item, u32 flags) {
    ASSERT_EQ(flags & flags::ContainerMask, flags);
    item.flags = (item.flags & ~flags::ContainerMask) | flags;
}
void SetContain(Context& ctx, Id id, u32 flags) { SetContain(*GetItem(ctx, id), flags); }

static void SetMargins(Item& item, Margins m) {
    ASSERT(All(m.lrtb >= 0));
    ASSERT(All(m.lrtb < 65536)); // just some large value for sanity
    auto const ltrb = __builtin_shufflevector(m.lrtb, m.lrtb, 0, 2, 1, 3);
    item.margins_ltrb = ltrb;
}
void SetMargins(Context& ctx, Id id, Margins m) { SetMargins(*GetItem(ctx, id), m); }

Margins GetMargins(Context& ctx, Id id) {
    auto const ltrb = GetItem(ctx, id)->margins_ltrb;
    return {.lrtb = __builtin_shufflevector(ltrb, ltrb, 0, 2, 1, 3)};
}

constexpr usize k_total_item_size = sizeof(Item) + sizeof(f32x4);

static Span<u8> Allocation(Context& ctx) { return {(u8*)ctx.items, ctx.capacity * k_total_item_size}; }

void ReserveItemsCapacity(Context& ctx, Allocator& a, u32 new_capacity) {
    if (new_capacity <= ctx.capacity) return;

    if (auto existing_allocation = Allocation(ctx); !existing_allocation.size) {
        ctx.items = (Item*)(void*)a
                        .Allocate({
                            .size = new_capacity * k_total_item_size,
                            .alignment = k_max_alignment,
                            .allow_oversized_result = false,
                        })
                        .data;
    } else {
        ctx.items = (Item*)(void*)a
                        .Resize({
                            .allocation = existing_allocation,
                            .new_size = new_capacity * k_total_item_size,
                            .allow_oversize_result = false,
                            .move_memory_handler =
                                {
                                    .function =
                                        [](ResizeCommand::MoveMemoryHandler::Args args) {
                                            CopyMemory(args.destination, args.source, args.num_bytes);
                                        },
                                },
                        })
                        .data;
    }

    ctx.capacity = new_capacity;

    static_assert(alignof(f32x4) % alignof(Item) == 0);
    auto const* past_last = ctx.items + ctx.capacity;
    ctx.rects = (f32x4*)past_last;
}

void DestroyContext(Context& ctx, Allocator& a) {
    if (ctx.capacity) {
        a.Free(Allocation(ctx));
        ctx.items = nullptr;
        ctx.rects = nullptr;
        ctx.capacity = 0;
    }
}

void ResetContext(Context& ctx) { ctx.num_items = 0; }

template <u32 dim>
static void CalcSize(Context& ctx, Id id);
template <u32 dim>
static void Arrange(Context& ctx, Id id);

void RunItem(Context& ctx, Id id) {
    CalcSize<0>(ctx, id);
    Arrange<0>(ctx, id);

    for (u32 i = 0; i < ctx.num_items; ++i)
        if (ctx.items[i].flags & flags::SetItemHeightAfterWidth) {
            ctx.items[i].size[1] = ctx.item_height_from_width_calculation(Id {i}, ctx.rects[i][2]);
            ctx.items[i].flags |= flags::VerticalSizeFixed;
        }

    CalcSize<1>(ctx, id);
    Arrange<1>(ctx, id);

    if (ctx.snap_to_integers) {
        // We round the edges (pos and pos+size) independently so that two elements sharing a float edge
        // always snap to the same pixel.
        for (auto const i : Range(ctx.num_items)) {
            auto& r = ctx.rects[i];
            auto const min = Round(r.xy);
            auto const max = Round(r.xy + r.zw);
            r = __builtin_shufflevector(min, max - min, 0, 1, 2, 3);
        }
    }
}

void RunContext(Context& ctx) {
    if (ctx.num_items > 0) RunItem(ctx, Id {0});
}

void ClearItemBreak(Context& ctx, Id item) {
    Item* pitem = GetItem(ctx, item);
    pitem->flags = pitem->flags & ~flags::LineBreak;
}

u32 ItemsCount(Context& ctx) { return ctx.num_items; }

u32 ItemsCapacity(Context& ctx) { return ctx.capacity; }

Id CreateItem(Context& ctx, Allocator& a) {
    Id idx {ctx.num_items++};

    if (ToInt(idx) >= ctx.capacity) ReserveItemsCapacity(ctx, a, ctx.capacity < 1 ? 32 : (ctx.capacity * 4));

    auto* item = GetItem(ctx, idx);
    // We can either do this here, or when creating/resetting buffer
    *item = {};
    item->first_child = k_invalid_id;
    item->next_sibling = k_invalid_id;
    // hmm
    ctx.rects[ToInt(idx)] = {};
    return idx;
}

static ALWAYS_INLINE void AppendByPtr(Item* __restrict earlier, Id later_id, Item* __restrict later) {
    later->next_sibling = earlier->next_sibling;
    later->flags |= flags::ItemInserted;
    earlier->next_sibling = later_id;
}

Id LastChild(Context const& ctx, Id parent_id) {
    auto parent = GetItem(ctx, parent_id);
    auto child_id = parent->first_child;
    if (child_id == k_invalid_id) return k_invalid_id;
    auto child = GetItem(ctx, child_id);
    auto result = child_id;
    for (;;) {
        auto next = child->next_sibling;
        if (next == k_invalid_id) break;
        result = next;
        child = GetItem(ctx, next);
    }
    return result;
}

void Append(Context& ctx, Id earlier_id, Id later_id) {
    ASSERT(later_id != Id {0}); // Must not be root item
    ASSERT(earlier_id != later_id); // Must not be same item id
    Item* __restrict earlier = GetItem(ctx, earlier_id);
    Item* __restrict later = GetItem(ctx, later_id);
    AppendByPtr(earlier, later_id, later);
}

void Insert(Context& ctx, Id parent_id, Id child_id) {
    ASSERT(child_id != Id {0}); // Must not be root item
    ASSERT(parent_id != child_id); // Must not be same item id
    Item* __restrict parent = GetItem(ctx, parent_id);
    Item* __restrict child = GetItem(ctx, child_id);
    ASSERT(!(child->flags & flags::ItemInserted));
    if (parent->first_child == k_invalid_id) {
        // Parent has no existing children, make inserted item the first child.
        parent->first_child = child_id;
        child->flags |= flags::ItemInserted;
    } else {
        // Parent has existing items, iterate to find the last child and append the inserted item after it.
        auto next_id = parent->first_child;
        Item* __restrict next = GetItem(ctx, next_id);
        for (;;) {
            next_id = next->next_sibling;
            if (next_id == k_invalid_id) break;
            next = GetItem(ctx, next_id);
        }
        AppendByPtr(next, child_id, child);
    }
}

void Push(Context& ctx, Id parent_id, Id new_child_id) {
    ASSERT(new_child_id != Id {0}); // Must not be root item
    ASSERT(parent_id != new_child_id); // Must not be same item id
    Item* __restrict parent = GetItem(ctx, parent_id);
    auto old_child = parent->first_child;
    Item* __restrict child = GetItem(ctx, new_child_id);
    ASSERT(!(child->flags & flags::ItemInserted));
    parent->first_child = new_child_id;
    child->flags |= flags::ItemInserted;
    child->next_sibling = old_child;
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE f32 MaxChildSize(Context& ctx, Id id) {
    constexpr u32 k_size_dim = dim + 2;
    Item const* __restrict item = GetItem(ctx, id);
    auto max_child_size = 0.0f;
    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        auto const child = GetItem(ctx, child_id);
        // rect[dim] will contain the start margin already
        auto const rect = ctx.rects[ToInt(child_id)];
        auto const child_size = rect[dim] + rect[k_size_dim] + child->margins_ltrb[k_size_dim];
        max_child_size = Max(max_child_size, child_size);
        child_id = child->next_sibling;
    }
    return max_child_size;
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE f32 TotalChildSize(Context& ctx, Id id) {
    constexpr u32 k_size_dim = dim + 2;
    Item const* __restrict item = GetItem(ctx, id);
    auto need_size = 0.0f;
    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        auto const child = GetItem(ctx, child_id);
        auto const rect = ctx.rects[ToInt(child_id)];
        // rect[dim] will contain the start margin already
        need_size += rect[dim] + rect[k_size_dim] + child->margins_ltrb[k_size_dim];
        child_id = child->next_sibling;
    }
    return need_size;
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE f32 MaxChildSizeWrapped(Context& ctx, Id id) {
    constexpr u32 k_size_dim = dim + 2;
    Item const* __restrict item = GetItem(ctx, id);
    auto max_child_size = 0.0f;
    auto max_child_size2 = 0.0f;
    u32 num_lines = 1;
    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        auto const child = GetItem(ctx, child_id);
        auto const rect = ctx.rects[ToInt(child_id)];
        if (child->flags & flags::LineBreak) {
            max_child_size2 += max_child_size;
            max_child_size = 0;
            ++num_lines;
        }
        auto const child_size = rect[dim] + rect[k_size_dim] + child->margins_ltrb[k_size_dim];
        max_child_size = Max(max_child_size, child_size);
        child_id = child->next_sibling;
    }
    return max_child_size2 + max_child_size +
           (num_lines > 1 ? (f32)(num_lines - 1) * item->contents_gap[dim] : 0);
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE f32 TotalChildSizeWrapped(Context& ctx, Id id) {
    constexpr u32 k_size_dim = dim + 2;
    Item const* __restrict item = GetItem(ctx, id);
    auto max_child_size = 0.0f;
    auto max_child_size2 = 0.0f;
    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        auto const child = GetItem(ctx, child_id);
        auto const rect = ctx.rects[ToInt(child_id)];
        if (child->flags & flags::LineBreak) {
            max_child_size2 = Max(max_child_size2, max_child_size);
            max_child_size = 0;
        }
        max_child_size += rect[dim] + rect[k_size_dim] + child->margins_ltrb[k_size_dim];
        child_id = child->next_sibling;
    }
    return Max(max_child_size2, max_child_size);
}

template <u32 dim>
NO_UBSAN static void CalcSize(Context& ctx, Id const id) {
    constexpr u32 k_size_dim = dim + 2;
    auto item = GetItem(ctx, id);

    auto const item_layout_dim = item->flags & 1;

    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        auto child = GetItem(ctx, child_id);

        // To support item gaps, we increase the inner margins between items
        if (child->next_sibling != k_invalid_id && dim == item_layout_dim)
            child->margins_ltrb[k_size_dim] += item->contents_gap[dim];

        // To support container padding, we increase the margins of the children
        if (dim == item_layout_dim) {
            // Along the layout direction we don't increase margins between items, only the first and last
            if (child_id == item->first_child) child->margins_ltrb[dim] += item->container_padding_ltrb[dim];
            if (child->next_sibling == k_invalid_id)
                child->margins_ltrb[k_size_dim] += item->container_padding_ltrb[k_size_dim];
        } else {
            // Cross-axis direction: for wrapping layouts, padding is added during arrangement instead
            auto const is_wrapping = (item->flags & flags::Wrap) && (item->flags & flags::AutoLayout);
            if (!is_wrapping) {
                child->margins_ltrb[dim] += item->container_padding_ltrb[dim];
                child->margins_ltrb[k_size_dim] += item->container_padding_ltrb[k_size_dim];
            }
        }

        // NOTE: this is recursive and will run out of stack space if items are nested too deeply.
        CalcSize<dim>(ctx, child_id);
        child_id = child->next_sibling;
    }

    // Set the mutable rect output data to the starting input data
    ctx.rects[ToInt(id)][dim] = item->margins_ltrb[dim];

    // If we have an explicit input size, ust set our output size (which other calc_size and arrange
    // procedures will use) to it.
    if (item->size[dim] != 0) {
        ctx.rects[ToInt(id)][k_size_dim] = item->size[dim];
        return;
    }

    // Calculate our size based on children items. Note that we've already called CalcSize on our children at
    // this point.
    f32 cal_size;
    switch (item->flags & flags::LayoutModeMask) {
        case flags::Column | flags::Wrap:
            if constexpr (dim == 1)
                cal_size = TotalChildSize<1>(ctx, id);
            else
                cal_size = MaxChildSize<0>(ctx, id);
            break;
        case flags::Row | flags::Wrap:
            if constexpr (dim == 0)
                cal_size = TotalChildSizeWrapped<0>(ctx, id);
            else
                cal_size = MaxChildSizeWrapped<1>(ctx, id);
            break;
        case flags::Column:
        case flags::Row:
            if (item_layout_dim == dim)
                cal_size = TotalChildSize<dim>(ctx, id);
            else
                cal_size = MaxChildSize<dim>(ctx, id);
            break;
        default:
            // NoLayout
            cal_size = MaxChildSize<dim>(ctx, id);
            break;
    }

    // For wrapping layouts, cross-axis padding is not added to children's margins (it's applied during
    // arrangement instead), so we need to include it in the container's calculated size.
    {
        auto const is_wrapping = (item->flags & flags::Wrap) && (item->flags & flags::AutoLayout);
        if (is_wrapping && dim != item_layout_dim)
            cal_size += item->container_padding_ltrb[dim] + item->container_padding_ltrb[k_size_dim];
    }

    // Set our output data size. Will be used by parent calc_size procedures., and by arrange procedures.
    ctx.rects[ToInt(id)][k_size_dim] = cal_size;
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE void ArrangeStacked(Context& ctx, Id id, bool const wrap) {
    constexpr u32 k_size_dim = dim + 2;
    auto item = GetItem(ctx, id);

    auto const item_flags = item->flags;
    auto rect = ctx.rects[ToInt(id)];
    auto space = rect[k_size_dim];

    auto max_x2 = rect[dim] + space;

    auto start_child_id = item->first_child;
    while (start_child_id != k_invalid_id) {
        f32 used = 0;
        u32 count = 0; // count of fillers
        u32 total = 0;
        bool hardbreak = false;
        // first pass: count items that need to be expanded, and the space that is used
        auto child_id = start_child_id;
        auto end_child_id = k_invalid_id;
        auto prev_child_id = k_invalid_id;
        while (child_id != k_invalid_id) {
            auto* child = GetItem(ctx, child_id);
            auto const child_flags = child->flags;
            auto const behaviour_flags = (child_flags & flags::ChildBehaviourMask) >> dim;
            auto const child_margins = child->margins_ltrb;
            auto child_rect = ctx.rects[ToInt(child_id)];
            auto extend = used;
            if ((behaviour_flags & flags::AnchorLeftAndRight) == flags::AnchorLeftAndRight) {
                ++count;
                extend += child_rect[dim] + child_margins[k_size_dim];
                if (child_flags & (flags::FillOrHugHorizontal << dim)) extend += child_rect[k_size_dim];
            } else {
                extend += child_rect[dim] + child_rect[k_size_dim] + child_margins[k_size_dim];
            }
            // wrap on end of line or manual flag
            if (wrap && (total && ((extend > space) || (child_flags & flags::LineBreak)))) {
                end_child_id = child_id;
                hardbreak = (child_flags & flags::LineBreak) == flags::LineBreak;
                // add marker for subsequent queries
                child->flags = child_flags | flags::LineBreak;
                break;
            } else {
                used = extend;
                prev_child_id = child_id;
                child_id = child->next_sibling;
            }
            ++total;
        }

        // For wrapping layouts, adjust gaps and padding for line breaks
        if (wrap) {
            // Add start padding to first item of this line (if not the very first child overall)
            if (start_child_id != item->first_child) {
                auto* first_on_line = GetItem(ctx, start_child_id);
                first_on_line->margins_ltrb[dim] += item->container_padding_ltrb[dim];
                ctx.rects[ToInt(start_child_id)][dim] += item->container_padding_ltrb[dim];
                used += item->container_padding_ltrb[dim];
            }

            // Handle last item on this line (if there's a next line)
            if (end_child_id != k_invalid_id && prev_child_id != k_invalid_id) {
                auto* last_on_line = GetItem(ctx, prev_child_id);

                // Remove the gap since next item is on a different line
                last_on_line->margins_ltrb[k_size_dim] -= item->contents_gap[dim];
                used -= item->contents_gap[dim];

                // Add end padding to last item of this line
                last_on_line->margins_ltrb[k_size_dim] += item->container_padding_ltrb[k_size_dim];
                used += item->container_padding_ltrb[k_size_dim];
            }
        }

        auto extra_space = space - used;
        auto filler = 0.0f;
        auto spacer = 0.0f;
        auto extra_margin = 0.0f;

        if (extra_space > 0) {
            if (count > 0)
                filler = extra_space / (f32)count;
            else if (total > 0) {
                switch (item_flags & flags::Justify) {
                    case flags::Justify:
                        // ustify when not wrapping or not in last line, or not manually breaking
                        if (!wrap || ((end_child_id != k_invalid_id) && !hardbreak))
                            spacer = extra_space / (f32)(total - 1);
                        break;
                    case flags::Start: break;
                    case flags::End: extra_margin = extra_space; break;
                    default: extra_margin = extra_space / 2.0f; break;
                }
            }
        }

        // distribute width among items
        auto x = rect[dim];
        f32 x1;
        // second pass: distribute and rescale
        child_id = start_child_id;
        while (child_id != end_child_id) {
            f32 ix0;
            f32 ix1;
            auto* child = GetItem(ctx, child_id);
            auto const child_flags = child->flags;
            auto const behaviour_flags = (child_flags & flags::ChildBehaviourMask) >> dim;
            auto const fixed_size_flags = (child_flags & flags::FixedSizeMask) >> dim;
            auto const child_margins = child->margins_ltrb;
            auto child_rect = ctx.rects[ToInt(child_id)];

            x += child_rect[dim] + extra_margin;
            if ((behaviour_flags & flags::AnchorLeftAndRight) == flags::AnchorLeftAndRight) { // grow
                x1 = x + filler;
                if (child_flags & (flags::FillOrHugHorizontal << dim)) x1 += child_rect[k_size_dim];
            } else if ((fixed_size_flags & flags::HorizontalSizeFixed) == flags::HorizontalSizeFixed)
                x1 = x + child_rect[k_size_dim];
            else // squeeze
                // NOTE(Sam): I have removed the eater addition in the squeeze calculations, so that when
                // passing 0 as a width or height, the compenent will fit to the size of it's children, even
                // if it overruns the parent size. This is not fully tested if it does what I expect all the
                // time
                x1 = x + Max(0.0f, child_rect[k_size_dim] /* + eater */);

            ix0 = x;
            if (wrap)
                ix1 = Min(max_x2 - child_margins[k_size_dim], x1);
            else
                ix1 = x1;
            child_rect[dim] = ix0; // pos
            child_rect[k_size_dim] = ix1 - ix0; // size
            ctx.rects[ToInt(child_id)] = child_rect;
            x = x1 + child_margins[k_size_dim];
            child_id = child->next_sibling;
            extra_margin = spacer;
        }

        start_child_id = end_child_id;
    }
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE void ArrangeOverlay(Context& ctx, Id id) {
    constexpr u32 k_size_dim = dim + 2;
    auto* item = GetItem(ctx, id);
    auto const rect = ctx.rects[ToInt(id)];
    auto const offset = rect[dim];
    auto const space = rect[k_size_dim];

    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        auto* child = GetItem(ctx, child_id);
        auto const behaviour_flags = (child->flags & flags::ChildBehaviourMask) >> dim;
        auto const child_margins = child->margins_ltrb;
        auto child_rect = ctx.rects[ToInt(child_id)];

        switch (behaviour_flags & flags::AnchorLeftAndRight) {
            case flags::CentreHorizontal:
                child_rect[dim] += ((space - child_rect[k_size_dim]) / 2) - child_margins[k_size_dim];
                break;
            case flags::AnchorRight:
                child_rect[dim] +=
                    space - child_rect[k_size_dim] - child_margins[dim] - child_margins[k_size_dim];
                break;
            case flags::AnchorLeftAndRight: {
                auto const fill_size = Max(0.0f, space - child_rect[dim] - child_margins[k_size_dim]);
                child_rect[k_size_dim] = (child->flags & (flags::FillOrHugHorizontal << dim))
                                             ? Max(child_rect[k_size_dim], fill_size)
                                             : fill_size;
                break;
            }
            default: break;
        }

        child_rect[dim] += offset;
        ctx.rects[ToInt(child_id)] = child_rect;
        child_id = child->next_sibling;
    }
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE void
ArrangeOverlaySqueezedRange(Context& ctx, Id start_item_id, Id end_item_id, f32 offset, f32 space) {
    constexpr u32 k_size_dim = dim + 2;
    auto item_id = start_item_id;
    while (item_id != end_item_id) {
        auto* item = GetItem(ctx, item_id);
        // IMPORTANT: we bitwise shift by the dimension so that we can use the left/right flags regardless of
        // what dimension we are in
        auto const behaviour_flags = (item->flags & flags::ChildBehaviourMask) >> dim;
        auto const margins = item->margins_ltrb;
        auto rect = ctx.rects[ToInt(item_id)];
        auto min_size = Max(0.0f, space - rect[dim] - margins[k_size_dim]);
        switch (behaviour_flags & flags::AnchorLeftAndRight) {
            case flags::CentreHorizontal:
                rect[k_size_dim] = Min(rect[k_size_dim], min_size);
                rect[dim] += ((space - rect[k_size_dim]) / 2) - margins[k_size_dim];
                break;
            case flags::AnchorRight:
                rect[k_size_dim] = Min(rect[k_size_dim], min_size);
                rect[dim] = space - rect[k_size_dim] - margins[k_size_dim];
                break;
            case flags::AnchorLeftAndRight: {
                rect[k_size_dim] = (item->flags & (flags::FillOrHugHorizontal << dim))
                                       ? Max(rect[k_size_dim], min_size)
                                       : min_size;
                break;
            }
            default: {
                rect[k_size_dim] = Min(rect[k_size_dim], min_size);
                break;
            }
        }
        rect[dim] += offset;
        ctx.rects[ToInt(item_id)] = rect;
        item_id = item->next_sibling;
    }
}

template <u32 dim>
NO_UBSAN static ALWAYS_INLINE f32 ArrangeWrappedOverlaySqueezed(Context& ctx, Id id) {
    constexpr u32 k_size_dim = dim + 2;
    auto* item = GetItem(ctx, id);
    auto offset = ctx.rects[ToInt(id)][dim];

    // Add top/start padding for wrapping layouts in cross-axis
    offset += item->container_padding_ltrb[dim];

    auto need_size = 0.0f;
    auto child_id = item->first_child;
    auto start_child_id = child_id;
    while (child_id != k_invalid_id) {
        Item* child = GetItem(ctx, child_id);
        if (child->flags & flags::LineBreak) {
            ArrangeOverlaySqueezedRange<dim>(ctx, start_child_id, child_id, offset, need_size);
            offset += need_size + item->contents_gap[dim];
            start_child_id = child_id;
            need_size = 0;
        }
        f32x4 const rect = ctx.rects[ToInt(child_id)];
        f32 child_size = rect[dim] + rect[k_size_dim] + child->margins_ltrb[k_size_dim];
        need_size = Max(need_size, child_size);
        child_id = child->next_sibling;
    }
    ArrangeOverlaySqueezedRange<dim>(ctx, start_child_id, k_invalid_id, offset, need_size);
    offset += need_size;

    // Add bottom/end padding for wrapping layouts in cross-axis
    offset += item->container_padding_ltrb[k_size_dim];

    return offset;
}

template <u32 dim>
NO_UBSAN static void Arrange(Context& ctx, Id id) {
    auto* item = GetItem(ctx, id);
    if (item->first_child == k_invalid_id) return;

    auto const flags = item->flags;
    switch (flags & flags::LayoutModeMask) {
        case flags::Column | flags::Wrap:
            if constexpr (dim != 0) {
                ArrangeStacked<1>(ctx, id, true);
                f32 offset = ArrangeWrappedOverlaySqueezed<0>(ctx, id);
                ctx.rects[ToInt(id)][2 + 0] = offset - ctx.rects[ToInt(id)][0];
            }
            break;
        case flags::Row | flags::Wrap:
            if constexpr (dim == 0)
                ArrangeStacked<0>(ctx, id, true);
            else
                // discard return value
                ArrangeWrappedOverlaySqueezed<1>(ctx, id);
            break;
        case flags::Column:
        case flags::Row:
            if ((flags & 1) == dim) {
                ArrangeStacked<dim>(ctx, id, false);
            } else {
                f32x4 const rect = ctx.rects[ToInt(id)];
                ArrangeOverlaySqueezedRange<dim>(ctx,
                                                 item->first_child,
                                                 k_invalid_id,
                                                 rect[dim],
                                                 rect[dim + 2]);
            }
            break;
        default: ArrangeOverlay<dim>(ctx, id); break;
    }
    auto child_id = item->first_child;
    while (child_id != k_invalid_id) {
        // NOTE: this is recursive and will run out of stack space if items are nested too deeply.
        Arrange<dim>(ctx, child_id);
        auto* child = GetItem(ctx, child_id);
        child_id = child->next_sibling;
    }
}

Id CreateItem(Context& ctx, Allocator& a, ItemOptions const& options) {
    auto const id = CreateItem(ctx, a);

    if (ToInt(id) == 0) {
        ASSERT(All(options.size != k_fill_parent));
        ASSERT(All(options.size >= 0));
        ASSERT(!options.parent);
        ASSERT(options.anchor == Anchor::None);
        ASSERT(!options.set_item_height_after_width_calculated);
    }

    if (auto const width = options.size.x; width > 0)
        ASSERT(options.contents_padding.l + options.contents_padding.r < width);
    if (auto const height = options.size.y; height > 0)
        ASSERT(options.contents_padding.t + options.contents_padding.b < height);

    auto& item = *GetItem(ctx, id);
    item.container_padding_ltrb =
        __builtin_shufflevector(options.contents_padding.lrtb, options.contents_padding.lrtb, 0, 2, 1, 3);
    SetItemSize(item, options.size);
    SetMargins(item, options.margins);
    item.contents_gap = options.contents_gap;
    item.flags |= ToInt(options.anchor) | (options.line_break ? flags::LineBreak : 0) |
                  ToInt(options.contents_direction) | ToInt(options.contents_cross_axis_align) |
                  ToInt(options.contents_align) | (options.contents_multiline ? flags::Wrap : flags::NoWrap) |
                  (options.set_item_height_after_width_calculated ? flags::SetItemHeightAfterWidth : 0);
    if (options.parent) {
        Insert(ctx, *options.parent, id);
        auto& parent = *GetItem(ctx, *options.parent);
        // there's no harm in setting both Top | Left, even though only one will be valid depending on if the
        // parent is a row or column.
        if (parent.flags & flags::CrossAxisStart)
            item.flags |= flags::AnchorTop | flags::AnchorLeft;
        else if (parent.flags & flags::CrossAxisEnd)
            item.flags |= flags::AnchorBottom | flags::AnchorRight;
    }
    return id;
}

} // namespace layout

enum Colours : u32 {
    Rosewater = 0xdc8a78,
    Flamingo = 0xdd7878,
    Pink = 0xea76cb,
    Mauve = 0x8839ef,
    Red = 0xd20f39,
    Maroon = 0xe64553,
    Peach = 0xfe640b,
    Yellow = 0xdf8e1d,
    Green = 0x40a02b,
    Teal = 0x179299,
    Sky = 0x04a5e5,
    Sapphire = 0x209fb5,
    Blue = 0x1e66f5,
    Lavender = 0x7287fd,
    Text = 0x4c4f69,
    Subtext1 = 0x5c5f77,
    Subtext0 = 0x6c6f85,
    Overlay2 = 0x7c7f93,
    Overlay1 = 0x8c8fa1,
    Overlay0 = 0x9ca0b0,
    Surface2 = 0xacb0be,
    Surface1 = 0xbcc0cc,
    Surface0 = 0xccd0da,
    Base = 0xeff1f5,
    Mantle = 0xe6e9ef,
    Crust = 0xdce0e8,
};

struct LayoutImageArgs {
    layout::ItemOptions root_options;
    Array<layout::ItemOptions, 3> child_options;
};

static ErrorCodeOr<void> WriteRectSvg(Writer& out, Rect rect, u32 colour) {
    return FormatToWriter(out,
                          "<rect x=\"{}\" y=\"{}\" width=\"{}\" height=\"{}\" fill=\"#{06x}\" />\n",
                          rect.x,
                          rect.y,
                          rect.w,
                          rect.h,
                          colour);
}

static ErrorCodeOr<void> WriteSvgContainerHugChildFill(Writer& out, ArenaAllocator& arena) {
    layout::Context ctx;
    DEFER { layout::DestroyContext(ctx, arena); };

    auto const root = layout::CreateItem(ctx,
                                         arena,
                                         {
                                             .size = layout::k_hug_contents,
                                             .contents_gap = 3.0f,
                                             .contents_direction = layout::Direction::Column,
                                         });

    auto const child1_wrapper =
        layout::CreateItem(ctx,
                           arena,
                           {
                               .parent = root,
                               .size = {layout::k_hug_contents, layout::k_hug_contents},
                           });

    auto const child1_inner = layout::CreateItem(ctx,
                                                 arena,
                                                 {
                                                     .parent = child1_wrapper,
                                                     .size = {60, 20},
                                                 });

    auto const child2_wrapper =
        layout::CreateItem(ctx,
                           arena,
                           {
                               .parent = root,
                               .size = {layout::k_fill_parent, layout::k_hug_contents},
                           });

    auto const child2_inner = layout::CreateItem(ctx,
                                                 arena,
                                                 {
                                                     .parent = child2_wrapper,
                                                     .size = {100, 20},
                                                 });

    layout::RunContext(ctx);

    auto const root_rect = layout::GetRect(ctx, root);

    TRY(FormatToWriter(out,
                       "<svg width=\"{}\" height=\"{}\" xmlns=\"http://www.w3.org/2000/svg\">\n",
                       root_rect.w,
                       root_rect.h));

    TRY(WriteRectSvg(out, {.pos = 0, .size = root_rect.size}, Base));

    TRY(WriteRectSvg(out, layout::GetRect(ctx, child1_wrapper), Yellow));
    TRY(WriteRectSvg(out, layout::GetRect(ctx, child1_inner), Red));

    TRY(WriteRectSvg(out, layout::GetRect(ctx, child2_wrapper), Yellow));
    TRY(WriteRectSvg(out, layout::GetRect(ctx, child2_inner), Green));

    TRY(out.WriteChars("</svg>\n<p>"_s));

    struct NamedItem {
        String name;
        layout::Id id;
    };
    for (auto const item : Array {
             NamedItem {"root", root},
             NamedItem {"child1_wrapper", child1_wrapper},
             NamedItem {"child1_inner", child1_inner},
             NamedItem {"child2_wrapper", child2_wrapper},
             NamedItem {"child2_inner", child2_inner},
         }) {
        auto const rect = layout::GetRect(ctx, item.id);
        TRY(FormatToWriter(out,
                           "{}: {.0}, {.0}, {.0}, {.0}<br>\n",
                           item.name,
                           rect.x,
                           rect.y,
                           rect.w,
                           rect.h));
    }

    return out.WriteChars("</p><hr>\n"_s);
}

static ErrorCodeOr<void>
WriteLayoutSvg3ChildElements(Writer& out, ArenaAllocator& arena, LayoutImageArgs args) {
    layout::Context ctx;
    DEFER { layout::DestroyContext(ctx, arena); };

    auto root = layout::CreateItem(ctx, arena, args.root_options);
    for (auto& child_options : args.child_options)
        child_options.parent = root;

    Array<layout::Id, args.child_options.size> children;
    for (auto const i : Range(children.size))
        children[i] = layout::CreateItem(ctx, arena, args.child_options[i]);

    layout::RunContext(ctx);

    TRY(FormatToWriter(out,
                       "<svg width=\"{}\" height=\"{}\" xmlns=\"http://www.w3.org/2000/svg\">\n",
                       args.root_options.size.x,
                       args.root_options.size.y));

    TRY(WriteRectSvg(out, {.pos = 0, .size = args.root_options.size}, Base));

    auto const colours = Array {Red, Green, Blue, Yellow, Peach, Pink, Mauve, Flamingo, Rosewater};

    for (auto const i : Range(children.size))
        TRY(WriteRectSvg(out, layout::GetRect(ctx, children[i]), colours[i]));
    TRY(out.WriteChars("</svg>\n"_s));
    for (auto const i : Range(children.size)) {
        auto& item = *layout::GetItem(ctx, children[i]);
        auto const rect = layout::GetRect(ctx, children[i]);
        TRY(FormatToWriter(out,
                           "<p>child {}: {.0}, {.0}, {.0}, {.0}, margins ltrb: {.0}, {.0}, {.0}, {.0}</p>\n",
                           i,
                           rect.x,
                           rect.y,
                           rect.w,
                           rect.h,
                           item.margins_ltrb[0],
                           item.margins_ltrb[1],
                           item.margins_ltrb[2],
                           item.margins_ltrb[3]));
    }
    return out.WriteChars("<hr>\n"_s);
}

static String DirectionName(layout::Direction direction) {
    switch (direction) {
        case layout::Direction::Row: return "row";
        case layout::Direction::Column: return "column";
        case layout::Direction::Overlay: return "overlay";
    }
    PanicIfReached();
    return {};
}

static String JustifyContentName(layout::Alignment j) {
    switch (j) {
        case layout::Alignment::Start: return "start";
        case layout::Alignment::Middle: return "middle";
        case layout::Alignment::End: return "end";
        case layout::Alignment::Justify: return "justify";
    }
    PanicIfReached();
    return {};
}

static String AnchorName(layout::Anchor a) {
    switch (ToInt(a)) {
        case ToInt(layout::Anchor::None): return "none";
        case ToInt(layout::Anchor::Left): return "left";
        case ToInt(layout::Anchor::Right): return "right";
        case ToInt(layout::Anchor::Top): return "top";
        case ToInt(layout::Anchor::Bottom): return "bottom";
        case ToInt(layout::Anchor::Left | layout::Anchor::Right): return "fill-x";
        case ToInt(layout::Anchor::Top | layout::Anchor::Bottom): return "fill-y";
    }
    PanicIfReached();
    return {};
}

TEST_CASE(TestLayout) {
    using namespace layout;

    auto const output_dir = tests::HumanCheckableOutputFilesFolder(tester);
    auto file =
        TRY(OpenFile(path::Join(tester.arena, Array {output_dir, "layout-tests.html"}), FileMode::Write()));
    Array<u8, Kb(4)> buffer;
    auto html = file.Writer(buffer);
    DEFER { html.FlushOrDiscard(); };
    TRY(html.WriteChars("<!DOCTYPE html><html>\n<head>\n<title>Layout Tests</title>\n</head>\n<body>\n"_s));

    auto const basic_child = layout::ItemOptions {
        .size = 20,
    };

    for (auto const padding : Array {0, 8}) {
        for (auto const gap : Array {0.0f, 8.0f}) {
            for (auto const contents_direction : Array {Direction::Row, Direction::Column}) {
                for (auto const contents_align :
                     Array {Alignment::Start, Alignment::Middle, Alignment::End, Alignment::Justify}) {
                    for (auto const middle_item_anchor :
                         Array {Anchor::None,
                                Anchor::Left,
                                Anchor::Right,
                                Anchor::Top,
                                Anchor::Bottom,
                                contents_direction == Direction::Row ? Anchor::Top | Anchor::Bottom
                                                                     : Anchor::Left | Anchor::Right}) {
                        auto const filename = Format(tester.arena,
                                                     "{}, {}, middle-anchor: {}, gap: {.0}, padding: {.0}",
                                                     DirectionName(contents_direction),
                                                     JustifyContentName(contents_align),
                                                     AnchorName(middle_item_anchor),
                                                     gap,
                                                     padding);
                        LayoutImageArgs args {
                            .root_options =
                                {
                                    .size = 128,
                                    .contents_padding = {.lrtb = padding},
                                    .contents_gap = gap,
                                    .contents_direction = contents_direction,
                                    .contents_align = contents_align,
                                },
                            .child_options = {basic_child, basic_child, basic_child},
                        };
                        args.child_options[1].anchor = middle_item_anchor;
                        TRY(FormatToWriter(html, "<p>{}</p>\n", filename));
                        TRY(WriteLayoutSvg3ChildElements(html, tester.arena, args));
                    }
                }
            }
        }
    }

    TRY(WriteSvgContainerHugChildFill(html, tester.arena));

    TRY(html.WriteChars("</body>\n</html>\n"_s));
    TRY(html.Flush());
    return k_success;
}

TEST_CASE(TestLayoutFillOrHug) {
    struct Case {
        layout::Direction parent_direction;
        f32 content_height;
        f32 expected_height;
    };
    for (auto const c : Array {
             Case {layout::Direction::Column, 30, 100},
             Case {layout::Direction::Column, 150, 150},
             Case {layout::Direction::Row, 30, 100},
             Case {layout::Direction::Row, 150, 150},
         }) {
        layout::Context ctx;
        DEFER { layout::DestroyContext(ctx, tester.arena); };

        auto const root = layout::CreateItem(ctx,
                                             tester.arena,
                                             {
                                                 .size = 100,
                                                 .contents_direction = c.parent_direction,
                                                 .contents_align = layout::Alignment::Start,
                                             });
        auto const child = layout::CreateItem(ctx,
                                              tester.arena,
                                              {
                                                  .parent = root,
                                                  .size = {layout::k_fill_parent, layout::k_fill_or_hug},
                                                  .contents_direction = layout::Direction::Column,
                                              });
        layout::CreateItem(ctx,
                           tester.arena,
                           {
                               .parent = child,
                               .size = {50, c.content_height},
                           });

        layout::RunContext(ctx);

        auto const child_rect = layout::GetRect(ctx, child);
        CHECK_EQ(child_rect.w, 100.0f);
        CHECK_EQ(child_rect.h, c.expected_height);
    }
    return k_success;
}

TEST_REGISTRATION(RegisterLayoutTests) {
    REGISTER_TEST(TestLayout);
    REGISTER_TEST(TestLayoutFillOrHug);
}

BENCHMARK_FN void BenchmarkLayoutColumn10000() {
    ArenaAllocator arena {PageAllocator::Instance()};

    constexpr u32 k_num_children = 10000;

    layout::Context ctx;
    layout::ReserveItemsCapacity(ctx, arena, k_num_children + 1);

    auto const root = layout::CreateItem(ctx,
                                         arena,
                                         {
                                             .size = {400, layout::k_hug_contents},
                                             .contents_gap = 2.0f,
                                             .contents_direction = layout::Direction::Column,
                                             .contents_align = layout::Alignment::Start,
                                         });

    for (auto const _ : Range(k_num_children))
        layout::CreateItem(ctx,
                           arena,
                           {
                               .parent = root,
                               .size = {layout::k_fill_parent, 20},
                           });

    for (auto const _ : Range(700u)) {
        layout::RunContext(ctx);
        auto rect = layout::GetRect(ctx, root);
        benchmarks::DoNotOptimise(rect);
    }

    layout::DestroyContext(ctx, arena);
}

BENCHMARK_FN void BenchmarkLayoutWrappingGrid10000() {
    ArenaAllocator arena {PageAllocator::Instance()};

    constexpr u32 k_num_children = 10000;

    layout::Context ctx;
    layout::ReserveItemsCapacity(ctx, arena, k_num_children + 1);

    auto const root = layout::CreateItem(ctx,
                                         arena,
                                         {
                                             .size = {400, layout::k_hug_contents},
                                             .contents_gap = 4.0f,
                                             .contents_direction = layout::Direction::Row,
                                             .contents_multiline = true,
                                             .contents_align = layout::Alignment::Start,
                                         });

    for (auto const _ : Range(k_num_children))
        layout::CreateItem(ctx,
                           arena,
                           {
                               .parent = root,
                               .size = {30, 30},
                           });

    for (auto const _ : Range(800u)) {
        layout::RunContext(ctx);
        auto rect = layout::GetRect(ctx, root);
        benchmarks::DoNotOptimise(rect);
    }

    layout::DestroyContext(ctx, arena);
}

BENCHMARK_FN void BenchmarkLayoutNestedContainers10000() {
    ArenaAllocator arena {PageAllocator::Instance()};

    constexpr u32 k_groups = 500;
    constexpr u32 k_children_per_group = 20;

    layout::Context ctx;
    layout::ReserveItemsCapacity(ctx, arena, 1 + (k_groups * (1 + k_children_per_group)));

    auto const root = layout::CreateItem(ctx,
                                         arena,
                                         {
                                             .size = {800, layout::k_hug_contents},
                                             .contents_gap = 4.0f,
                                             .contents_direction = layout::Direction::Column,
                                             .contents_align = layout::Alignment::Start,
                                         });

    for (auto const _ : Range(k_groups)) {
        auto const group = layout::CreateItem(ctx,
                                              arena,
                                              {
                                                  .parent = root,
                                                  .size = {layout::k_fill_parent, layout::k_hug_contents},
                                                  .contents_padding = {.lrtb = 4},
                                                  .contents_gap = 2.0f,
                                                  .contents_direction = layout::Direction::Row,
                                                  .contents_align = layout::Alignment::Start,
                                              });

        for (auto const _ : Range(k_children_per_group))
            layout::CreateItem(ctx,
                               arena,
                               {
                                   .parent = group,
                                   .size = {60, 20},
                               });
    }

    for (auto const _ : Range(700u)) {
        layout::RunContext(ctx);
        auto rect = layout::GetRect(ctx, root);
        benchmarks::DoNotOptimise(rect);
    }

    layout::DestroyContext(ctx, arena);
}

BENCHMARK_REGISTRATION(RegisterLayoutBenchmarks) {
    REGISTER_BENCHMARK(BenchmarkLayoutColumn10000);
    REGISTER_BENCHMARK(BenchmarkLayoutWrappingGrid10000);
    REGISTER_BENCHMARK(BenchmarkLayoutNestedContainers10000);
}
