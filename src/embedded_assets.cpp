// Firelight portable — embedded asset archive reader / unpacker.
// Self-contained: no third-party libraries, no additional DLL imports (CNG is
// deliberately not used; SHA-256 below is a plain implementation).
#include "embedded_assets.h"
#include "embedded_pack_id.h"
#include "i18n.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace firelight::embedded {

namespace i18n = firelight::i18n;
namespace {

constexpr char kMagic[8] = { 'F', 'L', 'P', 'A', 'K', '1', '\r', '\n' };
constexpr uint32_t kFormatVersion = 1;
constexpr unsigned kMaxEntries = 4096;
constexpr size_t kMaxRelPath = 240;
constexpr uint64_t kMaxPackBytes = 512ull * 1024ull * 1024ull;
constexpr wchar_t kCompleteMarker[] = L".complete";
constexpr wchar_t kBackslash = L'\\';

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4), incremental.
// ---------------------------------------------------------------------------
struct Sha256 {
    uint32_t h[8];
    uint64_t total = 0;
    uint8_t buf[64];
    size_t buflen = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void init() {
        h[0] = 0x6a09e667u; h[1] = 0xbb67ae85u; h[2] = 0x3c6ef372u; h[3] = 0xa54ff53au;
        h[4] = 0x510e527fu; h[5] = 0x9b05688cu; h[6] = 0x1f83d9abu; h[7] = 0x5be0cd19u;
        total = 0; buflen = 0;
    }

    void block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const void* data, size_t n) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        total += (uint64_t)n;
        while (n > 0) {
            if (buflen == 0 && n >= 64) { block(p); p += 64; n -= 64; continue; }
            const size_t take = std::min(n, (size_t)64 - buflen);
            std::memcpy(buf + buflen, p, take);
            buflen += take; p += take; n -= take;
            if (buflen == 64) { block(buf); buflen = 0; }
        }
    }

    void final(uint8_t out[32]) {
        const uint64_t bits = total * 8ull;
        uint8_t pad[72];
        std::memset(pad, 0, sizeof(pad));
        pad[0] = 0x80;
        const size_t padLen = (buflen < 56) ? (56 - buflen) : (120 - buflen);
        update(pad, padLen);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = (uint8_t)(bits >> (56 - 8 * i));
        update(len, 8);
        for (int i = 0; i < 8; ++i) {
            out[4 * i] = (uint8_t)(h[i] >> 24); out[4 * i + 1] = (uint8_t)(h[i] >> 16);
            out[4 * i + 2] = (uint8_t)(h[i] >> 8); out[4 * i + 3] = (uint8_t)(h[i]);
        }
    }
};

std::string HexLower(const uint8_t* d, size_t n) {
    static const char* kHex = "0123456789abcdef";
    std::string s;
    s.resize(n * 2);
    for (size_t i = 0; i < n; ++i) { s[2 * i] = kHex[d[i] >> 4]; s[2 * i + 1] = kHex[d[i] & 15]; }
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string NarrowUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Win32ErrorText(DWORD e) {
    char* msg = nullptr;
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, e, 0, (LPSTR)&msg, 0, nullptr);
    std::string s = (n && msg) ? std::string(msg, n) : std::string();
    if (msg) LocalFree(msg);
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '.')) s.pop_back();
    if (s.empty()) s = "unknown error";
    return s + " (Win32 " + std::to_string((unsigned long)e) + ")";
}

double QpcMs() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return freq.QuadPart ? (double)c.QuadPart * 1000.0 / (double)freq.QuadPart : 0.0;
}

// ---------------------------------------------------------------------------
// Path helpers.  Win32/filesystem calls use extended-length ("\\?\") paths.
// ---------------------------------------------------------------------------
std::wstring JoinWin(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + kBackslash + b;
}

std::wstring Extended(const std::wstring& p) {
    if (p.rfind(L"\\\\?\\", 0) == 0) return p;
    if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    return L"\\\\?\\" + p;
}

std::wstring ParentWin(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    if (k == std::wstring::npos) return {};
    if (k == 2 && p.size() > 2 && p[1] == L':') return p.substr(0, k + 1);
    return p.substr(0, k);
}

