#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

#include "ave/backend.hpp"
#include "ave/platform.hpp"

namespace {

void check(const bool condition, const char* message) {
    if (condition) {
        return;
    }
    std::cerr << "platform_tests failed: " << message << '\n';
    std::abort();
}

bool endsWithPath(const std::filesystem::path& path,
                  const std::filesystem::path& suffix) {
    auto pathIt = path.end();
    auto suffixIt = suffix.end();
    while (suffixIt != suffix.begin()) {
        if (pathIt == path.begin()) {
            return false;
        }
        --pathIt;
        --suffixIt;
        if (*pathIt != *suffixIt) {
            return false;
        }
    }
    return true;
}

void testQuoteShellArg() {
#if defined(_WIN32)
    check(ave::platform::quoteShellArg("plain") == "\"plain\"",
          "Windows quoting wraps in double quotes");
    check(ave::platform::quoteShellArg("a b") == "\"a b\"",
          "Windows quoting keeps spaces inside the quotes");
    check(ave::platform::quoteShellArg("a\"b") == "\"a\\\"b\"",
          "Windows quoting escapes embedded double quotes");
    check(ave::platform::quoteShellArg("C:\\dir\\") ==
              "\"C:\\dir\\\\\"",
          "Windows quoting doubles a trailing backslash");
#else
    check(ave::platform::quoteShellArg("plain") == "'plain'",
          "POSIX quoting wraps in single quotes");
    check(ave::platform::quoteShellArg("it's") == "'it'\\''s'",
          "POSIX quoting escapes embedded single quotes");
#endif
}

void testDirectories() {
    namespace platform = ave::platform;
#if defined(_WIN32)
    check(platform::setEnv("APPDATA", "C:\\Users\\test\\AppData\\Roaming"),
          "setEnv APPDATA");
    check(platform::setEnv("LOCALAPPDATA", "C:\\Users\\test\\AppData\\Local"),
          "setEnv LOCALAPPDATA");
    check(endsWithPath(platform::configDirectory(),
                       std::filesystem::path("Roaming") / "ave"),
          "config directory lives under %APPDATA% on Windows");
    check(endsWithPath(platform::dataDirectory(),
                       std::filesystem::path("Local") / "ave"),
          "data directory lives under %LOCALAPPDATA% on Windows");
    check(endsWithPath(platform::cacheDirectory(),
                       std::filesystem::path("Local") / "ave" / "cache"),
          "cache directory lives under %LOCALAPPDATA% on Windows");
#else
    check(platform::setEnv("XDG_CONFIG_HOME", "/tmp/ave-test-config"),
          "setEnv XDG_CONFIG_HOME");
    check(platform::setEnv("XDG_CACHE_HOME", "/tmp/ave-test-cache"),
          "setEnv XDG_CACHE_HOME");
    check(platform::setEnv("XDG_DATA_HOME", "/tmp/ave-test-data"),
          "setEnv XDG_DATA_HOME");
    check(platform::configDirectory() ==
              std::filesystem::path("/tmp/ave-test-config/ave"),
          "config directory honours XDG_CONFIG_HOME");
    check(platform::cacheDirectory() ==
              std::filesystem::path("/tmp/ave-test-cache/ave"),
          "cache directory honours XDG_CACHE_HOME");
    check(platform::dataDirectory() ==
              std::filesystem::path("/tmp/ave-test-data/ave"),
          "data directory honours XDG_DATA_HOME");
    check(endsWithPath(platform::configDirectory(),
                       std::filesystem::path("ave")),
          "config directory ends with the app folder");
#endif
    check(!platform::tempDirectory().empty(),
          "temp directory is never empty");
}

void testProcessHelpers() {
    namespace platform = ave::platform;
    const long pid = platform::currentProcessId();
    check(pid > 0, "current process id is positive");
    check(platform::processExists(pid), "own process exists");
    check(!platform::processExists(-1), "negative pid does not exist");
#if defined(_WIN32)
    check(std::string(platform::executableSuffix()) == ".exe",
          "Windows executable suffix is .exe");
    check(std::string(platform::nullDevicePath()) == "NUL",
          "Windows null device is NUL");
#else
    check(std::string(platform::executableSuffix()).empty(),
          "POSIX executable suffix is empty");
    check(std::string(platform::nullDevicePath()) == "/dev/null",
          "POSIX null device is /dev/null");
#endif
    const auto exePath = platform::executablePath();
    check(exePath.has_value() && !exePath->empty(),
          "executable path resolves");
}

void testDirectMlBackendName() {
    check(std::string(ave::toString(ave::BackendType::DirectMl)) ==
              "directml",
          "DirectML backend serializes as directml");
}

}  // namespace

int main() {
    testQuoteShellArg();
    testDirectories();
    testProcessHelpers();
    testDirectMlBackendName();
    return 0;
}
