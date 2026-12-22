#pragma once

// Firelight Stage VII-portable — physics backend diagnostic.
//
// The deterministic JoltPhysics rigid-body solver is the ONLY physics backend
// in this build and it runs on the CPU.  There is no CUDA solver to select.
// ProbeBackend() only reports whether an NVIDIA CUDA driver is detectable, so
// the application can truthfully state "CUDA unavailable -> running on CPU"
// (or "CUDA detected but unused -> running on CPU").  nvcuda.dll is loaded
// lazily and never linked; its absence can never prevent the game from starting.

#include <string>

namespace firelight::diag {

struct BackendDiag {
    std::string physicsBackend = "JoltPhysics-CPU";
    std::string cudaProbe = "unavailable";   // "unavailable" | "detected-unused"
    std::string cudaReason;
    int cuInitResult = -1;
    int cudaDeviceCount = 0;
    bool forceNoCuda = false;
    bool cudaDriverLoaded = false;
    bool cudaAccelerationImplemented = false;
    bool continueOnCpu = true;
};

// FIRELIGHT_FORCE_NO_CUDA=1 (or any non-empty value other than "0") skips the
// probe and reports CUDA unavailable -> CPU fallback for deterministic QA.
BackendDiag ProbeBackend();

// Multi-line human-readable diagnostic block (LF separated, no trailing LF).
std::string BackendReport(const BackendDiag& d);

} // namespace firelight::diag
