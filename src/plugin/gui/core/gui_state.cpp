// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/core/gui_state.hpp"

#include <IconsFontAwesome6.h>
#include <stb_image.h>

#include "base/diagnostics/logger.hpp"
#include "base/foundation/foundation.hpp"

#include "shared/app/persistent_store.hpp"
#include "shared/descriptors/preference_descriptors.hpp"

#include "build_resources/embedded_files.h"
#include "clap_interface/plugin.hpp"
#include "engine/engine.hpp"
#include "gui/app_window/app_window.hpp"
#include "gui/core/custom_icons.hpp"
#include "gui/core/gui_dropped_files.hpp"
#include "gui/core/gui_file_picker.hpp"
#include "gui/core/gui_frame_context.hpp"
#include "gui/core/gui_library_images.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/debug/gui_developer_panel.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/framework/gui_frame.hpp"
#include "gui/framework/gui_imgui.hpp"
#include "gui/framework/renderer.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "gui/overlays/gui_loading_overlay.hpp"
#include "gui/overlays/gui_notifications.hpp"
#include "gui/panels/gui_attribution_panel.hpp"
#include "gui/panels/gui_bot_panel.hpp"
#include "gui/panels/gui_errors_panel.hpp"
#include "gui/panels/gui_feedback_panel.hpp"
#include "gui/panels/gui_info_panel.hpp"
#include "gui/panels/gui_inst_browser.hpp"
#include "gui/panels/gui_ir_browser.hpp"
#include "gui/panels/gui_legacy_params_panel.hpp"
#include "gui/panels/gui_mid_panel.hpp"
#include "gui/panels/gui_package_install.hpp"
#include "gui/panels/gui_prefs_panel.hpp"
#include "gui/panels/gui_top_panel.hpp"
#include "servers/sample_library_server.hpp"

static void SampleLibraryChanged(GuiState& g, sample_lib::LibraryId library_id) {
    InvalidateLibraryImages(g.library_images, library_id, *GuiIo().in.renderer);
}

