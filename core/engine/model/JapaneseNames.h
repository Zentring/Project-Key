#pragma once

#include <string>
#include <vector>
#include "MemoryMappedFile.h"
#include "common/FileReads.h"
#include "model/SortedLines.h"

namespace ProjectKey {

// Independent of the decoder's span limit.
class JapaneseNames {
 public:
  struct Name { std::string text, types; };

  void load(const std::string& path) {
    reads_.close();
    file_.close();
    rows_ = {};
    if (path.empty() || !file_.open(path.c_str())) return;
    reads_.open(path.c_str(), file_.data());
    rows_.open(reads_, file_.data(), file_.data(), file_.data() + file_.length());
  }

  // Gives back the pages lookups read through the mapping, as a composition ends.
  void releasePages() const { reads_.release(0, file_.length()); }

  bool hasPrefix(const std::string& kana) const { return file_.data() && rows_.hasPrefix(kana); }

  std::vector<Name> lookup(std::string reading) const {
    std::vector<Name> names;
    if (!file_.data() || reading.empty() || reading.starts_with('_')) return names;
    std::erase(reading, '-');
    reading += '\t';
    for (const auto& line : rows_.findRows(reading)) {
      auto row = std::string_view(line).substr(reading.size());
      auto tab = row.find('\t');
      if (tab != row.npos && tab) names.push_back({std::string(row.substr(0, tab)), std::string(row.substr(tab + 1))});
    }
    return names;
  }

 private:
  McBopomofo::MemoryMappedFile file_;
  FileReads reads_;
  SortedLines rows_;
};

}  // namespace ProjectKey