std::wstring RelW(const std::string& rel) {
    std::wstring w = Widen(rel);
    for (wchar_t& c : w) if (c == L'/') c = kBackslash;
    return w;
}

bool IsAbsoluteWin(const std::wstring& p) {
    if (p.size() >= 3 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return true;
    if (p.size() >= 3 && p[0] == L'\\' && p[1] == L'\\') return true;   // UNC
    return false;
}

bool IsRegularFile(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(Extended(path).c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(Extended(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool RemoveTree(const std::wstring& path) {
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(Extended(path)), ec);
    return !ec;
}

std::wstring EnvW(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring s((size_t)n, L'\0');
    const DWORD m = GetEnvironmentVariableW(name, &s[0], n);
    if (m == 0 || m >= n) return {};
    s.resize((size_t)m);
    return s;
}

// ---------------------------------------------------------------------------
// Archive parsing (all bounds are checked; every path is whitelisted).
// ---------------------------------------------------------------------------
struct Entry {
    std::string rel;
    uint64_t offset = 0;
    uint64_t size = 0;
    uint8_t sha[32] = {};
};

struct PackView {
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint64_t payloadOffset = 0;
    uint64_t payloadSize = 0;
    std::vector<Entry> entries;
};

uint32_t RdU32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint64_t RdU64(const uint8_t* p) {
    return (uint64_t)RdU32(p) | ((uint64_t)RdU32(p + 4) << 32);
}

// Only ASCII letters/digits/underscore/dash/dot inside slash-separated
// components; no leading/trailing slash, no empty/dot/dotdot component, no
// backslash, no drive colon.  This is a whitelist, not a blacklist.
bool SafeRelPath(const std::string& p) {
    if (p.empty() || p.size() > kMaxRelPath) return false;
    if (p.front() == '/' || p.back() == '/') return false;
    size_t start = 0;
    while (start <= p.size()) {
        const size_t slash = p.find('/', start);
        const size_t end = (slash == std::string::npos) ? p.size() : slash;
        if (end == start) return false;
        if (end - start > 120) return false;
        if (end - start == 1 && p[start] == '.') return false;
        if (end - start == 2 && p[start] == '.' && p[start + 1] == '.') return false;
        for (size_t i = start; i < end; ++i) {
            const unsigned char c = (unsigned char)p[i];
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            if (!ok) return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool ParsePack(const uint8_t* data, size_t size, PackView& out, std::string& err) {
    if (!data || size < 32) { err = "archive too small"; return false; }
    if (std::memcmp(data, kMagic, 8) != 0) { err = "bad archive magic"; return false; }
    const uint32_t version = RdU32(data + 8);
    const uint32_t count = RdU32(data + 12);
    const uint64_t payloadSize = RdU64(data + 16);
    const uint64_t payloadOffset = RdU64(data + 24);
    if (version != kFormatVersion) { err = "unsupported archive version " + std::to_string(version); return false; }
    if (count == 0 || count > kMaxEntries) { err = "bad archive entry count " + std::to_string(count); return false; }
    if (payloadOffset < 32 || payloadOffset > size) { err = "bad payload offset"; return false; }
    if (payloadSize > kMaxPackBytes || payloadOffset + payloadSize > (uint64_t)size) { err = "payload larger than embedded resource"; return false; }
    if (payloadOffset + payloadSize != (uint64_t)size) { err = "archive size mismatch (trailing or missing payload bytes)"; return false; }

    PackView v;
    v.data = data; v.size = size; v.payloadOffset = payloadOffset; v.payloadSize = payloadSize;
    v.entries.reserve(count);
    size_t cursor = 32;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (cursor + 4 > (size_t)payloadOffset) { err = "table truncated (path length)"; return false; }
        const uint32_t pathLen = RdU32(data + cursor); cursor += 4;
        if (pathLen == 0 || pathLen > kMaxRelPath) { err = "bad path length in entry " + std::to_string(i); return false; }
        if (cursor + 8 + 8 + 32 + (size_t)pathLen > (size_t)payloadOffset) { err = "table truncated (entry " + std::to_string(i) + ")"; return false; }
        Entry e;
        e.offset = RdU64(data + cursor); cursor += 8;
        e.size = RdU64(data + cursor); cursor += 8;
        std::memcpy(e.sha, data + cursor, 32); cursor += 32;
        e.rel.assign(reinterpret_cast<const char*>(data + cursor), pathLen); cursor += pathLen;
        if (!SafeRelPath(e.rel)) { err = "unsafe relative path in embedded archive: \"" + e.rel + "\""; return false; }
        if (e.offset != sum) { err = "non-contiguous offset for " + e.rel; return false; }
        if (e.size > payloadSize || e.offset > payloadSize - e.size) { err = "entry out of payload bounds: " + e.rel; return false; }
        for (const Entry& prev : v.entries) if (prev.rel == e.rel) { err = "duplicate entry: " + e.rel; return false; }
        sum += e.size;
        v.entries.push_back(std::move(e));
    }
    if (sum != payloadSize) { err = "payload size does not match entry table"; return false; }
    out = std::move(v);
    return true;
}

bool LoadPack(PackView& view, std::string& err) {
    HMODULE mod = GetModuleHandleW(nullptr);
    const HRSRC hr = FindResourceW(mod, MAKEINTRESOURCEW(FIRELIGHT_PACK_RESOURCE_ID), RT_RCDATA);
    if (!hr) { err = "embedded RCDATA resource " + std::to_string((unsigned)FIRELIGHT_PACK_RESOURCE_ID) + " not found (Win32 error " + std::to_string((unsigned long)GetLastError()) + ")"; return false; }
    const DWORD sz = SizeofResource(mod, hr);
    if (sz == 0) { err = "embedded RCDATA resource is empty"; return false; }
    const HGLOBAL hg = LoadResource(mod, hr);
    if (!hg) { err = "LoadResource failed (Win32 error " + std::to_string((unsigned long)GetLastError()) + ")"; return false; }
    const void* ptr = LockResource(hg);
    if (!ptr) { err = "LockResource failed"; return false; }
    if ((uint64_t)sz > kMaxPackBytes) { err = "embedded resource is implausibly large"; return false; }
    return ParsePack(static_cast<const uint8_t*>(ptr), (size_t)sz, view, err);
}

// ---------------------------------------------------------------------------
// Cache verification and extraction.
// ---------------------------------------------------------------------------
bool ReadMarker(const std::wstring& markerPath, std::string& out) {
    HANDLE h = CreateFileW(Extended(markerPath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[160];
    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(h);
    if (!ok || got == 0) return false;
    out.assign(buf, got);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return true;
}

bool HashFileMatches(const std::wstring& path, uint64_t expectedSize, const uint8_t expected[32], std::string& why) {
    HANDLE h = CreateFileW(Extended(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { why = "cannot open cached file: " + Win32ErrorText(GetLastError()); return false; }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li)) { why = "GetFileSizeEx failed: " + Win32ErrorText(GetLastError()); CloseHandle(h); return false; }
    if ((uint64_t)li.QuadPart != expectedSize) { why = "cached file has wrong size"; CloseHandle(h); return false; }
    Sha256 sha; sha.init();
    std::vector<uint8_t> buf(1u << 20);
    uint64_t done = 0;
    bool ok = true;
    while (done < expectedSize) {
        DWORD got = 0;
        const DWORD want = (DWORD)std::min<uint64_t>(buf.size(), expectedSize - done);
        if (!ReadFile(h, buf.data(), want, &got, nullptr) || got == 0) { why = "ReadFile failed while verifying cache: " + Win32ErrorText(GetLastError()); ok = false; break; }
        sha.update(buf.data(), got);
        done += got;
    }
    CloseHandle(h);
    if (!ok) return false;
    uint8_t digest[32];
    sha.final(digest);
    if (std::memcmp(digest, expected, 32) != 0) { why = "cached file SHA-256 mismatch"; return false; }
    return true;
}

bool VerifyCacheDir(const std::wstring& finalDir, const PackView& view, const std::string& packSha, std::string& why,
                    firelight::startup::ProgressSink* progress = nullptr) {
    std::string marker;
    if (!ReadMarker(JoinWin(finalDir, kCompleteMarker), marker)) { why = "cache dir has no .complete marker"; return false; }
    if (marker != packSha) { why = "cache dir .complete marker belongs to a different pack"; return false; }
    for (size_t i = 0; i < view.entries.size(); ++i) {
        const Entry& e = view.entries[i];
        if (progress && (i % 3 == 0 || i + 1 == view.entries.size())) {
            wchar_t detail[96];
            swprintf_s(detail, i18n::T(i18n::StrId::ProgCachedFilesDetail), i + 1, view.entries.size());
            progress->OnProgress(0.014f + 0.078f * (float)i / (float)view.entries.size(), i18n::T(i18n::StrId::ProgCheckingResources), detail);
        }
        const std::wstring dest = JoinWin(finalDir, RelW(e.rel));
        if (!IsRegularFile(dest)) { why = "cached file missing: " + e.rel; return false; }
        std::string perWhy;
        if (!HashFileMatches(dest, e.size, e.sha, perWhy)) { why = e.rel + ": " + perWhy; return false; }
    }
    return true;
}

bool WriteAll(HANDLE h, const uint8_t* p, size_t n, DWORD& e) {
    while (n > 0) {
        const DWORD want = (DWORD)std::min<size_t>(n, 1u << 20);
        DWORD wrote = 0;
        if (!WriteFile(h, p, want, &wrote, nullptr)) { e = GetLastError(); return false; }
        if (wrote != want) { e = ERROR_WRITE_FAULT; return false; }
        p += wrote; n -= wrote;
    }
    return true;
}

bool ExtractAllTo(const std::wstring& stagingDir, const PackView& view, const std::string& packSha, std::string& err,
                  firelight::startup::ProgressSink* progress = nullptr) {
    const uint8_t* payload = view.data + (size_t)view.payloadOffset;
    for (size_t i = 0; i < view.entries.size(); ++i) {
        const Entry& e = view.entries[i];
        if (progress) {
            wchar_t detail[96];
            swprintf_s(detail, i18n::T(i18n::StrId::ProgUnpackingFileDetail), i + 1, view.entries.size());
            progress->OnProgress(0.022f + 0.070f * (float)i / (float)view.entries.size(), i18n::T(i18n::StrId::ProgUnpackingResources), detail);
        }
        const std::wstring dest = JoinWin(stagingDir, RelW(e.rel));
        const std::wstring parent = ParentWin(dest);
        if (!parent.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(Extended(parent)), ec);
            if (ec) { err = "cannot create directory for " + e.rel + ": " + ec.message(); return false; }
        }
        HANDLE h = CreateFileW(Extended(dest).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) { err = "cannot create " + e.rel + ": " + Win32ErrorText(GetLastError()); return false; }
        Sha256 sha; sha.init();
        const uint8_t* src = payload + (size_t)e.offset;
        sha.update(src, (size_t)e.size);   // one pass over the resource bytes
        DWORD we = 0;
        const bool wrote = WriteAll(h, src, (size_t)e.size, we);
        const BOOL closed = CloseHandle(h);
        if (!wrote) { err = "write failed for " + e.rel + ": " + Win32ErrorText(we); return false; }
        if (!closed) { err = "close failed for " + e.rel + ": " + Win32ErrorText(GetLastError()); return false; }
        uint8_t digest[32];
        sha.final(digest);
        if (std::memcmp(digest, e.sha, 32) != 0) { err = "embedded payload SHA-256 mismatch while unpacking " + e.rel; return false; }
    }
    // Completion marker is written LAST: its presence (plus successful hashes)
    // is what makes the directory a valid reusable cache.
    const std::wstring marker = JoinWin(stagingDir, kCompleteMarker);
    HANDLE h = CreateFileW(Extended(marker).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = "cannot create cache completion marker: " + Win32ErrorText(GetLastError()); return false; }
    const std::string content = packSha + "\n";
    DWORD we = 0;
    const bool wrote = WriteAll(h, reinterpret_cast<const uint8_t*>(content.data()), content.size(), we);
    CloseHandle(h);
    if (!wrote) { err = "cannot write cache completion marker: " + Win32ErrorText(we); return false; }
    return true;
}

// Tries one cache base directory: reuse a verified complete cache, otherwise
// unpack into a private staging directory, verify every file hash, then install
// it with an atomic directory rename.
bool TryAtCacheBase(const std::wstring& cacheBase, const PackView& view, const std::string& packSha, const std::string& cacheKey,
                    std::wstring& assetRoot, std::wstring& cacheState, bool& extracted, std::string& err,
                    firelight::startup::ProgressSink* progress = nullptr) {
    std::string ignored;
    if (!cacheBase.empty() && IsAbsoluteWin(cacheBase)) {
        const std::wstring finalDir = JoinWin(cacheBase, Widen(cacheKey));
        if (VerifyCacheDir(finalDir, view, packSha, ignored, progress)) {
            assetRoot = finalDir; cacheState = L"reuse"; extracted = false;
            return true;
        }
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(Extended(cacheBase)), ec);
        if (ec) { err = "cannot create cache directory " + NarrowUtf8(cacheBase) + ": " + ec.message(); return false; }
        const unsigned long pid = (unsigned long)GetCurrentProcessId();
        const unsigned long long tick = (unsigned long long)GetTickCount64();
        wchar_t suffix[96];
        swprintf_s(suffix, L".staging-%lu-%llu", pid, tick);
        std::wstring stagingDir = finalDir + suffix;
        for (int attempt = 1; FileExists(stagingDir) && attempt < 100; ++attempt) {
            swprintf_s(suffix, L".staging-%lu-%llu-%d", pid, tick, attempt);
            stagingDir = finalDir + suffix;
        }
        std::filesystem::create_directories(std::filesystem::path(Extended(stagingDir)), ec);
        if (ec) { err = "cannot create staging directory under " + NarrowUtf8(cacheBase) + ": " + ec.message(); return false; }
        std::string exErr;
        if (!ExtractAllTo(stagingDir, view, packSha, exErr, progress)) {
            RemoveTree(stagingDir);
            err = exErr;
            return false;
        }
        // Install.  Another instance may have finished first: accept its
        // identical, now-complete cache and drop our staging copy.
        if (VerifyCacheDir(finalDir, view, packSha, ignored)) {
            RemoveTree(stagingDir);
            assetRoot = finalDir; cacheState = L"reuse"; extracted = false;
            return true;
        }
        if (FileExists(finalDir)) {
            // Incomplete or corrupt leftover in OUR content-addressed directory:
            // move it aside and remove it, then retry the rename below.
            const std::wstring stale = finalDir + L".stale-" + suffix + L"-1";
            if (MoveFileExW(std::filesystem::path(Extended(finalDir)).c_str(), std::filesystem::path(Extended(stale)).c_str(), 0)) {
                RemoveTree(stale);
            } else if (VerifyCacheDir(finalDir, view, packSha, ignored)) {
                RemoveTree(stagingDir);
                assetRoot = finalDir; cacheState = L"reuse"; extracted = false;
                return true;
            }
        }
        if (!MoveFileExW(std::filesystem::path(Extended(stagingDir)).c_str(), std::filesystem::path(Extended(finalDir)).c_str(), 0)) {
            const DWORD e = GetLastError();
            if (VerifyCacheDir(finalDir, view, packSha, ignored)) {
                RemoveTree(stagingDir);
                assetRoot = finalDir; cacheState = L"reuse"; extracted = false;
                return true;
            }
            RemoveTree(stagingDir);
            err = "installing unpacked cache directory failed: " + Win32ErrorText(e);
            return false;
        }
        assetRoot = finalDir; cacheState = L"fresh"; extracted = true;
        return true;
    }
    err = "cache base is not an absolute path";
    return false;
}

void AddCacheCandidate(std::vector<std::wstring>& out, std::wstring base) {
    if (base.empty()) return;
    for (wchar_t& c : base) if (c == L'/') c = L'\\';
    while (base.size() > 3 && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    if (!IsAbsoluteWin(base)) return;
    for (const std::wstring& e : out) if (_wcsicmp(e.c_str(), base.c_str()) == 0) return;
    out.push_back(std::move(base));
}

std::vector<std::wstring> CacheCandidates() {
    std::vector<std::wstring> out;
    const std::wstring overrideRoot = EnvW(L"FIRELIGHT_CACHE_ROOT");
    std::wstring localKnown;
    PWSTR kf = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &kf)) && kf) localKnown = kf;
    if (kf) CoTaskMemFree(kf);

    if (!overrideRoot.empty()) {
        AddCacheCandidate(out, JoinWin(overrideRoot, L"Firelight\\cache"));
    } else {
        const std::wstring envLocal = EnvW(L"LOCALAPPDATA");
        if (!envLocal.empty()) AddCacheCandidate(out, JoinWin(envLocal, L"Firelight\\cache"));
        if (!localKnown.empty()) AddCacheCandidate(out, JoinWin(localKnown, L"Firelight\\cache"));
    }
    // Temp fallbacks, in order: TEMP / TMP / GetTempPath / LocalAppData\Temp / Windows\Temp.
    const std::wstring envTemp = EnvW(L"TEMP");
    if (!envTemp.empty()) AddCacheCandidate(out, JoinWin(envTemp, L"Firelight\\cache"));
    const std::wstring envTmp = EnvW(L"TMP");
    if (!envTmp.empty()) AddCacheCandidate(out, JoinWin(envTmp, L"Firelight\\cache"));
    wchar_t tmp[MAX_PATH + 4] = {};
    const DWORD tn = GetTempPathW(MAX_PATH + 2, tmp);
    if (tn > 0 && tn <= MAX_PATH + 2) AddCacheCandidate(out, JoinWin(std::wstring(tmp, tn), L"Firelight\\cache"));
    if (!localKnown.empty()) AddCacheCandidate(out, JoinWin(localKnown, L"Temp\\Firelight\\cache"));
    wchar_t winDir[MAX_PATH + 4] = {};
    const UINT wn = GetWindowsDirectoryW(winDir, MAX_PATH + 2);
    if (wn > 0 && wn <= MAX_PATH + 2) AddCacheCandidate(out, JoinWin(std::wstring(winDir, wn), L"Temp\\Firelight\\cache"));
    // Last-resort portable cache: when the account's LocalAppData/TEMP are
    // unavailable (restricted tokens, sandboxed launch, missing profile), a
    // writable executable folder still lets the single-file build start.  This
    // never overrides a working user cache and is only reached after all
    // normal per-user/temp candidates failed.  A read-only install location is
    // harmless here: the next candidate simply fails and the normal error is
    // reported.
    wchar_t exePath[MAX_PATH + 4] = {};
    const DWORD en = GetModuleFileNameW(nullptr, exePath, MAX_PATH + 2);
    if (en > 0 && en < MAX_PATH + 2) {
        std::wstring exeDir(exePath, en);
        const size_t slash = exeDir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            exeDir.resize(slash);
            AddCacheCandidate(out, JoinWin(exeDir, L"Firelight.cache\\cache"));
        }
    }
    return out;
}

std::wstring TrimTrailingSeparators(std::wstring s) {
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

} // namespace

AssetPrepareResult PrepareEmbeddedAssets(firelight::startup::ProgressSink* progress) {
    const double t0 = QpcMs();
    AssetPrepareResult r;
    r.packSha256 = FIRELIGHT_PACK_SHA256_HEX;
    if (progress) progress->OnProgress(0.006f, i18n::T(i18n::StrId::ProgCheckingBuiltin), i18n::T(i18n::StrId::ProgReadArchiveDetail));

    PackView view;
    std::string perr;
    if (!LoadPack(view, perr)) {
        r.failureReason = L"embedded asset archive is unreadable: " + Widen(perr);
        r.elapsedMs = QpcMs() - t0;
        return r;
    }
    if (view.entries.size() != (size_t)FIRELIGHT_PACK_FILE_COUNT || view.payloadSize != (uint64_t)FIRELIGHT_PACK_PAYLOAD_BYTES) {
        r.failureReason = L"embedded asset archive does not match its build metadata (file count / payload size)";
        r.elapsedMs = QpcMs() - t0;
        return r;
    }
    r.fileCount = (unsigned)view.entries.size();
    r.totalBytes = view.payloadSize;
    if (progress) progress->OnProgress(0.010f, i18n::T(i18n::StrId::ProgCheckingBuiltin), i18n::T(i18n::StrId::ProgArchiveReadDetail));
    const std::string packSha = NarrowUtf8(FIRELIGHT_PACK_SHA256_HEX);

    // Optional unpacked/modded asset tree: explicit, never a silent fallback.
    const std::wstring overrideDir = EnvW(L"FIRELIGHT_ASSET_DIR");
    if (!overrideDir.empty()) {
        if (progress) progress->OnProgress(0.02f, i18n::T(i18n::StrId::ProgCheckingResources), i18n::T(i18n::StrId::ProgReadUnpackedDetail));
        std::error_code ec;
        fs::path rootPath = fs::absolute(fs::path(overrideDir), ec);
        if (ec) rootPath = fs::path(overrideDir);
        std::wstring root = TrimTrailingSeparators(rootPath.lexically_normal().wstring());
        std::vector<std::string> missing;
        for (const Entry& e : view.entries) {
            if (!IsRegularFile(JoinWin(root, RelW(e.rel)))) missing.push_back(e.rel);
        }
        r.overrideMode = true;
        r.mode = L"override";
        r.cacheState = L"n/a";
        r.assetRoot = root;
        if (!missing.empty()) {
            std::string m = "FIRELIGHT_ASSET_DIR override is incomplete: missing " + std::to_string(missing.size()) + " of " + std::to_string(view.entries.size()) + " files. Expected layout (same as embedded cache): src\\*.hlsl, assets\\splitwood\\models\\**, assets\\log_model\\**. First missing: " + missing.front();
            r.failureReason = Widen(m) + L" [FIRELIGHT_ASSET_DIR=" + root + L"]";
            r.elapsedMs = QpcMs() - t0;
            return r;
        }
        r.ok = true;
        if (progress) progress->OnProgress(0.098f, i18n::T(i18n::StrId::ProgResourcesReady), i18n::T(i18n::StrId::ProgExternalFolderDetail));
        r.elapsedMs = QpcMs() - t0;
        return r;
    }

    r.mode = L"embedded";
    const std::wstring keyW = Widen(packSha.substr(0, 32));   // 128-bit content-addressed cache key
    std::vector<std::wstring> candidates = CacheCandidates();
    std::string errors;
    for (const std::wstring& base : candidates) {
        std::wstring root, state;
        bool extracted = false;
        std::string err;
        if (progress) progress->OnProgress(0.012f, i18n::T(i18n::StrId::ProgCheckingCache), i18n::T(i18n::StrId::ProgLookingForCopyDetail));
        if (TryAtCacheBase(base, view, packSha, packSha.substr(0, 32), root, state, extracted, err, progress)) {
            r.ok = true;
            r.assetRoot = root;
            r.cacheDir = root;
            r.cacheBase = base;
            r.cacheState = state;
            r.cacheReused = (state == L"reuse");
            r.extracted = extracted;
            if (progress) progress->OnProgress(0.098f, i18n::T(i18n::StrId::ProgResourcesReady),
                                               i18n::T(extracted ? i18n::StrId::ProgFilesVerifiedDetail : i18n::StrId::ProgCachedVerifiedDetail));
            r.elapsedMs = QpcMs() - t0;
            return r;
        }
        // record only the non-sensitive, actionable part
        errors += "[" + NarrowUtf8(base) + "] " + err + "; ";
    }
        std::string msg = "could not unpack embedded runtime assets (pack " + packSha + "). Tried LOCALAPPDATA cache, temp and executable-adjacent fallbacks. ";
    if (errors.empty()) msg += "No writable cache location was found. ";
    msg += errors;
    r.failureReason = Widen(msg);
    r.elapsedMs = QpcMs() - t0;
    return r;
}

const wchar_t* PackSha256Hex() { return FIRELIGHT_PACK_SHA256_HEX; }
unsigned PackFileCount() { return (unsigned)FIRELIGHT_PACK_FILE_COUNT; }
unsigned long long PackPayloadBytes() { return (unsigned long long)FIRELIGHT_PACK_PAYLOAD_BYTES; }

} // namespace firelight::embedded
