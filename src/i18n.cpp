// Firelight v0.2 — Stage XI: language selection + localised string table.
// See i18n.h for the precedence rules and i18n_strings.inc for every UI string.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "i18n.h"

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>

namespace firelight::i18n {
namespace {

// [language][StrId]: column 0 = Russian, column 1 = English (matches Lang).
const wchar_t* const kStrings[][2] = {
#define FIRELIGHT_STR(id, ru, en) { ru, en },
#include "i18n_strings.inc"
#undef FIRELIGHT_STR
};
constexpr int kStringCount = (int)(sizeof(kStrings) / sizeof(kStrings[0]));
static_assert(kStringCount == (int)StrId::Count, "i18n_strings.inc / StrId mismatch");

Lang g_current = Lang::En;

bool IsAsciiSpace(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }

} // namespace

Lang Current() { return g_current; }
void SetCurrent(Lang lang) { g_current = (lang == Lang::Ru) ? Lang::Ru : Lang::En; }
const wchar_t* Code(Lang lang) { return lang == Lang::Ru ? L"ru" : L"en"; }

const wchar_t* T(StrId id, Lang lang) {
    const int i = (int)id;
    if (i < 0 || i >= kStringCount) return L"";
    const wchar_t* s = kStrings[i][lang == Lang::Ru ? 0 : 1];
    return s ? s : L"";
}
const wchar_t* T(StrId id) { return T(id, g_current); }

bool ParseRequest(const wchar_t* text, Lang& explicitLang, bool& isAuto) {
    isAuto = true;
    if (!text) return false;
    const wchar_t* b = text;
    while (*b && IsAsciiSpace(*b)) ++b;
    const wchar_t* e = b + std::wcslen(b);
    while (e > b && IsAsciiSpace(e[-1])) --e;
    const size_t n = (size_t)(e - b);
    auto equals = [&](const wchar_t* word) {
        const size_t wn = std::wcslen(word);
        return n == wn && _wcsnicmp(b, word, wn) == 0;
    };
    if (equals(L"auto")) { isAuto = true; return true; }
    if (equals(L"ru")) { explicitLang = Lang::Ru; isAuto = false; return true; }
    if (equals(L"en")) { explicitLang = Lang::En; isAuto = false; return true; }
    return false;
}

bool PrimarySubtagIsRussian(const wchar_t* languageTag) {
    if (!languageTag) return false;
    const wchar_t* p = languageTag;
    while (*p && IsAsciiSpace(*p)) ++p;
    const wchar_t* end = p;
    while (*end && *end != L'-' && *end != L'_') ++end;
    return (end - p) == 2 && (p[0] == L'r' || p[0] == L'R') && (p[1] == L'u' || p[1] == L'U');
}

Lang ClassifyUiLanguage(unsigned defaultUiLangId, const wchar_t* const* preferredUiLanguages, std::size_t preferredCount) {
    if ((defaultUiLangId & 0x3FFu) == (unsigned)LANG_RUSSIAN) return Lang::Ru;
    if (preferredUiLanguages) {
        for (std::size_t i = 0; i < preferredCount; ++i) {
            if (PrimarySubtagIsRussian(preferredUiLanguages[i])) return Lang::Ru;
        }
    }
    return Lang::En;
}

WindowsLanguageInfo DetectWindowsLanguage() {
    WindowsLanguageInfo info;
    const LANGID def = GetUserDefaultUILanguage();
    info.defaultUiLangId = (unsigned)def;
    if (def != 0) {
        info.russianByDefaultUi = PRIMARYLANGID(def) == LANG_RUSSIAN;
        wchar_t locale[LOCALE_NAME_MAX_LENGTH] = {};
        if (LCIDToLocaleName(MAKELCID(def, SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0) > 0) {
            info.defaultLocale = locale;
        }
    }

    // GetUserPreferredUILanguages(MUI_LANGUAGE_NAME) returns a double-NUL
    // terminated list of BCP-47 names (e.g. "ru-RU\0en-US\0\0").  The first call
    // with a null buffer returns FALSE/ERROR_INSUFFICIENT_BUFFER and the needed
    // size in `chars`; that is the documented probe pattern, not a failure.
    std::vector<std::wstring> preferred;
    ULONG count = 0, chars = 0;
    GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &chars);
    if (chars > 0) {
        std::vector<wchar_t> buffer((size_t)chars + 2, L'\0');
        ULONG got = chars, countOut = 0;
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &countOut, buffer.data(), &got)) {
            const wchar_t* p = buffer.data();
            size_t guard = 0;
            while (*p && guard++ < 64) {
                preferred.emplace_back(p);
                p += std::wcslen(p) + 1;
            }
        }
    }
    for (const std::wstring& tag : preferred) {
        if (PrimarySubtagIsRussian(tag.c_str())) info.russianByPreferred = true;
        if (!info.preferred.empty()) info.preferred += L", ";
        info.preferred += tag;
    }
    info.language = (info.russianByDefaultUi || info.russianByPreferred) ? Lang::Ru : Lang::En;
    return info;
}

Selection SelectLanguage(const wchar_t* cliRequest, const wchar_t* envValue, const WindowsLanguageInfo& win) {
    Selection s;
    s.language = win.language;
    s.source = Source::Windows;
    s.requestedAuto = true;
    s.envInvalid = false;

    Lang cli = Lang::En;
    bool cliAuto = true;
    if (cliRequest && *cliRequest) {
        // Invalid CLI values are rejected earlier by ParseOptions; defensively
        // treat an unparseable value as "auto" rather than trusting it.
        if (!ParseRequest(cliRequest, cli, cliAuto)) cliAuto = true;
    }
    s.requestedAuto = cliAuto;
    if (!cliAuto) {
        s.language = cli;
        s.source = Source::Cli;
        return s;
    }
    if (envValue && *envValue) {
        Lang env = Lang::En;
        bool envAuto = true;
        if (ParseRequest(envValue, env, envAuto)) {
            if (!envAuto) {
                s.language = env;
                s.source = Source::Env;
                return s;
            }
        } else {
            s.envInvalid = true;
        }
    }
    return s;
}

std::wstring FormatSelectionLog(const Selection& selection, const WindowsLanguageInfo& win) {
    wchar_t id[24] = {};
    swprintf_s(id, L"0x%04X", win.defaultUiLangId & 0xFFFFu);
    std::wstring s = L"lang: selected=";
    s += Code(selection.language);
    s += L" (Windows UI language ";
    s += id;
    s += L" ";
    s += win.defaultLocale.empty() ? L"unknown" : win.defaultLocale;
    s += L"; preferred: ";
    s += win.preferred.empty() ? L"none" : win.preferred;
    if (selection.source == Source::Cli) {
        s += L"; override --lang ";
        s += Code(selection.language);
    } else if (selection.source == Source::Env) {
        s += L"; override FIRELIGHT_LANG=";
        s += Code(selection.language);
    }
    s += L")";
    return s;
}

} // namespace firelight::i18n
