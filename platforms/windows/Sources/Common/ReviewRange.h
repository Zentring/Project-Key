#pragma once

#include <cstddef>
#include <string_view>

namespace ProjectKey {

// The verified sentence may span several Office formatting runs. Leave both
// unchanged ends in the document. Never place a boundary inside a surrogate pair.
struct ReviewRange {
  std::size_t prefix, suffix;
};

inline ReviewRange ChangedRange(std::wstring_view before, std::wstring_view after) {
  auto low = [](wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; };
  std::size_t first = 0, last = 0;
  while (first < before.size() && first < after.size() && before[first] == after[first]) ++first;
  if (first && ((first < before.size() && low(before[first])) ||
                (first < after.size() && low(after[first])))) --first;
  while (last < before.size() - first && last < after.size() - first &&
         before[before.size() - 1 - last] == after[after.size() - 1 - last]) ++last;
  if (last && low(before[before.size() - last])) --last;
  return {first, last};
}

}  // namespace ProjectKey