// Keep in sync with the icons used across the GUI. Any icon not listed here will render as a missing glyph.
static constexpr auto k_used_icons = Array {
    String {ICON_FA_ARROWS_UP_DOWN},
    String {ICON_FA_ARROW_LEFT},
    String {ICON_FA_ARROW_RIGHT},
    String {ICON_FA_ARROW_ROTATE_LEFT},
    String {ICON_FA_ARROW_ROTATE_RIGHT},
    String {ICON_FA_BOOK_OPEN},
    String {ICON_FA_BOX_OPEN},
    String {ICON_FA_BULLSEYE},
    String {ICON_FA_CARET_DOWN},
    String {ICON_FA_CARET_LEFT},
    String {ICON_FA_CARET_RIGHT},
    String {ICON_FA_CARET_UP},
    String {ICON_FA_CHECK},
    String {ICON_FA_CHEVRON_DOWN},
    String {ICON_FA_CHEVRON_UP},
    String {ICON_FA_CIRCLE},
    String {ICON_FA_CIRCLE_INFO},
    String {ICON_FA_CIRCLE_MINUS},
    String {ICON_FA_CIRCLE_NODES},
    String {ICON_FA_CIRCLE_PLUS},
    String {ICON_FA_CIRCLE_QUESTION},
    String {ICON_FA_DRUM_STEELPAN},
    String {ICON_FA_ELLIPSIS},
    String {ICON_FA_ELLIPSIS_VERTICAL},
    String {ICON_FA_EYE},
    String {ICON_FA_FACE_FROWN},
    String {ICON_FA_FACE_MEH},
    String {ICON_FA_FACE_SMILE},
    String {ICON_FA_FILE_IMPORT},
    String {ICON_FA_FILE_SIGNATURE},
    String {ICON_FA_FILTER},
    String {ICON_FA_FIRE},
    String {ICON_FA_FLASK},
    String {ICON_FA_FLOPPY_DISK},
    String {ICON_FA_FOLDER_OPEN},
    String {ICON_FA_GAUGE},
    String {ICON_FA_GAVEL},
    String {ICON_FA_GEAR},
    String {ICON_FA_GEM},
    String {ICON_FA_GUITAR},
    String {ICON_FA_HAND},
    String {ICON_FA_HEADPHONES},
    String {ICON_FA_HOUSE},
    String {ICON_FA_INDUSTRY},
    String {ICON_FA_INFO},
    String {ICON_FA_LANDMARK},
    String {ICON_FA_LAYER_GROUP},
    String {ICON_FA_LINK},
    String {ICON_FA_LIST},
    String {ICON_FA_LOCATION_ARROW},
    String {ICON_FA_LOCK},
    String {ICON_FA_M},
    String {ICON_FA_MAGNIFYING_GLASS},
    String {ICON_FA_MASKS_THEATER},
    String {ICON_FA_MICROCHIP},
    String {ICON_FA_MUSIC},
    String {ICON_FA_PEN},
    String {ICON_FA_PLAY},
    String {ICON_FA_PLUS},
    String {ICON_FA_POWER_OFF},
    String {ICON_FA_REPEAT},
    String {ICON_FA_RIGHT_LONG},
    String {ICON_FA_ROTATE_LEFT},
    String {ICON_FA_ROTATE_RIGHT},
    String {ICON_FA_S},
    String {ICON_FA_SEEDLING},
    String {ICON_FA_SHUFFLE},
    String {ICON_FA_SLIDERS},
    String {ICON_FA_STAR},
    String {ICON_FA_STOP},
    String {ICON_FA_TAG},
    String {ICON_FA_TOGGLE_OFF},
    String {ICON_FA_TOGGLE_ON},
    String {ICON_FA_TOOLBOX},
    String {ICON_FA_TRASH},
    String {ICON_FA_TREE},
    String {ICON_FA_TRIANGLE_EXCLAMATION},
    String {ICON_FA_UNLOCK},
    String {ICON_FA_UP_DOWN},
    String {ICON_FA_UP_RIGHT_FROM_SQUARE},
    String {ICON_FA_USER},
    String {ICON_FA_USERS},
    String {ICON_FA_VOLUME_HIGH},
    String {ICON_FA_WAND_MAGIC_SPARKLES},
    String {ICON_FA_WAVE_SQUARE},
    String {ICON_FA_XMARK},
};

static constexpr auto k_icon_glyph_ranges = []() {
    Array<GlyphRange, k_used_icons.size> ranges {};
    for (auto const index : Range(k_used_icons.size)) {
        auto const codepoint = (Char16)Utf8CharacterToUtf32(k_used_icons[index]);
        ranges[index] = {codepoint, codepoint};
    }
    return ranges;
}();

static constexpr auto k_custom_icon_glyph_ranges = Array {
    GlyphRange {ICON_CUSTOM_MIN, ICON_CUSTOM_MAX},
};

static void AddFonts(FontAtlas& fonts, f32 pixels_per_ww) {
    auto const load_font =
        [&](BinaryData ttf, f32 font_size, Span<GlyphRange const> ranges, bool merge_into_previous) {
            font_size *= pixels_per_ww;
            FontConfig config {};
            config.font_data_reference_only = true;
            config.merge_mode = merge_into_previous;
            fonts.AddFontFromMemoryTTF((void*)ttf.data, ttf.size, font_size, config, ranges);
        };

    auto const def_ranges = fonts.GetGlyphRangesDefaultAudioPlugin();
    auto const roboto_ttf = EmbeddedRoboto();
    auto const roboto_italic_ttf = EmbeddedRobotoItalic();

    for (auto const font_type : EnumIterator<FontType>()) {
        switch (font_type) {
            case FontType::Body: load_font(roboto_ttf, k_font_body_size, def_ranges, false); break;
            case FontType::BodyItalic:
                load_font(roboto_italic_ttf, k_font_body_italic_size, def_ranges, false);
                break;
            case FontType::Heading1: load_font(roboto_ttf, k_font_heading1_size, def_ranges, false); break;
            case FontType::Heading2: load_font(roboto_ttf, k_font_heading2_size, def_ranges, false); break;
            case FontType::Heading3: load_font(roboto_ttf, k_font_heading3_size, def_ranges, false); break;
            case FontType::LargeTitle:
                load_font(EmbeddedOutfitSemiBold(), k_font_large_title_size, def_ranges, false);
                break;
            case FontType::Icons:
                load_font(EmbeddedFontAwesome(), k_font_icons_size, k_icon_glyph_ranges, false);
                load_font(EmbeddedCustomIcons(), k_font_icons_size, k_custom_icon_glyph_ranges, true);
                break;
            case FontType::Count: PanicIfReached();
        }
    }
}

