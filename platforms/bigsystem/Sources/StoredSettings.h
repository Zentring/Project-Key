// Settings kept in the user's settings store (<bs/settings.h>), under this program's own key, one value per
// setting named Settings::Name and written as decimal text. What was read is kept, so a key press asks the
// store at most once per setting; a write goes to the store and the copy together.
#pragma once

#include <map>
#include <optional>

#include "controller/Controller.h"

namespace ProjectKey::BigSystem {

// The key under Me:\Settings\Apps the settings are in, as the program's place under Apps:.
inline constexpr char kSettingsKey[] = "ProjectKey\\ProjectKey";

class StoredSettings final : public Settings {
 public:
  std::optional<int> stored(Setting setting) const override;
  void set(Setting setting, int value) override;
  // Drops what was read, so the next read sees what another program (the settings page) wrote since.
  void forget() { read_.clear(); }

 private:
  mutable std::map<Setting, std::optional<int>> read_;
};

}  // namespace ProjectKey::BigSystem
