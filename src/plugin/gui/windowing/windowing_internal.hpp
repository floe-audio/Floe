// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#pragma once

#include "base/os/misc.hpp"

#include "windowing.hpp"

// Shared by the common code and the platform implementations.

namespace windowing {

// Defined once per platform.
struct ViewInternals;

// Stage of a view along its lifespan.
enum class ViewStage : u8 {
    Allocated,
    Realized,
    Configured,
};

// How a platform implements a GraphicsContext.
struct GraphicsContextFunctions;

struct View {
    GraphicsContextFunctions const* graphics {};
    ViewInternals* impl {};
    void* handle {};
    EventFunc event_func {};
    NativeView parent {};
    ConfigureEvent last_configure {};
    Array<Point, ToInt(PositionHint::Count)> position_hints {};
    Array<Area, ToInt(SizeHint::Count)> size_hints {};
    Array<BoundedString<k_max_view_string_size>, ToInt(StringHint::Count)> strings {};
    ViewStage stage {};
    bool resizable {};
    bool resizing {};
};

struct GraphicsContextFunctions {
    // Get visual information from the display and set up the view as necessary.
    [[nodiscard]] Status (*configure)(View&);

    // Create surface and drawing context.
    [[nodiscard]] Status (*create)(View&);

    // Destroy surface and drawing context.
    void (*destroy)(View&);

    // Enter drawing context, for drawing if expose is non-null.
    [[nodiscard]] Status (*enter)(View&, ExposeEvent const*);

    // Leave drawing context, after drawing if expose is non-null.
    [[nodiscard]] Status (*leave)(View&, ExposeEvent const*);
};

// =========================================================================================================
// Utilities for the platform implementations
// =========================================================================================================

bool IsValidPosition(int x, int y);
bool IsValidSize(u32 width, u32 height);
bool IsValidArea(Area size);

// Returns the initial size of a view.
Area GetInitialSize(View const& view);

// Returns the initial position of a view if known, or an invalid position.
Point GetInitialPosition(View const& view, Area size);

// Stores width and height as the current value of a size hint.
Status StoreSizeHint(View& view, SizeHint hint, u32 width, u32 height);

// Returns the Unicode code point for buf, or the replacement character.
u32 DecodeUtf8(u8 const* buf);

// Returns state with any flags related to key removed.
Mods FilterMods(Mods state, Key key);

// Whether the last Configure event said that the view was visible.
bool VisibleWhenLastConfigured(View const& view);

// Returns the window to ask the system about for display queries, or 0 if there's nothing to go on.
NativeView WindowForDisplayQueries(View const* view, NativeView parent_hint);

// Checks that a view is ready to be realized by the platform implementation.
Status PreRealize(View const& view);

// Dispatches an event that has no fields other than its type.
Status DispatchSimpleEvent(View& view, EventType type);

// Dispatches an event to the view, entering the graphics context if necessary.
Status DispatchEvent(View& view, Event const& event);

// =========================================================================================================
// What each platform implementation must define, along with most of windowing.hpp
// =========================================================================================================

// Allocated with Malloc. Returns null on failure.
ViewInternals* InitViewInternals();
void FreeViewInternals(View& view);

// Returns null if the platform doesn't have it.
GraphicsContextFunctions const* FunctionsForGraphicsContext(GraphicsContext context);

// Returns the time in seconds, from an arbitrary starting point.
f64 GetTime();

// Returns the center point of some "soft" ancestor (parent window or screen).
Point GetAncestorCenter(View const& view);

// Applies StringHint::WindowTitle to the window, if there is one.
Status UpdateWindowTitle(View& view);

// =========================================================================================================
// Default implementations for GraphicsContextFunctions
// =========================================================================================================

inline Status NoOpConfigure(View&) { return Status::Success; }

inline Status NoOpCreate(View&) { return Status::Success; }

inline void NoOpDestroy(View&) {}

inline Status NoOpEnter(View&, ExposeEvent const*) { return Status::Success; }

inline Status NoOpLeave(View&, ExposeEvent const*) { return Status::Success; }

} // namespace windowing
