// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_dropped_files.hpp"

#include <IconsFontAwesome6.h>

#include "base/testing/test_framework.hpp"

#include "shared/packages/license.hpp"
#include "shared/packages/package_format.hpp"
#include "shared/state/state_coding.hpp"

#include "engine/engine.hpp"
#include "engine/package_installation.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/overlays/gui_notifications.hpp"
#include "gui/panels/gui_package_install.hpp"

enum class DroppedFileType : u8 { Package, License, Preset, Unsupported, Count };

static DroppedFileType TypeOfDroppedFile(String path) {
    if (package::HasPackageExtension(path)) return DroppedFileType::Package;
    if (path::Equal(path::Extension(path), license::k_license_file_extension))
        return DroppedFileType::License;
    if (PresetFormatFromPath(path)) return DroppedFileType::Preset;
    return DroppedFileType::Unsupported;
}

static bool AnyPackageAwaitingLicense(package::InstallJobs& jobs) {
    for (auto& job : jobs)
        if (job.job->state.Load(LoadMemoryOrder::Acquire) == package::InstallJob::State::AwaitingLicenseKey)
            return true;
    return false;
}

struct FileDropConditions {
    bool package_awaiting_license;
    usize num_free_install_jobs;
};

static FileDropConditions CurrentFileDropConditions(Engine& engine) {
    usize num_jobs = 0;
    for (auto const& _ : engine.package_install_jobs)
        ++num_jobs;
    return {
        .package_awaiting_license = AnyPackageAwaitingLicense(engine.package_install_jobs),
        .num_free_install_jobs = package::k_max_install_jobs - num_jobs,
    };
}

// Why we won't use some of the files.
enum class FileDropProblem : u8 {
    None,
    TooManyPackages,
    LicenseNotNeeded,
    SeveralPresets,
    UnsupportedType,
};

struct FileDropText {
    String title;
    String message;
};

static FileDropText TextForProblem(FileDropProblem problem) {
    switch (problem) {
        case FileDropProblem::None: break;
        case FileDropProblem::TooManyPackages:
            return {"Too many packages at once"_s, "Try again once the others have finished."_s};
        case FileDropProblem::LicenseNotNeeded:
            return {"Install the package first"_s, "Floe asks for your license file when it's needed."_s};
        case FileDropProblem::SeveralPresets:
            return {"Drop one preset at a time"_s, "To add several, put them in your presets folder."_s};
        case FileDropProblem::UnsupportedType:
            return {"Floe can't open that"_s,
                    "You can drop Floe packages, license files and presets here."_s};
    }
    return {};
}

struct FileDropPlan {
    bool DoesAnything() const { return packages.size || license || preset; }

    Span<String const> packages;
    Optional<String> license;
    Optional<String> preset;
    usize num_ignored;
    FileDropProblem problem; // Can be None even if some are ignored.
};

// The rules for both what we say during a drag, and what we do after the drop.
static FileDropPlan
PlanFileDrop(Span<String const> paths, FileDropConditions const& conditions, Arena& arena) {
    Array<u32, ToInt(DroppedFileType::Count)> num_of_type {};
    Array<String, ToInt(DroppedFileType::Count)> first_of_type {};
    ArenaAppendList<String> packages {};
    for (auto const path : paths) {
        auto const type = TypeOfDroppedFile(path);
        if (!num_of_type[ToInt(type)]++) first_of_type[ToInt(type)] = path;
        if (type == DroppedFileType::Package && packages.size < conditions.num_free_install_jobs)
            packages.Append(arena, path);
    }
    auto const num_packages = num_of_type[ToInt(DroppedFileType::Package)];
    auto const num_licenses = num_of_type[ToInt(DroppedFileType::License)];
    auto const num_presets = num_of_type[ToInt(DroppedFileType::Preset)];

    FileDropPlan plan {};

    auto const packages_to_install = arena.Alloc<String>(packages.size);
    usize package_index = 0;
    for (auto const path : packages)
        packages_to_install[package_index++] = path;
    plan.packages = packages_to_install;

    if (num_licenses && conditions.package_awaiting_license)
        plan.license = first_of_type[ToInt(DroppedFileType::License)];
    if (num_presets == 1) plan.preset = first_of_type[ToInt(DroppedFileType::Preset)];

    plan.num_ignored = paths.size - plan.packages.size - (plan.license ? 1 : 0) - (plan.preset ? 1 : 0);

    plan.problem = ({
        auto problem = FileDropProblem::None;
        if (num_packages > plan.packages.size) problem = FileDropProblem::TooManyPackages;
        // With a package, it'll be asked for if it's needed.
        else if (num_licenses && !plan.license && !num_packages)
            problem = FileDropProblem::LicenseNotNeeded;
        else if (num_presets > 1)
            problem = FileDropProblem::SeveralPresets;
        else if (num_of_type[ToInt(DroppedFileType::Unsupported)] || !paths.size)
            problem = FileDropProblem::UnsupportedType;
        problem;
    });

    ASSERT(plan.DoesAnything() || plan.problem != FileDropProblem::None);
    return plan;
}

