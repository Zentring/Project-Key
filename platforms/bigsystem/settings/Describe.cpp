// Writes projectkey.settings, the description Big System's Settings draws the input method's pages from,
// out of the rows the Linux settings windows show (platforms/linux/Settings/Rows.h) and the engine's own
// names and defaults (core/engine/common/Settings.cpp).
//
// The format, one record per line, fields separated by tabs:
//   version 1
//   page    <title>
//   heading <title>                                 a group on the page
//   toggle  <name> <default> <title> <detail>       stored as 0 or 1
//   choice  <name> <default> <title> <detail>       followed by its options
//   option  <value> <text>
//   requires <name> <value>                         the row above applies only while <name> holds <value>
#define PROJECTKEY_VERSION "0"
#define PROJECTKEY_DATA_DIR ""
#include "Settings/Rows.h"
#include "common/Settings.h"

#include <cstdio>
#include <set>
#include <string>

namespace {

using ProjectKey::Setting;
using ProjectKey::Settings;
using ProjectKey::SettingsRows::Group;
using ProjectKey::SettingsRows::Row;

// The rows the engine alone honors. The rest need something this port does not have: the candidate
// window's looks, shortcuts it does not bind, a tray, updates, speech.
const std::set<std::string> kHonored = {
    "TraditionalChinese", "KeyboardLayout", "Simplified", "SimplifiedKeyboardLayout", "BoBan", "OmitTones",
    "ZhuyinReconversion", "DigitPicks", "CompositionLimit", "ShuangpinKeys", "Abbreviated", "FuzzySounds",
    "MixedInput", "CjkSpacing", "EnglishMode", "CapsLockToggle", "EnglishPhraseFirst", "Japanese",
    "JapanesePrivate", "JapaneseTraditional", "Juche", "ShiftToggle", "ShiftSide", "FullWidthToggle",
    "ControlPunctuation", "HalfWidthPunctuation", "BackslashKey", "EmojiList", "EnglishToZhuyin",
    "ZhuyinToEnglish", "TabSwitchesMode", "CandidatePosition", "NextDoubtful", "SelectionKeys", "KeypadPicks",
    "SpaceAction", "ReturnAction", "AddWordCursor", "TypingCandidates", "RememberChoices",
};

// Upstream writes a line under most rows; only the ones whose title does not say what they do are kept.
const std::set<std::string> kExplained = {
    "BoBan", "OmitTones", "Abbreviated", "FuzzySounds", "MixedInput", "ShuangpinKeys",
    "EnglishToZhuyin", "ZhuyinToEnglish",
};

// 選字鍵's last choice types the keys in a field of its own, which these pages do not have.
constexpr int kCustomSelectionChoice = 3;

bool FindSetting(const std::string& name, Setting& found) {
  for (int index = 0; index < static_cast<int>(Setting::kCount); index++) {
    if (name == Settings::Name(static_cast<Setting>(index))) {
      found = static_cast<Setting>(index);
      return true;
    }
  }
  return false;
}

// Choices listed as numbers (組字音節上限) are stored as the number; the others by their place.
bool StoresTheNumber(const std::string& name) { return name == "CompositionLimit"; }

void PrintRow(const char* kind, const std::string& name, Setting setting, const Row& row) {
  std::printf("%s\t%s\t%d\t%s\t%s\n", kind, name.c_str(), Settings::DefaultValue(setting), row.title,
              row.detail && kExplained.contains(name) ? row.detail : "");
}

void PrintLayouts(const Row& row) {
  int value = 0;
  for (const auto& method : *row.methods) {
    const auto& names = method.shown.empty() ? method.values : method.shown;
    if (std::string(method.name) == "與繁體相同") {
      std::printf("option\t-1\t%s\n", method.name);
      continue;
    }
    for (const char* layout : names) std::printf("option\t%d\t%s・%s\n", value++, method.name, layout);
  }
}

bool PrintSetting(const Row& row) {
  const std::string name = row.key;
  if (!kHonored.contains(name)) return false;
  Setting setting;
  if (!FindSetting(name, setting)) {
    std::fprintf(stderr, "Describe: the engine has no setting named %s\n", name.c_str());
    std::exit(1);
  }
  if (row.kind == Row::kToggle) {
    PrintRow("toggle", name, setting, row);
  } else if (row.kind == Row::kInputMethod) {
    PrintRow("choice", name, setting, row);
    PrintLayouts(row);
  } else if (row.kind == Row::kChoice) {
    PrintRow("choice", name, setting, row);
    const auto& names = row.shown.empty() ? row.values : row.shown;
    for (size_t index = 0; index < names.size(); index++) {
      const int value = StoresTheNumber(name) ? std::stoi(row.values[index]) : static_cast<int>(index);
      if (name == "SelectionKeys" && value == kCustomSelectionChoice) continue;
      std::printf("option\t%d\t%s\n", value, names[index]);
    }
  } else {
    return false;
  }
  if (row.enabledWith) std::printf("requires\t%s\t1\n", row.enabledWith);
  return true;
}

// A page is printed with only the groups that have a row left.
void PrintPage(const Group& page) {
  bool titled = false;
  const char* heading = "";
  bool headed = false;
  for (const Row& row : page.rows) {
    if (row.kind == Row::kHeading) {
      heading = row.title;
      headed = false;
      continue;
    }
    if (!kHonored.contains(row.key)) continue;
    if (!titled) std::printf("page\t%s\n", page.title);
    if (!headed) std::printf("heading\t%s\n", heading);
    titled = headed = true;
    PrintSetting(row);
  }
}

}  // namespace

int main(int count, char** arguments) {
  // Opened in binary mode: the reader expects bare line feeds.
  if (count != 2 || !std::freopen(arguments[1], "wb", stdout)) {
    std::fprintf(stderr, "usage: Describe <output file>\n");
    return 1;
  }
  std::printf("version\t1\n");
  for (const Group& page : ProjectKey::SettingsRows::Groups()) PrintPage(page);
}