static void CreateFontsIfNeeded(FontAtlas& fonts, ThreadPool& thread_pool) {
    auto& renderer = *GuiIo().in.renderer;

    if (renderer.font_texture == renderer.invalid_texture) {
        fonts.Clear();
        AddFonts(fonts, GuiIo().in.pixels_per_ww);
        auto const built = fonts.Build(&thread_pool);
        ASSERT(built);

        auto const outcome = renderer.CreateFontTexture(fonts);
        if (outcome.HasError())
            LogError(ModuleName::Gui, "Failed to create font texture: {}", outcome.Error());
    }
}

GuiState::GuiState(Engine& engine)
    : engine(engine)
    , shared_engine_systems(engine.shared_engine_systems)
    , prefs(engine.shared_engine_systems.prefs)
    , waveform_images {
          .thread_pool = engine.shared_engine_systems.thread_pool,
          .renders {
              .policy = AsyncOperationPolicy::Concurrent,
              .work = RenderWaveformImage,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
              .priority = JobPriority::High,
              .release = ReleaseWaveformImageRender,
          },
      }
    , item_previews {
          .thread_pool = engine.shared_engine_systems.thread_pool,
          .server = engine.shared_engine_systems.sample_library_server,
          .analyses {
              .policy = AsyncOperationPolicy::Concurrent,
              .work = RunItemPreviewAnalysis,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
          },
          .processor = &engine.processor,
          .decodes {
              .policy = AsyncOperationPolicy::NewestWins,
              .work = DecodeItemForAudition,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
              .priority = JobPriority::High,
              .release = ReleaseItemAuditionDecode,
          },
      }
    , floe_logo_decode {
          .policy = AsyncOperationPolicy::NewestWins,
          .work = DecodeLogoImage,
          .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
          .priority = JobPriority::High,
      }
    , library_images {
          .thread_pool = engine.shared_engine_systems.thread_pool,
          .icon_loads {
              .policy = AsyncOperationPolicy::Concurrent,
              .work = LoadLibraryIcon,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
          },
          .backgrounds_loads {
              .policy = AsyncOperationPolicy::Concurrent,
              .work = LoadLibraryBackgrounds,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
              .priority = JobPriority::High,
          },
      }
    , sample_lib_server_async_channel(sample_lib_server::OpenAsyncCommsChannel(
          engine.shared_engine_systems.sample_library_server,
          {
              .error_notifications = engine.error_notifications,
              .result_added_callback = []() {},
              .library_changed_callback =
                  [&gui = *this](sample_lib::LibraryId lib_id) {
                      gui.main_thread_callbacks.Push([&gui, lib_id]() { SampleLibraryChanged(gui, lib_id); });
                      RequestGuiUpdate(gui.engine.instance_index);
                  },
          }))
    , file_trasher {
          .operation {
              .policy = AsyncOperationPolicy::InOrder,
              .work = TrashFile,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
          },
          .thread_pool = engine.shared_engine_systems.thread_pool,
      }
    , license_file_read {
          .policy = AsyncOperationPolicy::NewestWins,
          .work = ReadLicenseFile,
          .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
      }
    , section_menu_state {
          .jobs {
              .policy = AsyncOperationPolicy::InOrder,
              .work = DoSectionPresetJob,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
          },
      }
    , rename_preset_dialog_state {
          .renames {
              .policy = AsyncOperationPolicy::InOrder,
              .work = RenamePresetFile,
              .wake = [instance_index = engine.instance_index]() { RequestGuiUpdate(instance_index); },
          },
      } {
    Trace(ModuleName::Gui);

    ASSERT(!engine.listener);
    engine.listener = this;

    // The GUI has opened, we can check for updates if needed. We don't want to do this before because it has
    // no use until the GUI is open.
    check_for_update::FetchLatestIfNeeded(shared_engine_systems.check_for_update_state);
    shared_engine_systems.StartPollingThreadIfNeeded();

    LoadDefaultPresetIfNeeded(engine);
}

