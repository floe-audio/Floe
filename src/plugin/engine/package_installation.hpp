// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "shared/app/paths.hpp"
#include "shared/app/preferences.hpp"
#include "shared/packages/encrypted_package.hpp"
#include "shared/packages/license.hpp"
#include "shared/packages/package_format.hpp"

#include "servers/preset_server.hpp"
#include "servers/sample_library_server.hpp"

// This is a higher-level API on top of package_format.hpp.
//
// It provides an API for multi-threaded code to install packages. It brings together other parts of the
// codebase such as the sample library server in order to make the best decisions when installing.

namespace package {

enum class VersionDifference : u8 {
    Equal, // Installed version is the same as the package version.
    InstalledIsOlder, // Installed version is older than the package version.
    InstalledIsNewer, // Installed version is newer than the package version.
    Count,
};

enum class ModifiedSinceInstalled : u8 {
    Unmodified, // Installed version is known to be unmodified since it was installed.
    MaybeModified, // We don't know if the installed version has been modified since it was installed.
    Modified, // Installed version has been modified since it was installed.
    UnmodifiedButFilesAdded, // Unchanged, but extra files were added.
    Count,
};

struct ExistingInstalledComponent {
    bool operator==(ExistingInstalledComponent const& o) const = default;
    bool installed;
    VersionDifference version_difference; // if installed
    ModifiedSinceInstalled modified_since_installed; // if installed
};

bool32 UserInputIsRequired(ExistingInstalledComponent status);
bool32 NoInstallationRequired(ExistingInstalledComponent status);

struct ComponentInstallConfig {
    String filename {};
    String folder {};
    bool allow_overwrite {};
};

struct InstallJob {
    enum class State : u8 {
        Installing, // worker owns all data
        AwaitingUserInput, // worker thread is not running, user input needed
        AwaitingLicenseKey, // worker thread is not running, license key paste needed
        DoneSuccess, // worker thread is not running, packages install completed
        DoneError, // worker thread is not running, packages install failed
        DoneCancelled, // worker thread is not running, the user chose not to install
    };

    enum class UserDecision : u8 {
        Unknown,
        Overwrite,
        Skip,
        InstallCopy,
    };

    enum class InstallDestinationType : u8 {
        FolderNonExistent,
        FolderOverwritable,
        FileOverwritable,
    };

    Arena& arena;
    Atomic<State> state {State::Installing};
    Atomic<bool> abort {false};
    String const path;
    Array<String, ToInt(ComponentType::Count)> const install_folders;
    sample_lib_server::Server& sample_lib_server;
    PresetServer& preset_server;

    Optional<Reader> file_reader {};
    Optional<PackageReader> reader {}; // NOTE: needs uninit
    ArrayList<char> error_buffer {};

    // Encrypted package support
    bool is_encrypted {};
    Optional<encrypted_package::Header> encrypted_header {};
    Optional<Reader> encrypted_file_reader {}; // raw file reader kept alive while decrypting_reader uses it
    Optional<encrypted_package::DecryptingReader> decrypting_reader {};
    Array<u8, encrypted_package::k_key_size> package_key {}; // extracted from verified license
    BoundedString<4096> pasted_license_text {}; // set by UI when license is pasted
    BoundedString<license::k_max_email_size>
        license_email {}; // set after successful verification, shown in UI

    struct Component {
        package::Component component;
        ExistingInstalledComponent existing_installation_status {};
        UserDecision user_decision {UserDecision::Unknown};
        ComponentInstallConfig install_config {};
        bool installed_to_fallback_folder {};

        // Absolute path of the installed file or folder. Empty if nothing was installed.
        String installed_path {};

        // Absolute path of the preset that this component's bank suggests as the default preset. Empty if
        // there's no suggestion, or if the suggestion doesn't resolve to a file.
        String suggested_default_preset_path {};
    };
    ArenaList<Component> components;

