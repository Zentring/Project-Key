// Usage: JapaneseEval <directory containing japanese.txt> [japanese-sentence.bin] < Mozc dictionary_oss/evaluation.tsv
#include <algorithm>
#include <iostream>
#include <sstream>
#include <string>

#include "engines/japanese/JapaneseComposer.h"
#include "model/Bigram.h"

int main(int argc, char** argv) {
  if (argc != 2 && argc != 3) return 2;
  using namespace ProjectKey;
  std::string base = std::string(argv[1]) + "/";
  auto lm = std::make_shared<Lexicon>();
  lm->loadLanguageModel((base + "japanese.txt").c_str());
  lm->setJapanese(base + "japanese-readings.tsv");
  auto pairs = std::make_shared<Bigram>();
  if (!lm->isDataModelLoaded() || !pairs->load(base + "japanese-bigram.bin")) return 2;
  std::shared_ptr<SentenceModel> sentences;
  if (argc == 3 && !(sentences = std::make_shared<SentenceModel>())->load(argv[2])) return 2;
  int required = 0, requiredHits = 0;
  int total = 0, first = 0, single = 0, found = 0, topTen = 0;
  for (std::string line; std::getline(std::cin, line);) {
    std::istringstream stream(line);
    std::string status, kana, reference, command, expected;
    for (auto* field : {&status, &kana, &reference, &command, &expected}) std::getline(stream, *field, '\t');
    if (status != "OK:" || !command.starts_with("Conversion Expected") || kana.empty() || expected.empty()) continue;
    JapaneseComposer composer(lm, nullptr, pairs);
    if (sentences) composer.setSentenceModel(sentences);
    JapaneseComposer::InsertKana(composer, kana);
    if (composer.isEmpty()) continue;
    ++total;
    std::string result = composer.text();
    if (result == expected) ++first;
    if (command == "Conversion Expected") {
      ++required;
      if (result == expected) ++requiredHits;
    }
    int rank = 0;
    if (auto span = composer.conversionSpan(0, composer.readingCount())) {
      ++single;
      auto candidates = composer.candidates(*span);
      auto it = std::find(candidates.begin(), candidates.end(), expected);
      if (it != candidates.end()) {
        ++found;
        rank = 1 + static_cast<int>(it - candidates.begin());
        if (rank <= 10) ++topTen;
      }
    }
    std::cout << kana << '\t' << expected << '\t' << result << '\t' << rank << '\n';
  }
  std::cerr << "Required first " << requiredHits << "/" << required << ", all first " << first << "/" << total << ", single-span candidates " << found << "/" << single
            << ", single-span top ten " << topTen << "/" << single << '\n';
  return total ? 0 : 1;
}