// Linux filenames can be any bytes, and they can be very long.
static String DisplayName(String path, Arena& arena) {
    constexpr usize k_max_size = 60;
    auto const name = path::FilenameWithoutExtension(path);
    if (!name.size || !IsValidUtf8(name)) return {};
    if (name.size <= k_max_size) return Format(arena, " \"{}\"", name);
    return Format(arena, " \"{}…\"", name.SubSpan(0, FindUtf8TruncationPoint(name, k_max_size)));
}

static FileDropText DescribeFileDrop(FileDropPlan const& plan, Arena& arena) {
    if (!plan.DoesAnything()) return TextForProblem(plan.problem);

    FileDropText result {.message = "Drop to open these files."_s};

    BoundedArray<String, 3> actions {};
    if (plan.packages.size == 1) {
        auto const name = DisplayName(plan.packages[0], arena);
        Append(actions, name.size ? (String)Format(arena, "Install{}", name) : "Install package"_s);
        result.message = "Drop to install this package."_s;
    } else if (plan.packages.size) {
        Append(actions, Format(arena, "Install {} packages", plan.packages.size));
        result.message = "Drop to install these packages."_s;
    }
    if (plan.license) {
        Append(actions, actions.size ? "use this license file"_s : "Use this license file"_s);
        result.message = "Drop to continue installing."_s;
    }
    if (plan.preset) {
        Append(actions,
               Format(arena,
                      "{} preset{}",
                      actions.size ? "load"_s : "Load"_s,
                      DisplayName(*plan.preset, arena)));
        result.message = "Drop to replace the current sound."_s;
    }
    if (actions.size > 1) result.message = "Drop to open these files."_s;

    result.title = FormatJoin(arena, actions, " and "_s);
    if (plan.num_ignored)
        result.message = Format(arena,
                                "{} other {} will be ignored.",
                                plan.num_ignored,
                                plan.num_ignored == 1 ? "file"_s : "files"_s);
    return result;
}

void HandleDroppedFiles(Span<String const> paths, DroppedFilesContext const& context) {
    ASSERT(g_is_logical_main_thread);
    if (!paths.size) return;

    ArenaStartingFixed<1000> scratch_arena {Malloc::Instance()};
    auto const plan = PlanFileDrop(paths, CurrentFileDropConditions(context.engine), scratch_arena);

    for (auto const path : plan.packages)
        if (!TryInstallPackage(context.engine, context.prefs, context.notifications, path)) break;

    if (plan.license)
        RequestLicenseFileRead(context.license_file_read,
                               context.engine.shared_engine_systems.thread_pool,
                               *plan.license);

    if (plan.preset) LoadPresetFromFile(context.engine, *plan.preset);

    if (plan.problem != FileDropProblem::None) {
        auto const text = TextForProblem(plan.problem);
        auto& notification = context.notifications.AddOrUpdate(HashFnv1a("dropped files problem"));
        notification.icon = Notification::IconType::Info;
        AssignTruncating(notification.title, text.title);
        AssignTruncating(notification.message, text.message);
    }
}

bool CanDropFiles(Engine& engine, Optional<Span<String const>> paths) {
    if (!paths) return true;
    ArenaStartingFixed<1000> scratch_arena {Malloc::Instance()};
    return PlanFileDrop(*paths, CurrentFileDropConditions(engine), scratch_arena).DoesAnything();
}

static void FileDragPanel(GuiBuilder& builder, FileDropText const& text, bool can_drop) {
    auto const root = DoBox(builder,
                            {
                                .size = {360, k_hug},
                                .padding = {.lrtb = k_default_spacing},
                                .gap = 8,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });
    auto const title_row = DoBox(builder,
                                 root,
                                 {
                                     .size = {k_fill, k_hug},
                                     .gap = 8,
                                     .direction = Direction::Row,
                                     .cross_align = CrossAlign::Start,
                                 });
    DoBox(builder,
          title_row,
          {
              .text = can_drop ? ICON_FA_CHECK ""_s : ICON_FA_TRIANGLE_EXCLAMATION ""_s,
              .font = FontType::Icons,
              .text_colour = Col {.c = can_drop ? Col::Green : Col::Red},
          });
    DoBox(builder,
          title_row,
          {
              .text = text.title,
              .font = FontType::Heading2,
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });
    DoBox(builder,
          root,
          {
              .text = text.message,
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });
}

