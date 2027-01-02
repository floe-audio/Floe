// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"

bool FillDistributionInfo(OsInfo& info, String filename) {
    auto const file_data = TRY_OR(ReadEntireFile(filename, PageAllocator::Instance()), return false);
    DEFER { PageAllocator::Instance().Free(file_data.ToByteSpan()); };

    for (auto const line : SplitIterator {file_data, '\n'}) {
        auto const equals_pos = Find(line, '=');
        if (!equals_pos) continue;

        auto const key = WhitespaceStripped(line.SubSpan(0, *equals_pos));
        auto value = WhitespaceStripped(line.SubSpan(*equals_pos + 1));
        value = TrimEndIfMatches(value, '"');
        value = TrimStartIfMatches(value, '"');

        if (key == "PRETTY_NAME")
            AssignTruncating(info.distribution_pretty_name, value);
        else if (key == "ID")
            AssignTruncating(info.distribution_name, value);
        else if (key == "VERSION_ID")
            AssignTruncating(info.distribution_version, value);
    }

    return true;
}

// This code is based on Sentry's Native SDK
// Copyright (c) 2019 Sentry (https://sentry.io) and individual contributors.
// SPDX-License-Identifier: MIT
OsInfo GetOsInfo() {
    OsInfo result {};

    if (!FillDistributionInfo(result, "/etc/os-release")) FillDistributionInfo(result, "/usr/lib/os-release");

    struct utsname uts {};
    if (uname(&uts) == 0) {
        char const* release = uts.release;
        size_t num_dots = 0;
        for (; release[0] != '\0'; release++) {
            char c = release[0];
            if (c == '.') num_dots += 1;
            if (!(c >= '0' && c <= '9') && (c != '.' || num_dots > 2)) break;
        }
        auto release_start = release;
        if (release[0] == '-' || release[0] == '.') release_start++;

        if (release_start[0] != '\0') AssignTruncating(result.build, FromNullTerminated(release_start));

        AssignTruncating(result.name, FromNullTerminated((char const*)uts.sysname));
        AssignTruncating(result.version, FromNullTerminated((char const*)uts.release));
    }

    if (!result.name.size) result.name = "Linux";

    return result;
}

String GetFileBrowserAppName() { return "File Explorer"; }

static bool FillCpuInfo(SystemStats& stats, char const* filename) {
    auto fd = open(filename, O_RDONLY);
    if (fd == -1) return false;
    DEFER { close(fd); };

    Array<char, Kb(16)> buffer;
    auto const num_read = read(fd, buffer.data, buffer.size);
    if (num_read == -1) return false;
    String const file_data {buffer.data, (usize)num_read};

    for (auto const line : SplitIterator {file_data, '\n'}) {
        auto const colon_pos = Find(line, ':');
        if (!colon_pos) continue;

        auto const key = WhitespaceStripped(line.SubSpan(0, *colon_pos));
        auto value = WhitespaceStripped(line.SubSpan(*colon_pos + 1));

        if (key == "model name")
            AssignTruncating(stats.cpu_name, value);
        else if (key == "cpu MHz")
            if (auto const mhz = ParseFloat(value)) stats.frequency_mhz = *mhz;
    }

    return true;
}

static bool FillMemoryInfo(SystemStats& stats, char const* filename) {
    auto fd = open(filename, O_RDONLY);
    if (fd == -1) return false;
    DEFER { close(fd); };

    Array<char, Kb(4)> buffer;
    auto const num_read = read(fd, buffer.data, buffer.size);
    if (num_read == -1) return false;
    String const file_data {buffer.data, (usize)num_read};

    for (auto const line : SplitIterator {file_data, '\n'}) {
        auto const colon_pos = Find(line, ':');
        if (!colon_pos) continue;

        auto const key = WhitespaceStripped(line.SubSpan(0, *colon_pos));
        auto value = WhitespaceStripped(line.SubSpan(*colon_pos + 1));

        if (key == "MemTotal") {
            // Parse value like "16384000 kB"
            auto const space_pos = Find(value, ' ');
            if (space_pos) {
                auto const kb_str = value.SubSpan(0, *space_pos);
                if (auto const kb = ParseInt(kb_str, ParseIntBase::Decimal)) {
                    stats.total_ram_bytes = CheckedCast<usize>(*kb * 1024);
                    break;
                }
            }
        }
    }
    return true;
}

