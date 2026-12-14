// GTK and Qt share page placement and the rules for disabling incompatible controls.
#undef NDEBUG
#include <cassert>
#include <map>
#include <string>
#include "Rows.h"

using namespace ProjectKey::SettingsRows;

int main() {
  // Use a private data directory. Checking or retrying must leave partial files intact.
  char temp[] = "/tmp/projectkey-rows-XXXXXX";
  assert(mkdtemp(temp) && setenv("XDG_DATA_HOME", temp, 1) == 0);
  const auto& speech = SpeechAddOn("blackbear");
  const auto folder = speech.downloaded();
  assert(InstalledAddOnText(speech) == "未下載");
  assert(DownloadAction(&speech) == "下載");
  std::filesystem::create_directories(folder / "invalid.partial");
  assert(!HasPartialDownload(speech));
  assert(!CanRemoveAddOn(speech));
  auto partial = StartModels("2026-12-11", folder);
  assert(partial.lock);
  assert(std::filesystem::exists(folder / "invalid.partial"));
  for (auto name : speech.files) std::ofstream(partial.path / name) << "test";
  assert(InstalledAddOnText(speech) == "下載未完成");
  assert(DownloadAction(&speech) == "重新下載");
  assert(AddOnRetry(speech).find("重試") != std::string::npos);
  assert(std::filesystem::exists(partial.path / "speech.gguf"));
  assert(!StartModels("2026-12-12", folder).lock);
  assert(!RemoveAddOn(speech));
  assert(partial.finish());
  partial = {};
  auto replacement = StartModels("2026-12-11", folder);
  assert(replacement.lock);
  std::filesystem::create_directory(replacement.path / "models-version.txt");
  assert(!replacement.finish());
  assert(std::filesystem::exists(folder / "2026-12-11/speech.gguf"));
  replacement.abandon();
  replacement = {};
  auto repair = StartModels("2026-12-11", folder);
  for (auto name : speech.files) std::ofstream(repair.path / name) << "replacement";
  assert(repair.finish());
  assert(std::filesystem::file_size(folder / "2026-12-11/speech.gguf") == 11);
  repair = {};
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  std::filesystem::create_directories(folder / "2026-12-12.partial");
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  assert(InstalledAddOnText(SpeechAddOn("speech")) == "未下載");
  const auto& qwen = SpeechAddOn("speech");
  assert(CanRemoveAddOn(speech) && !CanRemoveAddOn(qwen));
  auto interrupted = StartModels("2026-12-11", qwen.downloaded());
  assert(interrupted.lock);
  std::ofstream(interrupted.path / "speech.gguf") << "partial";
  interrupted = {};  // window closed mid-download
  assert(CanRemoveAddOn(qwen));
  assert(RemoveAddOn(qwen));
  assert(!CanRemoveAddOn(qwen) && !std::filesystem::exists(qwen.downloaded()));
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  assert(RemoveAddOn(speech));
  assert(!CanRemoveAddOn(speech) && !std::filesystem::exists(folder));
  assert(DownloadAction(&speech) == "下載");
  ProjectKey::TypingStats sample((UserData() / "typing-stats.txt").string());
  sample.press(30, 0, 20261214);
  sample.flush(true);
  assert(TypingReport().view.totals[0] == "1");
  assert(TypingReport(true).message.starts_with("尚無統計") && !std::filesystem::exists(UserData() / "typing-stats.txt"));
  std::filesystem::remove_all(temp);

  std::map<std::string, std::string> config = {
      {"TraditionalChinese", "True"}, {"Japanese", "關閉"}, {"KeyboardLayout", "大千"}, {"SimplifiedKeyboardLayout", "與繁體相同"}};
  std::map<std::string, const Row*> rows;
  std::map<std::string, std::string> pages;
  for (const Group& group : Groups()) {
    for (const Row& row : group.rows) {
      if (!*row.key) continue;
      assert(rows.emplace(row.key, &row).second);
      pages[row.key] = group.title;
    }
  }
  auto enabled = [&](const char* key) {
    return RowEnabled(*rows.at(key), [&](const std::string& name) { return config[name]; });
  };
  assert(pages.at("TypingStats") == "打字統計" && !enabled("SwitchLife"));
  config["TypingStats"] = "True";
  assert(enabled("SwitchLife") && std::string(rows.at("SwitchLife")->values[3]) == "50000000");
  assert(pages.at("ShiftToggle") == "快捷鍵" && pages.at("EnglishMode") == "輸入方式");
  assert(pages.at("CandidatePosition") == "選字" && pages.at("TypingCandidates") == "候選視窗");
  assert(!enabled("TraditionalChinese") && !enabled("ShiftToggle") && !enabled("CapsLockToggle"));
  assert(!enabled("ModePerApp"));
  assert(pages.at("ShowWidthFill") == "候選視窗" && !enabled("ShowWidthFill"));
  config["FullWidthToggle"] = "True";
  assert(enabled("ShowWidthFill"));
  config["FullWidthToggle"] = "False";
  config["Japanese"] = "羅馬字";
  assert(enabled("ModePerApp"));
  assert(enabled("TraditionalChinese") && enabled("ShiftToggle") && !enabled("CapsLockToggle"));
  config["TraditionalChinese"] = "False";
  assert(!enabled("ShiftToggle") && !enabled("BoBan"));
  config["EnglishMode"] = "True";
  assert(enabled("ShiftToggle") && enabled("CapsLockToggle"));
  config["TraditionalChinese"] = "True";
  config["Japanese"] = "關閉";
  config["SimplifiedToggle"] = "True";
  assert(!enabled("SimplifiedKey"));
  config["Simplified"] = "True";
  assert(enabled("SimplifiedKey"));
  config["EnglishMode"] = "False";
  assert(enabled("ModePerApp"));

  config["OmitTones"] = "True";
  config["Abbreviated"] = "True";
  assert(!enabled("OmitTones"));
  config["Abbreviated"] = "False";
  assert(enabled("OmitTones") && config["OmitTones"] == "True");
  config["BoBan"] = "True";
  for (auto key : {"CandidatePosition", "SpaceAction", "ReturnAction", "OmitTones", "Abbreviated", "TypingCandidates",
                   "KeypadPicks", "NextDoubtful", "AssociatedPhrases"}) {
    assert(!enabled(key));
  }
  assert(!enabled("CompositionLimit") && !enabled("DigitPicks"));
  config["SimplifiedKeyboardLayout"] = "漢語拼音";
  assert(enabled("CompositionLimit") && !enabled("DigitPicks"));
  assert(enabled("BoBan") && enabled("Abbreviated") && enabled("TypingCandidates") && !enabled("OmitTones"));
  config["BoBan"] = "False";
  assert(enabled("NextDoubtful") && enabled("ProofPreview") && enabled("ChoosingProof"));
  config["KeyboardLayout"] = "微軟雙拼";
  assert(!enabled("NextDoubtful") && !enabled("ProofPreview") && !enabled("ChoosingProof"));
  assert(!enabled("BoBan") && enabled("ReturnAction"));
  config["InputWindow"] = "True";
  assert(!enabled("ProofPreview") && !enabled("ChoosingProof"));
  config["Vertical"] = "直式";
  assert(!enabled("RowWidth"));
  assert(!enabled("KeypadPicks"));
  config["TypingCandidates"] = "True";
  assert(enabled("DigitPicks") && enabled("CompositionLimit"));
  assert(enabled("KeypadPicks"));
}
