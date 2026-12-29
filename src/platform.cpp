#include "ave/platform.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>
#include <optional>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <tlhelp32.h>
#elif defined(__unix__) || defined(__APPLE__)
#  include <cerrno>
#  include <csignal>
#  include <unistd.h>
#endif

namespace ave::platform {
namespace {

namespace fs = std::filesystem;

std::optional<fs::path> envPath(const char* name) {
#if defined(_WIN32)
    // Wide environment access so profile paths with non-ANSI characters
    // in the user name survive intact.
    const std::wstring wideName(name, name + std::char_traits<char>::length(name));
    const wchar_t* raw = ::_wgetenv(wideName.c_str());
    if (raw == nullptr || *raw == L'\0') {
        return std::nullopt;
    }
    return fs::path(raw);
#else
    const char* raw = std::getenv(name);
    if (raw == nullptr || *raw == '\0') {
        return std::nullopt;
    }
    return fs::path(raw);
#endif
}

#ifdef _WIN32
// Suspend or resume every thread belonging to `pid`. There is no
// documented single-call equivalent of SIGSTOP/SIGCONT; enumerating the
// process's threads is the standard approach.
bool setProcessSuspended(const long pid, const bool suspend) {
    if (pid <= 0) {
        return false;
    }
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool acted = false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (::Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != static_cast<DWORD>(pid)) {
                continue;
            }
            const HANDLE thread =
                ::OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
            if (thread == nullptr) {
                continue;
            }
            if (suspend) {
                acted = ::SuspendThread(thread) != static_cast<DWORD>(-1) || acted;
            } else {
                acted = ::ResumeThread(thread) != static_cast<DWORD>(-1) || acted;
            }
            ::CloseHandle(thread);
        } while (::Thread32Next(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
    return acted;
}
#endif


#ifdef _WIN32
// All descendant pids of `rootPid` (excluding the root), parents first.
std::vector<long> descendantProcessIds(const long rootPid) {
    std::vector<long> result;
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return result;
    }
    std::vector<std::pair<long, long>> parentChild;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (::Process32FirstW(snapshot, &entry)) {
        do {
            parentChild.emplace_back(
                static_cast<long>(entry.th32ParentProcessID),
                static_cast<long>(entry.th32ProcessID));
        } while (::Process32NextW(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
    std::vector<long> frontier{rootPid};
    while (!frontier.empty()) {
        const long parent = frontier.back();
        frontier.pop_back();
        for (const auto& [parentPid, childPid] : parentChild) {
            if (parentPid == parent
                && std::find(result.begin(), result.end(), childPid) == result.end()) {
                result.push_back(childPid);
                frontier.push_back(childPid);
            }
        }
    }
    return result;
}
#endif

}  // namespace

bool setEnv(const std::string& name, const std::string& value) {
#if defined(_WIN32)
    return ::_putenv_s(name.c_str(), value.c_str()) == 0;
#elif defined(__unix__) || defined(__APPLE__)
    return ::setenv(name.c_str(), value.c_str(), 1) == 0;
#else
    (void)name;
    (void)value;
    return false;
#endif
}

bool unsetEnv(const std::string& name) {
#if defined(_WIN32)
    return ::_putenv_s(name.c_str(), "") == 0;
#elif defined(__unix__) || defined(__APPLE__)
    return ::unsetenv(name.c_str()) == 0;
#else
    (void)name;
    return false;
#endif
}

long currentProcessId() {
#if defined(_WIN32)
    return static_cast<long>(::GetCurrentProcessId());
#elif defined(__unix__) || defined(__APPLE__)
    return static_cast<long>(::getpid());
#else
    return 0;
#endif
}

bool processExists(const long pid) {
    if (pid <= 0) {
        return false;
    }
#if defined(_WIN32)
    const HANDLE process =
        ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) {
        // Access denied still means the process exists.
        return ::GetLastError() == ERROR_ACCESS_DENIED;
    }
    DWORD exitCode = 0;
    const bool running =
        ::GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE;
    ::CloseHandle(process);
    return running;
#elif defined(__unix__) || defined(__APPLE__)
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#else
    return false;
#endif
}

bool suspendProcess(const long pid) {
#if defined(_WIN32)
    return setProcessSuspended(pid, true);
#elif defined(__unix__) || defined(__APPLE__)
    return pid > 0 && ::kill(static_cast<pid_t>(pid), SIGSTOP) == 0;
#else
    (void)pid;
    return false;
#endif
}

bool resumeProcess(const long pid) {
#if defined(_WIN32)
    return setProcessSuspended(pid, false);
#elif defined(__unix__) || defined(__APPLE__)
    return pid > 0 && ::kill(static_cast<pid_t>(pid), SIGCONT) == 0;
#else
    (void)pid;
    return false;
#endif
}


bool suspendProcessTree(const long pid) {
#if defined(_WIN32)
    bool acted = suspendProcess(pid);
    for (const long child : descendantProcessIds(pid)) {
        acted = suspendProcess(child) || acted;
    }
    return acted;
#else
    return suspendProcess(pid);
#endif
}

bool resumeProcessTree(const long pid) {
#if defined(_WIN32)
    bool acted = resumeProcess(pid);
    for (const long child : descendantProcessIds(pid)) {
        acted = resumeProcess(child) || acted;
    }
    return acted;
#else
    return resumeProcess(pid);
#endif
}

bool terminateProcessTree(const long pid) {
    if (pid <= 0) {
        return false;
    }
#if defined(_WIN32)
    bool acted = false;
    // Children first so nothing is orphaned holding the output file.
    std::vector<long> tree = descendantProcessIds(pid);
    tree.push_back(pid);
    for (const long target : tree) {
        const HANDLE process = ::OpenProcess(PROCESS_TERMINATE, FALSE,
                                             static_cast<DWORD>(target));
        if (process == nullptr) {
            continue;
        }
        acted = ::TerminateProcess(process, 1) != FALSE || acted;
        ::CloseHandle(process);
    }
    return acted;
#elif defined(__unix__) || defined(__APPLE__)
    return ::kill(static_cast<pid_t>(pid), SIGTERM) == 0;
#else
    return false;
#endif
}

std::string quoteShellArg(const std::string& value) {
#if defined(_WIN32)
    // cmd.exe double quotes. Backslashes are literal to cmd.exe but the
    // receiving program parses its command line with C-runtime rules, so
    // a backslash run before a quote (or the closing quote) is doubled
    // and embedded quotes are backslash-escaped.
    std::string out = "\"";
    std::size_t backslashes = 0;
    for (const char ch : value) {
        if (ch == '\\') {
            ++backslashes;
            continue;
        }
        if (ch == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(backslashes, '\\');
            out.push_back(ch);
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, '\\');
    out.push_back('"');
    return out;
#else
    std::string out = "'";
    for (const char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
#endif
}

std::string nullDevicePath() {
#if defined(_WIN32)
    return "NUL";
#else
    return "/dev/null";
#endif
}

std::FILE* popenShell(const std::string& command, const bool writeMode) {
#if defined(_WIN32)
    // _popen runs `cmd /c <command>`; wrapping the command in quotes
    // makes cmd.exe strip only those outer quotes, so a quoted program
    // path at the start of the command is preserved.
    const std::string wrapped = "\"" + command + "\"";
    return ::_popen(wrapped.c_str(), writeMode ? "wb" : "rb");
#else
    return ::popen(command.c_str(), writeMode ? "w" : "r");
#endif
}

int pcloseShell(std::FILE* pipe) {
    if (pipe == nullptr) {
        return -1;
    }
#if defined(_WIN32)
    return ::_pclose(pipe);
#else
    return ::pclose(pipe);
#endif
}

fs::path tempDirectory() {
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec);
    if (ec || base.empty()) {
#if defined(_WIN32)
        base = fs::path("C:\\Windows\\Temp");
#else
        base = fs::path("/tmp");
#endif
    }
    return base;
}

fs::path configDirectory() {
#if defined(_WIN32)
    if (const auto appData = envPath("APPDATA"); appData.has_value()) {
        return *appData / "ave";
    }
    if (const auto localAppData = envPath("LOCALAPPDATA"); localAppData.has_value()) {
        return *localAppData / "ave";
    }
#else
    if (const auto xdg = envPath("XDG_CONFIG_HOME"); xdg.has_value()) {
        return *xdg / "ave";
    }
    if (const auto home = envPath("HOME"); home.has_value()) {
        return *home / ".config" / "ave";
    }
#endif
    return tempDirectory() / "ave" / "config";
}

fs::path cacheDirectory() {
#if defined(_WIN32)
    if (const auto localAppData = envPath("LOCALAPPDATA"); localAppData.has_value()) {
        return *localAppData / "ave" / "cache";
    }
    if (const auto appData = envPath("APPDATA"); appData.has_value()) {
        return *appData / "ave" / "cache";
    }
#else
    if (const auto xdg = envPath("XDG_CACHE_HOME"); xdg.has_value()) {
        return *xdg / "ave";
    }
    if (const auto home = envPath("HOME"); home.has_value()) {
        return *home / ".cache" / "ave";
    }
#endif
    return tempDirectory() / "ave" / "cache";
}

fs::path dataDirectory() {
#if defined(_WIN32)
    if (const auto localAppData = envPath("LOCALAPPDATA"); localAppData.has_value()) {
        return *localAppData / "ave";
    }
    if (const auto appData = envPath("APPDATA"); appData.has_value()) {
        return *appData / "ave";
    }
#else
    if (const auto xdg = envPath("XDG_DATA_HOME"); xdg.has_value()) {
        return *xdg / "ave";
    }
    if (const auto home = envPath("HOME"); home.has_value()) {
        return *home / ".local" / "share" / "ave";
    }
#endif
    return tempDirectory() / "ave";
}

std::string executableSuffix() {
#if defined(_WIN32)
    return ".exe";
#else
    return {};
#endif
}

std::optional<fs::path> executablePath() {
#if defined(_WIN32)
    std::wstring buffer(1024, L'\0');
    for (;;) {
        const DWORD size = ::GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (size == 0) {
            return std::nullopt;
        }
        if (size < buffer.size()) {
            buffer.resize(size);
            return fs::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__linux__)
    std::error_code ec;
    fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (ec || self.empty()) {
        return std::nullopt;
    }
    return self;
#else
    return std::nullopt;
#endif
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const int size = ::MultiByteToWideChar(CP_UTF8, 0, value.data(),
                                           static_cast<int>(value.size()),
                                           nullptr, 0);
    if (size <= 0) {
        // Not valid UTF-8: fall back to the ANSI code page so the path
        // still resolves the way narrow Win32 APIs would see it.
        const int ansiSize = ::MultiByteToWideChar(CP_ACP, 0, value.data(),
                                                   static_cast<int>(value.size()),
                                                   nullptr, 0);
        if (ansiSize <= 0) {
            return {};
        }
        std::wstring wide(static_cast<std::size_t>(ansiSize), L'\0');
        ::MultiByteToWideChar(CP_ACP, 0, value.data(),
                              static_cast<int>(value.size()),
                              wide.data(), ansiSize);
        return wide;
    }
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, value.data(),
                          static_cast<int>(value.size()), wide.data(), size);
    return wide;
}
#endif

}  // namespace ave::platform
