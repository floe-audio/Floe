// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "font_type.hpp"
#include "gui/framework/colours.hpp"
#include "gui_imgui.hpp"
#include "layout.hpp"

// GUI Builder
//
// This is an API for conveniently building whole GUI panels. It's built on top of our IMGUI system, which
// provides immediate-mode GUI functionality (gui_imgui.hpp), and our flexbox-like layout system (layout.hpp).
// Understanding the other 2 APIs will be necessary to properly use this API.
//
// This higher-level API makes the most common parts of building a GUI quick and easy:
// - Laying out boxes (containers, alignment, nesting, etc.). This is outsourced to our layout.hpp module, but
//   this builder makes it easier to use in an immediate-mode way by seamlessly performing 2 passes: firstly
//   building the layout, then handling user input and rendering.
// - Making an element clickable (button behaviour).
// - Drawing text (colour, alignment, font choice, etc.).
// - Drawing rectangles (backgrounds, borders, rounding. etc.).
// - Adding a tooltip to an element.
// All other uses are deliberately not covered by this API, such as sliders, text input, or custom,
// complicated UI elements like an ADSR envelope UI. To implement such things you can just create an box and
// then get a rectangle using BoxRect - and then use the IMGUI API inside the rectangle to build more advanced
// behaviour.
//
// Terminology
// ===========================================================================================================
// - Builder: the name of this API - the bookkeeping involved with running box-viewports.
// - Box-viewport: very similar to imgui::Viewport, except box-viewports have a layout, and are managed by the
//   builder system. Box-viewports run your callback to build the viewport and the boxes inside it.
//   Box-viewports work for any imgui::ViewportMode.
// - Box: a rectangle inside a box-viewport. It might have drawing involved, or button interactivity, or just
//   a be a layout container. Boxes are configured with a big struct; C++ designated initialiser syntax is
//   great and this config leans into it.
//
// 2-pass approach
// ===========================================================================================================
// In order to have a single codepath for both layout and input-handling/rendering, we use a 2-pass approach.
// This means that your box-viewport functions are actually called twice per frame - this is almost
// entirely a technical detail, though occasionally you need to be aware of it if you want to add some custom
// rendering or input-handling (which must be done in the second pass). This is also why we have callbacks as
// part of the API - we need to call the function twice at different stages.
// 1. The first pass is the layout pass where we build a tree of boxes and perform layout on them. No input or
//    rendering should be done here.
// 2. The second pass is the input-handling and rendering pass. At this point we have the layout data.
//
// Unique IDs
// ===========================================================================================================
// Every box MUST have a unique ID otherwise you will hit a Panic. Rather than having to laboriously set an
// ID for every box, there are a few shortcuts that should be used, made up of 4 parts. Provide a mix of
// any of the 4 parts to ensure the system gets a unique ID. In the DoBox function, these 4 parts are hashed
// together.
//
// Firstly, DoBox has a default function argument accepting a source location hash - if DoBox is called from a
// singular, unique location in the codebase, it's already unique. Next, the BoxConfig struct takes an
// id_extra option - provide any value here to build uniqueness (perhaps an index if DoBox is called in a
// loop). Next, the box's ID is seeded on the parent Box's id. And finally, DoBox uses the IMGUI's ID stack
// system (it calls MakeId) which is effected by PushId and PopId - push/pop unique values to ensure
// uniqueness in a scope.
//
// When building custom GUI elements (such as MyTextButton() function), you should probably use the same
// techniques that are used in this system: add a default SourceLocationHash() argument and/or add an id_extra
// option in an arguments struct. Alternatively, you could hash the button text, or any other kind of unique,
// consistent attribute of the element. The most appropriate method will vary.

struct GuiBuilder;

struct Box {
    layout::Id layout_id;
    imgui::Id imgui_id;
    bool32 is_hot : 1 = false;
    bool32 is_active : 1 = false;
    bool32 button_fired : 1 = false;
    bool32 contents_culled : 1 = false; // See BoxConfig::cull_contents_when_offscreen.
};

struct BoxViewportConfig {
    using RunFunction = TrivialFunctionRef<void(GuiBuilder&)>;

    enum class BoundsType : u8 { Box, Rect };

    using Bounds =
        TaggedUnion<BoundsType, TypeAndTag<Box, BoundsType::Box>, TypeAndTag<Rect, BoundsType::Rect>>;

    // The run function is where you do all the work which presumably includes lots of calls to DoBox. The
    // function object is cloned if the system needs to store it, so it's safe to use a lambda here (so long
    // as you understand the lambda references lifetime comment of DoBoxViewport).
    RunFunction run;

