#pragma once

#include <memory>
#include <string>

#include "ave/backend.hpp"

namespace ave {

// ONNX Runtime DirectML backend: the Windows counterpart of the
// ROCm/HIP ONNX Runtime backend. Both share one implementation
// (src/backends/rocm_hip_backend.cpp) parameterized by execution
// provider; DirectML is what gives AMD GPUs a first-class ONNX
// inference path on Windows, where MiGraphX/ROCm are unavailable.
class DirectMlBackend final : public IAcceleratorBackend {
  public:
    DirectMlBackend();
    ~DirectMlBackend() override;

    BackendType type() const override;
    std::string name() const override;
    bool isAvailable(std::string& reason) const override;
    bool initialize(std::string& error) override;
    StageResult runStage(const EnhancementStage& stage, std::string& error) override;
    StageResult processVideoFile(
        const EnhancementStage& stage,
        const std::string& inputVideo,
        const std::string& outputVideo,
        const FrameProgressCb& progressCb,
        std::string& error,
        const ProcessVideoOptions& opts = {}) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ave
