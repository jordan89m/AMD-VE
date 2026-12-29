#pragma once

// Small OS-abstraction helpers shared by the Linux and Windows builds.
//
// The application builds most of its external-tool invocations as shell
// command strings (ffmpeg/ffprobe pipelines). On Linux those run under
// /bin/sh; on Windows they run under cmd.exe. The quoting, null-device,
// process and per-user directory rules differ between the two, so they
// live here instead of being open-coded at every call site.

#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

namespace ave::platform {

// Environment variables. unsetEnv removes the variable (on Windows,
// _putenv_s with an empty value deletes it from the process block).
bool setEnv(const std::string& name, const std::string& value);
bool unsetEnv(const std::string& name);

long currentProcessId();
bool processExists(long pid);

// Pause/resume another process. Linux: SIGSTOP/SIGCONT. Windows: suspend
// or resume every thread of the process. Returns false when the process
// cannot be found or access is denied.
bool suspendProcess(long pid);
bool resumeProcess(long pid);

// Tree variants: also act on descendants. Needed on Windows where a
// shell command runs as cmd.exe with the real tool (ffmpeg) as its
// child; on Linux the shell execs the tool, so the tree is one process.
bool suspendProcessTree(long pid);
bool resumeProcessTree(long pid);
// Ask a process tree to end: SIGTERM on Linux, TerminateProcess on
// Windows (which has no graceful console-signal equivalent for a
// detached child).
bool terminateProcessTree(long pid);

// Quote one argument for the platform shell: POSIX single quotes on
// Linux, cmd.exe double quotes on Windows. Inside cmd.exe double quotes
// the characters &, |, <, >, ^ and spaces are literal; a literal " is
// backslash-escaped for the receiving program's C runtime. cmd.exe still
// expands %VAR% inside quotes, so paths containing a literal % remain a
// known limitation of shell-string commands on Windows.
std::string quoteShellArg(const std::string& value);

// "/dev/null" on Linux, "NUL" on Windows.
std::string nullDevicePath();

// popen/pclose with the right names and, critically on Windows, binary
// mode: raw-video frame pipes must not get CRLF translation.
std::FILE* popenShell(const std::string& command, bool writeMode);
int pcloseShell(std::FILE* pipe);

// Per-user directories. Linux follows XDG (with ~/.config, ~/.cache and
// ~/.local/share fallbacks); Windows uses %APPDATA% for config and
// %LOCALAPPDATA% for cache/data. All three end in an "ave" component.
// They are not created here; callers create them when writing.
std::filesystem::path configDirectory();
std::filesystem::path cacheDirectory();
std::filesystem::path dataDirectory();

// System temporary directory, with a platform fallback when the
// environment does not provide one.
std::filesystem::path tempDirectory();

// ".exe" on Windows, "" elsewhere.
std::string executableSuffix();

// Full path of the running executable, when the OS exposes it. Used to
// find bundled tools (ffmpeg.exe, ffprobe.exe, glslc.exe) shipped next
// to the application binary.
std::optional<std::filesystem::path> executablePath();

#ifdef _WIN32
// UTF-8 to UTF-16 for Win32 APIs and ONNX Runtime session paths
// (ORTCHAR_T is wchar_t on Windows).
std::wstring utf8ToWide(const std::string& value);
#endif

}  // namespace ave::platform
