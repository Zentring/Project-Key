#include "ContractClient.h"

#include <optional>
#include <utility>

namespace ProjectKey::BigSystem {

namespace {

constexpr unsigned char kContinuationMask = 0xC0, kContinuation = 0x80;
constexpr unsigned char kFourByteLead = 0xF0;  // a character outside the BMP: two UTF-16 units

// The UTF-8 bytes of `text` before its first `units` UTF-16 code units, as the Controller counts them.
uint32_t Utf8OffsetOf(const std::string& text, uint32_t units) {
  size_t offset = 0;
  uint32_t counted = 0;
  while (offset < text.size() && counted < units) {
    const auto lead = static_cast<unsigned char>(text[offset]);
    counted += lead >= kFourByteLead ? 2 : 1;
    ++offset;
    while (offset < text.size() && (static_cast<unsigned char>(text[offset]) & kContinuationMask) == kContinuation) ++offset;
  }
  return static_cast<uint32_t>(offset);
}

uint32_t Length(const std::string& text) { return static_cast<uint32_t>(text.size()); }

// The badge ModeLabel gives, as the status bar's mode.
uint32_t ModeOf(const std::string& label) {
  std::optional<ModeGlyph> glyph = ModeGlyphOf(label);
  if (!glyph) return BS_IME_MODE_UNKNOWN;
  return glyph->glyph == "A" ? BS_IME_MODE_ENGLISH : BS_IME_MODE_NATIVE;
}

uint32_t PanelFlagsOf(const PanelContent& content) {
  uint32_t flags = 0;
  if (content.expanded) flags |= BS_IME_PANEL_EXPANDED;
  if (content.vertical) flags |= BS_IME_PANEL_VERTICAL;
  if (content.excluding) flags |= BS_IME_PANEL_EXCLUDING;
  return flags;
}

void WritePanel(BsImeWriter& writer, const PanelContent& content) {
  BsBeginImePanel(&writer, PanelFlagsOf(content), content.selectedRow, content.selection, content.pageLabel.data(),
                  Length(content.pageLabel), content.pendingReading.data(), Length(content.pendingReading),
                  static_cast<uint32_t>(content.rows.size()));
  for (const std::vector<std::string>& row : content.rows) {
    BsAddImePanelRow(&writer, static_cast<uint32_t>(row.size()));
    for (const std::string& cell : row) BsAddImePanelCell(&writer, cell.data(), Length(cell));
  }
  BsEndImeOperation(&writer);
}

struct OperationWriter {
  BsImeWriter& writer;
  void operator()(const InsertText& operation) const {
    BsInsertImeText(&writer, operation.text.data(), Length(operation.text));
  }
  void operator()(const SetComposition& operation) const {
    BsSetImeComposition(&writer, operation.text.data(), Length(operation.text), operation.caret, operation.activeStart,
                        operation.activeLength);
  }
  void operator()(const ShowPanel& operation) const { WritePanel(writer, operation.content); }
  void operator()(const HidePanel&) const { BsHideImePanel(&writer); }
  void operator()(const ShowIndicator& operation) const {
    BsShowImeIndicator(&writer, operation.label.data(), Length(operation.label), operation.mode);
  }
  void operator()(const Beep&) const { BsBeepIme(&writer); }
};

}  // namespace

void ContractClient::insertText(const std::string& text) { operations_.emplace_back(InsertText{text}); }

void ContractClient::setComposition(const Composition& composition) {
  const std::string& text = composition.text;
  const uint32_t activeStart = Utf8OffsetOf(text, composition.activeStart);
  const uint32_t activeEnd = Utf8OffsetOf(text, composition.activeStart + composition.activeLength);
  operations_.emplace_back(SetComposition{text, Utf8OffsetOf(text, composition.caret), activeStart, activeEnd - activeStart});
}

void ContractClient::showPanel(const PanelContent& content) { operations_.emplace_back(ShowPanel{content}); }

void ContractClient::hidePanel() { operations_.emplace_back(HidePanel{}); }

void ContractClient::showIndicator(const std::string& label) {
  operations_.emplace_back(ShowIndicator{label, ModeOf(label)});
}

void ContractClient::beep() { operations_.emplace_back(Beep{}); }

void ContractClient::writeOperations(BsImeWriter& writer) {
  for (const Operation& operation : operations_) std::visit(OperationWriter{writer}, operation);
  operations_.clear();
}

}  // namespace ProjectKey::BigSystem
