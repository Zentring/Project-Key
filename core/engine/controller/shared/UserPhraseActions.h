// Stateless helpers for user phrase promotion, exclusion, and undo shared across IME sessions.
#pragma once

#include <string>

#include "common/PhraseFile.h"
#include "controller/Environment.h"

namespace ProjectKey {

// After a write of ours, force files to be reloaded even on coarse filesystem timestamps (Windows).
inline void ReloadPhrasesAfterEdit(Environment& env) {
  env.userPhrasesStamp.reset();
  env.excludedPhrasesStamp.reset();
  env.englishPhrasesStamp.reset();
  env.japanesePhrasesStamp.reset();
  env.japaneseExcludedStamp.reset();
  ReloadUserPhrases(env);
}

// Appends `word reading\n` to `path` if not already present, then reloads user phrases.
inline bool AppendUniquePhraseLine(Environment& env, const std::string& path,
                                   const std::string& word, const std::string& reading,
                                   std::string* writtenLine = nullptr) {
  if (path.empty() || word.empty() || reading.empty()) return false;
  std::string line = word + ' ' + reading + '\n';
  std::string existing = ReadWholeFile(path);
  if (HasLine(existing, line) || !AppendLine(path, line)) return false;
  ReloadPhrasesAfterEdit(env);
  if (writtenLine) *writtenLine = std::move(line);
  return true;
}

// Appends an exclusion line (`word reading\n`) and reloads user phrases.
inline bool AppendExclusionLine(Environment& env, const std::string& path,
                                const std::string& word, const std::string& reading,
                                std::string* writtenLine = nullptr) {
  if (path.empty() || word.empty() || reading.empty()) return false;
  std::string line = word + ' ' + reading + '\n';
  if (!AppendLine(path, line)) return false;
  ReloadPhrasesAfterEdit(env);
  if (writtenLine) *writtenLine = std::move(line);
  return true;
}

// Removes a previously appended phrase/exclusion line and reloads user phrases.
inline bool UndoPhraseFileLine(Environment& env, const std::string& path, const std::string& line,
                               std::string* wordOut = nullptr) {
  if (path.empty() || line.empty() || !RemoveLastLine(path, line)) return false;
  ReloadPhrasesAfterEdit(env);
  if (wordOut) *wordOut = line.substr(0, line.find(' '));
  return true;
}

}  // namespace ProjectKey
