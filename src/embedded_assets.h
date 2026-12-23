#pragma once

// Firelight portable — embedded runtime assets.
//
// The shipping Firelight.exe carries one RCDATA archive (resource id 101) with
// every runtime shader / model / texture.  PrepareEmbeddedAssets() validates the
// archive and unpacks it into a content-addressed, versioned cache directory:
//
//     %LOCALAPPDATA%\Firelight\cache\<pack-sha256 first 32 hex>
//         src\*.hlsl
//         assets\splitwood\models\**
//         assets\log_model\**
//         .complete                    (written last; contains the full pack sha256)
//
// Nothing is ever written next to the executable.  If LOCALAPPDATA is missing
// or unusable the same layout is unpacked under the Windows temp directory.
// An explicit FIRELIGHT_ASSET_DIR=<dir> uses an already-unpacked/modified tree
// with the layout above instead of the embedded archive (no cache writes).

#include <string>

#include "startup_progress.h"

namespace firelight::embedded {

struct AssetPrepareResult {
    bool ok = false;
    bool overrideMode = false;
    bool cacheReused = false;
    bool extracted = false;
    std::wstring assetRoot;       // directory containing "src" and "assets"
    std::wstring cacheBase;       // <root>/Firelight/cache (embedded mode)
    std::wstring cacheDir;        // <cacheBase>/<pack sha256 first 32 hex>
    std::wstring packSha256;      // 64 lowercase hex chars of the embedded archive
    std::wstring mode;            // "embedded" | "override"
    std::wstring cacheState;      // "fresh" | "reuse" | "n/a"
    std::wstring failureReason;   // populated when ok == false
    unsigned fileCount = 0;
    unsigned long long totalBytes = 0;
    double elapsedMs = 0.0;
};

// Loads/validates the embedded pack and makes the runtime assets available.
// Never throws; fatal problems are returned in failureReason.
// [shell] An optional sink receives UI progress during verification /
// unpacking (fractions 0.01..0.10 of the whole interactive startup).
AssetPrepareResult PrepareEmbeddedAssets(firelight::startup::ProgressSink* progress = nullptr);

const wchar_t* PackSha256Hex();
unsigned PackFileCount();
unsigned long long PackPayloadBytes();

} // namespace firelight::embedded
