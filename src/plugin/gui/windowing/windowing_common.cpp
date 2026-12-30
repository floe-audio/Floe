// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include "windowing_internal.hpp"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

using namespace windowing;

World*
windowing::NewWorld(WorldType type, WorldFlags flags)
{
  World* world = (World*)calloc(1, sizeof(World));
  if (!world || !(world->impl = InitWorldInternals(type, flags))) {
    free(world);
    return NULL;
  }

  world->start_time = GetTime(world);
  world->type      = type;

  SetString(&world->strings[ToInt(StringHint::ClassName)], "Floe");

  return world;
}

void
windowing::FreeWorld(World* const world)
{
  FreeWorldInternals(world);

  for (size_t i = 0; i < ToInt(StringHint::Count); ++i) {
    free(world->strings[i]);
  }

  free(world->views);
  free(world);
}

Status
windowing::SetWorldString(World* const     world,
                   const StringHint key,
                   const char* const    value)
{
  if ((unsigned)key >= ToInt(StringHint::Count)) {
    return Status::BadParameter;
  }

  SetString(&world->strings[ToInt(key)], value);
  return Status::Success;
}

static void
SetDefaultHints(View* const view)
{
  view->hints[ToInt(ViewHint::ContextApi)]           = k_hint_opengl_api;
  view->hints[ToInt(ViewHint::ContextVersionMajor)] = 2;
  view->hints[ToInt(ViewHint::ContextVersionMinor)] = 0;
  view->hints[ToInt(ViewHint::ContextProfile)]       = k_hint_opengl_core_profile;
  view->hints[ToInt(ViewHint::ContextDebug)]         = k_hint_false;
  view->hints[ToInt(ViewHint::RedBits)]              = 8;
  view->hints[ToInt(ViewHint::GreenBits)]            = 8;
  view->hints[ToInt(ViewHint::BlueBits)]             = 8;
  view->hints[ToInt(ViewHint::AlphaBits)]            = 8;
  view->hints[ToInt(ViewHint::DepthBits)]            = 0;
  view->hints[ToInt(ViewHint::StencilBits)]          = 0;
  view->hints[ToInt(ViewHint::SampleBuffers)]        = k_hint_dont_care;
  view->hints[ToInt(ViewHint::Samples)]               = 0;
  view->hints[ToInt(ViewHint::DoubleBuffer)]         = k_hint_true;
  view->hints[ToInt(ViewHint::SwapInterval)]         = k_hint_dont_care;
  view->hints[ToInt(ViewHint::Resizable)]             = k_hint_false;

  for (unsigned i = 0U; i < ToInt(PositionHint::Count); ++i) {
    view->position_hints[i].x = INT16_MIN;
    view->position_hints[i].y = INT16_MIN;
  }

  for (unsigned i = 0U; i < ToInt(SizeHint::Count); ++i) {
    view->size_hints[i].width  = 0U;
    view->size_hints[i].height = 0U;
  }
}

View*
windowing::NewView(World* const world)
{
  View* view = (View*)calloc(1, sizeof(View));
  if (!view || !(view->impl = InitViewInternals(world))) {
    free(view);
    return NULL;
  }

  view->world = world;
  SetDefaultHints(view);

  // Enlarge world view list
  const size_t     newNumViews = world->num_views + 1U;
  View** const views =
    (View**)realloc(world->views, newNumViews * sizeof(View*));

  if (!views) {
    free(view);
    return NULL;
  }

  // Add to world view list
  world->views                  = views;
  world->views[world->num_views] = view;
  world->num_views               = newNumViews;

  return view;
}

void
windowing::FreeView(View* view)
{
  // Remove from world view list
  World* world = view->world;
  for (size_t i = 0; i < world->num_views; ++i) {
    if (world->views[i] == view) {
      if (i == world->num_views - 1) {
        world->views[i] = NULL;
      } else {
        memmove(world->views + i,
                world->views + i + 1,
                sizeof(View*) * (world->num_views - i - 1));
        world->views[world->num_views - 1] = NULL;
      }
      --world->num_views;
    }
  }

  for (size_t i = 0; i < ToInt(StringHint::Count); ++i) {
    free(view->strings[i]);
  }

  FreeViewInternals(view);
  free(view);
}

World*
windowing::GetWorld(View* view)
{
  return view->world;
}

void
windowing::SetHandle(View* view, void* handle)
{
  view->handle = handle;
}

void*
windowing::GetHandle(View* view)
{
  return view->handle;
}

Status
windowing::SetBackend(View* view, const Backend* backend)
{
  view->backend = backend;
  return Status::Success;
}

Status
windowing::SetEventFunc(View* view, EventFunc eventFunc)
{
  view->event_func = eventFunc;
  return Status::Success;
}

