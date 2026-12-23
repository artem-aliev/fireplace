#pragma once

// Firelight — static backend policy diagnostic.
//
// These are compile-time product facts, not hardware probe results. Physics is
// always the deterministic JoltPhysics solver on the CPU. Rendering tries a
// hardware Direct3D 11 device first and falls back to Microsoft WARP software
// rendering; the live renderer logs the device actually selected.
//
// This module does not query adapters, load graphics/compute drivers, or read
// environment switches.

#include <string>

namespace firelight::diag {

struct BackendDiag {
    std::string physicsBackend = "JoltPhysics-CPU";
    std::string renderPolicy = "hardware-first-then-D3D11-WARP";
};

// Report the fixed backend policy. Does not initialize D3D or inspect hardware.
BackendDiag DescribeBackend();

// Multi-line human-readable diagnostic block (LF separated, no trailing LF).
std::string BackendReport(const BackendDiag& d);

} // namespace firelight::diag
