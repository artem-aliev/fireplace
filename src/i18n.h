#pragma once

// Firelight v0.2 — language detection and the single UI string catalogue.
//
// At process start the language is resolved ONCE:
//   1. an explicit `--lang ru|en` wins (the CLI is the operator's choice);
//   2. otherwise FIRELIGHT_LANG=ru|en (tests / QA override; "auto" = no override);
//   3. otherwise the Windows user UI language decides:
//        Russian  -> ru   (LANG_RUSSIAN as GetUserDefaultUILanguage primary language,
//                          or a preferred UI language whose primary subtag is "ru")
//        anything else -> en
// `--lang auto` (also the default when the flag is absent) follows steps 2–3.
//
// The selected language is logged once as
//   lang: selected=<ru|en> (Windows UI language 0x<LANGID> <locale>; preferred: <list>)
// with an `; override --lang en` / `; override FIRELIGHT_LANG=en` suffix when a
// source other than Windows won.
//
// Every string that can reach the user (splash, HUD, progress lines, startup
// error dialogs) is an entry of i18n_strings.inc and is read through T(StrId).
// Logs, --help/usage and other developer diagnostics stay English by design.

#include <cstddef>
#include <string>

namespace firelight::i18n {

enum class Lang : int { Ru = 0, En = 1 };

// Where the selected language came from.
enum class Source : int { Windows = 0, Cli, Env };

// String identifiers; generated from the X-macro catalogue.
enum class StrId : int {
#define FIRELIGHT_STR(id, ru, en) id,
#include "i18n_strings.inc"
#undef FIRELIGHT_STR
    Count
};

// The process-wide selected language (default English until SetCurrent()).
// Written once on the UI thread at startup before any worker exists; only read
// afterwards, including by the shader compiler worker that emits progress text.
Lang Current();
void SetCurrent(Lang lang);
const wchar_t* Code(Lang lang);   // L"ru" / L"en"

// Localised string for `lang` / for the current language.
const wchar_t* T(StrId id, Lang lang);
const wchar_t* T(StrId id);

// Parses an accepted request: auto|ru|en, case-insensitive, surrounding ASCII
// whitespace ignored.  `explicitLang` is only meaningful when isAuto is false.
// Returns false for anything else.
bool ParseRequest(const wchar_t* text, Lang& explicitLang, bool& isAuto);

// True when the FIRST subtag of a BCP-47 language tag is "ru" (case-insensitive):
// "ru", "ru-RU", "RU_ru" -> true; "rus", "bur-RU", "en-US" -> false; nullptr -> false.
bool PrimarySubtagIsRussian(const wchar_t* languageTag);

// Pure classification (no OS calls; unit-testable):
//   Russian when the primary language of defaultUiLangId is LANG_RUSSIAN (0x19),
//   or when any preferred UI language tag has primary subtag "ru";
//   every other input (including 0 / no preferences) -> English.
Lang ClassifyUiLanguage(unsigned defaultUiLangId, const wchar_t* const* preferredUiLanguages, std::size_t preferredCount);

struct WindowsLanguageInfo {
    Lang language = Lang::En;
    unsigned defaultUiLangId = 0;   // GetUserDefaultUILanguage(); 0 when unavailable
    std::wstring defaultLocale;     // e.g. "ru-RU" (empty when unavailable)
    std::wstring preferred;         // comma-joined GetUserPreferredUILanguages(MUI_LANGUAGE_NAME); empty when unavailable
    bool russianByDefaultUi = false;
    bool russianByPreferred = false;
};

// Reads GetUserDefaultUILanguage + GetUserPreferredUILanguages(MUI_LANGUAGE_NAME)
// and classifies them with ClassifyUiLanguage.  Never throws.
WindowsLanguageInfo DetectWindowsLanguage();

struct Selection {
    Lang language = Lang::En;
    Source source = Source::Windows;
    bool requestedAuto = true;      // true: Windows/env decided; false: explicit CLI ru|en
    bool envInvalid = false;        // FIRELIGHT_LANG was set but not auto|ru|en (ignored)
};

// Precedence: explicit CLI ru|en > valid FIRELIGHT_LANG ru|en > win.language.
// Invalid env values are ignored (envInvalid=true); a missing/auto CLI request
// never overrides the env override.
Selection SelectLanguage(const wchar_t* cliRequest, const wchar_t* envValue, const WindowsLanguageInfo& win);

// One-line `lang: selected=...` diagnostic.  Format:
//   lang: selected=en (Windows UI language 0x0409 en-US; preferred: en-US)
//   lang: selected=en (Windows ...; override --lang en)
//   lang: selected=ru (Windows ...; override FIRELIGHT_LANG=ru)
std::wstring FormatSelectionLog(const Selection& selection, const WindowsLanguageInfo& win);

} // namespace firelight::i18n
