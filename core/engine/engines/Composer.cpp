#include "engines/Composer.h"

#include "engines/japanese/JapaneseComposer.h"
#include "engines/pinyin/PinyinComposer.h"
#include "engines/zhuyin/ZhuyinComposer.h"

namespace ProjectKey {

Composer::Composer(std::shared_ptr<Lexicon> lm, std::shared_ptr<const Bigram> bigram,
                   std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
                   double contextWeight, double trigramWeight,
                   std::shared_ptr<const CharModel> chars, double charWeight,
                   std::shared_ptr<const PersonalModel> personal, bool abbreviated,
                   bool omitTones, bool fuzzy,
                   const Formosa::Mandarin::BopomofoKeyboardLayout* layout,
                   Romanization romanization) {
  if (romanization != Romanization::kNone) {
    impl_ = std::make_unique<PinyinComposer>(std::move(lm), std::move(bigram), std::move(userModel),
                                             contextWeight, trigramWeight, std::move(chars), charWeight,
                                             std::move(personal), abbreviated, fuzzy, romanization);
  } else if (lm && lm->isJapanese()) {
    impl_ = std::make_unique<JapaneseComposer>(std::move(lm), nullptr, std::move(bigram),
                                               std::move(userModel), 1, layout);
  } else {
    impl_ = std::make_unique<ZhuyinComposer>(std::move(lm), std::move(bigram), std::move(userModel),
                                             contextWeight, trigramWeight, std::move(chars), charWeight,
                                             std::move(personal), abbreviated, omitTones, fuzzy, layout);
  }
}

Composer::~Composer() = default;
Composer::Composer(Composer&&) noexcept = default;
Composer& Composer::operator=(Composer&&) noexcept = default;

}  // namespace ProjectKey
