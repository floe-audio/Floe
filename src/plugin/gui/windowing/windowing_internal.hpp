// Copyright 2012-2022 David Robillard <d@drobilla.net>
// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2016-2023 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#pragma once

#include "windowing.hpp"

// Shared by the common code and the platform implementations.

namespace windowing {

// Defined once per platform.
struct WorldInternals;
struct ViewInternals;

using Hints = int[ToInt(ViewHint::Count)];

struct Blob {
    void* data; // allocated with malloc
    usize len; // bytes
};

// Stage of a view along its lifespan.
enum class ViewStage : u8 {
    Allocated,
    Realized,
    Configured,
};

struct View {
    World* world;
    Backend const* backend;
    ViewInternals* impl;
    void* handle;
    EventFunc event_func;
    NativeView parent;
    ConfigureEvent last_configure;
    Hints hints;
    Point position_hints[ToInt(PositionHint::Count)];
    Area size_hints[ToInt(SizeHint::Count)];
    char* strings[ToInt(StringHint::Count)];
    ViewStage stage;
    bool resizing;
};

struct World {
    WorldInternals* impl;
    f64 start_time;
    usize num_views;
    View** views;
    char* strings[ToInt(StringHint::Count)];
    WorldType type;
};

// Opaque surface used by a graphics backend.
using Surface = void;

struct Backend {
    // Get visual information from display and set up the view as necessary.
    [[nodiscard]] Status (*configure)(View*);

    // Create surface and drawing context.
    [[nodiscard]] Status (*create)(View*);

    // Destroy surface and drawing context.
    void (*destroy)(View*);

    // Enter drawing context, for drawing if expose is non-null.
    [[nodiscard]] Status (*enter)(View*, ExposeEvent const*);

    // Leave drawing context, after drawing if expose is non-null.
    [[nodiscard]] Status (*leave)(View*, ExposeEvent const*);
};

// =========================================================================================================
// Utilities for the platform implementations
// =========================================================================================================

bool IsValidPosition(int x, int y);
bool IsValidSize(u32 width, u32 height);
bool IsValidArea(Area size);

// Returns the initial size of a view.
Area GetInitialSize(View const* view);

// Returns the initial position of a view if known, or an invalid position.
Point GetInitialPosition(View const* view, Area size);

// Sets dest to a copy of data, reallocating if necessary.
Status SetBlob(Blob* dest, void const* data, usize len);

// Reallocates and sets *dest to a copy of string.
void SetString(char** dest, char const* string);

// Stores width and height as the current value of a size hint.
Status StoreSizeHint(View* view, SizeHint hint, u32 width, u32 height);

// Returns the Unicode code point for buf, or the replacement character.
u32 DecodeUtf8(u8 const* buf);

// Returns state with any flags related to key removed.
Mods FilterMods(Mods state, Key key);

// Checks that a view is ready to be realized by the platform implementation.
Status PreRealize(View* view);

// Dispatches an event that has no fields other than its type.
Status DispatchSimpleEvent(View* view, EventType type);

// Processes a configure event while already in the graphics context.
[[nodiscard]] Status Configure(View* view, Event const* event);

// Dispatches an event to the view, entering the graphics context if necessary.
Status DispatchEvent(View* view, Event const* event);

// =========================================================================================================
// What each platform implementation must define, along with most of windowing.hpp
// =========================================================================================================

// Returns null on failure.
WorldInternals* InitWorldInternals(WorldType type, WorldFlags flags);
void FreeWorldInternals(World* world);

// Returns null on failure.
ViewInternals* InitViewInternals(World* world);
void FreeViewInternals(View* view);

// Returns the time in seconds.
f64 GetTime(World const* world);

// Returns the center point of some "soft" ancestor (parent window or screen).
Point GetAncestorCenter(View const* view);

// Handles a changed string property.
Status ViewStringChanged(View* view, StringHint key, char const* value);

// =========================================================================================================
// Default implementations for a Backend
// =========================================================================================================

static inline Status StubConfigure(View*) { return Status::Success; }

static inline Status StubCreate(View*) { return Status::Success; }

static inline void StubDestroy(View*) {}

static inline Status StubEnter(View*, ExposeEvent const*) { return Status::Success; }

static inline Status StubLeave(View*, ExposeEvent const*) { return Status::Success; }

} // namespace windowing
