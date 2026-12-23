#pragma once

// [shell] Small, UI-independent progress contract shared by the
// embedded-asset unpacker, the D3D renderer initialization and the Win32 host.
//
// fraction is a monotonic 0..1 position in the whole interactive startup.
// status is the short Russian headline shown on the splash; detail is a smaller
// secondary line (what exactly is happening right now).
//
// Calls normally arrive on the UI thread (asset unpacking, textures, settle).
// The heavy HLSL compilation runs on a short-lived worker and calls the sink
// from that worker; SplashScreen marshals those updates to the UI thread.

#include <cstddef>

namespace firelight::startup {

class ProgressSink {
public:
    virtual ~ProgressSink() = default;
    virtual void OnProgress(float fraction, const wchar_t* status, const wchar_t* detail) = 0;
};

} // namespace firelight::startup
