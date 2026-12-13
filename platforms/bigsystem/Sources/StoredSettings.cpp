#include "StoredSettings.h"

#include <charconv>
#include <cstdio>
#include <cstring>

#include <bs/settings.h>

namespace ProjectKey::BigSystem {
namespace {

// Room for any int written as decimal text, its sign included.
constexpr size_t kValueBytes = 16;

std::optional<int> ReadStored(Setting setting) {
  const char* name = Settings::Name(setting);
  char text[kValueBytes];
  uint32_t length = 0;
  const BsStatus status = BsReadAppSetting(kSettingsKey, sizeof kSettingsKey - 1, name,
                                           static_cast<uint32_t>(std::strlen(name)), text, sizeof text, &length);
  if (status == BS_STATUS_NOT_FOUND) return std::nullopt;
  if (BS_FAILED(status)) {
    std::fprintf(stderr, "Project Key: cannot read the setting %s (%d)\n", name, static_cast<int>(status));
    return std::nullopt;
  }
  int value = 0;
  const auto [end, error] = std::from_chars(text, text + length, value);
  if (error != std::errc() || end != text + length) {
    std::fprintf(stderr, "Project Key: the setting %s is not a number; using the default\n", name);
    return std::nullopt;
  }
  return value;
}

}  // namespace

std::optional<int> StoredSettings::stored(Setting setting) const {
  auto found = read_.find(setting);
  if (found == read_.end()) found = read_.emplace(setting, ReadStored(setting)).first;
  return found->second;
}

void StoredSettings::set(Setting setting, int value) {
  read_[setting] = value;
  const char* name = Settings::Name(setting);
  char text[kValueBytes];
  const auto [end, error] = std::to_chars(text, text + sizeof text, value);
  const BsStatus status = BsWriteAppSetting(kSettingsKey, sizeof kSettingsKey - 1, name,
                                            static_cast<uint32_t>(std::strlen(name)), text,
                                            static_cast<uint32_t>(end - text));
  // Kept for this run either way; only the next start would lose it.
  if (error != std::errc() || BS_FAILED(status)) {
    std::fprintf(stderr, "Project Key: cannot save the setting %s (%d)\n", name, static_cast<int>(status));
  }
}

}  // namespace ProjectKey::BigSystem