    // The rectangle for this viewport. Just like IMGUI BeginViewport, the interpretation of this value is
    // dependent on the config's positioning field. For WindowCentred, only size matters (pos is ignored).
    // You can provide either a Box if you are already in a box-viewport, or a Rect in *pixels*.
    Bounds bounds;

    // Box-viewports must be provided with a unique ID.
    imgui::Id imgui_id;

    // IMPORTANT: all sizes in this config should be WW units, not pixels. The builder converts all contents
    // to pixels.
    imgui::ViewportConfig viewport_config;

    String debug_name {}; // Recommended but optional. Must have static storage, it isn't copied.
};

enum class GuiBuilderPass : u8 {
    LayoutBoxes,
    HandleInputAndRender,
};

// Sides are tried in the order named. The first side is strongly preferred: text is wrapped narrower to fit
// there, and only when even the minimum width doesn't fit is the next side tried. The remaining sides are
// tried after the named ones.
enum class TooltipPlacement : u8 {
    BelowThenAbove,
    AboveThenBelow,
    RightThenLeft,
    LeftThenRight,
    RightThenBelow,
};

// Two boxes: the value popup (regular font, nearest the element) and the tooltip (italic, stacked beside
// the value popup). Either is skipped when its opacity is 0.
struct DrawTooltipArgs {
    Rect r; // The rect that opened the tooltip.
    Rect avoid_r; // The rect to avoid when placing the tooltip;
    TooltipPlacement placement;
    String value_popup {};
    f32 value_popup_opacity = 0;
    // WW units. See TooltipArgs::value_popup_fixed_width.
    Optional<f32> value_popup_fixed_width {};
    String tooltip {};
    String tooltip_footer {}; // Drawn dimmer beneath the tooltip text, inside the same box.
    f32 tooltip_opacity = 0;
};
using DrawOverlayTooltipForRectFunc = void(imgui::Context const& imgui,
                                           Fonts& fonts,
                                           DrawTooltipArgs const& args);
struct DropShadowOptions {
    Optional<f32> rounding {};
    f32 opacity = 1;
    f32 blur_radius_ww = 9;
};
using DrawDropShadowFunc = void(DrawList& draw_list, Rect r, DropShadowOptions const& options);
enum class ControlSurface : u8 {
    None,
    Normal, // Emphasised while hot or active.
    Emphasised, // Always emphasised, e.g. the selected tab.
    Inset, // Sunk into the surface, e.g. a field that holds text.
};

struct ControlSurfaceOptions {
    f32 rounding = 0;
    Corners rounded_corners = 0b1111;
    bool emphasised = false; // The control is being interacted with, or is the selected one of a group.
    bool inset = false;
    bool pressed = false; // The mouse is held down on it.
};
using DrawControlSurfaceFunc = void(imgui::Context const& imgui,
                                    Rect r,
                                    u32 colour,
                                    ControlSurfaceOptions const& options);

struct GuiBuilder {
    struct WordWrappedText {
        layout::Id id;
        String text;
        Font* font;
        f32 font_size;
    };

    // Ephemeral
    struct CurrentViewportState {
        BoxViewportConfig cfg;
        Optional<Rect> rect {};
        layout::Context layout {
            .snap_to_integers = true,
        };
        GuiBuilderPass pass {GuiBuilderPass::LayoutBoxes};
        HashTable<u64, Box, NoHash> boxes {};
        HashTable<layout::Id, WordWrappedText> word_wrapped_texts {};
        bool mouse_down_on_modal_background = false;
        CurrentViewportState* next {};
        CurrentViewportState* first_child {};

        // Cached values to speed up the hot path in DoBox.
        struct ViewportCache {
            bool is_auto_sized;
            DrawList* draw_list;
            f32 pixels_per_ww;

            f32 WwToPixels(f32 ww) const { return ww * pixels_per_ww; }
            f32x4 WwToPixels(f32x4 ww) const { return ww * pixels_per_ww; }
        };
        ViewportCache viewport_cache {};
    };

    struct Config {
        bool show_tooltips;
        bool instant_value_popups;
        DrawOverlayTooltipForRectFunc* draw_tooltip;
        DrawDropShadowFunc* draw_drop_shadow;
        DrawControlSurfaceFunc* draw_control_surface;
    };

    bool IsLayoutPass() const { return state->pass == GuiBuilderPass::LayoutBoxes; }
    bool IsInputAndRenderPass() const { return state->pass == GuiBuilderPass::HandleInputAndRender; }

    Arena& arena; // Scratch arena, cleared each frame.
    imgui::Context& imgui;
    Fonts& fonts;
    Config config;

    CurrentViewportState* state; // Ephemeral

    // Persistent: previous frame's box count per viewport, used to pre-reserve hash tables.
    DynamicHashTable<imgui::Id, u32> prev_box_counts {Malloc::Instance()};