static void DrawFileDragBackground(imgui::Context const& imgui) {
    DrawModalViewportBackgroundWithFullscreenDim(imgui);
}

static void DrawFileDragBackgroundWithWindowHighlight(imgui::Context const& imgui) {
    DrawFullscreenDim(imgui);
    auto const thickness = WwToPixels(2.0f);
    Rect const window_rect {.pos = 0, .size = GuiIo().in.window_size.ToFloat2()};
    imgui.draw_list->PushClipRectFullScreen();
    imgui.draw_list->AddRect(window_rect.Reduced(thickness / 2),
                             ToU32(Col {.c = Col::Green}),
                             0,
                             0b1111,
                             thickness);
    imgui.draw_list->PopClipRect();
    DrawOverlayViewportBackground(imgui);
}

void DoFileDragOverlay(GuiBuilder& builder, Engine& engine, GuiFrameInput::FileDrag const& file_drag) {
    bool can_drop = true;
    FileDropText text {.title = "Drop to open in Floe"_s};
    if (file_drag.paths) {
        auto const plan = PlanFileDrop(*file_drag.paths, CurrentFileDropConditions(engine), builder.arena);
        can_drop = plan.DoesAnything();
        text = DescribeFileDrop(plan, builder.arena);
    }

    auto viewport_config = k_default_modal_viewport;
    viewport_config.draw_background =
        can_drop ? DrawFileDragBackgroundWithWindowHighlight : DrawFileDragBackground;
    viewport_config.mode = imgui::ViewportMode::Floating;
    viewport_config.positioning = imgui::ViewportPositioning::WindowCentred;
    viewport_config.close_on_click_outside = false;
    viewport_config.close_on_escape = false;
    viewport_config.exclusive_focus = false;
    viewport_config.auto_size = true;
    viewport_config.scrollbar_visibility = imgui::ViewportScrollbarVisibility::Never;
    viewport_config.z_order = ToInt(ViewportLayer::FileDrag);

    DoBoxViewport(builder,
                  {
                      .run = [text, can_drop](GuiBuilder& b) { FileDragPanel(b, text, can_drop); },
                      .bounds = Rect {},
                      .imgui_id = HashFnv1a("file-drag-overlay"),
                      .viewport_config = viewport_config,
                      .debug_name = "file-drag-overlay",
                  });
}

TEST_CASE(TestTypeOfDroppedFile) {
    CHECK_EQ(TypeOfDroppedFile("/a/Lib.floe-pkg"_s), DroppedFileType::Package);
    CHECK_EQ(TypeOfDroppedFile("/a/Lib.floe-pkg-enc"_s), DroppedFileType::Package);
    CHECK_EQ(TypeOfDroppedFile("/a/Lib.zip"_s), DroppedFileType::Package);
    CHECK_EQ(TypeOfDroppedFile("/a/Me.floe-license"_s), DroppedFileType::License);
    CHECK_EQ(TypeOfDroppedFile("/a/Pad.floe-preset"_s), DroppedFileType::Preset);
    CHECK_EQ(TypeOfDroppedFile("/a/Pad.mirage-wraith"_s), DroppedFileType::Preset);
    CHECK_EQ(TypeOfDroppedFile("/a/Kick.wav"_s), DroppedFileType::Unsupported);
    CHECK_EQ(TypeOfDroppedFile("/a/folder"_s), DroppedFileType::Unsupported);
    return k_success;
}

