// What the Controller does to the app, as operations of Big System's input method contract
// (<bs/ime.h>). A reply says whether the key was taken before its operations, and the Controller
// knows that only after it has acted, so the operations are kept until the reply is written.
#pragma once

#include <string>
#include <variant>
#include <vector>

#include "Controller.h"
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

using Operation = std::variant<InsertText, SetComposition, ShowPanel, HidePanel, ShowIndicator, Beep>;

class ContractClient final : public Client {
 public:
  void insertText(const std::string& text) override;
  void setComposition(const Composition& composition) override;
  void showPanel(const PanelContent& content) override;
  void hidePanel() override;
  void showIndicator(const std::string& label) override;
  void beep() override;
  // The contract does not carry the text before the caret yet.
  std::string textBeforeCaret() override { return {}; }
  bool knowsTextBeforeCaret() const override { return false; }

  // Writes the operations kept since the last call, and forgets them.
  void writeOperations(BsImeWriter& writer);
  // Drops what was recorded without writing it: what the engine did on its own, with no request to answer.
  void discardOperations() { operations_.clear(); }

 private:
  std::vector<Operation> operations_;
};

}  // namespace ProjectKey::BigSystem
