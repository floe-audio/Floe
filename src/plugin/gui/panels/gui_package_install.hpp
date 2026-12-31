// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/persistent_store.hpp"
#include "shared/app/preferences.hpp"
#include "shared/packages/license.hpp"

struct Engine;
struct FilePickerState;
struct FileTrasher;
struct GuiBuilder;
struct Notifications;

using ComponentDisplayNameString = BoundedString<100>;

struct PackageInstallPanelState {
    enum class LicenseInputMode : u8 { AllKeysAtOnce, PerProduct };
    LicenseInputMode license_input_mode = LicenseInputMode::AllKeysAtOnce;

    struct SuccessfulInstall {
        struct ComponentResult {
            ComponentDisplayNameString name {};
            String action_taken {}; // Static string.
            bool installed {};
        };

        String package_path {}; // In paths_arena.
        BoundedArray<ComponentResult, 8> components {};
        u8 num_truncated {};
        BoundedString<license::k_max_email_size> license_email {};

        // Empty if the package's preset bank doesn't name a usable default preset.
        String default_preset_path {}; // In paths_arena.
        bool default_preset_auto_loaded {};

        // Applied when the dialogue is closed with Done.
        bool load_default_preset {};
        bool trash_package_file {};
    };
    BoundedArray<SuccessfulInstall, 16> successful_installs {};
    Arena paths_arena {Malloc::Instance()}; // Reset when successful_installs empties.
};

// Shows a notification and returns false if there are already as many installations as we support at once.
bool TryInstallPackage(Engine& engine, prefs::Preferences& prefs, Notifications& notifications, String path);

void DoPackageInstallNotifications(GuiBuilder& builder,
                                   Engine& engine,
                                   Notifications& notifications,
                                   PackageInstallPanelState& panel_state,
                                   FilePickerState& file_picker_state,
                                   persistent_store::Store& persistent_store,
                                   prefs::Preferences& prefs,
                                   FileTrasher& file_trasher);