    // Persistent: sizes in WW of boxes whose contents are culled, see
    // BoxConfig::cull_contents_when_offscreen.
    DynamicHashTable<imgui::Id, f32x2> culled_box_sizes {Malloc::Instance()};
};

void BeginFrame(GuiBuilder& builder, GuiBuilder::Config const& config);

// Begin a viewport, or if we're already in a box-viewport function, queue it to run after the current has
// completed. This very directly maps to a call to IMGUI BeginViewport (although you don't need EndViewport).
// IMPORTANT: if the cfg.bounds is a Box and you are already inside a DoBoxViewport function, the run function
// of this viewport will be run AFTER the current run function completes. As such, you must not capture by
// reference variables that will not be alive at that point. If cfg.bounds is a rect it's run immediately.
void DoBoxViewport(GuiBuilder& builder, BoxViewportConfig const& cfg);

constexpr f32 k_default_font_size = 0;

using layout::Anchor;
using layout::Direction;
using Align = layout::Alignment;
using CrossAlign = layout::CrossAxisAlign;

// Special values for BoxConfig::size, set per axis.
constexpr f32 k_hug = layout::k_hug_contents; // As large as the box's children, or its text.
constexpr f32 k_fill = layout::k_fill_parent; // Fills the parent's available space.
constexpr f32 k_fill_or_hug = layout::k_fill_or_hug; // Whichever of the two is larger.

// A value for BoxConfig::radius: the fill is a circle, as large as fits in the box.
constexpr f32 k_round = 1e6f;

enum class TextOverflow : u8 {
    Allow, // The text is drawn past the box's edges.
    DotsOnRight, // The end of the text is replaced with dots.
    DotsOnLeft, // The start of the text is replaced with dots.
    Wrap, // The text wraps at the box's width, so the width can't be k_hug.
};

enum class TooltipStringType : u8 { None, Function, String };

using TooltipString = TaggedUnion<TooltipStringType,
                                  TypeAndTag<NulloptType, TooltipStringType::None>,
                                  TypeAndTag<FunctionRef<String()>, TooltipStringType::Function>,
                                  TypeAndTag<String, TooltipStringType::String>>;

// A colour for each interaction state. A hot or active colour left as Col::None uses the colour of the
// state before it: active falls back to hot, hot falls back to base.
struct ColSet {
    Col base {};
    Col hot {};
    Col active {};
};

struct Colours {
    constexpr Colours(Col c) : base(c), hot(c), active(c) {}
    constexpr Colours(ColSet set)
        : base(set.base)
        , hot(set.hot.c != Col::None ? set.hot : base)
        , active(set.active.c != Col::None ? set.active : hot) {}
    Col base;
    Col hot;
    Col active;
};

enum class ImageFillMode : u8 {
    Stretch, // Stretch the image to fill the whole box.
    Cover, // Keep the image's aspect ratio, cropping it so that it fills the box.
};

struct BoxImage {
    ImageID const* id {};
    u8 alpha = 255;
    ImageFillMode fill_mode = ImageFillMode::Stretch;
};

// Makes a box clickable: true for a standard left-click button, or a config for anything else.
struct BoxButton {
    BoxButton() = default;
    BoxButton(bool enabled) {
        if (enabled) config = imgui::ButtonConfig {};
    }
    BoxButton(imgui::ButtonConfig const& c) : config(c) {}
    BoxButton(Optional<imgui::ButtonConfig> const& c) : config(c) {}
    Optional<imgui::ButtonConfig> config {};
};

struct BoxTooltipPlacement {
    TooltipPlacement side = TooltipPlacement::BelowThenAbove;
    imgui::Id avoid_viewport_id = 0; // The tooltip is placed outside this viewport. 0 = avoid nothing.
    Box const* avoid_box = nullptr; // The tooltip is placed outside the visible part of this box.
};

// The default for BoxConfig::text, so that an empty string can be told apart from no text at all.
inline constexpr char k_no_text_marker = 0;
constexpr String k_no_text {&k_no_text_marker, 0};

// Sizes are in WW units. The parent box is an argument to DoBox rather than a field.
struct BoxConfig {
    u64 id_extra = 0;

    //
    // Text
    //

    // Draws this text in the box. Any k_hug axis of the box's size is taken from the text, even if the text
    // is an empty string.
    String text = k_no_text;
    FontType font {FontType::Body};
    f32 font_size = k_default_font_size;
    Colours text_colour = Col {.c = Col::Text};
    TextJustification text_justify = TextJustification::TopLeft;
    TextOverflow text_overflow = TextOverflow::Allow;
    MultilineTextAlignment multiline_alignment = MultilineTextAlignment::Left;

    //
    // Layout
    //

