// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/os/misc_mac.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include <AppKit/AppKit.h>
#include <CoreServices/CoreServices.h>
#include <mach/mach_init.h>
#include <mach/task.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#pragma clang diagnostic pop

#include "base/diagnostics/debug.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"
#include "base/os/threading.hpp"
#include "base/testing/test_framework.hpp"

static ErrorCodeOr<void> ConvertToStringWithNSDomain(NSErrorDomain domain, s64 code, Writer& writer) {
    // We haven't saved the userInfo from the original source (as we converted the error code into a plain
    // integer to fit in our Error struct). However, the documentation says that if there is no userInfo, "a
    // default string is constructed from the domain and code" for the localizedDescription, so we should be
    // ok.
    auto nserr = [NSError errorWithDomain:domain code:(NSInteger)code userInfo:nil];
    auto const error_text = nserr.localizedDescription.UTF8String;
    return writer.WriteChars(FromNullTerminated(error_text));
}

static constexpr ErrorCodeCategory k_cocoa_category {
    .category_id = "CC",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        return ConvertToStringWithNSDomain(NSCocoaErrorDomain, code.code, writer);
    }};

static constexpr ErrorCodeCategory k_mach_category {
    .category_id = "MC",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        return ConvertToStringWithNSDomain(NSMachErrorDomain, code.code, writer);
    }};

static constexpr ErrorCodeCategory k_os_status_category {
    .category_id = "OS",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        return ConvertToStringWithNSDomain(NSOSStatusErrorDomain, code.code, writer);
    }};

static constexpr ErrorCodeCategory k_url_category {
    .category_id = "UR",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        return ConvertToStringWithNSDomain(NSURLErrorDomain, code.code, writer);
    }};

static constexpr ErrorCodeCategory k_unknown_category {
    .category_id = "UN",
    .message = [](Writer& writer, ErrorCode code) -> ErrorCodeOr<void> {
        return FormatToWriter(writer, "Mac error (no domain): {}", code.code);
    }};

ErrorCode ErrorFromNSError(NSError* error, char const* extra_debug_info, SourceLocation loc) {
    ASSERT(error != nil);
    ErrorCodeCategory const* code_type = nullptr;
    if ([error.domain isEqualToString:NSCocoaErrorDomain])
        code_type = &k_cocoa_category;
    else if ([error.domain isEqualToString:NSPOSIXErrorDomain])
        return ErrnoErrorCode(error.code, extra_debug_info, loc);
    else if ([error.domain isEqualToString:NSOSStatusErrorDomain])
        code_type = &k_os_status_category;
    else if ([error.domain isEqualToString:NSMachErrorDomain])
        code_type = &k_mach_category;
    else if ([error.domain isEqualToString:NSURLErrorDomain])
        code_type = &k_url_category;
    else
        code_type = &k_unknown_category;
    return {*code_type, (s64)error.code, extra_debug_info, loc};
}

// Leaves dest empty if the value can't be read or doesn't fit.
template <usize k_capacity>
static bool ReadSysctlString(BoundedString<k_capacity>& dest, char const* sysctl_name) {
    ASSERT(dest.size == 0);
    usize num_bytes = k_capacity;
    if (sysctlbyname(sysctl_name, dest.data.data, &num_bytes, nullptr, 0) != 0) return false;
    dest.size = Find(String {dest.data.data, num_bytes}, '\0').ValueOr(num_bytes);
    return true;
}

OsInfo GetOsInfo() {
    OsInfo result {
        .name = "macOS",
    };

    // This code is based on Sentry's Native SDK
    // Copyright (c) 2019 Sentry (https://sentry.io) and individual contributors.
    // SPDX-License-Identifier: MIT
    if (ReadSysctlString(result.version, "kern.osproductversion"))
        if (Count(result.version, '.') < 2) WriteAdvanceTruncating(result.version, ".0");

    ReadSysctlString(result.build, "kern.osversion");

    struct utsname uts {};
    if (uname(&uts) == 0)
        AssignTruncating(result.kernel_version, FromNullTerminated((char const*)uts.release));

    return result;
}

String GetFileBrowserAppName() { return "Finder"; }

SystemStats GetSystemStats() {
    SystemStats result {};

    result.num_logical_cpus = (u32)[[NSProcessInfo processInfo] activeProcessorCount];
    ASSERT(result.num_logical_cpus);
    result.page_size = (u32)NSPageSize();
    ASSERT(result.page_size);

    ReadSysctlString(result.cpu_name, "machdep.cpu.brand_string");

    u64 freq = 0;
    usize size = sizeof(freq);
    if (sysctlbyname("hw.cpufrequency", &freq, &size, nullptr, 0) == 0)
        result.frequency_mhz = (double)freq / 1000000.0;

    result.total_ram_bytes = [[NSProcessInfo processInfo] physicalMemory];

    return result;
}

void OpenFolderInFileBrowser(String path) {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:StringToNSString(path) isDirectory:YES]];
}

void OpenFileInDefaultApp(String path) {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:StringToNSString(path)]];
}

void OpenUrlInBrowser(String url) {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:StringToNSString(url)]];
}

ErrorCodeOr<void> StartDetachedProcess(String, Span<String const>) {
    return ErrorCode {FilesystemError::NotSupported};
}

u64 RandomSeed() {
    u64 result;
    arc4random_buf(&result, sizeof(result));
    return result;
}

// https://github.com/grafikrobot/debugging/blob/main/src/macos.cxx
// MIT License
// Copyright (c) 2021-2022 René Ferdinand Rivera Morell
// Copyright (c) 2018 Isabella Muerte
bool IsRunningUnderDebugger() {
    mach_msg_type_number_t count {};
    Array<exception_mask_t, EXC_TYPES_COUNT> masks {};
    Array<mach_port_t, EXC_TYPES_COUNT> ports {};
    Array<exception_behavior_t, EXC_TYPES_COUNT> behaviors {};
    Array<thread_state_flavor_t, EXC_TYPES_COUNT> flavors {};
    exception_mask_t mask = EXC_MASK_ALL & ~(EXC_MASK_RESOURCE | EXC_MASK_GUARD);
    kern_return_t result = task_get_exception_ports(mach_task_self(),
                                                    mask,
                                                    masks.data,
                                                    &count,
                                                    ports.data,
                                                    behaviors.data,
                                                    flavors.data);
    if (result != KERN_SUCCESS) return false;
    for (unsigned i = 0; i < count; ++i)
        if (MACH_PORT_VALID(ports[i])) return true;
    return false;
}
