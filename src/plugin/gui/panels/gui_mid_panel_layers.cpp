// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shared/descriptors/preference_descriptors.hpp"

#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/panels/gui_inst_browser.hpp"
#include "gui/panels/gui_layer_subtabbed.hpp"
#include "gui/panels/gui_section_menu.hpp"
#include "gui_mid_panel.hpp"

static void
DoLayersContainer(GuiBuilder& builder, GuiState& g, GuiFrameContext const& frame_context, Box parent) {
    auto const overall_lib = LibraryForOverallBackground(g.engine);
    auto const all_layers_use_overall_lib =
        prefs::GetBool(g.prefs, PreferenceDescriptor(Preference::DefaultBackgroundForMixedLibraries));

    auto const layers_row = DoBox(builder,
                                  parent,
                                  {
                                      .size = {k_fill, k_fill},
                                      .gap = 8,
                                      .direction = Direction::Row,
                                      .align = Align::Middle,
                                      .name = "layers-row"_s,
                                  });

    if (IsScreenshotRequest("layers"_s)) {
        g.layer_panel_states[0].selected_page = LayerPageType::Playback;
        g.layer_panel_states[1].selected_page = LayerPageType::Lfo;
        g.layer_panel_states[2].selected_page = LayerPageType::Config;
    }

    for (auto const layer_index : Range<u8>(k_num_layers)) {
        auto const layer_box = DoBox(builder,
                                     layers_row,
                                     {
                                         .id_extra = layer_index,
                                         .size = {k_fill, k_fill},
                                         .align = Align::Middle,
                                     });

        if (auto const r = BoxRect(builder, layer_box)) {
            auto const window_r = builder.imgui.ViewportRectToWindowRect(*r);
            g.layer_drop_rects[layer_index] = window_r;
            auto const layer_lib = g.engine.Layer(layer_index).LibId();
            DrawMidBlurredPanelSurface(g,
                                       frame_context,
                                       window_r,
                                       (layer_lib && !all_layers_use_overall_lib) ? *layer_lib : overall_lib);
        }

        DoLayerPanel(g, frame_context, layer_index, layer_box);
    }
}

void MidPanelLayersContent(GuiBuilder& builder,
                           GuiState& g,
                           GuiFrameContext const& frame_context,
                           Box parent,
                           Box tab_extra_buttons_box) {
    constexpr f32 k_subpanel_gap_x = 8.08f;

    {
        auto const rand_btn = DoMidPanelIconButton(
            builder,
            tab_extra_buttons_box,
            {.icon = MidPanelIcon::Shuffle,
             .tooltip =
                 "Jump to a random Instrument on every layer at once, as if you'd clicked each layer's random button in turn.\n\nEach layer picks from whatever its Instrument Browser filters currently allow, so you can put bounds on the randomness: filter one layer to bass sounds, say, and another to textures, then click this to roll through combinations that stay within those bounds."_s});
        if (auto const r = BoxRect(builder, rand_btn))
            builder.imgui.RegisterNamedRect("layers.random-all-button"_s,
                                            builder.imgui.ViewportRectToWindowRect(*r));

        if (rand_btn.button_fired) {
            Array<Optional<sample_lib::InstrumentId>, k_num_layers> new_ids {};
            for (auto& layer : g.engine.processor.layer_processors) {
                InstBrowserContext context {
                    .layer = layer,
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
                new_ids[layer.index] = RandomInstrumentId(context, g.inst_browser_state[layer.index]);
            }
            LoadInstruments(g.engine, new_ids, "Random instruments"_s);
        }
    }

    {
        bool any_loaded = false;
        for (auto const& layer : g.engine.processor.layer_processors) {
            if (layer.instrument_id.tag != InstrumentType::None) {
                any_loaded = true;
                break;
            }
        }

        auto const unload_btn = DoMidPanelIconButton(
            builder,
            tab_extra_buttons_box,
            {.icon = MidPanelIcon::Unload,
             .tooltip =
                 any_loaded
                     ? "Clear the Instrument from every layer, as if you'd clicked each layer's clear button in turn. All the layers become empty: with no sound sources, Floe won't make any sound."_s
                     : "Clear the Instrument from every layer. There's nothing to clear right now, as all the layers are already empty."_s,
             .greyed_out = !any_loaded});
        if (auto const r = BoxRect(builder, unload_btn))
            builder.imgui.RegisterNamedRect("layers.unload-all-button"_s,
                                            builder.imgui.ViewportRectToWindowRect(*r));

        if (unload_btn.button_fired && any_loaded) {
            BeginUndoableStep(g.engine, "Unload all instruments"_s);
            DEFER { EndUndoableStep(g.engine); };
            for (auto const layer_index : Range<u32>(k_num_layers))
                LoadInstrument(g.engine, layer_index, InstrumentType::None);
        }
    }

    DoSectionMenuButton(g,
                        tab_extra_buttons_box,
                        {
                            .section = AllLayersSection {},
                            .name = "All Layers"_s,
                        });

    auto const root = DoBox(builder,
                            parent,
                            {
                                .size = k_fill,
                                .padding = {.t = 6.08f},
                                .gap = k_subpanel_gap_x,
                                .direction = Direction::Row,
                            });

    DoLayersContainer(builder, g, frame_context, root);
}
