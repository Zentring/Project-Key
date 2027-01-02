// Pure candidate grid packing, pagination, and cursor navigation geometry shared by all IME sessions.
// Contains zero language- or mode-specific rules.
#pragma once

#include <algorithm>
#include <cctype>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "common/Client.h"
#include "common/Settings.h"
#include "controller/Typing.h"

namespace ProjectKey {

struct CandidatePager {
  static constexpr int kExpandedRows = 5;

  std::vector<std::string> candidates;
  std::vector<int> rowStarts;
  std::vector<int> columns;
  int selection = 0;
  int firstRow = 0;
  bool expanded = false;

  static int Columns(const Settings& settings) {
    return kGridColumns + std::clamp(settings.get(Setting::kGridColumns), 0, kMaxGridColumns - kGridColumns);
  }

  static int SelectionKey(const KeyEvent& event, const Settings& settings) {
    char c = SingleCharacter(event);
    if (event.capsLock && !event.shift) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    size_t at = c ? SelectionKeys(settings).find(c) : std::string::npos;
    return at < static_cast<size_t>(Columns(settings)) ? static_cast<int>(at) : -1;
  }

  static int Span(const std::string& candidate, int limit, bool vertical,
                  const std::function<int(const std::string&)>& columnsSpannedBy) {
    if (vertical) return 1;
    return std::clamp(columnsSpannedBy ? columnsSpannedBy(candidate) : 1, 1, limit);
  }

  static size_t FirstRowSize(const std::vector<std::string>& words, int limit, bool vertical,
                             const std::function<int(const std::string&)>& columnsSpannedBy) {
    size_t count = 0;
    for (int used = 0; count < words.size(); count++) {
      used += Span(words[count], limit, vertical, columnsSpannedBy);
      if (used > limit) break;
    }
    return count;
  }

  static void Pack(const std::vector<std::string>& words, int limit, bool vertical,
                   const std::function<int(const std::string&)>& columnsSpannedBy,
                   std::vector<int>* outRowStarts, std::vector<int>* outColumns) {
    outRowStarts->clear();
    outColumns->clear();
    int col = limit;
    for (int i = 0; i < static_cast<int>(words.size()); i++) {
      int width = Span(words[i], limit, vertical, columnsSpannedBy);
      if (col + width > limit) {
        outRowStarts->push_back(i);
        col = 0;
      }
      outColumns->push_back(col);
      col += width;
    }
  }

  void clear() {
    candidates.clear();
    rowStarts.clear();
    columns.clear();
    selection = 0;
    firstRow = 0;
    expanded = false;
  }

  void pack(int limit, bool vertical, const std::function<int(const std::string&)>& columnsSpannedBy) {
    Pack(candidates, limit, vertical, columnsSpannedBy, &rowStarts, &columns);
  }

  int rowCount() const { return static_cast<int>(rowStarts.size()); }

  int rowOf(int index) const {
    if (rowStarts.empty()) return 0;
    return static_cast<int>(std::upper_bound(rowStarts.begin(), rowStarts.end(), index) - rowStarts.begin()) - 1;
  }

  int rowEnd(int row) const {
    return row + 1 < static_cast<int>(rowStarts.size()) ? rowStarts[row + 1] : static_cast<int>(candidates.size());
  }

  int indexInRow(int row, int column) const {
    int index = rowStarts[row];
    while (index + 1 < rowEnd(row) && columns[index + 1] <= column) index++;
    return index;
  }

  void fillGrid(PanelContent& content, bool /*vertical*/ = false, int expandedRows = kExpandedRows) {
    if (candidates.empty() || rowStarts.empty()) return;
    int row = rowOf(selection), rows = rowCount();
    int first = row, shown = 1;
    if (expanded) {
      firstRow = std::max(std::min(firstRow, row), row - expandedRows + 1);
      first = firstRow;
      shown = std::min(expandedRows, rows - first);
    }
    for (int r = first; r < first + shown; r++) {
      std::vector<std::string> cells;
      for (int i = rowStarts[r]; i < rowEnd(r); i++) cells.push_back(candidates[i]);
      content.rows.push_back(std::move(cells));
    }
    content.selectedRow = row - first;
    content.selection = selection - rowStarts[row];
    if (rows > 1) content.pageLabel = std::to_string(row + 1) + "/" + std::to_string(rows);
    content.expanded = expanded;
  }

  std::optional<int> hitIndex(int row, int index) const {
    if (row < 0 || index < 0 || index >= static_cast<int>(candidates.size()) ||
        row >= static_cast<int>(candidates.size())) {
      return std::nullopt;
    }
    if (!expanded && row != 0) return std::nullopt;
    int shown = expanded ? firstRow + row : rowOf(selection);
    if (shown >= static_cast<int>(rowStarts.size())) return std::nullopt;
    int at = rowStarts[shown] + index;
    if (at >= rowEnd(shown)) return std::nullopt;
    return at;
  }

  bool scrollRows(int delta) {
    if (rowStarts.empty()) return false;
    int row = rowOf(selection);
    int to = std::clamp(row + delta, 0, rowCount() - 1);
    if (to == row) return false;
    selection = expanded ? indexInRow(to, columns[selection]) : rowStarts[to];
    return true;
  }

  bool nextPage(bool wrap = true, int expandedRows = kExpandedRows) {
    int rows = rowCount();
    if (rows <= 1) return false;
    int row = rowOf(selection);
    if (expanded) {
      int next = std::min(rows - 1, row + expandedRows);
      if (next == row) return false;
      selection = indexInRow(next, columns[selection]);
      return true;
    }
    int next = wrap ? (row + 1) % rows : std::min(rows - 1, row + 1);
    if (next == row) return false;
    selection = rowStarts[next];
    return true;
  }

  bool prevPage(int expandedRows = kExpandedRows) {
    int rows = rowCount();
    if (rows <= 1) return false;
    int row = rowOf(selection);
    if (expanded) {
      int prev = std::max(0, row - expandedRows);
      if (prev == row) return false;
      selection = indexInRow(prev, columns[selection]);
      return true;
    }
    int prev = std::max(0, row - 1);
    if (prev == row) return false;
    selection = rowStarts[prev];
    return true;
  }
};

}  // namespace ProjectKey
