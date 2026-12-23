// 自訂選字鍵's check for the settings window: the engine's own (common/Settings.h), so the window says
// what the engine takes.
#include "Returned.h"
#include "common/Settings.h"

// What is wrong with the keys, in UTF-8; null when they can pick.
extern "C" __declspec(dllexport) char* SelectionKeysError(const char* keys) noexcept {
  return Returned(ProjectKey::SelectionKeysError(keys));
}