GuiState::~GuiState() {
    CancelConfirmationDialog(confirmation_dialog_state);
    ShutdownFileTrasher(file_trasher);
    Shutdown(license_file_read, shared_engine_systems.thread_pool);
    Shutdown(section_menu_state.jobs, shared_engine_systems.thread_pool);
    Shutdown(rename_preset_dialog_state.renames, shared_engine_systems.thread_pool);
    WriteFilesInBackgroundIfNeeded(shared_engine_systems);
    Shutdown(floe_logo_decode, shared_engine_systems.thread_pool);
    Shutdown(library_images);
    Shutdown(waveform_images);
    Shutdown(item_previews);

    engine.listener = nullptr;

    sample_lib_server::CloseAsyncCommsChannel(engine.shared_engine_systems.sample_library_server,
                                              sample_lib_server_async_channel);
    Trace(ModuleName::Gui);
    if (engine.processor.gui_note_click_state.Load(LoadMemoryOrder::Relaxed).is_held) {
        engine.processor.gui_note_click_state.Store({.is_held = false}, StoreMemoryOrder::Release);
        engine.host.request_process(&engine.host);
    }
    SetMacroAudition(engine.processor, k_nullopt);
}

void GuiState::OnEngineChange() {
    RequestGuiUpdate(engine.instance_index);
    OnEngineStateChange(save_preset_panel_state, engine);
}

static void DoResizeCorner(GuiState& g) {
    auto& imgui = g.imgui;
    auto const& frame_input = GuiIo().in;
    auto& frame_output = GuiIo().out;

    auto const corner_size = WwToPixels(14.37f);
    imgui.BeginViewport(
        {
            .scrollbar_visibility = imgui::ViewportScrollbarVisibility::Never,
        },
        Rect {
            .pos = imgui.CurrentVpSize() - corner_size,
            .size = corner_size,
        },
        "resize-corner");
    DEFER { imgui.EndViewport(); };

    auto const r = imgui.RegisterAndConvertRect({.pos = 0, .size = imgui.CurrentVpSize()});

    auto const id = imgui.MakeId("resize_corner");

    static f32x2 size_at_start {};
    if (g.imgui.ButtonBehaviour(r, id, imgui::SliderConfig::k_activation_cfg))
        size_at_start = frame_input.window_size.ToFloat2();

    if (g.imgui.IsHotOrActive(id, MouseButton::Left))
        frame_output.wants.cursor_type = CursorType::UpLeftDownRight;

    if (g.imgui.IsActive(id, MouseButton::Left)) {
        frame_output.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);

        auto const cursor = frame_input.cursor_pos;
        auto const delta = cursor - frame_input.Mouse(MouseButton::Left).last_press.point;
        auto const desired_new_size = Max(size_at_start + delta, f32x2(0.0f));

        UiSize32 const ui_size {
            (u32)desired_new_size.x,
            (u32)desired_new_size.y,
        };

        if (auto const new_size = NearestAspectRatioSizeInsideSize32(ui_size, k_gui_aspect_ratio))
            // The mouse works in physical pixels; the remembered width is in logical pixels.
            SetWindowWidth(g.shared_engine_systems,
                           LogicalWidthFromClapWidth(
                               ClapSizeFromPhysicalSize({(u16)Min<u32>(new_size->width, k_max_gui_width), 0},
                                                        frame_input.window_scale)
                                   .width,
                               frame_input.window_scale),
                           NotifyInstances::Yes);
    }

    DrawResizeCornerGrip(imgui,
                         r,
                         ToU32(Col {
                             .c = imgui.IsHotOrActive(id, MouseButton::Left) ? Col::Text : Col::Subtext0,
                             .dark_mode = true,
                         }));

    Tooltip(g.builder,
            id,
            r,
            {
                .tooltip = "Resize Floe's window. Floe has a fixed aspect ratio, so the whole interface "
                           "scales up and down together. You can also change the size in the Preferences."_s,
                .tooltip_footer = "Drag to resize."_s,
                .placement = TooltipPlacement::AboveThenBelow,
            });
}

