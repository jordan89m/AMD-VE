#include "ave/process_observer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cwctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <unordered_map>

#if defined(__unix__) || defined(__APPLE__)
#  include <sys/wait.h>
#  include <unistd.h>
#elif defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

#include "ave/platform.hpp"
#include "ave/video_probe.hpp"

namespace ave::process_observer {
namespace {

struct CommandPathCache {
    std::mutex mutex;
    std::unordered_map<std::string, std::optional<std::filesystem::path>> entries;
};

CommandPathCache& commandPathCache() {
    static CommandPathCache cache;
    return cache;
}

std::string makeCommandPathCacheKey(const std::string& pathEnv, const std::string& cmd) {
    std::string key = pathEnv;
    key.push_back('\0');
    key += cmd;
    return key;
}

bool isExecutableFile(const std::filesystem::path& candidate) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
        return false;
    }
#if defined(__unix__) || defined(__APPLE__)
    return ::access(candidate.c_str(), X_OK) == 0;
#else
    return true;
#endif
}

// Candidate file names for a bare command name. Windows resolves
// PATHEXT extensions; only the executable kinds this app launches are
// listed.
std::vector<std::string> commandNameCandidates(const std::string& cmd) {
#if defined(_WIN32)
    const std::filesystem::path asPath(cmd);
    if (asPath.has_extension()) {
        return {cmd};
    }
    return {cmd + ".exe", cmd + ".bat", cmd + ".cmd", cmd};
#else
    return {cmd};
#endif
}