Status
windowing::SetViewHint(View* view, ViewHint hint, int value)
{
  if (value == k_hint_dont_care) {
    switch (hint) {
    case ViewHint::ContextApi:
    case ViewHint::ContextVersionMajor:
    case ViewHint::ContextVersionMinor:
    case ViewHint::ContextProfile:
    case ViewHint::ContextDebug:
    case ViewHint::SwapInterval:
      return Status::BadParameter;
    default:
      break;
    }
  }

  if ((unsigned)hint < ToInt(ViewHint::Count)) {
    view->hints[ToInt(hint)] = value;
    return Status::Success;
  }

  return Status::BadParameter;
}

Status
windowing::SetViewString(View* const      view,
                  const StringHint key,
                  const char* const    value)
{
  if ((unsigned)key >= ToInt(StringHint::Count)) {
    return Status::BadParameter;
  }

  SetString(&view->strings[ToInt(key)], value);
  return ViewStringChanged(view, key, view->strings[ToInt(key)]);
}

Status
windowing::SetParent(View* view, NativeView parent)
{
  view->parent = parent;
  return Status::Success;
}

NativeView
windowing::GetParent(const View* const view)
{
  return view->parent;
}

bool
windowing::GetVisible(const View* view)
{
  return (view->last_configure.style & k_view_style_mapped) &&
         !(view->last_configure.style & k_view_style_hidden);
}

static Point
make_point(const s16 x, const s16 y)
{
  const Point point = {x, y};
  return point;
}

bool
windowing::IsValidPosition(const int x, const int y)
{
  // INT16_MIN is a sentinel, INT16_MAX is impossible with non-zero size
  return x > INT16_MIN && x < INT16_MAX && y > INT16_MIN && y < INT16_MAX;
}

bool
windowing::IsValidSize(const unsigned width, const unsigned height)
{
  return width && height && width <= INT16_MAX && height <= INT16_MAX;
}

bool
windowing::IsValidArea(const Area size)
{
  return size.width && size.height;
}

Area
windowing::GetInitialSize(const View* const view)
{
  if (view->last_configure.type == EventType::Configure) {
    // Use the last configured size
    const ConfigureEvent config = view->last_configure;
    const Area           size   = {config.width, config.height};
    return size;
  }

  // Use the default size hint set by the application
  return view->size_hints[ToInt(SizeHint::Default)];
}

Point
windowing::GetInitialPosition(const View* const view, const Area size)
{
  if (view->last_configure.type == EventType::Configure) {
    // Use the last configured frame
    return make_point(view->last_configure.x, view->last_configure.y);
  }

  const Point defaultPos = view->position_hints[ToInt(PositionHint::Default)];
  if (IsValidPosition(defaultPos.x, defaultPos.y)) {
    // Use the default position hint set by the application
    return make_point(defaultPos.x, defaultPos.y);
  }

  if (view->parent) {
    // Default to the top/left origin of the parent
    return make_point(0, 0);
  }

  // Center frame on a transient ancestor, or failing that, the screen
  const Point center = GetAncestorCenter(view);
  const Point pos    = {(s16)(center.x - (size.width / 2)),
                            (s16)(center.y - (size.height / 2))};
  return pos;
}

Status
windowing::SetBlob(Blob* const dest, const void* const data, const size_t len)
{
  if (data) {
    void* const newData = realloc(dest->data, len + 1);
    if (!newData) {
      free(dest->data);
      dest->len = 0;
      return Status::NoMemory;
    }

    memcpy(newData, data, len);
    ((char*)newData)[len] = 0;

    dest->len  = len;
    dest->data = newData;
  } else {
    dest->len  = 0;
    dest->data = NULL;
  }

  return Status::Success;
}

void
windowing::SetString(char** dest, const char* string)
{
  if (*dest == string) {
    return;
  }

  const size_t len = string ? strlen(string) : 0U;

  if (!len) {
    free(*dest);
    *dest = NULL;
  } else {
    *dest = (char*)realloc(*dest, len + 1U);
    strncpy(*dest, string, len + 1U);
  }
}

Status
windowing::StoreSizeHint(View* const    view,
                  const SizeHint hint,
                  const unsigned     width,
                  const unsigned     height)
{
  if (!IsValidSize(width, height)) {
    return Status::BadParameter;
  }

  view->size_hints[ToInt(hint)].width  = (u16)width;
  view->size_hints[ToInt(hint)].height = (u16)height;
  return Status::Success;
}

