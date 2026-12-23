// Big5 (CP950), Taiwan's 常用 and 次常用 國字: the dictionary's single characters outside it, Simplified
// forms (写) and rare variants (㝍), are listed after the characters in it.
#pragma once

#include <bitset>
#include <string_view>

#include "common/Utf8.h"
#include "model/CharModel.h"

namespace ProjectKey {

// The dictionary's scores run from 0 to -8, so this puts such a character after every word of its reading.
inline constexpr double kOutsideBig5Penalty = 8.0;

// Whether `word` is one Han character Big5 lacks. Words of several characters keep their place, as many
// are Taiwan's own: 游錫堃, 核苷酸.
inline bool IsOutsideBig5Character(std::string_view word) {
  static const std::bitset<0x10000> big5 = [] {
    std::bitset<0x10000> chars;
    std::string_view table =
#include "model/Big5Chars.inc"
        ;
    for (size_t at = 0; at < table.size();) chars.set(NextCodePoint(table, at));  // Big5 is all in the BMP
    return chars;
  }();
  if (word.empty()) return false;
  size_t at = 0;
  char32_t c = NextCodePoint(word, at);
  return at == word.size() && CharModel::IsHan(c) && (c >= big5.size() || !big5.test(c));
}

}  // namespace ProjectKey
