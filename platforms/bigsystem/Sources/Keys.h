// Big System's input method contract (<bs/ime.h>) keys, as the Controller takes them.
#pragma once

#include <optional>

#include "controller/Controller.h"
#include "bs/ime.h"

namespace ProjectKey::BigSystem {

// What a modifier key does to the Controller; the contract sends modifiers as keys of their own.
enum class ModifierKey { kNone, kShift, kCapsLock, kOther };

ModifierKey ModifierOf(const BsImeKey& key);

// The KeyEvent for a key that is not a modifier.
KeyEvent KeyEventOf(const BsImeKey& key);

}  // namespace ProjectKey::BigSystem