    // A size, or k_hug, k_fill or k_fill_or_hug. Set both axes to one value with a single assignment, or
    // each with braces: {k_fill, 20}.
    f32x2 size = k_hug;
    Margins margins {}; // Space around the box.
    Anchor anchor = Anchor::None; // Rarely needed: forces the box to an edge of its parent.
    bool line_break = false; // In a parent with wrap_children, puts this box on a new line.

    // The fields below arrange this box's children.
    Margins padding {}; // Space between the box's edges and its children.
    f32x2 gap {}; // Space between children.
    Direction direction = Direction::Row;
    bool wrap_children = false; // Children that don't fit along the direction go on a new line.
    Align align = Align::Start; // Where children sit along the direction.
    CrossAlign cross_align = CrossAlign::Middle; // Where children sit across the direction.

    //
    // Surface
    //

    Colours fill = Col {.c = Col::None};
    Colours border = Col {.c = Col::None};
    Edges border_edges = 0b1111; // Which sides of the border to draw. Fewer than all 4 are drawn square.
    f32 radius = 0; // Rounds the fill, border and image. k_round for a circle.
    Corners rounded_corners = 0b1111; // Which corners radius applies to.
    bool drop_shadow = false;
    // The fill is the body of a control such as a button or value field, which may be drawn with more
    // detail than a flat colour.
    ControlSurface control_surface = ControlSurface::None;
    BoxImage image {};

    //
    // Interaction
    //

    // A box that isn't a button takes its hot (hovered) and active (pressed) state from its parent, so the
    // contents of a button are drawn in the same state as the button.
    BoxButton button {};
    u8 hit_margin = 0; // Extends the area that responds to the mouse beyond the box, in pixels.
    // Blends a highlight over the fill and border while hot or active, instead of using their hot and
    // active colours.
    bool highlight = false;
    // Draw in the hot style regardless of the cursor, e.g. a menu item whose submenu is open.
    bool show_as_hot = false;

    //
    // Tooltips
    //

    // Help text. Shown in italics after the mouse rests on the box, only if the show-tooltips preference is
    // on. Placed beside the value popup when both are present.
    TooltipString tooltip = k_nullopt;
    // Interaction hints (e.g. "double-click to type"). Shown dimmer beneath the tooltip text.
    String tooltip_footer {};
    // Shown immediately while hovered or dragged, regardless of preferences. For information the UI doesn't
    // otherwise show: a knob's value, a meter's level, a preset's description.
    TooltipString value_popup = k_nullopt;
    // How long the mouse must be over the box before the value popup appears. Raise it for dense lists,
    // where a popup on every row would flicker as the cursor sweeps down them.
    f64 value_popup_delay_secs = imgui::Context::k_tooltip_settle_secs;
    BoxTooltipPlacement tooltip_placement {}; // Applies to the tooltip and the value popup.

    // For rows of long scrolling lists. While the box is well outside the visible area, the returned Box has
    // contents_culled set and any k_hug axis keeps the size it had when it was last built in full: return
    // early instead of building the box's children.
    bool cull_contents_when_offscreen = false;

    String name {};
};

// The root box: the first box in a box-viewport, which all others are inside.
Box DoBox(GuiBuilder& builder, BoxConfig const& config, u64 loc_hash = SourceLocationHash());

Box DoBox(GuiBuilder& builder, Box parent, BoxConfig const& config, u64 loc_hash = SourceLocationHash());

// Returns k_nullopt if we're in the layout pass. Otherwise, returns a viewport-relative rectangle that you
// can use to add IMGUI behaviours, or do custom drawing in. Use this to add additional functionality that
// isn't provided by BoxConfig, such as: drag behaviour, text input, adding multiple click-modes (right click,
// middle-click).
Optional<Rect> BoxRect(GuiBuilder& builder, Box const& box);

// For custom IMGUI elements that aren't boxes. Same semantics as BoxConfig::value_popup and
// BoxConfig::tooltip. Returns true if anything was drawn.
struct TooltipArgs {
    TooltipString value_popup = k_nullopt;
    f64 value_popup_delay_secs = imgui::Context::k_tooltip_settle_secs;
    // WW units. When set, the value popup box always uses this width instead of sizing to fit the text.
    // Use this when the text length varies between frames (e.g. a cutoff frequency shown as a note name,
    // where sharps change the string length) so the popup doesn't resize/jump as the value changes.
    Optional<f32> value_popup_fixed_width {};
    TooltipString tooltip = k_nullopt;
    String tooltip_footer {};
    Optional<Rect> avoid_r {}; // Window coords. If nullopt, uses the element's rect.
    TooltipPlacement placement = TooltipPlacement::BelowThenAbove;
};
bool Tooltip(GuiBuilder& builder, imgui::Id id, Rect rect_in_window_coords, TooltipArgs const& args);