uint32_t
windowing::DecodeUtf8(const uint8_t* buf)
{
#define FAIL_IF(cond) \
  do {                \
    if (cond)         \
      return 0xFFFD;  \
  } while (0)

  // http://en.wikipedia.org/wiki/UTF-8

  if (buf[0] < 0x80) {
    return buf[0];
  }

  if (buf[0] < 0xC2) {
    return 0xFFFD;
  }

  if (buf[0] < 0xE0) {
    FAIL_IF((buf[1] & 0xC0U) != 0x80);
    return ((uint32_t)buf[0] << 6U) + buf[1] - 0x3080U;
  }

  if (buf[0] < 0xF0) {
    FAIL_IF((buf[1] & 0xC0U) != 0x80);
    FAIL_IF(buf[0] == 0xE0 && buf[1] < 0xA0);
    FAIL_IF((buf[2] & 0xC0U) != 0x80);
    return ((uint32_t)buf[0] << 12U) + //
           ((uint32_t)buf[1] << 6U) +  //
           ((uint32_t)buf[2] - 0xE2080U);
  }

  if (buf[0] < 0xF5) {
    FAIL_IF((buf[1] & 0xC0U) != 0x80);
    FAIL_IF(buf[0] == 0xF0 && buf[1] < 0x90);
    FAIL_IF(buf[0] == 0xF4 && buf[1] >= 0x90);
    FAIL_IF((buf[2] & 0xC0U) != 0x80U);
    FAIL_IF((buf[3] & 0xC0U) != 0x80U);
    return (((uint32_t)buf[0] << 18U) + //
            ((uint32_t)buf[1] << 12U) + //
            ((uint32_t)buf[2] << 6U) +  //
            ((uint32_t)buf[3] - 0x3C82080U));
  }

  return 0xFFFD;
}

Mods
windowing::FilterMods(const Mods state, const Key key)
{
  switch (key) {
  case k_key_shift_l:
  case k_key_shift_r:
    return state & ~(Mods)k_mod_shift;
  case k_key_ctrl_l:
  case k_key_ctrl_r:
    return state & ~(Mods)k_mod_ctrl;
  case k_key_alt_l:
  case k_key_alt_r:
    return state & ~(Mods)k_mod_alt;
  case k_key_super_l:
  case k_key_super_r:
    return state & ~(Mods)k_mod_super;
  case k_key_num_lock:
    return state & ~(Mods)k_mod_num_lock;
  case k_key_scroll_lock:
    return state & ~(Mods)k_mod_scroll_lock;
  case k_key_caps_lock:
    return state & ~(Mods)k_mod_caps_lock;
  default:
    break;
  }

  return state;
}

Status
windowing::PreRealize(View* const view)
{
  // Ensure that a backend with at least a configure method has been set
  if (!view->backend || !view->backend->configure) {
    return Status::BadBackend;
  }

  // Ensure that the view has an event handler
  if (!view->event_func) {
    return Status::BadConfiguration;
  }

  // Ensure that the default size is set to a valid size
  if (!IsValidArea(view->size_hints[ToInt(SizeHint::Default)])) {
    return Status::BadConfiguration;
  }

  return Status::Success;
}

Status
windowing::DispatchSimpleEvent(View* view, const EventType type)
{
  assert(type == EventType::Realize || type == EventType::Unrealize ||
         type == EventType::Update || type == EventType::Close || type == EventType::LoopEnter ||
         type == EventType::LoopLeave);

  const Event event = {{type, 0U}};
  return DispatchEvent(view, &event);
}

static inline bool
MustConfigure(View* view, const ConfigureEvent* configure)
{
  return !!memcmp(configure, &view->last_configure, sizeof(ConfigureEvent));
}

Status
windowing::Configure(View* view, const Event* event)
{
  Status st = Status::Success;

  assert(event->type == EventType::Configure);
  if (MustConfigure(view, &event->configure)) {
    st                  = view->event_func(view, event);
    view->last_configure = event->configure;
  }

  return st;
}

Status
windowing::DispatchEvent(View* view, const Event* event)
{
  Status st0 = Status::Success;
  Status st1 = Status::Success;

  switch (event->type) {
  case EventType::Nothing:
    break;

  case EventType::Realize:
    assert(view->stage == ViewStage::Allocated);
    if ((st0 = view->backend->enter(view, NULL)) == Status::Success) {
      st0 = view->event_func(view, event);
      st1 = view->backend->leave(view, NULL);
    }
    view->stage = ViewStage::Realized;
    break;

  case EventType::Unrealize:
    assert(view->stage >= ViewStage::Realized);
    if ((st0 = view->backend->enter(view, NULL)) == Status::Success) {
      st0 = view->event_func(view, event);
      st1 = view->backend->leave(view, NULL);
    }
    view->stage = ViewStage::Allocated;
    break;

  case EventType::Configure:
    if (MustConfigure(view, &event->configure)) {
      if ((st0 = view->backend->enter(view, NULL)) == Status::Success) {
        st0 = Configure(view, event);
        st1 = view->backend->leave(view, NULL);
      }
    }
    if (view->stage == ViewStage::Realized) {
      view->stage = ViewStage::Configured;
    }
    break;

  case EventType::Expose:
    assert(view->stage == ViewStage::Configured);
    if ((st0 = view->backend->enter(view, &event->expose)) == Status::Success) {
      st0 = view->event_func(view, event);
      st1 = view->backend->leave(view, &event->expose);
    }
    break;

  default:
    st0 = view->event_func(view, event);
  }

  return st0 != Status::Success ? st0 : st1;
}