std::optional<std::filesystem::path> findInDirectory(
        const std::filesystem::path& dir, const std::string& cmd) {
    for (const auto& name : commandNameCandidates(cmd)) {
        const auto candidate = dir / name;
        if (isExecutableFile(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

#ifdef _WIN32
// Environment block for CreateProcess: the current process environment
// with `overrides` applied. Names compare case-insensitively on Windows.
std::wstring buildEnvironmentBlock(
        const std::vector<std::pair<std::string, std::string>>& overrides) {
    std::vector<std::pair<std::wstring, std::wstring>> entries;
    if (const LPWCH block = ::GetEnvironmentStringsW(); block != nullptr) {
        for (const wchar_t* cursor = block; *cursor != L'\0';) {
            const std::wstring entry(cursor);
            cursor += entry.size() + 1;
            const auto eq = entry.find(L'=');
            if (eq == std::wstring::npos || eq == 0) {
                continue;  // per-drive "=C:=..." entries are not inherited usefully
            }
            entries.emplace_back(entry.substr(0, eq), entry.substr(eq + 1));
        }
        ::FreeEnvironmentStringsW(block);
    }
    const auto iequals = [](const std::wstring& a, const std::wstring& b) {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (::towlower(a[i]) != ::towlower(b[i])) {
                return false;
            }
        }
        return true;
    };
    for (const auto& [name, value] : overrides) {
        const std::wstring wideName = platform::utf8ToWide(name);
        const auto existing = std::find_if(
            entries.begin(), entries.end(),
            [&](const auto& entry) { return iequals(entry.first, wideName); });
        if (existing != entries.end()) {
            existing->second = platform::utf8ToWide(value);
        } else {
            entries.emplace_back(wideName, platform::utf8ToWide(value));
        }
    }
    std::wstring block;
    for (const auto& [name, value] : entries) {
        block += name;
        block.push_back(L'=');
        block += value;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

struct WindowsChild {
    HANDLE process = nullptr;
    HANDLE readPipe = nullptr;
};

// Launch `commandLine` with stdout (and optionally stderr) redirected
// to a pipe the caller drains. Stdin is the NUL device so a tool that
// reads stdin cannot hang waiting on the terminal.
bool startWindowsChild(const std::wstring& applicationName,
                       std::wstring commandLine,
                       const std::vector<std::pair<std::string, std::string>>& envOverrides,
                       const bool mergeStderr,
                       WindowsChild& child,
                       std::string& error) {
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!::CreatePipe(&readPipe, &writePipe, &security, 0)) {
        error = "Failed to create subprocess pipe (error "
            + std::to_string(::GetLastError()) + ").";
        return false;
    }
    ::SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nullInput = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ,
                                     &security, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writePipe;
    startup.hStdError = mergeStderr ? writePipe
                                    : ::GetStdHandle(STD_ERROR_HANDLE);
    startup.hStdInput = nullInput != INVALID_HANDLE_VALUE
        ? nullInput
        : ::GetStdHandle(STD_INPUT_HANDLE);

    std::wstring environment = buildEnvironmentBlock(envOverrides);
    PROCESS_INFORMATION processInfo{};
    const BOOL created = ::CreateProcessW(
        applicationName.empty() ? nullptr : applicationName.c_str(),
        commandLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
        environment.data(),
        nullptr,
        &startup,
        &processInfo);
    const DWORD lastError = ::GetLastError();
    ::CloseHandle(writePipe);
    if (nullInput != INVALID_HANDLE_VALUE && nullInput != nullptr) {
        ::CloseHandle(nullInput);
    }
    if (!created) {
        ::CloseHandle(readPipe);
        error = "Failed to launch subprocess (error "
            + std::to_string(lastError) + ").";
        return false;
    }
    ::CloseHandle(processInfo.hThread);
    child.process = processInfo.hProcess;
    child.readPipe = readPipe;
    return true;
}

// Drain the child's pipe through `onChunk`, wait for exit, and return
// the exit code (or -1 when the wait itself fails).
int drainWindowsChild(WindowsChild& child,
                      const std::function<void(const char*, std::size_t)>& onChunk) {
    std::array<char, 4096> buffer{};
    for (;;) {
        DWORD bytesRead = 0;
        if (!::ReadFile(child.readPipe, buffer.data(),
                        static_cast<DWORD>(buffer.size()), &bytesRead, nullptr)
            || bytesRead == 0) {
            break;
        }
        onChunk(buffer.data(), static_cast<std::size_t>(bytesRead));
    }
    ::CloseHandle(child.readPipe);
    child.readPipe = nullptr;
    ::WaitForSingleObject(child.process, INFINITE);
    DWORD exitCode = 0;
    const bool haveExitCode = ::GetExitCodeProcess(child.process, &exitCode) != FALSE;
    ::CloseHandle(child.process);
    child.process = nullptr;
    return haveExitCode ? static_cast<int>(exitCode) : -1;
}

std::wstring windowsCommandInterpreter() {
    wchar_t buffer[MAX_PATH] = {};
    const DWORD size = ::GetEnvironmentVariableW(L"ComSpec", buffer, MAX_PATH);
    if (size > 0 && size < MAX_PATH) {
        return std::wstring(buffer, size);
    }
    return L"cmd.exe";
}

// Run a cmd.exe command string, streaming stdout chunks to `onChunk`.
// Returns the exit code, or -1 when the command could not be started.
int runWindowsShellCommand(
        const std::string& cmd,
        const std::vector<std::pair<std::string, std::string>>& envOverrides,
        const std::function<void(const char*, std::size_t)>& onChunk) {
    const std::wstring interpreter = windowsCommandInterpreter();
    const std::wstring commandLine = L"\"" + interpreter + L"\" /S /C \""
        + platform::utf8ToWide(cmd) + L"\"";
    WindowsChild child;
    std::string error;
    if (!startWindowsChild(interpreter, commandLine, envOverrides,
                           /*mergeStderr=*/false, child, error)) {
        return -1;
    }
    return drainWindowsChild(child, onChunk);
}
#endif  // _WIN32

}  // namespace

int normalizeShellExitCode(const int rawStatus) {
    if (rawStatus < 0) {
        return rawStatus;
    }
#if defined(__unix__) || defined(__APPLE__)
    if (WIFEXITED(rawStatus)) {
        return WEXITSTATUS(rawStatus);
    }
    if (WIFSIGNALED(rawStatus)) {
        return 128 + WTERMSIG(rawStatus);
    }
#endif
    // On Windows _pclose/CreateProcess already yield the exit code.
    return rawStatus;
}

bool fileExists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

std::optional<std::filesystem::path> resolveCommandPath(const std::string& cmd) {
    if (cmd.empty()) {
        return std::nullopt;
    }

    const char* pathEnv = std::getenv("PATH");
    const std::string pathValue = pathEnv != nullptr ? pathEnv : "";
    const std::string cacheKey = makeCommandPathCacheKey(pathValue, cmd);
    {
        std::lock_guard<std::mutex> lock(commandPathCache().mutex);
        const auto it = commandPathCache().entries.find(cacheKey);
        if (it != commandPathCache().entries.end()) {
            return it->second;
        }
    }

    std::optional<std::filesystem::path> resolved;

    const std::filesystem::path asPath(cmd);
    if (asPath.has_parent_path()) {
        // Explicit relative/absolute path: only the name itself (plus
        // Windows executable extensions) is meaningful.
        for (const auto& name : commandNameCandidates(cmd)) {
            if (isExecutableFile(name)) {
                resolved = std::filesystem::path(name);
                break;
            }
        }
    } else {
        // Bundled tools next to the application binary win over PATH, so
        // a shipped ffmpeg.exe/ffprobe.exe is the one that runs.
        if (const auto exe = platform::executablePath(); exe.has_value()) {
            resolved = findInDirectory(exe->parent_path(), cmd);
        }
#if defined(_WIN32)
        // The Vulkan SDK does not add its Bin directory to PATH, but
        // glslc.exe lives there and the Vulkan Compute backend needs it.
        if (!resolved.has_value()) {
            if (const char* sdk = std::getenv("VULKAN_SDK");
                sdk != nullptr && *sdk != '\0') {
                resolved = findInDirectory(std::filesystem::path(sdk) / "Bin", cmd);
            }
        }
#endif
        if (!resolved.has_value()) {
#if defined(_WIN32)
            constexpr char separator = ';';
#else
            constexpr char separator = ':';
#endif
            std::size_t start = 0;
            while (start <= pathValue.size()) {
                std::size_t end = pathValue.find(separator, start);
                if (end == std::string::npos) {
                    end = pathValue.size();
                }
                const std::string dir = pathValue.substr(start, end - start);
                if (!dir.empty()) {
                    resolved = findInDirectory(std::filesystem::path(dir), cmd);
                    if (resolved.has_value()) {
                        break;
                    }
                }
                if (end == pathValue.size()) {
                    break;
                }
                start = end + 1;
            }
        }
#if defined(_WIN32)
        // System tools (cmd.exe above all) must resolve even when the
        // inherited PATH is minimal or lacks System32, e.g. under a
        // developer-shell environment import.
        if (!resolved.has_value()) {
            wchar_t systemDir[MAX_PATH] = {};
            const UINT length = ::GetSystemDirectoryW(systemDir, MAX_PATH);
            if (length > 0 && length < MAX_PATH) {
                resolved = findInDirectory(
                    std::filesystem::path(std::wstring(systemDir, length)), cmd);
            }
        }
#endif
    }

    {
        std::lock_guard<std::mutex> lock(commandPathCache().mutex);
        commandPathCache().entries.emplace(cacheKey, resolved);
    }
    return resolved;
}

bool commandInPath(const std::string& cmd) {
    return resolveCommandPath(cmd).has_value();
}

std::string quoteShellArg(const std::string& value) {
    return platform::quoteShellArg(value);
}

std::string wrapCommandWithEnv(
    const std::string& cmd,
    const std::vector<std::pair<std::string, std::string>>& envOverrides) {
    if (envOverrides.empty()) {
        return cmd;
    }
#if defined(_WIN32)
    // cmd.exe has no `env VAR=value command` prefix. The capture/run
    // helpers below apply overrides through the CreateProcess
    // environment block instead, so the command string is unchanged.
    return cmd;
#else
    std::ostringstream wrapped;
    wrapped << "env";
    for (const auto& [name, value] : envOverrides) {
        wrapped << ' ' << quoteShellArg(name + "=" + value);
    }
    wrapped << " sh -c " << quoteShellArg(cmd);
    return wrapped.str();
#endif
}

std::string trimOutput(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::optional<std::string> captureCommandStdout(const std::string& cmd, int& exitCode) {
    return captureCommandStdout(cmd, {}, exitCode);
}

std::optional<std::string> captureCommandStdout(
        const std::string& cmd,
        const std::vector<std::pair<std::string, std::string>>& envOverrides,
        int& exitCode) {
#if defined(_WIN32)
    std::string output;
    exitCode = runWindowsShellCommand(
        cmd, envOverrides,
        [&output](const char* data, const std::size_t size) {
            output.append(data, size);
        });
    if (exitCode < 0) {
        return std::nullopt;
    }
    return output;
#else
    const std::string wrappedCommand = wrapCommandWithEnv(cmd, envOverrides);
    std::FILE* pipe = platform::popenShell(wrappedCommand, /*writeMode=*/false);
    if (pipe == nullptr) {
        exitCode = -1;
        return std::nullopt;
    }

    std::string output;
    std::array<char, 512> buffer{};
    while (true) {
        const std::size_t bytes = std::fread(buffer.data(), sizeof(char), buffer.size(), pipe);
        if (bytes == 0) {
            break;
        }
        output.append(buffer.data(), bytes);
    }

    exitCode = normalizeShellExitCode(platform::pcloseShell(pipe));
    return output;
#endif
}

int runObservedCommand(const std::string& cmd,
                       const std::function<void(const std::string&)>& onLine) {
    return runObservedCommand(cmd, {}, onLine);
}

int runObservedCommand(
        const std::string& cmd,
        const std::vector<std::pair<std::string, std::string>>& envOverrides,
        const std::function<void(const std::string&)>& onLine) {
    std::string line;
    const auto feed = [&](const char* data, const std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) {
            const char ch = data[i];
            if (ch == '\n' || ch == '\r') {
                const std::string trimmed = trimOutput(line);
                if (!trimmed.empty()) {
                    onLine(trimmed);
                }
                line.clear();
            } else {
                line.push_back(ch);
            }
        }
    };

#if defined(_WIN32)
    const int exitCode = runWindowsShellCommand(cmd, envOverrides, feed);
#else
    const std::string wrappedCommand = wrapCommandWithEnv(cmd, envOverrides);
    std::FILE* pipe = platform::popenShell(wrappedCommand, /*writeMode=*/false);
    if (pipe == nullptr) {
        return -1;
    }
    std::array<char, 512> buffer{};
    while (true) {
        const std::size_t bytes = std::fread(buffer.data(), sizeof(char), buffer.size(), pipe);
        if (bytes == 0) {
            break;
        }
        feed(buffer.data(), bytes);
    }
    const int exitCode = normalizeShellExitCode(platform::pcloseShell(pipe));
#endif

    const std::string trimmed = trimOutput(line);
    if (!trimmed.empty()) {
        onLine(trimmed);
    }
    return exitCode;
}

bool runCommandArgs(const std::vector<std::string>& args,
                    CommandResult& result,
                    std::string& error) {
    return runCommandArgs(args, {}, result, error);
}

bool runCommandArgs(
        const std::vector<std::string>& args,
        const std::vector<std::pair<std::string, std::string>>& envOverrides,
        CommandResult& result,
        std::string& error) {
    result = {};
    if (args.empty() || args.front().empty()) {
        error = "Cannot run an empty command.";
        return false;
    }

#if defined(__unix__) || defined(__APPLE__)
    int pipeFds[2] = {-1, -1};
    if (::pipe(pipeFds) != 0) {
        error = std::string("Failed to create subprocess pipe: ") + std::strerror(errno);
        return false;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        const int savedErrno = errno;
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        error = std::string("Failed to fork subprocess: ") + std::strerror(savedErrno);
        return false;
    }

    if (pid == 0) {
        ::close(pipeFds[0]);
        if (::dup2(pipeFds[1], STDOUT_FILENO) < 0 ||
            ::dup2(pipeFds[1], STDERR_FILENO) < 0) {
            const std::string message =
                std::string("Failed to redirect subprocess output: ") + std::strerror(errno) + "\n";
            const auto size = static_cast<unsigned long>(message.size());
            ::write(pipeFds[1], message.c_str(), size);
            ::close(pipeFds[1]);
            _exit(126);
        }
        ::close(pipeFds[1]);

        for (const auto& [name, value] : envOverrides) {
            if (::setenv(name.c_str(), value.c_str(), 1) != 0) {
                const std::string message =
                    std::string("Failed to set subprocess environment variable '") + name +
                    "': " + std::strerror(errno) + "\n";
                const auto size = static_cast<unsigned long>(message.size());
                ::write(STDERR_FILENO, message.c_str(), size);
                _exit(126);
            }
        }

        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& arg : args) {
            argv.push_back(const_cast<char*>(arg.c_str()));
        }
        argv.push_back(nullptr);

        if (args.front().find('/') != std::string::npos) {
            ::execv(args.front().c_str(), argv.data());
        } else {
            ::execvp(args.front().c_str(), argv.data());
        }

        const std::string message =
            std::string("Failed to exec '") + args.front() + "': " + std::strerror(errno) + "\n";
        const auto size = static_cast<unsigned long>(message.size());
        ::write(STDERR_FILENO, message.c_str(), size);
        _exit(errno == ENOENT ? 127 : 126);
    }

    ::close(pipeFds[1]);
    std::array<char, 4096> buffer{};
    while (true) {
        const auto bytesRead = ::read(pipeFds[0], buffer.data(), buffer.size());
        if (bytesRead == 0) {
            break;
        }
        if (bytesRead < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(pipeFds[0]);
            int status = 0;
            (void)::waitpid(pid, &status, 0);
            error = std::string("Failed to read subprocess output: ") + std::strerror(errno);
            return false;
        }
        result.mergedOutput.append(buffer.data(), static_cast<std::size_t>(bytesRead));
    }
    ::close(pipeFds[0]);

    int status = 0;
    pid_t waited = 0;
    do {
        waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) {
        error = std::string("Failed to wait for subprocess: ") + std::strerror(errno);
        return false;
    }

    result.exitCode = normalizeShellExitCode(status);
    return true;
#elif defined(_WIN32)
    // Resolve bare names ourselves so .exe/.bat/.cmd and bundled tools
    // next to the app are found the same way as everywhere else.
    const auto resolved = resolveCommandPath(args.front());
    const std::string program = resolved.has_value() ? resolved->string()
                                                     : args.front();

    // Batch files cannot be launched with CreateProcess directly; they
    // go through cmd.exe, matching how a shell would run them.
    const std::string loweredProgram = [&program] {
        std::string lowered = program;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                       [](const unsigned char ch) {
                           return static_cast<char>(std::tolower(ch));
                       });
        return lowered;
    }();
    const bool isBatch = loweredProgram.ends_with(".bat")
        || loweredProgram.ends_with(".cmd");
    // cmd.exe does not parse its command line with C-runtime rules:
    // quoting every argv element ("cmd.exe" "/c" "echo hi") makes the
    // /c switch and internal commands unrecognizable and the command
    // fails. Route cmd through the same /S /C "<command>" form used
    // for shell strings, joining the remaining argv elements back
    // into one command (a leading /c or /C is consumed).
    const bool isCmd = loweredProgram == "cmd" || loweredProgram == "cmd.exe"
        || loweredProgram.ends_with("\\cmd.exe");

    std::string commandLine;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            commandLine.push_back(' ');
        }
        commandLine += quoteShellArg(i == 0 ? program : args[i]);
    }

    WindowsChild child;
    if (isCmd) {
        std::size_t first = 1;
        if (args.size() > 1 && (args[1] == "/c" || args[1] == "/C")) {
            first = 2;
        }
        std::string inner;
        for (std::size_t i = first; i < args.size(); ++i) {
            if (i > first) {
                inner.push_back(' ');
            }
            // A lone remaining element is already a whole command;
            // with several, quote only elements cmd would split.
            inner += (args.size() - first == 1
                          || args[i].find_first_of(" \t\"&|<>^") == std::string::npos)
                ? args[i]
                : quoteShellArg(args[i]);
        }
        const std::wstring interpreter = windowsCommandInterpreter();
        const std::wstring wideCommandLine = L"\"" + interpreter + L"\" /S /C \""
            + platform::utf8ToWide(inner) + L"\"";
        if (!startWindowsChild(interpreter, wideCommandLine, envOverrides,
                               /*mergeStderr=*/true, child, error)) {
            return false;
        }
    } else if (isBatch) {
        const std::wstring interpreter = windowsCommandInterpreter();
        const std::wstring wideCommandLine = L"\"" + interpreter + L"\" /S /C \""
            + platform::utf8ToWide(commandLine) + L"\"";
        if (!startWindowsChild(interpreter, wideCommandLine, envOverrides,
                               /*mergeStderr=*/true, child, error)) {
            return false;
        }
    } else {
        if (!startWindowsChild(platform::utf8ToWide(program),
                               platform::utf8ToWide(commandLine),
                               envOverrides, /*mergeStderr=*/true, child,
                               error)) {
            return false;
        }
    }
    result.exitCode = drainWindowsChild(
        child, [&result](const char* data, const std::size_t size) {
            result.mergedOutput.append(data, size);
        });
    return result.exitCode >= 0;
