#include "Keys.h"

#include <string>

namespace ProjectKey::BigSystem {

namespace {

struct NamedKey {
  uint32_t contract;
  Key key;
  const char* characters;  // what the key types, for the keys that type something
};

constexpr NamedKey kNamedKeys[] = {
    {BS_IME_KEY_SPACE, Key::kSpace, " "},      {BS_IME_KEY_RETURN, Key::kReturn, ""},
    {BS_IME_KEY_TAB, Key::kTab, ""},           {BS_IME_KEY_BACKSPACE, Key::kBackspace, ""},
    {BS_IME_KEY_ESCAPE, Key::kEscape, ""},     {BS_IME_KEY_LEFT, Key::kLeft, ""},
    {BS_IME_KEY_RIGHT, Key::kRight, ""},       {BS_IME_KEY_UP, Key::kUp, ""},
    {BS_IME_KEY_DOWN, Key::kDown, ""},         {BS_IME_KEY_HOME, Key::kHome, ""},
    {BS_IME_KEY_END, Key::kEnd, ""},           {BS_IME_KEY_PAGE_UP, Key::kPageUp, ""},
    {BS_IME_KEY_PAGE_DOWN, Key::kPageDown, ""}, {BS_IME_KEY_DELETE, Key::kForwardDelete, ""},
};

bool Has(const BsImeKey& key, uint32_t modifier) { return (key.modifiers & modifier) != 0; }

std::optional<NamedKey> NamedKeyOf(uint32_t contract) {
  for (const NamedKey& named : kNamedKeys) {
    if (named.contract == contract) return named;
  }
  return std::nullopt;
}

}  // namespace

ModifierKey ModifierOf(const BsImeKey& key) {
  switch (key.key) {
    case BS_IME_KEY_SHIFT:
      return ModifierKey::kShift;
    case BS_IME_KEY_CAPS_LOCK:
      return ModifierKey::kCapsLock;
    case BS_IME_KEY_CONTROL:
    case BS_IME_KEY_ALT:
    case BS_IME_KEY_META:
      return ModifierKey::kOther;
    default:
      return ModifierKey::kNone;
  }
}

KeyEvent KeyEventOf(const BsImeKey& key) {
  KeyEvent event;
  if (std::optional<NamedKey> named = NamedKeyOf(key.key)) {
    event.key = named->key;
    event.characters = named->characters;
  } else {
    event.key = Key::kCharacter;
    event.characters.assign(key.text.text, key.text.length);
  }
  event.shift = Has(key, BS_IME_MOD_SHIFT);
  event.control = Has(key, BS_IME_MOD_CONTROL);
  event.alt = Has(key, BS_IME_MOD_ALT);
  event.win = Has(key, BS_IME_MOD_META);
  event.capsLock = Has(key, BS_IME_MOD_CAPS_LOCK);
  event.numpad = Has(key, BS_IME_MOD_NUMPAD);
  event.isP = key.physical == 'p' || key.physical == 'P';
  event.digitKey = key.digit >= '1' && key.digit <= '9' ? static_cast<char>(key.digit) : 0;
  return event;
}

}  // namespace ProjectKey::BigSystem
