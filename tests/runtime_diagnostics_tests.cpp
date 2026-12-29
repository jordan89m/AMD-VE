#include <cstdlib>
#include <iostream>

#include "ave/runtime_diagnostics.hpp"
#include "ave/platform.hpp"

namespace {

void check(const bool condition, const char* message) {
    if (condition) {
        return;
    }
    std::cerr << "runtime_diagnostics_tests failed: " << message << '\n';
    std::abort();
}

void testMigraphxReadyReport() {
    ave::AmdRuntimeSnapshot snapshot;
    snapshot.rocmRoot = "/opt/rocm";
    snapshot.rocmRootPresent = true;
    snapshot.kfdDevicePresent = true;
    snapshot.kfdAccessible = true;
    snapshot.rocminfoPresent = true;
    snapshot.hipInfoPresent = true;
    snapshot.migraphxDriverPresent = true;
    snapshot.migraphxLibraryPresent = true;
    snapshot.onnxruntimeLibraryPresent = true;
    snapshot.onnxruntimeRocmProviderPresent = true;
    snapshot.hipRuntimePresent = true;
    snapshot.vulkanLoaderPresent = true;
    snapshot.ncnnRuntimePresent = true;

    const auto report = ave::buildRuntimeDiagnosticsReport(snapshot);
    check(report.migraphxReady, "fully provisioned ROCm snapshot should be migraphx ready");
    check(report.rocmHipFallbackReady,
          "fully provisioned ROCm snapshot should keep ROCm/HIP fallback ready too");
    check(report.ncnnFallbackReady, "vulkan-ready snapshot should also keep ncnn fallback ready");
#if defined(_WIN32)
    // The ROCm/MiGraphX summary is Linux-only on Windows by design.
    check(report.summary().find("Linux-only") != std::string::npos,
          "Windows summary should say ROCm/MiGraphX diagnostics are Linux-only");
    check(report.summary().find("DirectML") != std::string::npos,
          "Windows summary should mention the DirectML path");
#else
    check(report.summary().find("preferred AMD execution path") != std::string::npos,
          "ready summary should mention preferred AMD execution path");
#endif
}

void testRocmHipFallbackReadyReport() {
    ave::AmdRuntimeSnapshot snapshot;
    snapshot.rocmRoot = "/opt/rocm";
    snapshot.rocmRootPresent = true;
    snapshot.kfdDevicePresent = true;
    snapshot.kfdAccessible = true;
    snapshot.rocminfoPresent = true;
    snapshot.hipInfoPresent = true;
    snapshot.migraphxDriverPresent = false;
    snapshot.migraphxLibraryPresent = false;
    snapshot.onnxruntimeLibraryPresent = true;
    snapshot.onnxruntimeRocmProviderPresent = true;
    snapshot.hipRuntimePresent = true;
    snapshot.vulkanLoaderPresent = false;
    snapshot.ncnnRuntimePresent = false;

    const auto report = ave::buildRuntimeDiagnosticsReport(snapshot);
    check(!report.migraphxReady, "MiGraphX should remain unavailable in fallback-only snapshot");
    check(report.rocmHipFallbackReady,
          "ROCm/HIP fallback should be marked ready when ONNX Runtime ROCm is present");
#if defined(_WIN32)
    check(report.summary().find("DirectML") != std::string::npos,
          "Windows summary should mention the DirectML path");
#else
    check(report.summary().find("ROCm/HIP fallback") != std::string::npos,
          "fallback summary should mention ROCm/HIP fallback");
#endif
}

void testFallbackReportIncludesRemediation() {
    ave::AmdRuntimeSnapshot snapshot;
    snapshot.rocmRoot = "/missing/rocm";
    snapshot.rocmRootPresent = false;
    snapshot.kfdDevicePresent = true;
    snapshot.kfdAccessible = false;
    snapshot.rocminfoPresent = false;
    snapshot.hipInfoPresent = false;
    snapshot.migraphxDriverPresent = false;
    snapshot.migraphxLibraryPresent = false;
    snapshot.hipRuntimePresent = false;
    snapshot.vulkanLoaderPresent = true;
    snapshot.ncnnRuntimePresent = true;

    const auto report = ave::buildRuntimeDiagnosticsReport(snapshot);
    check(!report.migraphxReady, "incomplete snapshot should not mark migraphx ready");
    check(report.ncnnFallbackReady, "vulkan fallback should still be marked ready");
    const std::string detailed = report.detailedText();
    check(detailed.find("Fix: Install ROCm") != std::string::npos,
          "detailed report should include remediation text");
    check(detailed.find("Fallback rationale:") != std::string::npos,
          "detailed report should include fallback rationale");
}

void testStatusToString() {
    check(ave::toString(ave::RuntimeDiagnosticStatus::Ok) == "ok",
          "ok status string mismatch");
    check(ave::toString(ave::RuntimeDiagnosticStatus::Warning) == "warning",
          "warning status string mismatch");
    check(ave::toString(ave::RuntimeDiagnosticStatus::Error) == "error",
          "error status string mismatch");
}

void testSharedGpuArchProbeRespectsEnvironmentOverride() {
    ave::platform::setEnv("HSA_OVERRIDE_GFX_VERSION", "gfx1101:test");
    check(ave::detectAmdGpuArch() == "gfx1101:test",
          "shared GPU arch probe should honor the HSA override before probing runtime tools");
}

void testPreferredAmdDeviceIndexFromEnvironment() {
    ave::platform::unsetEnv("AVE_MIGRAPHX_DEVICE_INDEX");
    ave::platform::setEnv("AVE_GPU_INDEX", "3");
    check(ave::preferredAmdDeviceIndexFromEnv().has_value(),
          "shared AMD device selection should parse AVE_GPU_INDEX");
    check(*ave::preferredAmdDeviceIndexFromEnv() == 3,
          "shared AMD device selection should use AVE_GPU_INDEX when no explicit MiGraphX index is set");
}

}  // namespace

int main() {
    testSharedGpuArchProbeRespectsEnvironmentOverride();
    testPreferredAmdDeviceIndexFromEnvironment();
    testMigraphxReadyReport();
      testRocmHipFallbackReadyReport();
    testFallbackReportIncludesRemediation();
    testStatusToString();
    return 0;
}
