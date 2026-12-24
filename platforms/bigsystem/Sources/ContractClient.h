// What the Controller does to the app, as operations of Big System's input method contract
// (<bs/ime.h>). A reply says whether the key was taken before its operations, and the Controller
// knows that only after it has acted, so the operations are kept until the reply is written.
#pragma once

#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "controller/Controller.h"
#include "bs/ime.h"

namespace ProjectKey::BigSystem {

struct InsertText {
  std::string text;
};
struct SetComposition {
  std::string text;
  uint32_t caret, activeStart, activeLength;  // UTF-8 bytes, as the contract counts
};
struct ShowPanel {
  PanelContent content;
};
struct HidePanel {};
struct ShowIndicator {
  std::string label;
  uint32_t mode;  // BS_IME_MODE_*
};
struct Beep {};
struct DeleteBeforeCaret {
  uint32_t characters;
};

using Operation = std::variant<InsertText, SetComposition, ShowPanel, HidePanel, ShowIndicator, Beep, DeleteBeforeCaret>;

class ContractClient final : public Client {
 public:
  void insertText(const std::string& text) override;
  void setComposition(const Composition& composition) override;
  void showPanel(const PanelContent& content) override;
  void hidePanel() override;
  void showIndicator(const std::string& label) override;
  void beep() override;
  // What the app last reported before its caret, with what this engine has done to it since. Unknown
  // from FOCUS_IN until the app reports: apps that never do (a terminal) keep Controller's fallback.
  std::string textBeforeCaret() override { return textBeforeCaret_.value_or(""); }
  bool knowsTextBeforeCaret() const override { return textBeforeCaret_.has_value(); }
  void setTextBeforeCaret(std::string text) { textBeforeCaret_ = std::move(text); }
  void forgetTextBeforeCaret() { textBeforeCaret_.reset(); }

  // Writes the operations kept since the last call, and forgets them.
  void writeOperations(BsImeWriter& writer);
  // Drops what was recorded without writing it: what the engine did on its own, with no request to answer.
  void discardOperations() { operations_.clear(); }

 private:
  // Deletes the UTF-16 units a composition takes the place of, as characters the app backspaces over.
  void deleteReplaced(uint32_t units);

  std::vector<Operation> operations_;
  std::optional<std::string> textBeforeCaret_;
};

}  // namespace ProjectKey::BigSystem
