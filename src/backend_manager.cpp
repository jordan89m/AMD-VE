#include "ave/backend_manager.hpp"

#include <iostream>
#include <memory>
#include <sstream>

#include "ave/backends/directml_backend.hpp"
#include "ave/backends/glsl_shader_backend.hpp"
#include "ave/backends/migraphx_backend.hpp"
#include "ave/backends/ncnn_vulkan_backend.hpp"
#include "ave/backends/rocm_hip_backend.hpp"
#include "ave/backends/vapoursynth_backend.hpp"
#include "ave/backends/vulkan_compute_backend.hpp"
#include "ave/interop_bridge.hpp"
#include "ave/runtime_diagnostics.hpp"

namespace ave {

std::vector<BackendInfo> BackendManager::probeBackends() const {
    std::vector<BackendInfo> infos;

    {
        MiGraphXBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::MiGraphX, backend.name(), ok, detail});
    }

    {
        RocmHipBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::RocmHip, backend.name(), ok, detail});
    }

    {
        DirectMlBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::DirectMl, backend.name(), ok, detail});
    }

    {
        VulkanComputeBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::VulkanCompute, backend.name(), ok, detail});
    }

    {
        NcnnVulkanBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::NcnnVulkan, backend.name(), ok, detail});
    }

    {
        VapourSynthBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::VapourSynth, backend.name(), ok, detail});
    }

    {
        GlslShaderBackend backend;
        std::string detail;
        const bool ok = backend.isAvailable(detail);
        infos.push_back(BackendInfo{BackendType::GlslShader, backend.name(), ok, detail});
    }

    return infos;
}

RuntimeDiagnosticsReport BackendManager::runtimeDiagnostics() const {
    return collectRuntimeDiagnostics();
}

