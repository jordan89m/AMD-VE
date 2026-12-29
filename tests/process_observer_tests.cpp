#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "ave/process_observer.hpp"

namespace {

void check(const bool condition, const char* message) {
    if (condition) {
        return;
    }
    std::cerr << "process_observer_tests failed: " << message << '\n';
    std::abort();
}

bool commandSucceeds(const std::string& command) {
    return std::system(command.c_str()) == 0;
}

// Shell snippets differ between POSIX sh and cmd.exe; the behaviour
// under test (line splitting, env overrides, exit codes, quoting) is
// the same.
#if defined(_WIN32)
constexpr const char* kEchoTwoLines = "echo alpha& echo beta";
constexpr const char* kEchoEnvVar =
    "echo %AVE_PROCESS_OBSERVER_TEST_VAR%";
constexpr const char* kEchoCaptureEnvVar =
    "echo %AVE_PROCESS_OBSERVER_CAPTURE_VAR%";
constexpr const char* kEchoGammaExit7 = "echo gamma& exit 7";
constexpr const char* kEchoDeltaExit9 = "echo delta& exit 9";
constexpr const char* kFfmpegProbe = "where ffmpeg >NUL 2>&1";
constexpr const char* kShellName = "cmd";
#else
constexpr const char* kEchoTwoLines = "printf 'alpha\\nbeta\\n'";
constexpr const char* kEchoEnvVar =
    "printf '%s\\n' \"$AVE_PROCESS_OBSERVER_TEST_VAR\"";
constexpr const char* kEchoCaptureEnvVar =
    "printf '%s' \"$AVE_PROCESS_OBSERVER_CAPTURE_VAR\"";
constexpr const char* kEchoGammaExit7 = "printf 'gamma\\n'; exit 7";
constexpr const char* kEchoDeltaExit9 = "printf 'delta'; exit 9";
constexpr const char* kFfmpegProbe = "command -v ffmpeg >/dev/null 2>&1";
constexpr const char* kShellName = "sh";
#endif

std::filesystem::path prepareTestClip() {
    if (!commandSucceeds(kFfmpegProbe)) {
        return {};
    }

    const auto tempDir =
        std::filesystem::temp_directory_path() / "ave_process_observer_tests";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);
    const auto videoPath = tempDir / "sample.mp4";

    const std::string createVideoCommand =
        "ffmpeg -hide_banner -loglevel error -y "
        "-f lavfi -i testsrc=size=4x2:rate=2 "
        "-frames:v 2 -pix_fmt yuv420p " +
        ave::process_observer::quoteShellArg(videoPath.string());
    check(commandSucceeds(createVideoCommand),
          "ffmpeg should create the process observer test clip");
    return videoPath;
}

