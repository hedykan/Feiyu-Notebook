// Two languages, chosen in Settings. Every user-facing string is written as a pair next to where
// it is used: tr("运行", "RUN"). Node keys never change with the language; labels do.
#pragma once
#include <stdint.h>

namespace fy {

enum Lang : uint8_t { LANG_ZH, LANG_EN };
extern Lang LANG;

inline const char *tr(const char *zh, const char *en) { return LANG == LANG_EN ? en : zh; }
inline const char *langCode() { return LANG == LANG_EN ? "en" : "zh"; }

}  // namespace fy
