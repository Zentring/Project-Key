// Tracks one inline composition. Geometry is in the host's own coordinate system.
#pragma once

#include <cmath>
#include <string>
#include "common/Client.h"
#include "common/Utf8.h"

namespace ProjectKey {

class CaretTracker {
 public:
  struct Point {
    double x = 0, y = 0, height = 0;
    bool valid() const {
      return std::isfinite(x) && std::isfinite(y) && std::isfinite(height) && height > 0 && (x || y);
    }
  };

  // Ignore edits within the unfinished syllable, including a one-symbol
  // reading. Keep the suffix when editing in the middle of a sentence.
  void edit(const Composition& composition) {
    uint32_t anchor = composition.panelCaret();
    if (anchor == composition.caret) return edit(composition.text, anchor);
    size_t start = Utf8Bytes(composition.text, anchor);
    size_t end = Utf8Bytes(composition.text, composition.caret);
    edit(composition.text.substr(0, start) + composition.text.substr(end), anchor);
  }

  // Only predict for appending full-width text. Conversion, cursor navigation,
  // deletion and mixed-width runs must be free to move in either direction.
  void edit(const std::string& text, uint32_t caret) {
    if (text == text_ && caret == caret_) return;  // redraw or deferred rerank
    bool append = atEnd_ && text.size() > text_.size() && text.starts_with(text_);
    unsigned count = 0;
    if (append) {
      for (size_t i = text_.size(); i < text.size();) {
        char32_t c = NextCodePoint(text, i);
        if (!((c >= 0x3105 && c <= 0x312f) || (c >= 0x3400 && c <= 0x9fff))) {
          append = false;
          break;
        }
        ++count;
      }
    }
    atEnd_ = caret == Utf16Length(text);
    steps_ = append && atEnd_ && count <= 4 ? count : 0;
    base_ = steps_ ? shown_ : Point{};
    if (!steps_) {
      shown_ = {};
      advance_ = 0;
    }
    text_ = text;
    caret_ = caret;
  }

  // Repeated layout notifications for the same edit use the same baseline.
  // Accept a fresh coordinate immediately, including a wrap or a scale change.
  Point resolve(Point host) {
    if (base_.valid() && (!host.valid() || (std::abs(host.y - base_.y) < base_.height * 0.5 &&
                                            std::abs(host.height - base_.height) < base_.height * 0.25))) {
      double dx = host.x - base_.x;
      double unit = advance_ > 0 ? advance_ : base_.height * 0.85;
      // Past the new characters, the host still has the caret after the Zhuyin they replaced.
      if (!host.valid() || (dx <= 0.5 && dx >= -base_.height * 12) || dx > (steps_ + 0.5) * unit) {
        shown_ = base_;
        shown_.x += steps_ * unit;
        estimated_ = true;
        return shown_;
      }
      double step = dx / steps_;
      if (!estimated_ && step >= host.height * 0.45 && step <= host.height * 1.5) advance_ = step;
    } else {
      advance_ = 0;
    }
    estimated_ = false;
    shown_ = host;
    return shown_;
  }

 private:
  std::string text_;
  uint32_t caret_ = 0;
  bool atEnd_ = true, estimated_ = false;
  unsigned steps_ = 0;
  double advance_ = 0;
  Point base_, shown_;
};

}  // namespace ProjectKey
