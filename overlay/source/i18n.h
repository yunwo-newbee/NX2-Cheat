// NX2-Cheat overlay i18n (zh / en). See i18n.cpp for the string table.
#pragma once

namespace nx2i18n {

enum Lang : int {
    LangZh = 0,
    LangEn = 1,
};

// Current UI language, set at overlay start (state/ui.ini or the console language).
extern int g_lang;

// Returns the English text for the given Chinese source literal, or the literal
// itself when the UI language is Chinese / no translation exists.
const char* tr(const char* zh);

inline const char* langLabel(int lang) { return lang == LangEn ? "English" : "中文"; }

} // namespace nx2i18n

#define L(x) ::nx2i18n::tr(x)