void GuiUpdate(GuiState& g) {
    ZoneScoped;
    ASSERT(g_is_logical_main_thread);

    auto const& frame_input = GuiIo().in;

    BeginFrame(g.library_images);
    BeginFrame(g.builder,
               {
                   .show_tooltips = prefs::GetBool(g.prefs, PreferenceDescriptor(Preference::ShowTooltips)),
                   .instant_value_popups =
                       prefs::GetBool(g.prefs, PreferenceDescriptor(Preference::InstantValueReadouts)),
                   .draw_tooltip = DrawOverlayTooltipForRect,
                   .draw_drop_shadow = DrawDropShadow,
                   .draw_control_surface = DrawControlSurface,
               });

    g.show_new_version_indicator =
        check_for_update::ShowNewVersionIndicator(g.shared_engine_systems.check_for_update_state,
                                                  g.prefs,
                                                  g.shared_engine_systems.persistent_store);

    g.voice_blip_markers = g.engine.processor.voice_pool.voice_blip_markers_for_gui.Consume().data;
    g.state_modified_from_pinned_this_frame = k_nullopt;

    g.scratch_arena.Reset();

    layout::ReserveItemsCapacity(g.layout, g.scratch_arena, 2048);
    DEFER {
        // We use the scratch arena for the layout, so we can just reset it to zero rather than having to do
        // the deallocations.
        g.layout = {};
    };

    while (auto function = g.main_thread_callbacks.TryPop(g.scratch_arena))
        (*function)();

    CollectTrashOutcomes(g.file_trasher,
                         {
                             .notifications = g.notifications,
                             .error_notifications = g.engine.error_notifications,
                             .preset_server = g.shared_engine_systems.preset_server,
                         });
    CollectSectionPresetJobs(g);
    CollectPresetRenames(g.rename_preset_dialog_state,
                         {
                             .engine = g.engine,
                             .prefs = g.prefs,
                             .thread_pool = g.shared_engine_systems.thread_pool,
                         });
    ApplyLicenseFileOnceRead(g.license_file_read,
                             g.engine.package_install_jobs,
                             g.shared_engine_systems.thread_pool);

    GuiFrameContext frame_context;
    DEFER { sample_lib_server::ReleaseAll(frame_context.libraries); };
    {
        auto const libraries_scanning =
            sample_lib_server::AreLibrariesScanning(g.shared_engine_systems.sample_library_server);
        auto libs = sample_lib_server::AllLibrariesRetained(g.shared_engine_systems.sample_library_server,
                                                            g.scratch_arena);
        Sort(libs, [](auto const& a, auto const& b) { return a->name < b->name; });
        auto libs_table = sample_lib_server::MakeTable(libs, g.scratch_arena);
        frame_context = {
            .libraries = libs,
            .lib_table = libs_table,
            .libraries_scanning = libraries_scanning,
        };
    }

    CheckForFilePickerResults(frame_input,
                              g.file_picker_state,
                              {
                                  .prefs = g.prefs,
                                  .paths = g.shared_engine_systems.paths,
                                  .license_file_read = g.license_file_read,
                                  .thread_pool = g.shared_engine_systems.thread_pool,
                                  .engine = g.engine,
                                  .notifications = g.notifications,
                                  .save_preset_panel_state = g.save_preset_panel_state,
                              });

    HandleDroppedFiles(frame_input.dropped_files,
                       {
                           .engine = g.engine,
                           .prefs = g.prefs,
                           .license_file_read = g.license_file_read,
                           .notifications = g.notifications,
                           .layer_rects = g.layer_drop_rects,
                           .drop_pos = frame_input.dropped_files_pos,
                       });
    g.layer_drop_rects = {};
    DoDropHandlerNotifications(g.engine, g.notifications);

    CreateFontsIfNeeded(g.fonts.atlas, g.shared_engine_systems.thread_pool);

    auto& imgui = g.imgui;

    BoundedArray<Instrument const*, k_num_layers> available_instruments;
    for (auto const layer_index : Range<u32>(k_num_layers)) {
        auto& l = g.engine.Layer(layer_index);
        Append(available_instruments, &l.instrument);
    }

    StartFrame(g.waveform_images, *frame_input.renderer);
    StartFrame(g.item_previews);
    DEFER { EndFrame(g.waveform_images, *frame_input.renderer, available_instruments); };

    imgui.record_interactive_elements = frame_input.ui_dump_output_path.size != 0;
    imgui.BeginFrame(
        {
            .draw_background =
                [](imgui::Context const& imgui) {
                    auto r = imgui.curr_viewport->unpadded_bounds;
                    imgui.draw_list->AddRectFilled(r, 0xff151515);
                },
            .scrollbar_visibility = imgui::ViewportScrollbarVisibility::Never,
        },
        g.fonts);
    DEFER { imgui.EndFrame(); };

    g.fonts.Push(ToInt(FontType::Body));
    DEFER { g.fonts.Pop(); };

    MacroGuiBeginFrame(g);
    DEFER { MacroGuiEndFrame(g); };

    {
        Rect remaining {.pos = 0, .size = frame_input.window_size.ToFloat2()};
        auto const top = rect_cut::CutTop(remaining, Round(WwToPixels(52.61f)));
        auto const bot = rect_cut::CutBottom(remaining, Round(WwToPixels(72.82f)));
        TopPanel(g, top, frame_context);
        MidPanel(g, remaining, frame_context);
        BotPanel(g, bot);
    }

    DoResizeCorner(g);

    DoLegacyParamsPanel(g.builder, g);

    {
        LibraryDevPanelContext context {
            .engine = g.engine,
            .notifications = g.notifications,
        };
        DoLibraryDevPanel(g.builder, context, g.library_dev_panel_state);
    }

    {
        PerformanceControlsPanelContext context {
            .engine = g.engine,
            .prefs = g.prefs,
            .confirmation_dialog_state = g.confirmation_dialog_state,
        };
        DoPerformanceControlsPanel(g.builder, context, g.performance_controls_panel_state);
    }

    {
        auto const& host = g.engine.host;
        PreferencesPanelContext context {
            .shared_engine_systems = g.shared_engine_systems,
            .prefs = g.prefs,
            .paths = g.shared_engine_systems.paths,
            .sample_lib_server = g.shared_engine_systems.sample_library_server,
            .package_install_jobs = g.engine.package_install_jobs,
            .thread_pool = g.shared_engine_systems.thread_pool,
            .file_picker_state = g.file_picker_state,
            .persistent_store = g.shared_engine_systems.persistent_store,
            .presets_server = g.shared_engine_systems.preset_server,
            .current_preset_path = g.engine.pinned_snapshot.preset_path,
            .standalone_host =
                (FloeClapExtensionHost const*)host.get_extension(&host, k_floe_clap_extension_id),
        };

        DoPreferencesPanel(g.builder, context, g.preferences_panel_state);
    }

    {
        FeedbackPanelContext context {
            .notifications = g.notifications,
        };
        DoFeedbackPanel(g.builder, context, g.feedback_panel_state);
    }

    DoConfirmationDialog(g.builder, g.confirmation_dialog_state);
    DoRenamePresetDialog(g.builder,
                         g.rename_preset_dialog_state,
                         {
                             .engine = g.engine,
                             .prefs = g.prefs,
                             .thread_pool = g.shared_engine_systems.thread_pool,
                         });

    {
        SavePresetPanelContext context {
            .engine = g.engine,
            .file_picker_state = g.file_picker_state,
            .paths = g.shared_engine_systems.paths,
            .prefs = g.prefs,
            .confirmation_dialog_state = g.confirmation_dialog_state,
            .top_panel_description_width = g.top_panel_description_width,
        };
        DoSavePresetPanel(g.builder, context, g.save_preset_panel_state);
    }

    {
        InfoPanelContext context {
            .server = g.shared_engine_systems.sample_library_server,
            .voice_pool = g.engine.processor.voice_pool,
            .scratch_arena = g.scratch_arena,
            .check_for_update_state = g.shared_engine_systems.check_for_update_state,
            .prefs = g.prefs,
            .persistent_store = g.shared_engine_systems.persistent_store,
            .libraries =
                sample_lib_server::AllLibrariesRetained(g.shared_engine_systems.sample_library_server,
                                                        g.scratch_arena),
            .file_trasher = g.file_trasher,
            .confirmation_dialog_state = g.confirmation_dialog_state,
        };
        DEFER { sample_lib_server::ReleaseAll(context.libraries); };

        DoInfoPanel(g.builder, context, g.info_panel_state);
    }

    {
        AttributionPanelContext context {
            .attribution_text = g.engine.attribution_requirements.formatted_text,
        };

        DoAttributionPanel(g.builder, context);
    }

    {
        for (auto& layer_obj : g.engine.processor.layer_processors) {
            imgui.PushId(layer_obj.index);
            DEFER { imgui.PopId(); };
            InstBrowserContext context {
                .layer = layer_obj,
                .sample_library_server = g.shared_engine_systems.sample_library_server,
                .library_images = g.library_images,
                .item_previews = g.item_previews,
                .engine = g.engine,
                .prefs = g.prefs,
                .notifications = g.notifications,
                .persistent_store = g.shared_engine_systems.persistent_store,
                .file_trasher = g.file_trasher,
                .confirmation_dialog_state = g.confirmation_dialog_state,
                .frame_context = frame_context,
            };

            auto& state = g.inst_browser_state[layer_obj.index];
            DoInstBrowserPopup(g.builder, context, state);
        }
    }

    {
        PresetBrowserContext context {
            .sample_library_server = g.shared_engine_systems.sample_library_server,
            .preset_server = g.shared_engine_systems.preset_server,
            .library_images = g.library_images,
            .item_previews = g.item_previews,
            .prefs = g.prefs,
            .engine = g.engine,
            .notifications = g.notifications,
            .persistent_store = g.shared_engine_systems.persistent_store,
            .file_trasher = g.file_trasher,
            .confirmation_dialog_state = g.confirmation_dialog_state,
            .rename_preset_dialog_state = g.rename_preset_dialog_state,
            .frame_context = frame_context,
        };
        DoPresetBrowser(g.builder, context, g.preset_browser_state);
    }

    {
        IrBrowserContext context {
            .sample_library_server = g.shared_engine_systems.sample_library_server,
            .library_images = g.library_images,
            .item_previews = g.item_previews,
            .engine = g.engine,
            .prefs = g.prefs,
            .notifications = g.notifications,
            .persistent_store = g.shared_engine_systems.persistent_store,
            .file_trasher = g.file_trasher,
            .confirmation_dialog_state = g.confirmation_dialog_state,
            .frame_context = frame_context,
        };

        DoIrBrowserPopup(g.builder, context, g.ir_browser_state);
    }

    auto const browser_step_waiting_for_scan = ({
        bool waiting = g.preset_browser_state.common_state.step_waiting_for_scan.HasValue() ||
                       g.ir_browser_state.common_state.step_waiting_for_scan.HasValue();
        for (auto const& state : g.inst_browser_state)
            if (state.common_state.step_waiting_for_scan) waiting = true;
        waiting;
    });
    // Keep polling so the step happens as soon as the scan finishes, not on the next input.
    if (browser_step_waiting_for_scan)
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);

    DoLoadingOverlay(g.builder,
                     g.engine.pending_state_change.HasValue() || g.engine.loading_default_preset ||
                         browser_step_waiting_for_scan,
                     g.engine.loading_default_preset ? "Loading Default Preset"_s : "Loading…"_s);

    {
        auto const& host = g.engine.host;
        auto const floe_ext =
            (FloeClapExtensionHost const*)host.get_extension(&host, k_floe_clap_extension_id);
        BoundedArray<ThreadsafeErrorNotifications*, 3> notifs {};
        Append(notifs, &g.engine.error_notifications);
        Append(notifs, &g.shared_engine_systems.error_notifications);
        if (floe_ext && floe_ext->error_notifications) Append(notifs, floe_ext->error_notifications);
        DoErrorsPanel(g.builder, notifs);
    }

    DoNotifications(g.builder, g.notifications);

    DoPackageInstallNotifications(g.builder,
                                  g.engine,
                                  g.notifications,
                                  g.package_install_panel_state,
                                  g.file_picker_state,
                                  g.shared_engine_systems.persistent_store,
                                  g.prefs,
                                  g.file_trasher);

    if (frame_input.file_drag)
        DoFileDragOverlay(g.builder, g.engine, *frame_input.file_drag, g.layer_drop_rects);

    DoDeveloperPanel(g.dev_gui);

    MaybeFireScreenshot(g);
    MaybeWriteUiDump(g);

    WriteFilesInBackgroundIfNeeded(g.shared_engine_systems);
}