SystemStats GetSystemStats() {
    SystemStats result {};
    if (!result.page_size) {
        result.num_logical_cpus = (u32)sysconf(_SC_NPROCESSORS_ONLN);
        result.page_size = (u32)sysconf(_SC_PAGESIZE);
        ASSERT(result.num_logical_cpus);
        ASSERT(result.page_size);
        FillCpuInfo(result, "/proc/cpuinfo");
        FillMemoryInfo(result, "/proc/meminfo");
    }
    return result;
}

bool IsRunningUnderDebugger() {
    auto fd = open("/proc/self/status", O_RDONLY);
    if (fd == -1) return false;
    DEFER { close(fd); };

    Array<char, Kb(4)> buffer;
    auto const num_read = read(fd, buffer.data, buffer.size);
    if (num_read == -1) return false;
    String const file_data {buffer.data, (usize)num_read};

    for (auto const line : SplitIterator {file_data, '\n'}) {
        auto const colon_pos = Find(line, ':');
        if (!colon_pos) continue;

        auto const key = WhitespaceStripped(line.SubSpan(0, *colon_pos));
        auto value = WhitespaceStripped(line.SubSpan(*colon_pos + 1));

        if (key == "TracerPid") return value[0] != '0';
    }

    return false;
}

u64 RandomSeed() {
    u64 seed = 0;
    auto _ = getrandom(&seed, sizeof(seed), 0);
    return seed;
}

static bool FireAndForgetCommand(char const* const command, String argument) {
    Array<char, Kb(4)> argument_storage;
    if (argument.size + 1 >= argument_storage.size) return false;
    CopyStringIntoBufferWithNullTerm(argument_storage, argument);

    pid_t pid = fork();
    if (pid == 0) {
        // Create new session to fully detach from parent
        setsid();
        char const* argv[] = {command, argument_storage.data, nullptr};
        if (execvp(command, (char* const*)argv) < 0) _exit(127);
    }

    return pid > 0;
}

ErrorCodeOr<void> StartDetachedProcess(String executable_path, Span<String const> arguments) {
    constexpr usize k_max_arguments = 8;
    if (!path::IsAbsolute(executable_path) || arguments.size > k_max_arguments) return ErrnoErrorCode(EINVAL);

    // Everything the new process needs is made before forking: only async-signal-safe functions may be used
    // after it, because other threads could be holding locks.
    Array<char, Kb(8)> string_storage;
    usize storage_used = 0;
    Array<char const*, k_max_arguments + 2> argv {};
    usize argc = 0;
    auto const add_string = [&](String string) -> bool {
        if (Contains(string, '\0') || storage_used + string.size + 1 > string_storage.size) return false;
        argv[argc++] = string_storage.data + storage_used;
        CopyMemory(string_storage.data + storage_used, string.data, string.size);
        storage_used += string.size;
        string_storage[storage_used++] = '\0';
        return true;
    };
    if (!add_string(executable_path)) return ErrnoErrorCode(EINVAL);
    for (auto const argument : arguments)
        if (!add_string(argument)) return ErrnoErrorCode(EINVAL);

    if (access(argv[0], X_OK) != 0) return ErrnoErrorCode(errno, "access");

    // Forking twice makes the program a child of init rather than of us, so it never becomes a zombie waiting
    // for us to collect it.
    auto const intermediate_pid = fork();
    if (intermediate_pid < 0) return ErrnoErrorCode(errno, "fork");

    if (intermediate_pid == 0) {
        setsid();
        auto const program_pid = fork();
        if (program_pid != 0) _exit(program_pid > 0 ? 0 : 1);

        sigset_t no_signals;
        sigemptyset(&no_signals);
        sigprocmask(SIG_SETMASK, &no_signals, nullptr);

        auto const null_fd = open("/dev/null", O_RDWR);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            dup2(null_fd, STDOUT_FILENO);
            dup2(null_fd, STDERR_FILENO);
        }
        if (syscall(SYS_close_range, 3u, ~0u, 0u) != 0)
            for (int fd = 3; fd < 1024; ++fd)
                close(fd);

        execv(argv[0], (char* const*)argv.data);
        _exit(127);
    }

    int status = 0;
    while (waitpid(intermediate_pid, &status, 0) < 0 && errno == EINTR) {
    }
    return k_success;
}

void OpenFolderInFileBrowser(String path) { FireAndForgetCommand("xdg-open", path); }

void OpenFileInDefaultApp(String path) { FireAndForgetCommand("xdg-open", path); }

void OpenUrlInBrowser(String url) { FireAndForgetCommand("xdg-open", url); }
