#include "Common/Layout.h"

#include <algorithm>
#include <cmath>

#include "common/Client.h"

using Microsoft::WRL::ComPtr;

namespace ProjectKey::Layout {

Fonts::Fonts() {
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(factory_.GetAddressOf())))) {
    return;
  }
  proof_ = makeFormat(kTextFont, kProofSize, DWRITE_FONT_WEIGHT_NORMAL);
  candidate_ = makeFormat(kTextFont, kCandidateSize, DWRITE_FONT_WEIGHT_NORMAL);
  label_ = makeFormat(kMonoFont, kLabelSize, DWRITE_FONT_WEIGHT_MEDIUM);
  page_ = makeFormat(kMonoFont, kPageSize, DWRITE_FONT_WEIGHT_MEDIUM);
  key_ = makeFormat(kKeyFont, kKeySize, DWRITE_FONT_WEIGHT_MEDIUM);
  badge_ = makeFormat(kTextFont, kBadgeSize, DWRITE_FONT_WEIGHT_MEDIUM);
  if (ok()) {
    cellPadding_ = kCellSide + widthOf(L"6", label()) + kLabelGap + kCellSide;
    emWidth_ = widthOf(L"國", candidate());
    columnWidth_ = cellWidth(L"國國");
  }
}

ComPtr<IDWriteTextFormat> Fonts::makeFormat(const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight) const {
  // Cascadia Mono ships with Windows 11; older systems have Consolas.
  if (family == kMonoFont) {
    ComPtr<IDWriteFontCollection> fonts;
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(factory_->GetSystemFontCollection(&fonts)) && SUCCEEDED(fonts->FindFamilyName(family, &index, &exists)) && !exists) {
      family = L"Consolas";
    }
  }
  ComPtr<IDWriteTextFormat> format;
  if (FAILED(factory_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                                        L"zh-TW", &format))) {
    return nullptr;
  }
  format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  return format;
}

float Fonts::widthOf(const std::wstring& text, IDWriteTextFormat* format) const {
  if (text.empty()) return 0;
  ComPtr<IDWriteTextLayout> layout;
  if (FAILED(factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format, 10000, 1000, &layout))) return 0;
  DWRITE_TEXT_METRICS metrics{};
  layout->GetMetrics(&metrics);
  return std::ceil(metrics.widthIncludingTrailingWhitespace);
}

float Fonts::cellWidth(const std::wstring& candidate) const {
  return cellPadding_ + widthOf(candidate, this->candidate());
}

int Fonts::span(const std::wstring& candidate) const {
  int span = static_cast<int>(std::ceil((cellWidth(candidate) + kCellGap) / (columnWidth_ + kCellGap)));
  return std::max(1, std::min(kMaxGridColumns, span));
}

int Fonts::span(std::string_view utf8Candidate) const {
  if (int units = EstimatedFullWidthUnits(utf8Candidate); units > 0) {
    return EstimatedColumns(units, cellPadding_, emWidth_, columnWidth_, kMaxGridColumns);
  }
  int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Candidate.data(), static_cast<int>(utf8Candidate.size()), nullptr, 0);
  std::wstring wide(wideLen > 0 ? wideLen : 0, L'\0');
  if (wideLen > 0) MultiByteToWideChar(CP_UTF8, 0, utf8Candidate.data(), static_cast<int>(utf8Candidate.size()), wide.data(), wideLen);
  return span(wide);
}

}  // namespace ProjectKey::Layout
