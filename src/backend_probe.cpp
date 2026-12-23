// Firelight — static backend policy diagnostic. No hardware or driver probing.
#include "backend_probe.h"

namespace firelight::diag {

BackendDiag DescribeBackend() {
    return BackendDiag{};
}

std::string BackendReport(const BackendDiag& d) {
    std::string s;
    s += "backend: physics=" + d.physicsBackend + " active_physics=" + d.physicsBackend + " render-policy=" + d.renderPolicy;
    s += "\nbackend: note=\"Physics is always JoltPhysics-CPU. Rendering uses hardware D3D11 when available and falls back to Microsoft WARP software rendering.\"";
    return s;
}

} // namespace firelight::diag