void cleanupArtifacts() {
    const auto tempDir =
        std::filesystem::temp_directory_path() / "ave_process_observer_tests";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

void testRunObservedCommandSplitsLines() {
    std::vector<std::string> lines;
    const int rc = ave::process_observer::runObservedCommand(
        kEchoTwoLines,
        [&](const std::string& line) {
            lines.push_back(line);
        });

    check(rc == 0, "runObservedCommand should return the process exit status");
    check(lines.size() == 2, "runObservedCommand should surface each output line");
    check(lines[0] == "alpha" && lines[1] == "beta",
          "runObservedCommand should preserve line order");
}

void testRunObservedCommandSupportsEnvOverrides() {
    std::vector<std::string> lines;
    const int rc = ave::process_observer::runObservedCommand(
        kEchoEnvVar,
        {{"AVE_PROCESS_OBSERVER_TEST_VAR", "process-env-ok"}},
        [&](const std::string& line) {
            lines.push_back(line);
        });

    check(rc == 0, "env-aware runObservedCommand should return the process exit status");
    check(lines.size() == 1, "env-aware runObservedCommand should capture the overridden output");
    check(lines[0] == "process-env-ok",
          "env-aware runObservedCommand should apply environment overrides");
}

void testCaptureCommandStdoutSupportsEnvOverrides() {
    int exitCode = -1;
    const auto output = ave::process_observer::captureCommandStdout(
        kEchoCaptureEnvVar,
        {{"AVE_PROCESS_OBSERVER_CAPTURE_VAR", "capture-env-ok"}},
        exitCode);

    check(output.has_value(), "env-aware captureCommandStdout should capture command output");
    check(exitCode == 0, "env-aware captureCommandStdout should return the exit status");
    check(ave::process_observer::trimOutput(*output) == "capture-env-ok",
          "env-aware captureCommandStdout should apply environment overrides");
}

    void testRunCommandArgsCapturesOutput() {
        ave::process_observer::CommandResult result;
        std::string error;
#if defined(_WIN32)
        // cmd /c takes the whole command as one argument; separate
        // quoted args ("echo" "arg-helper-ok") are not an internal
        // command invocation cmd.exe accepts.
        const std::vector<std::string> echoArgs = {"cmd", "/c", "echo arg-helper-ok"};
#else
        const std::vector<std::string> echoArgs = {"printf", "arg-helper-ok"};
#endif
        check(ave::process_observer::runCommandArgs(echoArgs, result, error),
            "runCommandArgs should launch a simple argv-based command");
        if (result.exitCode != 0) {
            std::cerr << "runCommandArgs exitCode=" << result.exitCode
                      << " output=[" << result.mergedOutput << "] error=["
                      << error << "]\n";
        }
        check(result.exitCode == 0,
            "runCommandArgs should preserve successful exit codes");
        check(ave::process_observer::trimOutput(result.mergedOutput) == "arg-helper-ok",
            "runCommandArgs should capture merged stdout/stderr output");
    }

    void testRunCommandArgsSupportsEnvOverrides() {
        ave::process_observer::CommandResult result;
        std::string error;
#if defined(_WIN32)
        const std::vector<std::string> envArgs = {"cmd", "/c", "set"};
#else
        const std::vector<std::string> envArgs = {"env"};
#endif
        check(ave::process_observer::runCommandArgs(
              envArgs,
              {{"AVE_PROCESS_OBSERVER_ARG_ENV", "argv-env-ok"}},
              result,
              error),
            "env-aware runCommandArgs should launch the command");
        if (result.exitCode != 0) {
            std::cerr << "env-aware runCommandArgs exitCode=" << result.exitCode
                      << " output=[" << result.mergedOutput << "] error=["
                      << error << "]\n";
        }
        check(result.exitCode == 0,
            "env-aware runCommandArgs should preserve the exit code");
        check(result.mergedOutput.find("AVE_PROCESS_OBSERVER_ARG_ENV=argv-env-ok") != std::string::npos,
            "env-aware runCommandArgs should apply environment overrides");
    }

void testCommandExitCodesAreNormalized() {
    std::vector<std::string> lines;
    const int rc = ave::process_observer::runObservedCommand(
        kEchoGammaExit7,
        [&](const std::string& line) {
            lines.push_back(line);
        });

    check(rc == 7,
          "runObservedCommand should normalize shell exit codes");
    check(lines.size() == 1 && lines[0] == "gamma",
          "runObservedCommand should preserve stdout when the command exits non-zero");

    int exitCode = -1;
    const auto output = ave::process_observer::captureCommandStdout(
        kEchoDeltaExit9,
        exitCode);
    check(output.has_value(),
          "captureCommandStdout should still capture output when the command exits non-zero");
    check(exitCode == 9,
          "captureCommandStdout should normalize shell exit codes");
    check(ave::process_observer::trimOutput(*output) == "delta",
          "captureCommandStdout should preserve stdout for non-zero exits");
}

void testQuoteShellArgPreventsExpansion() {
    const std::string tricky = "space $HOME `echo nope` 'quoted'";
    int exitCode = -1;
#if defined(_WIN32)
    // cmd.exe echo would print the quotes themselves; for %~i strips
    // them, which round-trips the quoted argument.
    const std::string command =
        "for %i in (" + ave::process_observer::quoteShellArg(tricky) +
        ") do @echo %~i";
#else
    const std::string command =
        "printf '%s' " + ave::process_observer::quoteShellArg(tricky);
#endif
    const auto output = ave::process_observer::captureCommandStdout(
        command, exitCode);

    check(output.has_value(), "quoteShellArg test should capture output");
    check(exitCode == 0, "quoteShellArg test command should succeed");
    check(ave::process_observer::trimOutput(*output) == tricky,
          "quoteShellArg should preserve literal values without shell expansion");
}

void testCountVideoFramesHonorsPreviewLimit() {
    const auto inputPath = prepareTestClip();
    if (inputPath.empty()) {
        return;
    }

    const auto fullCount =
        ave::process_observer::countVideoFrames(inputPath.string(), 0.0);
    const auto previewCount =
        ave::process_observer::countVideoFrames(inputPath.string(), 0.4);

    check(fullCount == 2, "countVideoFrames should report the full clip length");
    check(previewCount == 1, "countVideoFrames should apply preview trimming");

    cleanupArtifacts();
}

void testResolveCommandPathAndSummarizeDiagnostics() {
    const auto emptyPath = ave::process_observer::resolveCommandPath("");
    check(!emptyPath.has_value(),
          "resolveCommandPath should reject empty command names");

    const auto shPath = ave::process_observer::resolveCommandPath(kShellName);
    if (!shPath.has_value()) {
        const char* pathEnv = std::getenv("PATH");
        std::cerr << "resolveCommandPath(" << kShellName << ") failed; PATH=["
                  << (pathEnv != nullptr ? pathEnv : "<unset>") << "]\n";
    }
    check(shPath.has_value(), "resolveCommandPath should find commands from PATH");
    check(!shPath->empty(), "resolved command path should not be empty");
    check(ave::process_observer::summarizeDiagnostics({}) == "",
          "empty diagnostics should summarize to an empty string");
    check(ave::process_observer::summarizeDiagnostics({"first", "last"}) == "last",
          "diagnostic summary should prefer the most recent entry");
}

}  // namespace

int main() {
    testRunObservedCommandSplitsLines();
    testRunObservedCommandSupportsEnvOverrides();
    testCaptureCommandStdoutSupportsEnvOverrides();
    testRunCommandArgsCapturesOutput();
    testRunCommandArgsSupportsEnvOverrides();
    testCommandExitCodesAreNormalized();
    testQuoteShellArgPreventsExpansion();
    testCountVideoFramesHonorsPreviewLimit();
    testResolveCommandPathAndSummarizeDiagnostics();
    return 0;
}