ErrorCodeOr<void> EncodeGuiState(GuiState& g, Writer& writer) {
    Arena arena {PageAllocator::Instance()};
    persistent_store::StoreTable store;

    g_mid_panel_subsystem.encode(g.mid_panel_state, g.imgui, store, arena);
    g_bot_panel_subsystem.encode(g.bottom_panel_state, g.imgui, store, arena);
    g_prefs_panel_subsystem.encode(g.preferences_panel_state, g.imgui, store, arena);
    g_info_panel_subsystem.encode(g.info_panel_state, g.imgui, store, arena);
    for (auto const& layer : g.layer_panel_states)
        g_layer_panel_subsystem.encode(layer, g.imgui, store, arena);

    return persistent_store::Write(store, writer);
}

void DecodeGuiState(GuiState& g, String bytes) {
    if (!bytes.size) return;
    Arena arena {PageAllocator::Instance()};
    auto const store = persistent_store::Read(arena, bytes);

    g_mid_panel_subsystem.decode(g.mid_panel_state, g.imgui, store);
    g_bot_panel_subsystem.decode(g.bottom_panel_state, g.imgui, store);
    g_prefs_panel_subsystem.decode(g.preferences_panel_state, g.imgui, store);
    g_info_panel_subsystem.decode(g.info_panel_state, g.imgui, store);
    for (auto& layer : g.layer_panel_states)
        g_layer_panel_subsystem.decode(layer, g.imgui, store);
}

// Benchmarks
// ============================================================

#include "base/testing/benchmark_framework.hpp"

BENCHMARK_FN void BenchmarkFontAtlasBuild(ThreadPool* thread_pool) {
    FontAtlas atlas;
    for (auto const _ : Range(100)) {
        atlas.Clear();
        AddFonts(atlas, 1.0f);
        auto const built = atlas.Build(thread_pool);
        ASSERT(built);
        benchmarks::DoNotOptimise(*atlas.tex_pixels_alpha8);
    }
}

BENCHMARK_REGISTRATION(RegisterGuiStateBenchmarks) {
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkFontAtlasBuild(nullptr); }, "FontAtlasBuild/Serial");
    REGISTER_BENCHMARK_NAMED(
        []() {
            ThreadPool thread_pool;
            thread_pool.Init("bench", {});
            BenchmarkFontAtlasBuild(&thread_pool);
        },
        "FontAtlasBuild/Threaded");
}
