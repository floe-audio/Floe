We use a custom IMGUI system. There's 2 levels to it. The higher-level API is normally used. If you need more details, the .hpp files often contains lots more information in comments.

## The GUI system

Low-level:
- The IMGUI machinery is gui_imgui.hpp/cpp: button behaviour, 'hot' and 'active' tracking, viewport handling, scrollbars, provides a draw_list pointers, etc..
- The rectangle layout 'flexbox style' engine is layout.hpp/cpp: alignment, rows, columns, padding, etc..
- Drawing primitives: draw_list.hpp/cpp, fonts.hpp/cpp. Curves pick their own segment count. AddLine is geometrically exact, for diagonal or moving lines; use AddHorizontalLine, AddVerticalLine or AddBorderEdges for gridlines, dividers and borders because they snap to whole pixels.

Higher-level:
- The higher-level API is gui_builder.hpp/cpp. It builds on top of gui_imgui and layout to create 'boxes'. You create boxes using large config structs (great with C++ designated initializer syntax), and the box system handles the rest - running the boxes through 2 passes: once to build the layout, and a second time to handle user-interaction and rendering.

Unique IDs:
The every box needs a unique ID so that it can be tracked through its 2-pass system. Often the unique ID is deduced automatically, but you must always consider if it can't. If the ID isn't unique the will eventually program hit an assertion failure at runtime. The final unique ID that a box gets is hashed from a few different contexts:
- The loc_hash argument to DoBox (default set to SourceLocationHash())
- The id_extra field of BoxConfig
- The current ID pushed via imgui.PushId()/PopId()
- The ID of the box's parent box

Boxes:
- The parent is an argument: DoBox(builder, parent, {...}). Only the first box of a viewport, the root, has no parent.
- BoxConfig's .size takes WW sizes or the special values k_hug and k_fill, per axis. On a box with .text, a k_hug axis is the size of the text, so a label needs no size at all. For wrapped text, give the box a width and set .text_overflow = TextOverflow::Wrap.
- Children start at the start of their parent's direction (.align = Align::Start) and are centred across it (.cross_align = CrossAlign::Middle) unless set otherwise.
- .button = true makes a box clickable. A box that isn't a button is drawn in its parent's hot/active state, so the text and icons inside a button follow the button.
- In a ColSet, .active defaults to .hot and .hot defaults to .base.

## Floe's GUI implementation

gui_state.hpp/cpp is the core structure of our GUI - its 'update' callback get triggered whenever there's user input, or whenever update-request have been given.

When developing, we typically run the standalone version of Floe - which loads the Floe CLAP plugin dynamically, and watches the plugin for changes. When zig build install:clap is run, the CLAP changes, and the standalone hot-reloads the module - allowing for a quick iteration of visual changes.

Floe's GUI has 3 base styles, named by the surface an element is drawn on. These are defined in gui_constants.
- Light: modals, menus, tooltips, and the results half of browsers.
- Dark: the top and bottom panels, the filters half of browsers, and popups that contain parameter controls.
- Glass: the mid panel, which sits on a blurred background image. Its translucent shades also work on Dark. Parameter controls are always Glass, so don't put them on Light.

Use the named colours of the surface for text, icons and control backgrounds; one-off shades are only for bespoke drawing. Colours that describe content, such as graphs and meters, are separate from the surface.

Floe's GUI can be scaled to any size (maintaining aspect ratio). As such, we use 'window width', WW, units sometimes. Within standard GUI code, we can use free functions WwToPixels and PixelsToWw.

Time: anything that affects what's drawn (animations, timeouts, auto-dismissing) must use the frame clock, GuiIo().in.current_time, not TimePoint::Now(). The frame clock isn't always real time, for example when rendering offscreen frames at a fixed frame rate. Real time is fine for bookkeeping that doesn't change the visuals, such as cache eviction.

To see GUI work, take a screenshot: `zig build screenshot` (options in `zig build --help`).

To also run tests that open real windows: `zig build test -- --allow-windows-on-screen`.

Style guidelines:
- Use colours from the defined set: colours.hpp (ToU32)
- Consider beautiful, minimal, UX-friendly design
- Use the existing font sizes - we rare can use smaller fonts because the become illegible
- For sizes, 2 options: use a standard size from gui_constants.hpp; or if we need something custom, just use a inline number literal. ONLY refactor it out to a constexpr variable if the number literal is used in multiple places.
