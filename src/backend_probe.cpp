// Firelight Stage VII-portable — truth-in-advertising CUDA probe (report only).
#include "backend_probe.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <string>

namespace firelight::diag {
namespace {

std::string Win32Text(DWORD e) {
    char* msg = nullptr;
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, e, 0, (LPSTR)&msg, 0, nullptr);
    std::string s = (n && msg) ? std::string(msg, n) : std::string("unknown error");
    if (msg) LocalFree(msg);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s;
}

bool EnvTruthy(const char* name) {
    const char* v = std::getenv(name);
    if (!v || !*v) return false;
    return std::strcmp(v, "0") != 0;
}

} // namespace

BackendDiag ProbeBackend() {
    BackendDiag d;
    d.physicsBackend = "JoltPhysics-CPU";
    d.cudaAccelerationImplemented = false;
    d.continueOnCpu = true;
    d.forceNoCuda = EnvTruthy("FIRELIGHT_FORCE_NO_CUDA");

    if (d.forceNoCuda) {
        d.cudaProbe = "unavailable";
        d.cudaReason = "forced: FIRELIGHT_FORCE_NO_CUDA is set; CUDA probe skipped; running on CPU physics backend (JoltPhysics-CPU)";
        return d;
    }

    HMODULE nvcuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!nvcuda) nvcuda = LoadLibraryW(L"nvcuda.dll");
    if (!nvcuda) {
        const DWORD e = GetLastError();
        d.cudaProbe = "unavailable";
        d.cudaReason = "nvcuda.dll not found (Win32 error " + std::to_string((unsigned long)e) + ": " + Win32Text(e) +
                       "); CUDA is not available - continuing on CPU physics backend (JoltPhysics-CPU)";
        return d;
    }
    d.cudaDriverLoaded = true;

    using CuInitFn = int (__stdcall*)(unsigned int);
    using CuDeviceGetCountFn = int (__stdcall*)(int*);
    CuInitFn cuInit = reinterpret_cast<CuInitFn>(reinterpret_cast<void*>(GetProcAddress(nvcuda, "cuInit")));
    CuDeviceGetCountFn cuDeviceGetCount = reinterpret_cast<CuDeviceGetCountFn>(reinterpret_cast<void*>(GetProcAddress(nvcuda, "cuDeviceGetCount")));
    if (!cuInit || !cuDeviceGetCount) {
        d.cudaProbe = "unavailable";
        d.cudaReason = "nvcuda.dll loaded but cuInit/cuDeviceGetCount entry points are missing; CUDA is not usable - continuing on CPU physics backend";
        FreeLibrary(nvcuda);
        return d;
    }

    const int rc = cuInit(0);
    d.cuInitResult = rc;
    if (rc != 0) {
        // 100 = CUDA_ERROR_NO_DEVICE, 35 = CUDA_ERROR_INSUFFICIENT_DRIVER, 3 = CUDA_ERROR_NOT_INITIALIZED.
        d.cudaProbe = "unavailable";
        d.cudaReason = "CUDA driver library present but cuInit() returned " + std::to_string(rc) +
                       " (no usable CUDA device) - continuing on CPU physics backend (JoltPhysics-CPU)";
        FreeLibrary(nvcuda);
        return d;
    }
    int count = 0;
    const int rc2 = cuDeviceGetCount(&count);
    if (rc2 != 0 || count <= 0) {
        d.cudaProbe = "unavailable";
        d.cudaReason = "cuInit() succeeded but cuDeviceGetCount() returned rc=" + std::to_string(rc2) + ", count=" + std::to_string(count) +
                       " (no compatible CUDA device) - continuing on CPU physics backend (JoltPhysics-CPU)";
        FreeLibrary(nvcuda);
        return d;
    }
    d.cudaDeviceCount = count;
    d.cudaProbe = "detected-unused";
    d.cudaReason = "CUDA driver usable (cuInit=0, cuDeviceGetCount=" + std::to_string(count) +
                   "); CUDA detected but NOT used: this build has no CUDA physics/rendering backend - JoltPhysics-CPU remains the active physics backend";
    FreeLibrary(nvcuda);
    return d;
}

std::string BackendReport(const BackendDiag& d) {
    std::string s;
    s += "backend: physics=" + d.physicsBackend + " cuda=" + d.cudaProbe + " cuda_used=0 physics_cuda_implemented=0 active_physics=" + d.physicsBackend + " continue_on_cpu=" + (d.continueOnCpu ? "1" : "0");
    s += "\nbackend: cuda-detail=\"" + d.cudaReason + "\"";
    s += "\nbackend: note=\"JoltPhysics static CPU solver is always active; no CUDA acceleration exists in this build. CUDA absence or presence cannot change the physics path.\"";
    return s;
}

} // namespace firelight::diag
