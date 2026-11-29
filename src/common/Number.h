// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <charconv>
#include <cstdlib>
#include <cstring>
#include <string>

namespace pimax {

// Locale-independent number parsing.
//
// atof/strtod obey LC_NUMERIC, and a desktop configured for a comma decimal separator turns "69.1234" into 69 -
// silently, with no error to notice. That is not hypothetical: a Dutch LC_NUMERIC truncated every decimal in the
// panel's status file, which is how "the IPD looks rounded" was found. Qt adopts the environment locale for the
// whole process, so any tool that links it is exposed even if its own code never touches the locale.
//
// from_chars has no locale, so this is correct on every desktop. Use it for anything that came from a file, a
// socket, an argument or sysfs - not for constants, which are already parsed by the compiler.
inline double parseDouble(const char *text, double fallback = 0.0) {
    if (text == nullptr) return fallback;
    while (*text == ' ' || *text == '\t') ++text;
    double value = 0.0;
    const auto result = std::from_chars(text, text + std::strlen(text), value);
    return result.ec == std::errc() ? value : fallback;
}

inline double parseDouble(const std::string &text, double fallback = 0.0) {
    return parseDouble(text.c_str(), fallback);
}

} // namespace pimax
