#include "engines/Composer.h"
#include <iostream>
#include <sstream>
#include <stdexcept>
using namespace ProjectKey;
using namespace Formosa::Mandarin;

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  std::string dir = std::string(argv[1]) + "/";
  auto lm = std::make_shared<Lexicon>();
  auto b = std::make_shared<Bigram>();
  auto c = std::make_shared<CharModel>();
  auto m = std::make_shared<SentenceModel>();
  lm->loadLanguageModel((dir + "data.txt").c_str());
  if (!lm->isDataModelLoaded() || !b->load(dir+"bigram.bin") || !c->load(dir+"chars.bin") ||
      !m->load(dir+"sentence.bin")) throw std::runtime_error("Missing model");
  auto layout = BopomofoKeyboardLayout::StandardLayout();
  std::string id, reading;
  while (std::getline(std::cin,id,'\t') && std::getline(std::cin,reading)) {
    std::istringstream input(reading);
    std::string syllable, pinyin, zhuyin;
    while (input >> syllable) {
      auto bpmf = BopomofoSyllable::FromComposedString(syllable);
      auto keys = layout->keySequenceFromSyllable(bpmf);
      auto py = bpmf.HanyuPinyinString(false,true);
      if (keys.empty() || py.empty()) throw std::runtime_error(id + syllable);
      zhuyin += keys;
      if (std::string("3467").find(keys.back()) == std::string::npos) zhuyin += ' ';
      pinyin += py;
    }
    for (bool py : {true,false}) {
      Composer a(lm,b,nullptr,Composer::kContextWeight,Composer::kTrigramWeight,c,Composer::kCharWeight,
                 nullptr,true,false,false,layout,py ? Romanization::kHanyu : Romanization::kNone);
      a.setDeferredRerank(true);
      a.setSentenceModel(m);
      auto& keys = py ? pinyin : zhuyin;
      for (char k : keys) {
        auto status = k == ' ' ? a.completeWithFirstTone() : a.typeReadingKey(k);
        if (status != Composer::KeyResult::kHandled) throw std::runtime_error(id + keys);
      }
      a.endOpenSyllable();
      auto base = a.text();
      a.refine();
      std::cout << id << '\t' << (py ? "拼音" : "注音") << '\t' << keys << '\t' << base << '\t' << a.text() << '\n';
    }
  }
}
