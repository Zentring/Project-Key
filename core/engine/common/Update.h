// The input method's own check for a newer release (Setting::kCheckForUpdates): each platform
// fetches kLatestRelease at start and every kUpdateCheckInterval, in the background, and its
// input method menu offers what NewerRelease finds; the settings window updates to it.
#pragma once

#include <chrono>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace ProjectKey {

inline constexpr char kLatestRelease[] = "https://api.github.com/repos/KoukeNeko/Project-Key/releases/latest";
inline constexpr std::chrono::hours kUpdateCheckInterval{24};

// "0.10.1" as {0, 10, 1}; empty for anything else, such as "", "1..2" or "0.10.1-beta".
inline std::vector<unsigned long> VersionNumbers(const std::string& version) {
  if (version.empty()) return {};
  std::vector<unsigned long> numbers;
  size_t start = 0;
  while (start <= version.size()) {
    size_t dot = version.find('.', start);
    size_t end = dot == std::string::npos ? version.size() : dot;
    if (end == start) return {};
    unsigned long value = 0;
    for (size_t i = start; i < end; i++) {
      char c = version[i];
      if (c < '0' || c > '9') return {};
      if (value > (std::numeric_limits<unsigned long>::max() - static_cast<unsigned long>(c - '0')) / 10) return {};
      value = value * 10 + static_cast<unsigned long>(c - '0');
    }
    numbers.push_back(value);
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  while (numbers.size() > 1 && numbers.back() == 0) numbers.pop_back();
  return numbers;
}

// The version of GitHub's latest-release JSON ("tag_name": "v0.10.1" gives 0.10.1) when it is newer
// than current, compared number by number; nothing when it is not, or the JSON has no such tag.
inline std::optional<std::string> NewerRelease(const std::string& release, const std::string& current) {
  auto skipSpace = [&](size_t& pos) {
    while (pos < release.size() && (release[pos] == ' ' || release[pos] == '\t' || release[pos] == '\r' || release[pos] == '\n')) {
      pos++;
    }
  };
  size_t key = release.find("\"tag_name\"");
  if (key == std::string::npos) return std::nullopt;
  size_t pos = key + 10;
  skipSpace(pos);
  if (pos >= release.size() || release[pos] != ':') return std::nullopt;
  pos++;
  skipSpace(pos);
  if (pos >= release.size() || release[pos] != '"') return std::nullopt;
  size_t open = pos;
  size_t close = release.find('"', open + 1);
  if (close == std::string::npos) return std::nullopt;
  std::string latest = release.substr(open + 1, close - open - 1);
  if (!latest.empty() && latest[0] == 'v') latest.erase(0, 1);
  std::vector<unsigned long> newer = VersionNumbers(latest), older = VersionNumbers(current);
  if (newer.empty() || older.empty() || newer <= older) return std::nullopt;
  return latest;
}

}  // namespace ProjectKey
