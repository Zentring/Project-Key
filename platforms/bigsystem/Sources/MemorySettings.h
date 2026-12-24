// Settings kept for as long as the engine runs, every start beginning from the defaults
// (Settings::DefaultValue): the self-test's, so it types the same on every machine.
#pragma once

#include <map>
#include <optional>

#include "controller/Controller.h"

namespace ProjectKey::BigSystem {

class MemorySettings final : public Settings {
 public:
  std::optional<int> stored(Setting setting) const override {
    auto found = values_.find(setting);
    if (found == values_.end()) return std::nullopt;
    return found->second;
  }
  void set(Setting setting, int value) override { values_[setting] = value; }

 private:
  std::map<Setting, int> values_;
};

}  // namespace ProjectKey::BigSystem