TEST_CASE(TestPlanFileDrop) {
    auto& arena = tester.scratch_arena;
    constexpr FileDropConditions k_idle {.package_awaiting_license = false, .num_free_install_jobs = 16};
    constexpr FileDropConditions k_awaiting_license {
        .package_awaiting_license = true,
        .num_free_install_jobs = 15,
    };

    struct Expected {
        bool does_anything;
        FileDropProblem problem;
        String title;
        String message;
    };
    auto const check =
        [&](Span<String const> paths, FileDropConditions const& conditions, Expected const& expected) {
            auto const plan = PlanFileDrop(paths, conditions, arena);
            auto const text = DescribeFileDrop(plan, arena);
            CHECK_EQ(plan.DoesAnything(), expected.does_anything);
            CHECK(plan.problem == expected.problem);
            CHECK_EQ(text.title, expected.title);
            CHECK_EQ(text.message, expected.message);
            return plan;
        };

    constexpr auto k_package = "/a/Lib.floe-pkg"_s;
    constexpr auto k_package_2 = "/a/Other.zip"_s;
    constexpr auto k_license = "/a/Me.floe-license"_s;
    constexpr auto k_preset = "/a/Pad.floe-preset"_s;
    constexpr auto k_audio = "/a/Kick.wav"_s;

    SUBCASE("one kind of file") {
        auto const package =
            check(Array {k_package},
                  k_idle,
                  {true, FileDropProblem::None, "Install \"Lib\""_s, "Drop to install this package."_s});
        REQUIRE_EQ(package.packages.size, 1u);
        CHECK_EQ(package.packages[0], k_package);

        check(Array {k_package, k_package_2},
              k_idle,
              {true, FileDropProblem::None, "Install 2 packages"_s, "Drop to install these packages."_s});

        auto const preset = check(
            Array {k_preset},
            k_idle,
            {true, FileDropProblem::None, "Load preset \"Pad\""_s, "Drop to replace the current sound."_s});
        CHECK_EQ(preset.preset.Value(), k_preset);

        auto const license =
            check(Array {k_license},
                  k_awaiting_license,
                  {true, FileDropProblem::None, "Use this license file"_s, "Drop to continue installing."_s});
        CHECK_EQ(license.license.Value(), k_license);
    }

    SUBCASE("refused") {
        check(Array {k_license},
              k_idle,
              {false,
               FileDropProblem::LicenseNotNeeded,
               "Install the package first"_s,
               "Floe asks for your license file when it's needed."_s});
        check(Array {k_preset, k_preset},
              k_idle,
              {false,
               FileDropProblem::SeveralPresets,
               "Drop one preset at a time"_s,
               "To add several, put them in your presets folder."_s});
        Expected const unsupported {
            false,
            FileDropProblem::UnsupportedType,
            "Floe can't open that"_s,
            "You can drop Floe packages, license files and presets here."_s,
        };
        check(Array {k_audio}, k_idle, unsupported);
        check({}, k_idle, unsupported);
        check(Array {k_package},
              {.package_awaiting_license = false, .num_free_install_jobs = 0},
              {false,
               FileDropProblem::TooManyPackages,
               "Too many packages at once"_s,
               "Try again once the others have finished."_s});
    }

    SUBCASE("mixed") {
        check(Array {k_audio, k_package, k_audio},
              k_idle,
              {true,
               FileDropProblem::UnsupportedType,
               "Install \"Lib\""_s,
               "2 other files will be ignored."_s});
        check(Array {k_package, k_license},
              k_idle,
              {true, FileDropProblem::None, "Install \"Lib\""_s, "1 other file will be ignored."_s});
        check(Array {k_preset, k_license, k_package},
              k_awaiting_license,
              {true,
               FileDropProblem::None,
               "Install \"Lib\" and use this license file and load preset \"Pad\""_s,
               "Drop to open these files."_s});
        check(
            Array {k_preset, k_preset, k_package},
            k_idle,
            {true, FileDropProblem::SeveralPresets, "Install \"Lib\""_s, "2 other files will be ignored."_s});
        auto const partial = check(
            Array {k_package, k_package_2},
            {.package_awaiting_license = false, .num_free_install_jobs = 1},
            {true, FileDropProblem::TooManyPackages, "Install \"Lib\""_s, "1 other file will be ignored."_s});
        CHECK_EQ(partial.packages.size, 1u);
    }

    SUBCASE("names") {
        check(Array {"/a/\xff.floe-preset"_s},
              k_idle,
              {true, FileDropProblem::None, "Load preset"_s, "Drop to replace the current sound."_s});
        check(Array {"/a/\xff.floe-pkg"_s},
              k_idle,
              {true, FileDropProblem::None, "Install package"_s, "Drop to install this package."_s});

        Array<char, 200> long_name;
        FillMemory(long_name.data, 'a', long_name.size);
        auto const path = (String)Format(arena, "/{}.floe-preset", (String)long_name);
        auto const text = DescribeFileDrop(PlanFileDrop(Array {path}, k_idle, arena), arena);
        CHECK(EndsWithSpan(text.title, "a…\""_s));
        CHECK_LT(text.title.size, 90u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterDroppedFilesTests) {
    REGISTER_TEST(TestTypeOfDroppedFile);
    REGISTER_TEST(TestPlanFileDrop);
}