#else
    std::ostringstream command;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) {
            command << ' ';
        }
        command << quoteShellArg(args[i]);
    }
    int exitCode = -1;
    const auto output = captureCommandStdout(command.str(), envOverrides, exitCode);
    if (!output.has_value()) {
        error = "Failed to launch subprocess command.";
        return false;
    }
    result.exitCode = exitCode;
    result.mergedOutput = *output;
    return true;
#endif
}

std::int64_t countVideoFrames(const std::string& inputVideo,
                              const double previewDurationSec) {
    std::string error;
    const auto probe = probeVideoStream(inputVideo, error);
    if (!probe.has_value()) {
        return 0;
    }

    return countVideoFrames(*probe, previewDurationSec);
}

std::int64_t countVideoFrames(const VideoStreamProbe& probe,
                              const double previewDurationSec) {
    const std::int64_t countedFrames = probe.estimatedFrameCount();
    if (previewDurationSec > 0.0) {
        const double fps = probe.effectiveFrameRate(0.0);
        if (fps > 0.0) {
            const auto previewFrames =
                static_cast<std::int64_t>(previewDurationSec * fps + 0.5);
            if (countedFrames > 0) {
                return std::min(countedFrames, previewFrames);
            }
            return previewFrames;
        }
    }

    return countedFrames;
}

std::string summarizeDiagnostics(const std::vector<std::string>& diagnostics) {
    if (diagnostics.empty()) {
        return {};
    }
    return diagnostics.back();
}

}  // namespace ave::process_observer
