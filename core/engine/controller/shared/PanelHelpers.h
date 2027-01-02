// Shared stateless UI and literal helpers used across ZhuyinSession, PinyinSession, and JapaneseSession.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/Client.h"
#include "common/Utf8.h"
#include "engines/IComposer.h"
#include "model/LatticeDecoder.h"
#include "model/Punctuation.h"

namespace ProjectKey {

// Puts a message in the proof row in place of the sentence.
inline void SayInProof(PanelContent& panel, const std::string& text) {
  panel.segments = {text};
  panel.doubtful = {false};
  panel.activeSegment = -1;
  panel.caret = Utf16Length(text);
  panel.showsProof = true;
}

// Splits the proof sentence around `length` UTF-16 units at `start` so every platform highlights those units.
inline void SplitProof(PanelContent& panel, uint32_t start, uint32_t length) {
  std::string full;
  for (const std::string& segment : panel.segments) full += segment;
  const size_t from = Utf8Bytes(full, start), to = Utf8Bytes(full, start + length);
  panel.segments.clear();
  if (from > 0) panel.segments.push_back(full.substr(0, from));
  panel.activeSegment = static_cast<int>(panel.segments.size());
  panel.segments.push_back(full.substr(from, to - from));
  if (to < full.size()) panel.segments.push_back(full.substr(to));
  panel.doubtful.assign(panel.segments.size(), false);
}

// Builds PersonalModel learning text from segments, replacing macro segments with a non-Han separator.
inline std::string LearningText(const std::vector<Segment>& segments, size_t maxStart = SIZE_MAX) {
  std::string result;
  for (const Segment& segment : segments) {
    if (segment.start < maxStart) result += segment.macro ? " " : segment.text;
  }
  return result;
}

// Inserts a literal string that may contain '-' (Lexicon::IsLiteral accepts '-' only as a standalone atom).
inline bool InsertLiteralSplittingDash(IComposer& composer, const std::string& text) {
  if (text.empty()) return false;
  if (composer.insertLiteral(text)) return true;
  size_t inserted = 0;
  for (size_t pos = 0; pos < text.size();) {
    std::string part;
    if (text[pos] == '-') {
      part = "-";
      ++pos;
    } else {
      size_t dash = text.find('-', pos);
      size_t end = dash == std::string::npos ? text.size() : dash;
      part = text.substr(pos, end - pos);
      pos = end;
    }
    if (!composer.insertLiteral(part)) {
      while (inserted-- > 0) composer.backspace();
      return false;
    }
    ++inserted;
  }
  return inserted > 0;
}

// Keys that delete, cancel, or move the cursor without sending text: they act on what is shown and drop reranks.
inline bool LeavesCompositionUnsent(const KeyEvent& event) {
  if (event.control || event.alt || event.win) return false;
  switch (event.key) {
    case Key::kBackspace:
    case Key::kForwardDelete:
    case Key::kEscape:
    case Key::kLeft:
    case Key::kRight:
    case Key::kHome:
    case Key::kEnd:
      return true;
    default:
      return false;
  }
}

// Keys that open or navigate candidates.
inline bool MovesInCandidates(const KeyEvent& event) {
  if (event.control || event.alt || event.win) return false;
  return event.key == Key::kUp || event.key == Key::kDown || event.key == Key::kPageUp || event.key == Key::kPageDown;
}

// Matches a newly inserted closing bracket reading to the closest unclosed matching opening bracket.
inline void MatchUnclosedBracket(IComposer& composer, std::string_view closeReading) {
  if (composer.cursor() == 0) return;
  const std::string_view openReading = Punctuation::MirrorOpenReading(closeReading);
  if (openReading.empty()) return;
  const size_t at = composer.cursor() - 1;
  const std::optional<Segment> inserted = composer.segmentFrom(at);
  if (!inserted || inserted->length != 1 || inserted->reading != closeReading) return;
  size_t depth = 0;
  const auto& segs = composer.segments();
  for (size_t i = segs.size(); i-- > 0;) {
    const Segment& other = segs[i];
    if (other.start >= at) continue;
    if (other.reading == closeReading) {
      ++depth;
    } else if (other.reading == openReading) {
      if (depth > 0) --depth;
      else {
        const std::string_view wantClose = Punctuation::ClosingPair(other.text);
        if (!wantClose.empty() && wantClose != inserted->text) {
          composer.choose(*inserted, std::string(wantClose), /*fromEnd=*/false);
        }
        break;
      }
    }
  }
}

// Keeps paired opening/closing punctuation slots in sync when the user picks an alternate bracket.
inline void SyncPairedBracket(IComposer& composer, const Segment& segment,
                              std::string_view oldText, std::string_view newText) {
  if (segment.length != 1 || segment.reading.empty() || segment.reading[0] != '_' ||
      segment.reading.starts_with("_literal_") || oldText == newText) {
    return;
  }
  auto isPunctSlot = [](const Segment& s) {
    return s.length == 1 && !s.reading.empty() && s.reading[0] == '_' && !s.reading.starts_with("_literal_");
  };
  if (std::string_view oldClose = Punctuation::ClosingPair(oldText), newClose = Punctuation::ClosingPair(newText);
      !oldClose.empty() && !newClose.empty() && newClose != oldClose) {
    size_t depth = 0;
    const auto& segs = composer.segments();
    for (const Segment& other : segs) {
      if (other.start < segment.start + segment.length) continue;
      if (other.text == oldText) {
        ++depth;
      } else if (other.text == oldClose) {
        if (depth > 0) --depth;
        else {
          if (isPunctSlot(other)) {
            Segment target = other;
            composer.choose(target, std::string(newClose), /*fromEnd=*/false);
          }
          break;
        }
      }
    }
    return;
  }
  if (std::string_view oldOpen = Punctuation::OpeningPair(oldText), newOpen = Punctuation::OpeningPair(newText);
      !oldOpen.empty() && !newOpen.empty() && newOpen != oldOpen) {
    size_t depth = 0;
    const auto& segs = composer.segments();
    for (size_t i = segs.size(); i-- > 0;) {
      const Segment& other = segs[i];
      if (other.start + other.length > segment.start) continue;
      if (other.text == oldText) {
        ++depth;
      } else if (other.text == oldOpen) {
        if (depth > 0) --depth;
        else {
          if (isPunctSlot(other)) {
            Segment target = other;
            composer.choose(target, std::string(newOpen), /*fromEnd=*/false);
          }
          break;
        }
      }
    }
  }
}

}  // namespace ProjectKey
