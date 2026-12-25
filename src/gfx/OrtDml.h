// SPDX-License-Identifier: GPL-3.0-only
// The one ONNX Runtime + DirectML of the process, loaded by RifeDmlBackend.cpp.
#pragma once
#ifdef VEYRA_HAS_RIFE_DML
#include <d3d12.h>
#include <DirectML.h>
#include <onnxruntime_c_api.h>
#include <dml_provider_factory.h>
#include <string>
namespace veyra::gfx {
struct OrtDmlRuntime {
    const OrtApi* api = nullptr;
    const OrtDmlApi* dml = nullptr;
    OrtEnv* env = nullptr;
    decltype(&DMLCreateDevice) createDevice = nullptr;
    std::string error;
};
OrtDmlRuntime ortDmlRuntime();
}
#endif
namespace veyra::gfx { bool ortDmlInstalled(); }