    // Runs the job whenever the state is Installing.
    Thread thread {};
};

// ==========================================================================================================
//
//       _       _                _____ _____
//      | |     | |         /\   |  __ \_   _|
//      | | ___ | |__      /  \  | |__) || |
//  _   | |/ _ \| '_ \    / /\ \ |  ___/ | |
// | |__| | (_) | |_) |  / ____ \| |    _| |_
//  \____/ \___/|_.__/  /_/    \_\_|   |_____|
//
//
// ==========================================================================================================

struct CreateJobOptions {
    String package_path;
    Array<String, ToInt(ComponentType::Count)> install_folders;
    sample_lib_server::Server& sample_lib_server;
    PresetServer& preset_server;
};

// [main thread]
InstallJob* CreateInstallJob(Arena& arena, CreateJobOptions opts);

// [main thread]
void DestroyInstallJob(InstallJob* job);

// Run this and then check the 'state' variable. You might need to ask the user a question on the main thread
// and then call OnAllUserInputReceived.
// [worker thread (probably)]
void DoJobPhase1(InstallJob& job);

// [worker thread (probably)]
void DoJobPhase2(InstallJob& job);

// The decision to start from when asking the user about a component.
// [threadsafe]
InstallJob::UserDecision DefaultUserDecision(InstallJob::Component const& component);

// Complete a job that was started but needed user input.
// [main thread]
void OnAllUserInputReceived(InstallJob& job, ThreadPool& thread_pool);

// Complete a job that was waiting for a license key. The pasted_license_text must already be set.
// Returns true if the license was valid and installation will proceed.
// Returns false if the license was invalid - error_buffer will contain the reason.
// [main thread]
bool OnLicenseKeyReceived(InstallJob& job, ThreadPool& thread_pool);

// [threadsafe]
String TypeOfActionTaken(ExistingInstalledComponent existing_installation_status,
                         InstallJob::UserDecision user_decision);

// [main-thread]
String TypeOfActionTaken(InstallJob::Component const& component);

// ==========================================================================================================
//
//       _       _       _      _     _              _____ _____
//      | |     | |     | |    (_)   | |       /\   |  __ \_   _|
//      | | ___ | |__   | |     _ ___| |_     /  \  | |__) || |
//  _   | |/ _ \| '_ \  | |    | / __| __|   / /\ \ |  ___/ | |
// | |__| | (_) | |_) | | |____| \__ \ |_   / ____ \| |    _| |_
//  \____/ \___/|_.__/  |______|_|___/\__| /_/    \_\_|   |_____|
//
// ==========================================================================================================

struct ManagedInstallJob {
    ~ManagedInstallJob() {
        if (job) DestroyInstallJob(job);
    }
    Arena arena {PageAllocator::Instance()};
    InstallJob* job {};
};

// The 'state' variable dictates who is allowed access to a job's data at any particular time: whether that's
// the main thread or a worker thread. We use a data structure that does not reallocate memory, so that we can
// safely push more jobs onto the list from the main thread, and give the worker thread a reference to the
// job.
using InstallJobs = BoundedList<ManagedInstallJob, 16>;

// [main thread]
void AddJob(InstallJobs& jobs, CreateJobOptions const& options);

// Uses the install folders from the preferences.
// [main thread]
void AddJob(InstallJobs& jobs,
            String package_path,
            prefs::Preferences& prefs,
            FloePaths const& paths,
            sample_lib_server::Server& sample_library_server,
            PresetServer& preset_server);

// Parse a combined license text (containing one or more license key blocks) and apply each matching key to
// the jobs currently awaiting a license key. A job is licensed by the first block whose key decrypts it, so
// several packages can be activated at once from a single downloaded license file. Jobs left without a match
// have their error_buffer set explaining why. Returns the number of jobs that were licensed and resumed.
// [main thread]
u32 ApplyCombinedLicenseKeys(InstallJobs& jobs, String combined_license_text, ThreadPool& thread_pool);

// [main thread]
InstallJobs::Iterator RemoveJob(InstallJobs& jobs, InstallJobs::Iterator it);

// Stalls until all jobs are done.
// [main thread]
void ShutdownJobs(InstallJobs& jobs);

} // namespace package
