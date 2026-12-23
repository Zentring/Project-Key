// What the settings windows list and delete of what the input method learned, read from and
// written to its files in the user's data folder: the words chosen (choices.txt, and
// pinyin-choices.txt for romanized input) and the character triples typed (personal.txt). The
// input method reads a file again once it changed (ReloadLearning), so no message is sent to it.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ProjectKey::LearningRecords {

struct Choice {
  std::string word;
  std::string reading;   // as stored: syllables joined by '-'
  bool pinyin = false;   // from pinyin-choices.txt
  bool newWord = false;  // learned as a new word (UserChoices::kNewWordKey)
  int64_t day = 0;       // the latest record's
};

struct Typed {
  std::string triple;  // as personal.txt writes it, '^' for a sentence's start or end
  std::string text;    // without the '^'
  bool start = false, end = false;
  uint32_t count = 0;
};

// One per word and reading, newest first.
std::vector<Choice> Choices(const std::filesystem::path& folder);
// Every record of each word at its reading; false when a file could not be written.
bool ForgetChoices(const std::filesystem::path& folder, const std::vector<Choice>& choices);

// The most typed first.
std::vector<Typed> TypedText(const std::filesystem::path& folder);
bool ForgetTyped(const std::filesystem::path& folder, const std::vector<std::string>& triples);

// Removes the three files; false when one is left.
bool Clear(const std::filesystem::path& folder);

// Both lists as JSON, for the settings windows not written in C++:
// {"choices":[{"word","reading","pinyin","newWord"}],"typed":[{"triple","text","start","end","count"}]}
std::string Report(const std::filesystem::path& folder);

}  // namespace ProjectKey::LearningRecords
