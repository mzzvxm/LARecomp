#pragma once

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <locale.h>
#include <xlocale.h>
#include <string>

// libc++'s floating-point from_chars requires macOS 26, while the game
// supports macOS 13.3. Parse in the C locale and keep from_chars' result form.
inline std::from_chars_result MacFromCharsDouble(const char* first, const char* last, double& value) {
  if (first == last || *first == '+' || *first == ' ' || (*first >= '\t' && *first <= '\r'))
    return {first, std::errc::invalid_argument};
  std::string text(first, last);
  // strtod accepts hexadecimal prefixes; general-format from_chars does not.
  const size_t prefix = text[0] == '-' ? 1 : 0;
  if (text.size() > prefix + 1 && text[prefix] == '0' &&
      (text[prefix + 1] == 'x' || text[prefix + 1] == 'X'))
    text.resize(prefix + 1);
  static locale_t c_locale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
  if (!c_locale) return {first, std::errc::invalid_argument};
  char* end = nullptr;
  errno = 0;
  const double parsed = strtod_l(text.c_str(), &end, c_locale);
  const auto consumed = end - text.c_str();
  if (!consumed) return {first, std::errc::invalid_argument};
  if (errno == ERANGE && (parsed == 0.0 || !std::isfinite(parsed)))
    return {first + consumed, std::errc::result_out_of_range};
  value = parsed;
  return {first + consumed, {}};
}
