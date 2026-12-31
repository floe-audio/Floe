// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_dropped_files.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/packages/license.hpp"
#include "shared/packages/package_format.hpp"
#include "shared/state/state_coding.hpp"

#include "engine/engine.hpp"
#include "engine/package_installation.hpp"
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

void HandleDroppedFiles(ArenaAppendList<String> const& paths, DroppedFilesContext const& context) {
    ASSERT(g_is_logical_main_thread);
    if (!paths.size) return;

    auto const notify = [&](u64 id, String title, String message) {
        auto& notification = context.notifications.AddOrUpdate(id);
        notification.icon = Notification::IconType::Info;
        AssignTruncating(notification.title, title);
        AssignTruncating(notification.message, message);
    };

    Array<u32, ToInt(DroppedFileType::Count)> num_of_type {};
    Array<String, ToInt(DroppedFileType::Count)> first_of_type {};
    for (auto const path : paths) {
        auto const type = ToInt(TypeOfDroppedFile(path));
        if (!num_of_type[type]++) first_of_type[type] = path;
    }

    if (num_of_type[ToInt(DroppedFileType::Package)]) {
        for (auto const path : paths) {
            if (TypeOfDroppedFile(path) != DroppedFileType::Package) continue;
            if (!TryInstallPackage(context.engine, context.prefs, context.notifications, path)) break;
        }
    }

    if (num_of_type[ToInt(DroppedFileType::License)]) {
        if (AnyPackageAwaitingLicense(context.engine.package_install_jobs))
            RequestLicenseFileRead(context.license_file_read,
                                   context.engine.shared_engine_systems.thread_pool,
                                   first_of_type[ToInt(DroppedFileType::License)]);
        else if (!num_of_type[ToInt(DroppedFileType::Package)])
            notify(HashFnv1a("dropped license"),
                   "Install the package first"_s,
                   "Floe asks for your license file when it's needed. Drop it here again at that point."_s);
    }

    if (auto const num_presets = num_of_type[ToInt(DroppedFileType::Preset)]) {
        if (num_presets == 1)
            LoadPresetFromFile(context.engine, first_of_type[ToInt(DroppedFileType::Preset)]);
        else
            notify(HashFnv1a("dropped presets"),
                   "Drop one preset at a time"_s,
                   "To add several presets to Floe, put them in your presets folder."_s);
    }

    if (num_of_type[ToInt(DroppedFileType::Unsupported)])
        notify(HashFnv1a("dropped unsupported"),
               "Floe can't open that"_s,
               "You can drop Floe packages, license files and presets here."_s);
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

TEST_REGISTRATION(RegisterDroppedFilesTests) { REGISTER_TEST(TestTypeOfDroppedFile); }
