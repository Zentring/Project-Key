#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace ProjectKey::SingleKanji {

// Below all scored dictionary words. Fallback-only nodes are excluded
// from automatic segmentation until the user explicitly chooses them.
inline constexpr double kManualScore = -99.0;

inline std::string_view Lookup(std::string_view kana) {
  static constexpr std::pair<std::string_view, std::string_view> table[] = {
#include "model/SingleKanji.inc"
  };
  auto row = std::lower_bound(std::begin(table), std::end(table), kana,
                              [](const auto& entry, std::string_view key) { return entry.first < key; });
  return row != std::end(table) && row->first == kana ? row->second : std::string_view{};
}

}  // namespace ProjectKey::SingleKanji