std::unique_ptr<IAcceleratorBackend> BackendManager::createBackend(BackendType requested,
                                                                    std::string& selectionSummary) const {
    const RuntimeDiagnosticsReport diagnostics = runtimeDiagnostics();
    auto selectMigraphx = [&selectionSummary]() -> std::unique_ptr<IAcceleratorBackend> {
        selectionSummary = "Selected MiGraphX (ROCm).";
        InteropBridge bridge;
        std::string bridgeReason;
        const bool bridgeUp = bridge.isAvailable(bridgeReason);
        std::cout << "[backend-manager] interop-bridge: "
                  << (bridgeUp ? "GPU interop available" : bridgeReason)
                  << std::endl;
        return std::make_unique<MiGraphXBackend>();
    };

    auto selectRocmHip = [&selectionSummary]() -> std::unique_ptr<IAcceleratorBackend> {
        selectionSummary = "Selected ROCm/HIP (ONNX Runtime).";
        return std::make_unique<RocmHipBackend>();
    };

    auto selectDirectMl = [&selectionSummary]() -> std::unique_ptr<IAcceleratorBackend> {
        selectionSummary = "Selected DirectML (ONNX Runtime).";
        return std::make_unique<DirectMlBackend>();
    };

    if (requested == BackendType::MiGraphX) {
        MiGraphXBackend migraphx;
        std::string reason;
        if (migraphx.isAvailable(reason)) {
            return selectMigraphx();
        }
        selectionSummary = "MiGraphX explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::VulkanCompute) {
        VulkanComputeBackend vkCompute;
        std::string reason;
        if (vkCompute.isAvailable(reason)) {
            selectionSummary = "Selected Vulkan Compute.";
            return std::make_unique<VulkanComputeBackend>();
        }
        selectionSummary = "Vulkan Compute explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::RocmHip) {
        RocmHipBackend rocmHip;
        std::string reason;
        if (rocmHip.isAvailable(reason)) {
            return selectRocmHip();
        }
        selectionSummary = "ROCm/HIP explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::DirectMl) {
        DirectMlBackend directMl;
        std::string reason;
        if (directMl.isAvailable(reason)) {
            return selectDirectMl();
        }
        selectionSummary = "DirectML explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::NcnnVulkan) {
        NcnnVulkanBackend ncnn;
        std::string reason;
        if (ncnn.isAvailable(reason)) {
            selectionSummary = "Selected NCNN Vulkan.";
            return std::make_unique<NcnnVulkanBackend>();
        }
        selectionSummary = "NCNN Vulkan explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::VapourSynth) {
        VapourSynthBackend vs;
        std::string reason;
        if (vs.isAvailable(reason)) {
            selectionSummary = "Selected VapourSynth.";
            return std::make_unique<VapourSynthBackend>();
        }
        selectionSummary = "VapourSynth explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::GlslShader) {
        GlslShaderBackend glsl;
        std::string reason;
        if (glsl.isAvailable(reason)) {
            selectionSummary = "Selected GLSL Shader.";
            return std::make_unique<GlslShaderBackend>();
        }
        selectionSummary = "GLSL Shader explicitly requested but unavailable: " + reason;
        return nullptr;
    }

    if (requested == BackendType::Auto) {
        // Auto order follows the platform's inference stack: MiGraphX
        // first when compiled in and available (Linux, or Windows
        // builds against a Windows ROCm install), then DirectML on
        // Windows / ROCm-HIP on Linux, then the Vulkan paths.
        struct Candidate {
            BackendType type;
            const char* label;
        };
#if defined(_WIN32)
        const Candidate candidates[] = {
            {BackendType::MiGraphX, "MiGraphX"},
            {BackendType::DirectMl, "DirectML"},
            {BackendType::VulkanCompute, "Vulkan Compute"},
            {BackendType::NcnnVulkan, "NCNN Vulkan"},
        };
#else
        const Candidate candidates[] = {
            {BackendType::MiGraphX, "MiGraphX"},
            {BackendType::RocmHip, "ROCm/HIP"},
            {BackendType::VulkanCompute, "Vulkan Compute"},
            {BackendType::NcnnVulkan, "NCNN Vulkan"},
        };
#endif
        std::ostringstream unavailable;
        for (const Candidate& candidate : candidates) {
            std::unique_ptr<IAcceleratorBackend> backend;
            switch (candidate.type) {
                case BackendType::MiGraphX:
                    backend = std::make_unique<MiGraphXBackend>();
                    break;
                case BackendType::RocmHip:
                    backend = std::make_unique<RocmHipBackend>();
                    break;
                case BackendType::DirectMl:
                    backend = std::make_unique<DirectMlBackend>();
                    break;
                case BackendType::VulkanCompute:
                    backend = std::make_unique<VulkanComputeBackend>();
                    break;
                case BackendType::NcnnVulkan:
                    backend = std::make_unique<NcnnVulkanBackend>();
                    break;
                default:
                    break;
            }
            if (backend == nullptr) {
                continue;
            }
            std::string reason;
            if (backend->isAvailable(reason)) {
                if (candidate.type == BackendType::MiGraphX) {
                    return selectMigraphx();
                }
                if (candidate.type == BackendType::RocmHip) {
                    if (!unavailable.str().empty()) {
                        selectionSummary = unavailable.str()
                            + "Falling back to ROCm/HIP (ONNX Runtime).";
                        if (!diagnostics.migraphxReady) {
                            selectionSummary += " Runtime diagnostics: "
                                + diagnostics.summary();
                        }
                        return backend;
                    }
                    return selectRocmHip();
                }
                if (candidate.type == BackendType::DirectMl
                    && unavailable.str().empty()) {
                    return selectDirectMl();
                }
                selectionSummary = unavailable.str() + "Falling back to "
                    + candidate.label + ".";
#if !defined(_WIN32)
                if (!diagnostics.migraphxReady) {
                    selectionSummary += " Runtime diagnostics: "
                        + diagnostics.summary();
                }
#endif
                return backend;
            }
            unavailable << candidate.label << " unavailable: " << reason << ' ';
        }

        std::ostringstream os;
        os << "No supported AMD backend is available. " << unavailable.str();
        if (!diagnostics.checks.empty()) {
            os << "| Runtime diagnostics: " << diagnostics.summary();
        }
        selectionSummary = os.str();
        return nullptr;
    }

    selectionSummary = "Unsupported backend request.";
    return nullptr;
}

}  // namespace ave
