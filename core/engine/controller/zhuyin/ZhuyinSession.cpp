#include "controller/zhuyin/ZhuyinSession.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

#include "common/PanelMetrics.h"
#include "common/PhraseFile.h"
#include "common/Utf8.h"
#include "controller/LearningStore.h"
#include "controller/Typing.h"
#include "controller/shared/PanelHelpers.h"
#include "controller/shared/UserPhraseActions.h"
#include "engines/japanese/JapaneseComposer.h"

namespace ProjectKey {

namespace {

constexpr char kKeySymbols[] = "_punctuation_list_";

const Formosa::Mandarin::BopomofoKeyboardLayout* ZhuyinLayoutOf(int value) {
  using Formosa::Mandarin::BopomofoKeyboardLayout;
  switch (value) {
    case 1: return BopomofoKeyboardLayout::ETenLayout();
    case 2: return BopomofoKeyboardLayout::HsuLayout();
    case 3: return BopomofoKeyboardLayout::ETen26Layout();
    case 4: return BopomofoKeyboardLayout::IBMLayout();
    default: return BopomofoKeyboardLayout::StandardLayout();
  }
}

bool HasToneKey(const IComposer& composer, const std::string& keys) {
  return std::any_of(keys.begin(), keys.end(), [&](char key) { return composer.isToneKey(key); });
}

bool Syllables(const IComposer& composer, const std::string& keys) {
  for (size_t start = 0; start <= keys.size();) {
    size_t end = keys.find(' ', start);
    if (end == std::string::npos) end = keys.size();
    std::string word = keys.substr(start, end - start);
    if (!word.empty() && !composer.isSyllableKeys(word + " ") && !composer.isSyllableKeys(word)) return false;
    start = end + 1;
  }
  return true;
}

bool PreviewCorrection(PanelContent& panel, const std::vector<Segment>& segments,
                       const ZhuyinComposer::Correction& item) {
  std::string before, after;
  bool found = false;
  for (const auto& segment : segments) {
    if (item.at < segment.start || item.at >= segment.start + segment.length) {
      (found ? after : before) += segment.text;
      continue;
    }
    size_t pos = 0, begin = 0, end = 0;
    for (size_t i = 0; i < segment.length; ++i) {
      if (pos == segment.text.size()) return false;
      size_t start = pos;
      NextCodePoint(segment.text, pos);
      if (segment.start + i == item.at) {
        begin = start;
        end = pos;
      }
    }
    if (pos != segment.text.size()) return false;
    before.append(segment.text, 0, begin);
    after.append(segment.text, end);
    found = true;
  }
  if (!found) return false;

  constexpr size_t context = 16;
  size_t left = before.size(), right = 0;
  for (size_t i = 0; i < context; ++i) {
    if (left) {
      --left;
      while (left && (static_cast<unsigned char>(before[left]) & 0xc0) == 0x80) --left;
    }
    if (right < after.size()) NextCodePoint(after, right);
  }
  if (left) before = "…" + before.substr(left);
  if (right < after.size()) after.replace(right, std::string::npos, "…");
  panel.segments.clear();
  if (!before.empty()) panel.segments.push_back(before);
  panel.activeSegment = static_cast<int>(panel.segments.size());
  panel.segments.push_back(item.word);
  if (!after.empty()) panel.segments.push_back(after);
  panel.doubtful.assign(panel.segments.size(), false);
  panel.caret = Utf16Length(before) + Utf16Length(item.word);
  panel.showsProof = true;
  return true;
}

}  // namespace

ZhuyinSession::ZhuyinSession(SessionHost& host) : host_(host) {
  syncConfig();
}

ZhuyinSession::~ZhuyinSession() {
  refine_.drop(*host_.env().refines);
}

std::unique_ptr<ZhuyinComposer> ZhuyinSession::makeComposerInstance(bool scratch) const {
  const Environment& env = host_.env();
  bool learns = spec_.rememberChoices && host_.personal();
  auto zhuyin = std::make_unique<ZhuyinComposer>(env.lm, env.bigram, learns ? env.userModel : nullptr,
                                                 LatticeDecoder::kContextWeight, LatticeDecoder::kTrigramWeight,
                                                 env.chars, LatticeDecoder::kCharWeight,
                                                 learns ? env.personal : nullptr, spec_.abbreviated,
                                                 spec_.omitTones, spec_.fuzzy, ZhuyinLayoutOf(spec_.keyboardLayout),
                                                 spec_.requireTone);
  if (!spec_.boBan && spec_.mixedInput) {
    zhuyin->setMixedConfig(ZhuyinMixedConfig{env.mixedWords, env.isEnglish,
                                             spec_.zhuyinToEnglish, spec_.englishPhraseFirst,
                                             env.isEnglishPrefix, spec_.zhuyinKeys});
  }
  if (scratch) zhuyin->setScratch(true);
  zhuyin->setProfile(host_.profile());
  zhuyin->setDeferredRerank(host_.deferRerank());
  zhuyin->setRerankOpen(host_.deferRerank() && env.refines->background());
  if (learns && env.userChoices) zhuyin->setUserChoices(env.userChoices);
  if (env.sentences) zhuyin->setSentenceModel(env.sentences);
  if (env.bidirectional) zhuyin->setBidirectionalModel(env.bidirectional);
  if (env.reward) zhuyin->setRewardModel(env.reward);
  if (env.pkbpe) zhuyin->setPKBPEModel(env.pkbpe);
  if (env.shanjieLm) zhuyin->setShanjieLm(env.shanjieLm);
  return zhuyin;
}

std::string ZhuyinSession::syncConfig() {
  Environment& env = host_.env();
  int keyboardLayout = KeyboardLayoutInUse(env);
  if (RomanizationOf(keyboardLayout) != Romanization::kNone) keyboardLayout = 0;
  bool single = env.settings->flag(Setting::kBoBan);
  bool abbreviated = !single && env.settings->flag(Setting::kAbbreviated);
  bool omitTones = !single && !abbreviated && env.settings->flag(Setting::kOmitTones);
  bool requireTone = !single && !abbreviated && !omitTones && env.settings->flag(Setting::kRequireTone);
  bool fuzzy = env.settings->flag(Setting::kFuzzySounds);
  bool rememberChoices = env.settings->flag(Setting::kRememberChoices);
  bool mixedInput = !single && env.settings->flag(Setting::kMixedInput);
  bool zhuyinKeys = mixedInput && !abbreviated && !omitTones && !env.candidatesAlwaysOpen &&
                    env.settings->flag(Setting::kZhuyinKeys);
  bool openWord = !single && !zhuyinKeys && env.settings->get(Setting::kReturnAction) == 1;
  bool zhuyinToEnglish = !single && (mixedInput || env.settings->flag(Setting::kZhuyinToEnglish));
  bool englishPhraseFirst = zhuyinToEnglish && env.settings->flag(Setting::kEnglishPhraseFirst);
  if (!env.settings->flag(Setting::kFullWidthToggle)) env.fullWidth = false;

  uint64_t loaded = env.userPhrasesVersion;
  const auto english = env.englishPhrasesStamp;
  ReloadUserPhrases(env);
  ReloadLearning(env);
  if (env.lm) env.lm->setJuche(env.settings->flag(Setting::kJuche));
  std::string notice;
  if (env.userPhrasesVersion != loaded && env.lm) {
    const std::string phrases = env.lm->userPhrasesProblem();
    const std::string words = env.mixedWords ? env.mixedWords->userWordsProblem() : "";
    notice = phrases.empty() || (env.englishPhrasesStamp != english && !words.empty()) ? words : phrases;
    notice_ = notice;
  }

  Spec next{host_.personal(), abbreviated, omitTones, requireTone, fuzzy, rememberChoices, openWord,
            zhuyinToEnglish, englishPhraseFirst, mixedInput, zhuyinKeys, single, keyboardLayout,
            env.models, env.userPhrasesVersion};
  if (composer_ && next == spec_) return notice;

  refine_.drop(*env.refines);
  spec_ = next;
  dropScratch();
  if (spec_.rememberChoices && host_.personal()) EnsurePinyinLearning(env);
  composer_ = makeComposerInstance(/*scratch=*/false);
  composer_->setOpenWord(spec_.openWord);
  return notice;
}

void ZhuyinSession::onPersonalChanged(bool personal) {
  refine_.drop(*host_.env().refines);
  if (!composer_) return;
  bool active = personal && host_.env().settings->flag(Setting::kRememberChoices);
  composer_->setUserChoices(active ? host_.env().userChoices : nullptr);
  if (composer_->isEmpty()) {
    composer_.reset();
    syncConfig();
  }
}

void ZhuyinSession::setProfile(DecodeProfile profile) {
  if (composer_) composer_->setProfile(profile);
}

void ZhuyinSession::setDeferredRerank(bool deferred) {
  if (!composer_) return;
  composer_->setDeferredRerank(deferred);
  composer_->setRerankOpen(deferred && host_.env().refines->background());
}

ZhuyinComposer& ZhuyinSession::scratchComposer() {
  Environment& env = host_.env();
  auto learned = LatticeDecoder::LearnedVersion(env.userChoices.get(), env.personal.get());
  if (std::exchange(scratchLearned_, learned) != learned) dropScratch();
  if (!scratch_) scratch_ = makeComposerInstance(/*scratch=*/true);
  return *scratch_;
}

void ZhuyinSession::dropScratch() {
  scratch_.reset();
  scratchKeys_.clear();
  scratchWords_.clear();
}

int ZhuyinSession::columns() const {
  return CandidatePager::Columns(*host_.env().settings);
}

Setting ZhuyinSession::proofKey() const {
  return choosing_ ? Setting::kChoosingProof : Setting::kProofPreview;
}

ZhuyinSession::ProofMode ZhuyinSession::proofMode() const {
  return static_cast<ProofMode>(host_.env().settings->get(proofKey()));
}

void ZhuyinSession::toggleProofAndRefresh() {
  typed_ = false;
  Environment& env = host_.env();
  Setting lastOnKey = choosing_ ? Setting::kChoosingProofLastOn : Setting::kProofPreviewLastOn;
  ProofMode mode = proofMode();
  if (mode != kProofOff) env.settings->set(lastOnKey, mode);
  std::optional<int> lastOn = env.settings->stored(lastOnKey);
  int on = lastOn ? *lastOn : kProofAlways;
  env.settings->set(proofKey(), mode == kProofOff ? on : kProofOff);
  refresh();
}

bool ZhuyinSession::proofVisible() const {
  if (!composer_ || composer_->isEmpty()) return false;
  if (host_.env().settings->flag(Setting::kInputWindow)) return true;
  switch (proofMode()) {
    case kProofAlways: return true;
    case kProofWhenDoubtful:
      for (const Segment& seg : composer_->segments()) {
        if (seg.doubtful) return true;
      }
      return false;
    case kProofOff: return false;
  }
  return false;
}

bool ZhuyinSession::willHandleTab(bool) const {
  return choosing_ || (composer_ && !composer_->isEmpty());
}

bool ZhuyinSession::canReviewCommit() const {
  const Environment& env = host_.env();
  return host_.personal() && !boBan() && !WritesSimplified(env) && !host_.isLookupOpen() &&
         composer_ && !composer_->isEmpty() && CurrentMode(env) == InputMode::kChinese;
}

bool ZhuyinSession::allowsControlPunctuation(char key) const {
  if (!composer_) return false;
  if (composer_->hasPunctuation(key, /*control=*/true)) return true;
  const Environment& env = host_.env();
  return env.settings->get(Setting::kControlPunctuation) == 2 && env.lm &&
         !Punctuation::MicrosoftControlReading(*env.lm, key).empty();
}

bool ZhuyinSession::resumeZhuyin(const std::string& initial, char next, bool replaceInitial) {
  if (isComposing() || choosing_ || !composer_ || !composer_->isReadingKey(next)) return false;
  const auto* layout = ZhuyinLayoutOf(spec_.keyboardLayout);
  auto first = layout->keySequenceFromSyllable(Formosa::Mandarin::BopomofoSyllable::FromComposedString(initial));
  if (first.size() != 1 || layout->syllableFromKeySequence(first).composedString() != initial) return false;
  auto joined = layout->syllableFromKeySequence(first + next);
  if (layout->keySequenceFromSyllable(joined) != first + next ||
      !joined.composedString().starts_with(initial)) return false;
  if (composer_->typeReadingKey(first.front(), boBan()) != IComposer::KeyResult::kHandled) return false;
  host_.setReplacing(replaceInitial ? 1 : 0);
  return true;
}

void ZhuyinSession::beginKeyStep() {
  lastKey_ = std::exchange(thisKey_, NumberKey::kNone);
  if (!choosing_) {
    notice_.clear();
    toast_.clear();
    toastHintShown_ = false;
  }
}

// MARK: Background & Deferred Refine

bool ZhuyinSession::defersRefine(const KeyEvent& event) const {
  if (choosing_ || host_.env().englishMode || !composer_ || composer_->isEmpty() ||
      !corrections_.empty() || event.control || event.alt || event.win || event.numpad || event.dead) {
    return false;
  }
  if (event.key == Key::kSpace) return !event.shift && composer_->hasPendingReading();
  if (event.key != Key::kCharacter) return false;
  char c = SingleCharacter(event);
  if (c < 0x20 || c > 0x7e) return !event.emojiList;
  return (!event.shift || !std::isalpha(static_cast<unsigned char>(c))) && composer_->isReadingKey(c);
}

void ZhuyinSession::settleBeforeKey(const KeyEvent& event) {
  RefineCoordinator& refines = *host_.env().refines;
  const bool commitsDirectly = !choosing_ && !selectAnchor_ && corrections_.empty() &&
                               !event.control && !event.alt && !event.win &&
                               (event.key == Key::kReturn || (event.key == Key::kTab && !event.shift));
  if (!refines.background()) {
    if (!defersRefine(event) && !LeavesCompositionUnsent(event) && !MovesInCandidates(event)) {
      if (commitsDirectly) composer_->refine();
      else refine();
    }
  } else if (defersRefine(event) || LeavesCompositionUnsent(event)) {
    refine_.drop(refines);
  } else if (choosing_) {
    refine_.drop(refines);
  } else if (!MovesInCandidates(event)) {
    if (settleRefine() && !commitsDirectly) refresh();
  }
}

void ZhuyinSession::showRefined(const std::vector<Segment>& shown) {
  sameComposition_ = composer_->segments() == shown;
  if (!sameComposition_ || rowSegment_) refresh();
  sameComposition_ = false;
}

bool ZhuyinSession::submitRefine() {
  if (!composer_) return false;
  return refine_.submit(*host_.env().refines, composer_->refineJob(),
                        [this](RefineCoordinator::Apply apply) { onRefineReady(std::move(apply)); },
                        host_.incrementalRefine(), this);
}

void ZhuyinSession::onRefineReady(RefineCoordinator::Apply apply) {
  refine_.clearGeneration();
  if (choosing_ || host_.isCodePointOpen() || !composer_ || composer_->isEmpty()) return;
  const std::vector<Segment> shown = composer_->segments();
  apply();
  showRefined(shown);
}

bool ZhuyinSession::settleRefine() {
  if (!composer_) return false;
  return refine_.settle(*host_.env().refines,
                        [this] { return submitRefine(); },
                        [this] { return composer_->refine(); },
                        [this] { return composer_->refinePending(); },
                        this, host_.keyDeadline(), host_.requireSettledRefine());
}

void ZhuyinSession::refine(bool synchronous) {
  if (choosing_ || !composer_) return;
  RefineCoordinator& refines = *host_.env().refines;
  if (!synchronous && refines.background() && (refining() || submitRefine())) return;
  if (synchronous && refines.background()) {
    dropRefine();
    refines.waitOwner(this);
  }
  const bool pending = composer_->refinePending();
  const std::vector<Segment> shown = composer_->segments();
  if (composer_->refine() || pending) showRefined(shown);
}

void ZhuyinSession::refineAfterKey() {
  const bool queued = refining();
  refine();
  if (!queued) host_.env().refines->waitForPrefix(prefixTicket());
}

bool ZhuyinSession::pollRefine() {
  return refine_.poll(*host_.env().refines);
}

uint64_t ZhuyinSession::prefixTicket() const {
  return host_.incrementalRefine() && refining() && composer_ && composer_->cursor() >= 5 ? refine_.generation() : 0;
}

bool ZhuyinSession::refining() const {
  return refine_.current(*host_.env().refines);
}

void ZhuyinSession::dropRefine() {
  refine_.drop(*host_.env().refines);
}

// MARK: Transient State, Reset & Commit

void ZhuyinSession::clearTransientState() {
  closeCorrection();
  zhuyinKeys_.clear();
  zhuyinEdited_ = false;
  capital_ = 0;
  thisKey_ = NumberKey::kNone;
  selectAnchor_.reset();
  symbolReading_.clear();
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  undoPath_.clear();
  pendingLearn_.clear();
}

void ZhuyinSession::reset() {
  dropRefine();
  if (composer_) composer_->clear();
  choosing_ = false;
  progressiveFullSpan_ = 0;
  progressivePrefixIndex_ = -1;
  progressivePrefixSpan_ = 0;
  rowSegment_.reset();
  pinnedRow_.reset();
  pager_.clear();
  clearTransientState();
  host_.hidePanel();
}

void ZhuyinSession::commit(std::string_view suffix, bool recoverEnglish) {
  if (!composer_) return;
  Environment& env = host_.env();
  std::string recovered;
  if (recoverEnglish && !choosing_ && !env.fullWidth) {
    bool mutatedGrid = false;
    recovered = composer_->takePendingEnglish(&mutatedGrid);
    if (mutatedGrid) dropRefine();
  }
  composer_->finishNumber();
  if (!choosing_) settleRefine();
  bool listOpen = choosing_ && !symbolReading_.empty();
  dropSymbolList();
  if (!composer_->isEmpty() || !recovered.empty()) {
    std::string text = composer_->text() + recovered;
    std::string sent = host_.composedText(text);
    std::string learning = std::exchange(pendingLearn_, "") + LearningText(composer_->segments());
    if (!suffix.empty()) sent.append(suffix);
    if (recoverEnglish && !recovered.empty() && suffix.empty() && !env.fullWidth &&
        env.settings->flag(Setting::kCjkSpacing) && host_.client().knowsTextBeforeCaret()) {
      auto isAddressChar = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) ||
               std::string_view("._+-:").find(c) != std::string_view::npos;
      };
      size_t pos = sent.size();
      while (pos > 0 && isAddressChar(sent[pos - 1])) --pos;
      std::string prefix = sent.substr(pos);
      if (!prefix.empty() && prefix.size() < 96 && pos > 0 && sent[pos - 1] == ' ') {
        std::string_view beforeSpace = pos > 1 ? std::string_view(sent).substr(0, pos - 1) : std::string_view(host_.recentText());
        if (CjkSpaced(prefix, std::string(beforeSpace)).starts_with(' ')) host_.setSpacedPrefix(std::move(prefix));
      }
    }
    host_.rememberCommitted(sent);
    composer_->clear();
    host_.learn(learning);
    host_.insertText(sent);
    if (!host_.isActiveSession(this) || isComposing() || host_.isCodePointOpen()) return;
  } else {
    if (listOpen) host_.client().setComposition(Composition{});
    if (!suffix.empty()) {
      host_.insertText(std::string(suffix));
      if (!host_.isActiveSession(this) || isComposing() || host_.isCodePointOpen()) return;
    }
  }
  choosing_ = false;
  rowSegment_.reset();
  pinnedRow_.reset();
  host_.hidePanel();
}

void ZhuyinSession::commitSentence() {
  composer_->endOpenSyllable();
  settleRefine();
  commitText(composer_->text() + composer_->pendingReading(), LearningText(composer_->segments()));
}

void ZhuyinSession::commitText(const std::string& text, std::string learning) {
  if (host_.captureReview() && !composer_->segments().empty() && composer_->segments().size() <= 64 &&
      composer_->readingCount() <= 64 && pendingLearn_.empty() && text.size() <= 1024 &&
      !composer_->hasPendingReading() && text == composer_->text()) {
    size_t bytes = 0;
    for (const auto& segment : composer_->segments()) bytes += segment.reading.size() + segment.text.size();
    if (bytes <= 4096) {
      const auto sent = host_.composedText(text);
      auto segs = composer_->segments();
      if (host_.startCommitReview(text, sent, segs)) {
        composer_->clear();
        host_.rememberCommitted(sent);
        host_.insertText(sent);
        if (!host_.isActiveSession(this) || isComposing() || host_.isCodePointOpen()) return;
        commit();
        return;
      }
    }
  }
  std::string sent = host_.composedText(text);
  std::string combined = std::exchange(pendingLearn_, "") + learning;
  host_.rememberCommitted(sent);
  composer_->clear();
  host_.learn(combined);
  host_.insertText(sent);
  if (!host_.isActiveSession(this) || isComposing() || host_.isCodePointOpen()) return;
  commit();
}

// MARK: Cross-Mode Tab Conversion & Tracking

void ZhuyinSession::trackZhuyin(const KeyEvent& event) {
  Environment& env = host_.env();
  char c = SingleCharacter(event);
  bool englishSpace = !choosing_ && !event.shift && !event.control && !event.numpad &&
                      event.key == Key::kSpace && spacesEnglish();
  bool mixedCapital = !choosing_ && event.shift && !event.control && !event.numpad && !env.fullWidth &&
                      !composer_->isEmpty() && c >= 'A' && c <= 'Z' && composer_->acceptsMixedCapital(c);
  bool mixedSymbol = !choosing_ && !event.shift && !event.control && !event.numpad && !env.fullWidth &&
                     (!composer_->isEmpty() || capital_ != 0) && ZhuyinComposer::isMixedPunctuation(c) &&
                     composer_->mixedActive();
  bool typing = !choosing_ && !event.control && !event.numpad &&
                (mixedCapital || mixedSymbol ||
                 (!event.shift && (event.key == Key::kSpace ? (composer_->hasPendingReading() || englishSpace)
                                                            : c && composer_->isReadingKey(c))));
  if (!choosing_ && !mixedCapital && event.shift && c >= 'A' && c <= 'Z' && !env.fullWidth) {
    capital_ = c;
    zhuyinKeys_.clear();
    zhuyinEdited_ = false;
    dropScratch();
    return;
  }
  if (composer_->isEmpty()) {
    if (!typing || !zhuyinKeys_.empty()) capital_ = 0;
    zhuyinKeys_.clear();
    zhuyinEdited_ = false;
    dropScratch();
  }
  bool browsing = false;
  switch (event.key) {
    case Key::kDown:
      if (!choosing_ && !zhuyinEdited_) composer_->restoreDomainKeys(zhuyinKeys_);
      [[fallthrough]];
    case Key::kTab:
    case Key::kSpace:
      browsing = choosing_ || composer_->pendingReading().empty();
      break;
    case Key::kUp:
    case Key::kLeft:
    case Key::kRight:
    case Key::kPageUp:
    case Key::kPageDown:
    case Key::kEscape:
    case Key::kBackspace:
      browsing = choosing_;
      break;
    case Key::kReturn:
      browsing = !selectAnchor_;
      break;
    default:
      break;
  }
  if (typing) {
    zhuyinKeys_ += (event.key == Key::kSpace ? ' ' : c);
  } else if (!browsing) {
    zhuyinEdited_ = true;
  }
}

std::optional<std::string> ZhuyinSession::englishOf(const std::string& typed) const {
  return MixedWords::ResolveEnglish(typed, capital_, host_.env().mixedWords.get(), host_.env().isEnglish);
}

std::vector<std::pair<std::string, std::string>> ZhuyinSession::englishTyped() {
  std::vector<std::pair<std::string, std::string>> found;
  Environment& env = host_.env();
  if (zhuyinEdited_ || (!spec_.mixedInput && !env.settings->flag(Setting::kZhuyinToEnglish))) return found;
  auto wordsOf = [&](const std::string& keys) {
    if (keys.empty()) return std::string{};
    if (auto reused = composer_->prefixTextForKeys(keys)) return *reused;
    ZhuyinComposer& words = scratchComposer();
    for (const auto& [typed, text] : scratchWords_) {
      if (typed == keys) return text;
    }
    if (!keys.starts_with(scratchKeys_)) {
      words.clear();
      scratchKeys_.clear();
    }
    if (keys.size() > scratchKeys_.size()) {
      words.typeKeys(keys.substr(scratchKeys_.size()));
      scratchKeys_ = keys;
    }
    std::string text = words.text();
    scratchWords_.emplace_back(keys, text);
    return text;
  };
  const bool asShown = env.settings->get(Setting::kSpaceAction) == 4 && spec_.mixedInput &&
                       composer_->trailingPureEnglish() &&
                       (zhuyinKeys_.ends_with(' ') || zhuyinKeys_.find("  ") != std::string::npos);
  for (size_t run = 0; !asShown && run < zhuyinKeys_.size() && found.empty() && !(capital_ && run > 0); run++) {
    char end = run ? zhuyinKeys_[run - 1] : ' ';
    if (end != ' ' && (!composer_->isToneKey(end) || (end >= 'a' && end <= 'z'))) continue;
    std::string letters = zhuyinKeys_.substr(run);
    if (Syllables(*composer_, capital_ ? static_cast<char>(capital_ - 'A' + 'a') + letters : letters)) continue;
    std::optional<std::string> english = englishOf(letters);
    if (!english) continue;
    size_t space = letters.find(' ');
    if (!capital_ && space != std::string::npos && Syllables(*composer_, letters.substr(0, space))) {
      std::string rest = letters.substr(space + 1);
      std::optional<std::string> shorter = Syllables(*composer_, rest) ? std::nullopt : englishOf(rest);
      if (shorter) found.emplace_back(wordsOf(zhuyinKeys_.substr(0, run + space + 1)), *shorter);
    }
    found.emplace(env.settings->flag(Setting::kEnglishPhraseFirst) ? found.begin() : found.end(),
                  wordsOf(zhuyinKeys_.substr(0, run)), *english);
  }
  if (found.empty() && spec_.mixedInput) {
    if (!capital_ && zhuyinKeys_.size() >= 2 && composer_->consecutiveInitials(zhuyinKeys_)) {
      found.emplace_back("", zhuyinKeys_);
    } else if (composer_->trailingPureEnglish()) {
      std::string text = composer_->text();
      bool hasLetter = std::any_of(text.begin(), text.end(), [](unsigned char ch) { return std::isalpha(ch) != 0; });
      if (hasLetter) found.emplace_back("", (capital_ ? std::string(1, capital_) : "") + text);
    }
  }
  return found;
}

bool ZhuyinSession::offersJapanese() const {
  const Environment& env = host_.env();
  return env.settings->get(Setting::kJapanese) == 1 && env.settings->flag(Setting::kEnglishMode);
}

std::optional<CrossModeOffer> ZhuyinSession::compositionOffer() {
  Environment& env = host_.env();
  if (choosing_ || !composer_ || composer_->isEmpty() || zhuyinEdited_) return std::nullopt;
  auto english = englishTyped();
  if (!english.empty()) {
    return CrossModeOffer{InputMode::kEnglish, english.front().first + english.front().second, zhuyinKeys_};
  }
  if (capital_ || !offersJapanese() || Syllables(*composer_, zhuyinKeys_)) return std::nullopt;
  auto kana = JapaneseComposer::RomajiToKana(env.lm, zhuyinKeys_);
  if (!kana || !host_.loadJapanese(/*pairs=*/false) || !JapaneseComposer::HasJapaneseWords(*env.japanese, *kana)) {
    return std::nullopt;
  }
  return CrossModeOffer{InputMode::kJapanese,
                        JapaneseComposer::ConvertKanaText(env.japanese, env.japaneseBigram, *kana), zhuyinKeys_};
}

bool ZhuyinSession::convertComposition() {
  auto offer = compositionOffer();
  if (!offer) return false;
  std::string keys = std::exchange(zhuyinKeys_, "");
  composer_->clear();
  host_.hidePanel();
  if (offer->mode == InputMode::kEnglish) {
    host_.sendComposed(offer->text.substr(capital_ ? 1 : 0));
    if (host_.env().settings->flag(Setting::kEnglishMode) &&
        host_.env().settings->flag(Setting::kTabSwitchesMode)) {
      host_.setMode(InputMode::kEnglish);
    } else {
      capital_ = 0;
      host_.clearRecentText();
    }
    return true;
  }
  std::string kana = JapaneseComposer::RomajiToKana(host_.env().lm, keys).value_or("");
  return host_.switchToJapaneseWithKana(kana, keys);
}

// MARK: Key Dispatch

bool ZhuyinSession::handleKey(const KeyEvent& event, const KeyEvent& original) {
  settleBeforeKey(original);
  typed_ = false;
  if ((!corrections_.empty() || (choosing_ && event.shift && event.key == Key::kReturn)) &&
      handleCorrection(event)) {
    return true;
  }
  if (composer_->isEmpty()) {
    std::string problem = syncConfig();
    if (!problem.empty()) notice_ = std::move(problem);
  }

  const bool plainTab = event.key == Key::kTab && !event.shift;
  if (plainTab && convertComposition()) return true;

  if (choosing_ && boBan() && symbolReading_.empty() && event.key == Key::kCharacter && !event.shift &&
      !event.control && !event.numpad) {
    char c = SingleCharacter(event);
    if (c && CandidatePager::SelectionKey(event, *host_.env().settings) < 0 &&
        composer_->isReadingKey(c) && !composer_->isToneKey(c)) {
      pick(pager_.selection);
    }
  }
  trackZhuyin(event);
  return choosing_ ? handleChoosing(event) : handleComposing(event);
}

// MARK: Composing

bool ZhuyinSession::handleComposing(const KeyEvent& event) {
  const bool empty = composer_->isEmpty();
  bool extending = event.shift && (event.key == Key::kLeft || event.key == Key::kRight);
  if (!extending && event.key != Key::kReturn) selectAnchor_.reset();
  switch (event.key) {
    case Key::kSpace: return composingSpace(empty);
    case Key::kDown: return !empty && composingDown();
    case Key::kTab:
      if (empty) return false;
      commitSentence();
      return true;
    case Key::kReturn: return !empty && composingReturn();
    case Key::kBackspace: return !empty && composingBackspace();
    case Key::kEscape:
      if (empty) return false;
      if (composer_->hasPendingReading()) composer_->clearPendingReading();
      else composer_->clear();
      refresh();
      return true;
    case Key::kLeft:
    case Key::kRight:
    case Key::kHome:
    case Key::kEnd: return !empty && moveCursor(event, extending);
    case Key::kForwardDelete:
      if (empty) return false;
      if (composer_->pendingReading().empty() && composer_->deleteForward()) refresh();
      return true;
    case Key::kUp:
    case Key::kPageUp:
    case Key::kPageDown:
      return !empty;
    default:
      return typeCharacter(event, empty);
  }
}

bool ZhuyinSession::spacesEnglish() const {
  if (boBan() || !composer_ || !composer_->trailingPureEnglish()) return false;
  const int action = host_.env().settings->get(Setting::kSpaceAction);
  return action == 0 || (action == 4 && !host_.env().fullWidth);
}

bool ZhuyinSession::composingSpace(bool empty) {
  Environment& env = host_.env();
  if (composer_->hasPendingReading()) {
    typed_ = true;
    if (progressiveTouch() && !pager_.candidates.empty()) {
      const std::string open = typingReading();
      bool hasRealFirstTone = false;
      if (!open.empty() && env.lm) {
        for (const auto& u : env.lm->getUnigrams(open)) {
          if (u.value() != open) {
            hasRealFirstTone = true;
            break;
          }
        }
      }
      if (!hasRealFirstTone || composer_->completeWithFirstTone() == IComposer::KeyResult::kInvalid) {
        chooseAndCommit(0);
        return true;
      }
      refresh();
      return true;
    }
    const bool toned = composer_->completeWithFirstTone() != IComposer::KeyResult::kInvalid;
    if (toned || !spec_.zhuyinKeys || composer_->hasPendingReading()) {
      if (!toned) host_.client().beep();
      else if (boBan()) startChoosingAt(0, /*render=*/false);
      refresh();
      return true;
    }
  }
  if (composer_->completeWithFirstTone() == IComposer::KeyResult::kHandled) {
    typed_ = true;
    refresh();
    return true;
  }
  if (spacesEnglish() && composer_->insertEnglishSpace(env.settings->get(Setting::kSpaceAction) == 4)) {
    typed_ = true;
    refresh();
    return true;
  }
  if (!composer_->hasPendingReading()) {
    composer_->clearPendingReading();
    if (composer_->isEmpty()) {
      if (!empty) refresh();
      return host_.typeFullWidth(' ');
    }
  }
  if (empty) return host_.typeFullWidth(' ');
  if (progressiveTouch() && !pager_.candidates.empty()) {
    chooseAndCommit(0);
    return true;
  }
  switch (env.settings->get(Setting::kSpaceAction)) {
    case 1:
      commit(env.fullWidth ? FullWidth(' ') : std::string(" "));
      if (env.fullWidth && !isComposing()) host_.clearRecentText();
      break;
    case 2:
      commitText(composer_->text(), LearningText(composer_->segments()));
      break;
    case 3:
      break;
    case 4:
      if (composer_->insertLiteral(env.fullWidth ? FullWidth(' ') : std::string(" "))) {
        zhuyinEdited_ = true;
        refresh();
      }
      break;
    default:
      startChoosingAt(defaultSegment());
  }
  return true;
}

bool ZhuyinSession::composingDown() {
  size_t start = segmentBeforeCursor().value_or(0);
  auto domain = composer_->domainOffer(start);
  if (!domain.empty()) {
    startChoosingAt(start, false);
    if (choosing_) {
      auto it = std::find(pager_.candidates.begin(), pager_.candidates.end(), domain);
      if (it != pager_.candidates.end()) {
        int index = static_cast<int>(it - pager_.candidates.begin());
        if (pager_.rowOf(index) != pager_.rowOf(pager_.selection)) {
          if (pager_.rowOf(index) < CandidatePager::kExpandedRows) {
            pager_.expanded = true;
          } else {
            pager_.selection = index;
          }
        }
        refresh();
        return true;
      }
      choosing_ = false;
    }
  }
  if (!composer_->pendingReading().empty() || composer_->readingCount() == 0) return true;
  if (!composer_->hasPendingReading()) composer_->clearPendingReading();
  settleRefine();
  if (std::optional<size_t> seg = shownSegment()) startChoosingAt(*seg);
  return true;
}

bool ZhuyinSession::composingReturn() {
  if (selectAnchor_) return addSelectedWord();
  if ((!boBan() && host_.env().settings->get(Setting::kReturnAction) == 1) || progressiveTouch()) {
    commitSentence();
    return true;
  }
  std::string learning;
  if (composer_->pendingContinuesEnglish()) {
    const std::string letters = composer_->takePendingEnglish(nullptr);
    if (!letters.empty()) {
      const std::string before = shownText(&learning);
      commitText(before + letters, std::move(learning));
      return true;
    }
  }
  std::string shown = shownText(&learning);
  composer_->showSymbols();
  if (!composer_->hasPendingReading()) {
    settleRefine();
    shown = shownText(&learning);
  }
  commitText(shown, std::move(learning));
  return true;
}

bool ZhuyinSession::composingBackspace() {
  composer_->backspace();
  if (composer_->isEmpty()) zhuyinKeys_.clear();
  typed_ = !cursorMoved_;
  refresh();
  return true;
}

bool ZhuyinSession::moveCursor(const KeyEvent& event, bool extending) {
  if (event.key == Key::kRight && composer_->hasPendingReading()) {
    composer_->finishNumber();
    if (!composer_->hasPendingReading()) {
      refresh();
      return true;
    }
  }
  if (event.key == Key::kRight && !extending && composer_->pendingReading().empty() &&
      composer_->cursor() == composer_->readingCount()) {
    settleRefine();
    startChoosingAtNext();
    return true;
  }
  composer_->finishNumber();
  if (composer_->pendingReading().empty()) {
    size_t cursor = composer_->cursor();
    if (extending && !selectAnchor_) selectAnchor_ = cursor;
    switch (event.key) {
      case Key::kLeft: cursor = cursor > 0 ? cursor - 1 : 0; break;
      case Key::kRight: cursor++; break;
      case Key::kHome: cursor = 0; break;
      default: cursor = composer_->readingCount(); break;
    }
    composer_->setCursor(cursor);
    cursorMoved_ = true;
    refresh();
  }
  return true;
}

void ZhuyinSession::beginComposition() {
  std::string before = host_.client().textBeforeCaret();
  if (before.empty() && !host_.client().knowsTextBeforeCaret()) before = host_.recentText();
  if (host_.recentText().empty()) host_.setRecentText(before);
  composer_->setTextBefore(before);
  composer_->setLeadingCapital(capital_);
  if (capital_) {
    host_.setRecentText(std::string(1, capital_), /*boundaryOnly=*/false);
  }
}

void ZhuyinSession::typeReading(char key, char altKey, float altPenalty) {
  bool single = boBan();
  auto result = !single ? composer_->typeReadingKeyWithAlt(key, altKey, altPenalty)
                        : composer_->typeReadingKey(key, single);
  if (result == IComposer::KeyResult::kInvalid) host_.client().beep();
  else if (single && !composer_->hasPendingReading()) startChoosingAt(0, /*render=*/false);
}

bool ZhuyinSession::typePunctuation(char& key, bool control, bool empty) {
  Environment& env = host_.env();
  if (!composer_->hasPendingReading() &&
      (key == '`' || (key == '~' && env.settings->flag(Setting::kEmojiList)))) {
    if (key == '`' && host_.symbolKeyboardSupported() && env.settings->flag(Setting::kSymbolKeyboard)) {
      host_.openSymbolKeyboard();
      return true;
    }
    if (openSymbolList(key == '`' ? "_punctuation_list" : "_emoji_groups")) return true;
  }
  const int punctMode = env.settings->get(Setting::kControlPunctuation);
  const bool microsoftPunctuation = punctMode == 2;
  if (microsoftPunctuation && !control) {
    if (!std::ispunct(static_cast<unsigned char>(key))) return false;
    if (!boBan() && !env.fullWidth && (!empty || capital_ != 0) && ZhuyinComposer::isMixedPunctuation(key) &&
        composer_->mixedActive()) {
      if (empty) beginComposition();
      if (composer_->insertMixedPunctuation(key, std::string(1, key))) {
        refresh();
        return true;
      }
    }
    const std::string direct = env.fullWidth ? FullWidth(key) : std::string(1, key);
    if (composer_->insertLiteral(direct)) {
      finishMark(empty && composer_->segments().size() == 1);
      return true;
    }
    return false;
  }
  const bool keycapMark = !control && punctMode == 1 &&
                          std::string_view("<>\"?:!").find(key) != std::string_view::npos;
  const bool typesItself = keycapMark ? TypesHalfWidth(*env.settings, std::string_view(&key, 1))
                                      : !control && key == '\\' && env.settings->flag(Setting::kBackslashKey);
  const bool backslashPause = key == '\\' && !typesItself;
  std::string reading;
  if (backslashPause) {
    reading = env.lm->hasUnigrams("_ctrl_punctuation_'") ? "_ctrl_punctuation_'" : "";
  } else if (microsoftPunctuation && control) {
    reading = Punctuation::MicrosoftControlReading(*env.lm, key);
    if (reading.empty()) reading = composer_->punctuationReading(key, true);
  } else if (!typesItself) {
    reading = composer_->punctuationReading(key, control);
  }
  std::string literal;
  if (!reading.empty() && !microsoftPunctuation) {
    const std::string mark = env.lm->getUnigrams(reading).front().value();
    if (keycapMark) {
      if (mark != FullWidth(key)) literal = FullWidth(key);
    } else if (std::string half = HalfWidthPunctuation(mark); !half.empty() && TypesHalfWidth(*env.settings, half)) {
      literal = half;
    } else if (!control && key == '_' && !env.lm->isUserPhrase(reading, mark) &&
               TypesHalfWidth(*env.settings, "_")) {
      literal = "_";
    }
  }
  if (!control && !typesItself && !boBan() && !env.fullWidth && (!empty || capital_ != 0) &&
      ZhuyinComposer::isMixedPunctuation(key) && composer_->mixedActive()) {
    if (!reading.empty()) {
      if (empty) beginComposition();
      if (composer_->insertMixedPunctuation(key, literal)) {
        refresh();
        return true;
      }
    }
  }
  if (!typesItself && !reading.empty() &&
      (literal.empty() ? composer_->insertSymbols(reading) : composer_->insertLiteral(literal))) {
    if (literal.empty()) MatchUnclosedBracket(*composer_, reading);
    if (key == '.' && !control && spec_.mixedInput && composer_->text() == "。") {
      std::string before = host_.client().knowsTextBeforeCaret() ? host_.client().textBeforeCaret() : std::string();
      if (lastKey_ == NumberKey::kDigit || (!before.empty() && std::isdigit(static_cast<unsigned char>(before.back())))) {
        thisKey_ = NumberKey::kPoint;
      }
    }
    finishMark(empty && composer_->segments().size() == 1 &&
               composer_->candidates(composer_->segments().front()).size() <= 1);
    return true;
  }
  return false;
}

void ZhuyinSession::finishMark(bool alone) {
  if (boBan() || alone || host_.env().candidatesAlwaysOpen) commit();
  else refresh();
}

bool ZhuyinSession::startsNumber(const KeyEvent& event, char key) const {
  return !event.numpad && !event.shift && !event.control && !host_.env().fullWidth && composer_->startsNumber(key);
}

bool ZhuyinSession::typeIntoComposition(const KeyEvent& event, char& key, bool empty) {
  if (startsNumber(event, key) || (!event.shift && !event.control && composer_->isReadingKey(key))) {
    if (empty) beginComposition();
    typeReading(key, event.altKey, event.altPenalty);
    refresh();
    return true;
  }
  if (!empty && event.shift && !event.control && !host_.env().fullWidth && !boBan() &&
      key >= 'A' && key <= 'Z' && composer_->typeMixedCapital(key)) {
    refresh();
    return true;
  }
  if (!event.shift && !event.control && composer_->continueNumber(key)) {
    refresh();
    return true;
  }
  return typePunctuation(key, event.control, empty);
}

bool ZhuyinSession::typeItself(const KeyEvent& event, char key, bool empty) {
  Environment& env = host_.env();
  if (!empty) {
    composer_->finishNumber(std::string(1, key));
    composer_->endOpenSyllable();
    if (env.fullWidth) {
      if (key >= '0' && key <= '9') thisKey_ = NumberKey::kDigit;
      commit(FullWidth(key));
      if (!isComposing()) host_.clearRecentText();
      return true;
    }
    commit();
    if (startsNumber(event, key)) return handleComposing(event);
  }
  if (!env.fullWidth && env.settings->flag(Setting::kCjkSpacing) &&
      CjkSpaced(std::string(1, key), host_.recentText()).starts_with(' ')) {
    host_.insertText(" ");
  }
  if (key >= '0' && key <= '9') thisKey_ = NumberKey::kDigit;
  if (empty) return host_.typeFullWidth(key);
  host_.clearRecentText();
  if (host_.typeFullWidth(key)) return true;
  if (env.appTypesUnhandledKeys) return false;
  host_.rememberTypedKey(event);
  host_.insertText(event.characters);
  return true;
}

bool ZhuyinSession::typeCharacter(const KeyEvent& event, bool empty) {
  Environment& env = host_.env();
  char key = SingleCharacter(event);
  if (key < 0x20 || key > 0x7e) {
    if (empty || !IsTypedCharacter(event.characters)) return !empty;
    cursorMoved_ = false;
    typed_ = true;
    composer_->insertLiteral(event.characters);
    refresh();
    return true;
  }
  cursorMoved_ = false;
  typed_ = true;
  const bool digit = key >= '0' && key <= '9';
  if (event.numpad && env.settings->flag(Setting::kKeypadPicks) &&
      key >= '1' && key < '1' + columns() && rowSegment_ && !composer_->isEmpty()) {
    pickFromTypingRow(key - '1');
    return true;
  }
  if (digit && !event.control && lastKey_ == NumberKey::kPoint && composer_->text() == "。") {
    composer_->clear();
    composer_->insertLiteral(env.fullWidth ? FullWidth('.') : ".");
  }
  if (event.numpad && !empty && !boBan() &&
      std::string_view("0123456789.+-*/").find(key) != std::string_view::npos) {
    composer_->finishNumber("#");
    composer_->insertLiteral(env.fullWidth ? FullWidth(key) : std::string(1, key));
    refresh();
    return true;
  }
  if (!event.numpad && typeIntoComposition(event, key, empty)) return true;
  return typeItself(event, key, empty);
}

// MARK: Reading Correction

void ZhuyinSession::closeCorrection() {
  if (corrections_.empty()) return;
  corrections_.clear();
  pager_.candidates = std::move(originalGrid_.words);
  pager_.selection = originalGrid_.selection;
  pager_.firstRow = originalGrid_.firstRow;
  pager_.expanded = originalGrid_.expanded;
  notice_ = std::move(originalGrid_.notice);
  pager_.pack(columns(), host_.env().settings->flag(Setting::kVertical), host_.env().columnsSpannedBy);
}

void ZhuyinSession::pickCorrection(int index) {
  Environment& env = host_.env();
  if (index < 0 || index >= static_cast<int>(corrections_.size())) return;
  auto item = corrections_[index];
  closeCorrection();
  env.refines->cancelAndWait();
  auto version = env.userChoices ? env.userChoices->version() : 0;
  if (composer_->correct(item)) {
    choosing_ = pager_.expanded = false;
    notice_.clear();
    zhuyinEdited_ = true;
    if (env.userChoices && env.userChoices->version() != version) {
      env.userChoicesDirty = true;
      SaveUserChoices(env, false);
    }
  } else {
    host_.client().beep();
  }
  refresh();
}

bool ZhuyinSession::handleCorrection(const KeyEvent& event) {
  Environment& env = host_.env();
  if (!choosing_ || !symbolReading_.empty() || event.control || event.alt || event.win) {
    closeCorrection();
    return false;
  }
  const bool vertical = env.settings->flag(Setting::kVertical);
  const Key previous = vertical ? Key::kUp : Key::kLeft, next = vertical ? Key::kDown : Key::kRight;
  const Key earlier = vertical ? Key::kLeft : Key::kUp, later = vertical ? Key::kRight : Key::kDown;
  if (corrections_.empty() || event.key == earlier || event.key == later) {
    auto segment = activeSegment();
    std::vector<ZhuyinComposer::Correction> options;
    if (segment && segment->length) {
      size_t at = segment->start + (choosesFromEnd(segment->start) ? segment->length - 1 : 0);
      if (!corrections_.empty()) {
        size_t offset = corrections_.front().at - segment->start;
        at = segment->start + (offset + (event.key == earlier ? segment->length - 1 : 1)) % segment->length;
      }
      options = composer_->corrections(at);
    }
    excludeConfirm_ = false;
    if (options.empty()) {
      if (corrections_.empty()) notice_ = "此音節沒有可用的讀音修正";
      else host_.client().beep();
      refresh();
      return true;
    }
    if (corrections_.empty()) {
      originalGrid_ = {std::move(pager_.candidates), pager_.selection, pager_.firstRow, pager_.expanded, std::move(notice_)};
    }
    corrections_ = std::move(options);
    pager_.candidates.clear();
    for (const auto& item : corrections_) pager_.candidates.push_back(item.word + " " + item.reading);
    pager_.pack(columns(), vertical, env.columnsSpannedBy);
    pager_.selection = pager_.firstRow = 0;
    pager_.expanded = false;
    const auto& item = corrections_.front();
    notice_ = "原音 " + item.original;
    if (segment->length > 1) {
      notice_ += "　" + std::string(vertical ? "←→" : "↑↓") + " 音節 " +
                 std::to_string(item.at - segment->start + 1) + "/" + std::to_string(segment->length);
    }
  } else if (event.key == previous || event.key == next) {
    int count = static_cast<int>(pager_.candidates.size());
    pager_.selection = (pager_.selection + (event.key == previous ? count - 1 : 1)) % count;
  } else if (event.key == Key::kReturn) {
    pickCorrection(pager_.selection);
    return true;
  } else if (event.key == Key::kEscape) {
    closeCorrection();
  } else if (event.key == Key::kPageUp || event.key == Key::kPageDown || event.key == Key::kSpace) {
    int rows = pager_.rowCount();
    pager_.selection = pager_.rowStarts[(pager_.rowOf(pager_.selection) + (event.key == Key::kPageUp ? rows - 1 : 1)) % rows];
  } else if (int col = CandidatePager::SelectionKey(event, *env.settings); col >= 0) {
    int row = pager_.rowOf(pager_.selection), index = pager_.rowStarts[row] + col;
    if (index < pager_.rowEnd(row)) pickCorrection(index);
    return true;
  } else {
    closeCorrection();
    return false;
  }
  refresh();
  return true;
}

// MARK: Choosing & Candidate Grid

bool ZhuyinSession::handleChoosing(const KeyEvent& event) {
  Environment& env = host_.env();
  bool excludes = event.key == Key::kForwardDelete || (event.key == Key::kBackspace && event.shift);
  bool confirming = excludeConfirm_ && excludes;
  if (!confirming) excludeConfirm_ = false;
  std::string undoable = event.key == Key::kBackspace && !event.shift ? undoLine_ : "";
  std::string undoPath = undoPath_;
  notice_.clear();
  undoLine_.clear();
  if (!undoable.empty()) {
    undoLastLine(undoPath, undoable);
    return true;
  }
  int count = static_cast<int>(pager_.candidates.size());
  int row = pager_.rowOf(pager_.selection), rows = pager_.rowCount();
  int column = pager_.columns[pager_.selection];
  Key key = event.key;
  if (env.settings->flag(Setting::kVertical)) {
    if (key == Key::kDown) key = Key::kRight;
    else if (key == Key::kUp && pager_.selection > 0) key = Key::kLeft;
    else if (key == Key::kLeft) key = pager_.expanded ? Key::kUp : Key::kPageUp;
    else if (key == Key::kRight) key = Key::kDown;
  }
  switch (key) {
    case Key::kLeft:
      pager_.selection = std::max(0, pager_.selection - 1);
      break;
    case Key::kRight:
      pager_.selection = std::min(count - 1, pager_.selection + 1);
      break;
    case Key::kDown:
      if (row + 1 < rows) {
        pager_.expanded = true;
        pager_.selection = pager_.indexInRow(row + 1, column);
      }
      break;
    case Key::kUp:
      if (pager_.expanded && row > 0) {
        pager_.selection = pager_.indexInRow(row - 1, column);
      } else if (pager_.expanded) {
        pager_.expanded = false;
      } else if (row > 0) {
        pager_.selection = pager_.rowStarts[row - 1];
      } else {
        if (boBan() && symbolReading_.empty()) return true;
        dropSymbolList();
        choosing_ = false;
      }
      break;
    case Key::kSpace:
    case Key::kPageDown:
      pager_.nextPage(/*wrap=*/true);
      break;
    case Key::kPageUp:
      pager_.prevPage();
      break;
    case Key::kReturn:
      pick(pager_.selection);
      return true;
    case Key::kTab: {
      if (!symbolReading_.empty()) return true;
      std::optional<size_t> next = doubtfulAfter(activeStart_, event.shift);
      if (next) startChoosingAt(*next);
      return true;
    }
    case Key::kEscape:
      if (boBan() && !pager_.expanded && symbolReading_.empty()) {
        composer_->clear();
        choosing_ = false;
        break;
      }
      if (pager_.expanded && symbolReading_.empty()) {
        pager_.expanded = false;
      } else if (symbolReading_.rfind("_emoji_list_", 0) == 0) {
        int group = std::atoi(symbolReading_.c_str() + std::strlen("_emoji_list_"));
        composer_->backspace();
        if (openSymbolList(emojiGroups_) && choosing_ && group < static_cast<int>(env.lm->emojiGroupCount())) {
          pager_.selection = static_cast<int>(pager_.candidates.size() - env.lm->emojiGroupCount()) + group;
          refresh();
        }
        return true;
      } else {
        dropSymbolList();
        choosing_ = false;
      }
      break;
    case Key::kBackspace:
      if (event.alt) {
        forgetSelectedLearned();
        return true;
      }
      if (event.shift) {
        excludeSelected();
        return true;
      }
      if (!symbolReading_.empty()) {
        dropSymbolList();
        choosing_ = false;
      } else {
        choosing_ = false;
        if (boBan()) composer_->backspace();
      }
      break;
    case Key::kForwardDelete:
      excludeSelected();
      return true;
    default: {
      char c = SingleCharacter(event);
      if (!event.numpad && c == '+' && symbolReading_.empty()) {
        promoteSelected();
        return true;
      }
      if (!event.numpad && !event.shift && !event.control && !event.alt && !event.win &&
          symbolReading_ == "_punctuation_list" && (c == 'u' || c == 'b')) {
        host_.openCodePointInput(c == 'u' ? CodePointInput::Encoding::kUnicode : CodePointInput::Encoding::kBig5);
        return true;
      }
      if (int col = CandidatePager::SelectionKey(event, *env.settings); col >= 0) {
        int index = pager_.rowStarts[row] + col;
        if (index < pager_.rowEnd(row)) pick(index);
        return true;
      }
      const bool types = event.key == Key::kCharacter && ((c >= 0x20 && c <= 0x7e) || IsTypedCharacter(event.characters));
      if (types && symbolReading_.starts_with(kKeySymbols)) {
        env.refines->cancelAndWait();
        if (auto mark = activeSegment()) chooseFor(*mark, pager_.selection);
        symbolReading_.clear();
        choosing_ = false;
        finishMark(/*alone=*/false);
        return choosing_ || host_.isLookupOpen() ? host_.handleReenteredKey(event) : handleComposing(event);
      }
      if (!symbolReading_.empty()) {
        bool symbols = symbolReading_ == "_punctuation_list";
        composer_->backspace();
        symbolReading_.clear();
        if (!event.numpad && symbols && c && openSymbolList(kKeySymbols + std::string(1, c))) return true;
        choosing_ = false;
        refresh();
      } else if (boBan()) {
        if (event.numpad && c) {
          pick(pager_.selection);
          return handleComposing(event);
        }
        host_.client().beep();
        return true;
      }
      choosing_ = false;
      return handleComposing(event);
    }
  }
  refresh();
  return true;
}

size_t ZhuyinSession::defaultSegment() const {
  if (composer_->segments().empty()) return 0;
  size_t cursor = composer_->cursor();
  if (host_.env().settings->get(Setting::kCandidatePosition) == 1) {
    for (const Segment& segment : composer_->segments()) {
      if (cursor <= segment.start + segment.length) return segment.start;
    }
    return composer_->segments().back().start;
  }
  if (cursor < composer_->readingCount()) {
    for (const Segment& segment : composer_->segments()) {
      if (cursor < segment.start + segment.length) return std::max(cursor, segment.start);
    }
  }
  if (cursorMoved_) return composer_->readingCount() - 1;
  for (const Segment& segment : composer_->segments()) {
    if (segment.doubtful) return segment.start;
  }
  return composer_->segments().back().start;
}

static bool IsSpaceSegment(const Segment& segment) {
  return segment.text == " " || segment.text == FullWidth(' ');
}

std::optional<size_t> ZhuyinSession::shownSegment() const {
  if (std::optional<size_t> open = openSegment()) return open;
  const auto& segments = composer_->segments();
  if (segments.empty()) return std::nullopt;
  const bool atEnd = !cursorMoved_ && composer_->cursor() == composer_->readingCount();
  const size_t start = atEnd ? lastWordStart() : defaultSegment();
  for (size_t i = segments.size(); i-- > 0;) {
    if (segments[i].start > start || IsSpaceSegment(segments[i])) continue;
    const size_t end = segments[i].start + segments[i].length;
    if (start < end) return start;
    return host_.env().settings->get(Setting::kCandidatePosition) == 1 ? segments[i].start : end - 1;
  }
  auto word = std::find_if_not(segments.begin(), segments.end(), IsSpaceSegment);
  return word == segments.end() ? std::nullopt : std::optional(word->start);
}

size_t ZhuyinSession::lastWordStart() const {
  const auto& segments = composer_->segments();
  auto word = std::find_if_not(segments.rbegin(), segments.rend(), IsSpaceSegment);
  return word == segments.rend() ? segments.back().start : word->start;
}

std::optional<size_t> ZhuyinSession::openSegment() const {
  if (composer_->shownReading().empty()) return std::nullopt;
  return segmentBeforeCursor();
}

std::optional<size_t> ZhuyinSession::segmentBeforeCursor() const {
  if (composer_->cursor() == 0) return std::nullopt;
  size_t before = composer_->cursor() - 1;
  for (const Segment& segment : composer_->segments()) {
    if (before >= segment.start && before < segment.start + segment.length) return segment.start;
  }
  return std::nullopt;
}

bool ZhuyinSession::choosesFromEnd(size_t start) const {
  if (host_.env().settings->get(Setting::kCandidatePosition) == 1) return true;
  const auto& segments = composer_->segments();
  return !cursorMoved_ && !segments.empty() && composer_->cursor() == composer_->readingCount() &&
         start == lastWordStart();
}

bool ZhuyinSession::keepPinnedRow(const Segment& segment) const {
  if (host_.env().candidatesAlwaysOpen || !pinnedRow_ || pinnedRow_->start != segment.start ||
      pinnedRow_->length != segment.length || pinnedRow_->columns != columns() || pinnedRow_->reading != segment.reading) {
    return false;
  }
  const auto& words = pinnedRow_->words;
  if (!segment.chosen) return !words.empty() && words.front() == segment.text;
  return std::find(words.begin(), words.end(), segment.text) != words.end();
}

std::optional<size_t> ZhuyinSession::doubtfulAfter(size_t start, bool backwards) const {
  std::vector<size_t> doubtful;
  for (const Segment& segment : composer_->segments()) {
    if (segment.doubtful && segment.start != start) doubtful.push_back(segment.start);
  }
  if (doubtful.empty()) return std::nullopt;
  if (backwards) {
    for (auto it = doubtful.rbegin(); it != doubtful.rend(); ++it) {
      if (*it < start) return *it;
    }
    return doubtful.back();
  }
  for (size_t candidate : doubtful) {
    if (candidate > start) return candidate;
  }
  return doubtful.front();
}

std::optional<Segment> ZhuyinSession::activeSegment() const {
  if (!composer_->readingCount() && !composer_->domainOffer(0).empty()) {
    return Segment{"", "_domain", 0, 0, false};
  }
  std::optional<Segment> segment = composer_->segmentFrom(activeStart_);
  if (!segment || activeEnd_ >= segment->start + segment->length) return segment;
  size_t length = activeEnd_ - segment->start;
  size_t cut = 0;
  for (size_t i = 0; i < length; i++) cut = segment->reading.find('-', cut) + 1;
  std::u16string text = ToUtf16(segment->text);
  return Segment{text.size() == segment->length ? ToUtf8(text.substr(0, length)) : "",
                 segment->reading.substr(0, cut - 1), segment->start, length, false};
}

bool ZhuyinSession::buildProgressiveCandidates(std::vector<std::string>& out, int* readingIndex) {
  Environment& env = host_.env();
  out.clear();
  progressiveFullSpan_ = 0;
  progressivePrefixIndex_ = -1;
  progressivePrefixSpan_ = 0;
  *readingIndex = -1;
  const auto& segs = composer_->segments();
  const size_t total = composer_->readingCount();
  if (segs.empty() || total == 0) return false;

  std::unordered_set<std::string> seen;
  auto pushUnique = [&](const std::string& w) -> bool {
    if (w.empty() || !seen.insert(w).second) return false;
    out.push_back(w);
    return true;
  };

  const std::string full = composer_->text();
  if (pushUnique(full) && segs.size() >= 2) progressiveFullSpan_ = total;

  if (segs.size() >= 3 && segs.back().length < total) {
    std::string prefix;
    for (size_t i = 0; i + 1 < segs.size(); ++i) prefix += segs[i].text;
    if (pushUnique(prefix)) {
      progressivePrefixIndex_ = static_cast<int>(out.size() - 1);
      progressivePrefixSpan_ = total - segs.back().length;
    }
  }

  const Segment& firstSeg = segs.front();
  for (const std::string& cand : composer_->candidates(firstSeg, /*fromEnd=*/false)) {
    pushUnique(cand);
  }

  if (!out.empty() && !firstSeg.reading.empty() && firstSeg.reading[0] != '_' &&
      firstSeg.reading.find(Reading::kOr) == std::string::npos) {
    std::string zhuyin;
    for (char c : firstSeg.reading) {
      if (c != '-' && c != IComposer::kAnyTone) zhuyin += c;
    }
    if (!zhuyin.empty() && seen.find(zhuyin) == seen.end()) {
      bool vertical = env.settings->flag(Setting::kVertical);
      int limit = columns();
      int firstRow = static_cast<int>(CandidatePager::FirstRowSize(out, limit, vertical, env.columnsSpannedBy));
      *readingIndex = firstRow < limit || CandidatePager::Span(zhuyin, limit, vertical, env.columnsSpannedBy) > 1
                          ? firstRow
                          : limit - 1;
      if (progressivePrefixIndex_ >= *readingIndex) ++progressivePrefixIndex_;
      out.insert(out.begin() + *readingIndex, zhuyin);
    }
  }
  return !out.empty();
}

void ZhuyinSession::commitProgressivePrefix(size_t count, const std::string& text, const std::string& learnChunk) {
  const std::string beforeHan = host_.client().knowsTextBeforeCaret() ? host_.client().textBeforeCaret() : host_.recentText();
  std::string popped = composer_->popFront(count);
  if (popped != text) composer_->setTextBefore(beforeHan + text);
  host_.sendComposed(text);
  pendingLearn_ += learnChunk;
  choosing_ = false;
  pinnedRow_.reset();
  refresh();
}

std::vector<std::string> ZhuyinSession::choicesFor(const Segment& segment, int* readingIndex) const {
  Environment& env = host_.env();
  std::vector<std::string> candidates = composer_->candidates(segment, choosesFromEnd(segment.start));
  if (env.candidatesAlwaysOpen) {
    std::string text;
    for (const Segment& before : composer_->segments()) {
      if (before.start + before.length <= segment.start) text += before.text;
    }
    std::vector<uint32_t> shown = CharModel::CodePoints(text + segment.text);
    auto showing = std::find_if(candidates.begin(), candidates.end(), [&](const std::string& candidate) {
      std::vector<uint32_t> word = CharModel::CodePoints(candidate);
      return word.size() <= shown.size() && std::equal(word.begin(), word.end(), shown.end() - word.size());
    });
    if (showing != candidates.end()) std::rotate(candidates.begin(), showing, showing + 1);
  } else if (!segment.chosen && !segment.text.empty() && !segment.reading.starts_with('_')) {
    auto predicted = std::find(candidates.begin(), candidates.end(), segment.text);
    if (predicted != candidates.end()) std::rotate(candidates.begin(), predicted, predicted + 1);
  }
  *readingIndex = -1;
  if (candidates.empty() || segment.reading.rfind("_", 0) == 0 || segment.reading.find(Reading::kOr) != std::string::npos) {
    return candidates;
  }
  std::string zhuyin;
  for (char c : segment.reading) {
    if (c != '-' && c != IComposer::kAnyTone) zhuyin += c;
  }
  if (std::find(candidates.begin(), candidates.end(), zhuyin) == candidates.end()) {
    bool vertical = env.settings->flag(Setting::kVertical);
    int limit = columns();
    int firstRow = static_cast<int>(CandidatePager::FirstRowSize(candidates, limit, vertical, env.columnsSpannedBy));
    *readingIndex = firstRow < limit || CandidatePager::Span(zhuyin, limit, vertical, env.columnsSpannedBy) > 1
                        ? firstRow
                        : limit - 1;
    candidates.insert(candidates.begin() + *readingIndex, zhuyin);
  }
  return candidates;
}

std::vector<std::string> ZhuyinSession::passiveRow(const Segment& segment, std::vector<std::string>& all) const {
  Environment& env = host_.env();
  bool vertical = env.settings->flag(Setting::kVertical);
  std::vector<std::string> row, skipped;
  const int limit = columns();
  int used = 0;
  size_t i = 0;
  for (; i < all.size(); i++) {
    if (Metrics::IsSingleEmoji(all[i]) && all[i] != segment.text) {
      skipped.push_back(all[i]);
      continue;
    }
    int width = CandidatePager::Span(all[i], limit, vertical, env.columnsSpannedBy);
    if (used + width > limit) break;
    used += width;
    row.push_back(all[i]);
  }
  if (!skipped.empty()) {
    std::vector<std::string> ordered;
    ordered.reserve(all.size());
    ordered.insert(ordered.end(), row.begin(), row.end());
    ordered.insert(ordered.end(), skipped.begin(), skipped.end());
    ordered.insert(ordered.end(), all.begin() + static_cast<std::ptrdiff_t>(i), all.end());
    all = std::move(ordered);
  }
  return row;
}

ZhuyinSession::TypingRow ZhuyinSession::typingRow(size_t start) {
  Environment& env = host_.env();
  bool vertical = env.settings->flag(Setting::kVertical);
  TypingRow row;
  if (progressiveTouch() && start == 0) {
    pinnedRow_.reset();
    std::vector<std::string> all;
    if (!buildProgressiveCandidates(all, &readingIndex_)) return row;
    size_t first = CandidatePager::FirstRowSize(all, columns(), vertical, env.columnsSpannedBy);
    row.words.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(first));
    pager_.candidates = std::move(all);
    row.guess = 0;
    std::vector<int> rs, cols;
    CandidatePager::Pack(pager_.candidates, columns(), vertical, env.columnsSpannedBy, &rs, &cols);
    if (rs.size() > 1) row.page = "1/" + std::to_string(rs.size());
    return row;
  }
  std::optional<Segment> segment = composer_->segmentFrom(start);
  if (!segment || (segment->reading[0] == '_' && !segment->reading.starts_with("_mixed_"))) {
    pinnedRow_.reset();
    return row;
  }
  const bool pinned = keepPinnedRow(*segment);
  if (pinned) {
    row.words = pinnedRow_->words;
    row.page = pinnedRow_->page;
  } else {
    pinnedRow_.reset();
    int ri = -1;
    std::vector<std::string> all = choicesFor(*segment, &ri);
    if (!env.candidatesAlwaysOpen) {
      row.words = passiveRow(*segment, all);
    } else {
      size_t first = CandidatePager::FirstRowSize(all, columns(), vertical, env.columnsSpannedBy);
      row.words.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(first));
      pager_.candidates = std::move(all);
      row.guess = 0;
    }
    std::vector<int> rs, cols;
    CandidatePager::Pack(env.candidatesAlwaysOpen ? pager_.candidates : all, columns(), vertical, env.columnsSpannedBy, &rs, &cols);
    if (rs.size() > 1) row.page = "1/" + std::to_string(rs.size());
  }
  if (!env.candidatesAlwaysOpen) {
    auto at = std::find(row.words.begin(), row.words.end(), segment->text);
    if (at != row.words.end()) row.guess = static_cast<int>(at - row.words.begin());
    else if (!row.words.empty() && segment->reading.starts_with("_mixed_")) row.guess = 0;
  }
  if (!env.candidatesAlwaysOpen && !pinned && !row.words.empty()) {
    pinnedRow_ = PinnedRow{segment->start, segment->length, columns(), segment->reading, row.words, row.page};
  }
  return row;
}

void ZhuyinSession::fillTypingRow(PanelContent& panel, const TypingRow& row) const {
  if (row.words.empty()) return;
  panel.rows = {row.words};
  panel.columns = columns();
  panel.selectedRow = -1;
  panel.selection = row.guess;
  panel.pageLabel = row.page;
}

void ZhuyinSession::startChoosingAt(size_t start, bool render, const std::string& promoted) {
  closeCorrection();
  settleRefine();
  openListAt(start, render, promoted);
}

void ZhuyinSession::openListAt(size_t start, bool render, const std::string& promoted, size_t end) {
  Environment& env = host_.env();
  symbolReading_.clear();
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  if (progressiveTouch() && promoted.empty()) start = 0;
  activeStart_ = start;
  activeEnd_ = end;
  std::optional<Segment> whole = composer_->segmentFrom(start);
  size_t cursor = composer_->cursor();
  if (choosesFromEnd(start) && whole && start < cursor && cursor < whole->start + whole->length) activeEnd_ = cursor;
  std::optional<Segment> segment = activeSegment();
  if (!segment) return;
  if (!promoted.empty()) segment->text = promoted;
  std::vector<std::string> candidates;
  if (progressiveTouch() && start == 0 && promoted.empty()) {
    buildProgressiveCandidates(candidates, &readingIndex_);
  } else {
    candidates = choicesFor(*segment, &readingIndex_);
  }
  if (candidates.empty()) return;
  if (keepPinnedRow(*segment)) {
    std::string readingWord = readingIndex_ >= 0 ? candidates[readingIndex_] : "";
    std::vector<std::string> ordered;
    ordered.reserve(candidates.size());
    std::unordered_set<std::string> remaining(candidates.begin(), candidates.end());
    for (const std::string& word : pinnedRow_->words) {
      if (remaining.erase(word)) ordered.push_back(word);
    }
    for (const std::string& word : candidates) {
      if (remaining.erase(word)) ordered.push_back(word);
    }
    candidates = std::move(ordered);
    if (!readingWord.empty()) {
      auto at = std::find(candidates.begin(), candidates.end(), readingWord);
      readingIndex_ = at != candidates.end() ? static_cast<int>(at - candidates.begin()) : -1;
    }
  }
  choosing_ = true;
  pager_.expanded = false;
  pager_.firstRow = 0;
  pager_.candidates = std::move(candidates);
  pager_.pack(columns(), env.settings->flag(Setting::kVertical), env.columnsSpannedBy);
  auto current = std::find(pager_.candidates.begin(), pager_.candidates.end(), segment->text);
  pager_.selection = current == pager_.candidates.end() || env.candidatesAlwaysOpen
                         ? 0
                         : static_cast<int>(current - pager_.candidates.begin());
  if (render) refresh();
}

void ZhuyinSession::startChoosingAtNext() {
  if (std::optional<size_t> start = shownSegment()) startChoosingAt(*start, /*render=*/false);
  if (!choosing_) return;
  pager_.selection = std::min(static_cast<int>(pager_.candidates.size()) - 1, pager_.selection + 1);
  refresh();
}

void ZhuyinSession::choose(int index) {
  if (choosing_ && index >= 0 && index < static_cast<int>(pager_.candidates.size())) pick(index);
}

void ZhuyinSession::chooseAndCommit(int index) {
  Environment& env = host_.env();
  if (progressiveTouch()) {
    if (index < 0 || index >= static_cast<int>(pager_.candidates.size()) || composer_->segments().empty()) return;
    env.refines->cancelAndWait();
    if (index == 0 && progressiveFullSpan_ > 0) {
      choosing_ = false;
      commitSentence();
      return;
    }
    if (index == progressivePrefixIndex_ && progressivePrefixSpan_ > 0) {
      const size_t count = progressivePrefixSpan_;
      std::string text;
      for (const Segment& s : composer_->segments()) {
        if (s.start + s.length <= count) text += s.text;
      }
      std::string learnChunk = LearningText(composer_->segments(), count);
      commitProgressivePrefix(count, text, learnChunk);
      return;
    }
    if (index == readingIndex_) {
      const std::string literal = pager_.candidates[index];
      const size_t count = composer_->segments().front().length;
      if (count >= composer_->readingCount()) {
        choosing_ = false;
        commitText(literal, "");
      } else {
        commitProgressivePrefix(count, literal, "");
      }
      return;
    }
    const Segment firstSeg = composer_->segments().front();
    const std::string picked = pager_.candidates[index];
    const std::string pickedReading = composer_->readingOf(firstSeg, picked, /*fromEnd=*/false);
    const size_t pickedLen = pickedReading.empty() ? firstSeg.length : IComposer::SyllableCount(pickedReading);
    const size_t totalBefore = composer_->readingCount();
    const uint64_t beforeVer = env.userChoices ? env.userChoices->version() : 0;
    composer_->choose(firstSeg, picked, /*fromEnd=*/false);
    if (env.userChoices && env.userChoices->version() != beforeVer) {
      env.userChoicesDirty = true;
      SaveUserChoices(env, /*force=*/false);
    }
    if (pickedLen >= totalBefore || pickedLen >= composer_->readingCount()) {
      choosing_ = false;
      commitSentence();
      return;
    }
    commitProgressivePrefix(pickedLen, picked, picked);
    return;
  }
  if (!choosing_ && env.candidatesAlwaysOpen && rowSegment_) openListAt(*rowSegment_, /*render=*/false);
  if (!choosing_ || index < 0 || index >= static_cast<int>(pager_.candidates.size())) return;
  pick(index, /*moveOn=*/false);
  if (composer_->isEmpty()) return;
  commitSentence();
}

void ZhuyinSession::clickCandidate(int row, int index) {
  if (row < 0 || index < 0) return;
  if (!choosing_) {
    if (row == 0 && rowSegment_) pickFromTypingRow(index);
    return;
  }
  if (auto at = pager_.hitIndex(row, index)) pick(*at);
}

void ZhuyinSession::toggleGrid() {
  if (!choosing_ && rowSegment_) startChoosingAt(*rowSegment_);
  if (!choosing_) return;
  pager_.expanded = !pager_.expanded;
  refresh();
}

bool ZhuyinSession::scrollCandidates(int rows) {
  if (!host_.env().settings->flag(Setting::kWheelScroll)) return false;
  if (!choosing_ && rowSegment_) startChoosingAt(*rowSegment_);
  if (!choosing_) return false;
  if (!pager_.scrollRows(rows)) return false;
  refresh();
  return true;
}

void ZhuyinSession::pickFromTypingRow(int index) {
  if (!rowSegment_) {
    host_.client().beep();
    return;
  }
  openListAt(*rowSegment_, /*render=*/false);
  if (choosing_ && index >= 0 && index < pager_.rowEnd(0)) {
    pick(index, /*moveOn=*/false);
  } else {
    host_.client().beep();
    choosing_ = false;
    refresh();
  }
}

void ZhuyinSession::chooseFor(const Segment& segment, int index) {
  Environment& env = host_.env();
  uint64_t beforeVer = env.userChoices ? env.userChoices->version() : 0;
  const std::string oldText = segment.text;
  const std::string newText = pager_.candidates[index];
  const bool chosen = composer_->choose(segment, newText, choosesFromEnd(segment.start));
  if (chosen && symbolReading_.empty()) SyncPairedBracket(*composer_, segment, oldText, newText);
  if (env.userChoices && env.userChoices->version() != beforeVer) {
    env.userChoicesDirty = true;
    SaveUserChoices(env, /*force=*/false);
  }
}

void ZhuyinSession::pick(int index, bool moveOn) {
  if (!corrections_.empty()) return pickCorrection(index);
  Environment& env = host_.env();
  env.refines->cancelAndWait();
  if (symbolReading_.rfind("_emoji_groups", 0) == 0) {
    int symbols = static_cast<int>(pager_.candidates.size() - env.lm->emojiGroupCount());
    if (index >= symbols) {
      composer_->backspace();
      openSymbolList("_emoji_list_" + std::to_string(index - symbols));
      return;
    }
  }
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  zhuyinEdited_ = true;
  std::optional<Segment> segment = activeSegment();
  if (segment && index == readingIndex_) {
    std::string before, after, learnBefore, learnAfter;
    for (const Segment& other : composer_->segments()) {
      if (other.start + other.length <= segment->start) {
        before += other.text;
        learnBefore += other.macro ? " " : other.text;
      } else if (other.start >= segment->start + segment->length) {
        after += other.text;
        learnAfter += other.macro ? " " : other.text;
      } else {
        std::u16string segText = ToUtf16(other.text);
        if (segText.size() != other.length) continue;
        size_t end = segment->start + segment->length;
        if (other.start < segment->start) {
          before += ToUtf8(segText.substr(0, segment->start - other.start));
          learnBefore += other.macro ? " " : ToUtf8(segText.substr(0, segment->start - other.start));
        }
        if (other.start + other.length > end) {
          after += ToUtf8(segText.substr(end - other.start));
          learnAfter += other.macro ? " " : ToUtf8(segText.substr(end - other.start));
        }
      }
    }
    std::string text = before + pager_.candidates[index] + after;
    host_.sendComposed(text);
    host_.learn(learnBefore + pager_.candidates[index] + learnAfter);
    composer_->clear();
    choosing_ = false;
    host_.hidePanel();
    return;
  }
  if (segment) chooseFor(*segment, index);
  if (boBan() && symbolReading_.empty()) {
    commit();
    return;
  }
  std::optional<size_t> next;
  if (moveOn && env.settings->flag(Setting::kNextDoubtful)) next = doubtfulAfter(activeStart_, false);
  if (next) {
    startChoosingAt(*next);
  } else {
    choosing_ = false;
    refresh();
  }
}

// MARK: Symbols, User Phrases & Learning

bool ZhuyinSession::openSymbolList(const std::string& reading) {
  if (!composer_->insertSymbols(reading)) return false;
  if (reading.starts_with(kKeySymbols)) {
    std::optional<Segment> mark = composer_->segmentFrom(composer_->cursor() - 1);
    if (mark && composer_->candidates(*mark).size() == 1) {
      choosing_ = false;
      finishMark(composer_->segments().size() == 1);
      return true;
    }
  }
  startChoosingAt(composer_->cursor() - 1);
  if (!choosing_) {
    composer_->backspace();
    refresh();
    return true;
  }
  symbolReading_ = reading;
  if (reading.rfind("_emoji_groups", 0) == 0) emojiGroups_ = reading;
  pager_.expanded = true;
  refresh();
  return true;
}

bool ZhuyinSession::openEmojiList() {
  return !choosing_ && !composer_->hasPendingReading() && openSymbolList("_emoji_groups_alone");
}

void ZhuyinSession::dropSymbolList() {
  if (!choosing_ || symbolReading_.empty()) return;
  composer_->backspace();
  symbolReading_.clear();
}

bool ZhuyinSession::insertSymbolLiteral(const std::string& committed) {
  if (!InsertLiteralSplittingDash(*composer_, committed)) return false;
  zhuyinEdited_ = true;
  return true;
}

bool ZhuyinSession::insertHostLiteral(const std::string& committed) {
  if (!composer_->insertLiteral(committed)) return false;
  zhuyinEdited_ = true;
  return true;
}

bool ZhuyinSession::composePreviewForCodePoint(Composition& composition, std::string& sentenceOut,
                                               uint32_t& sentenceCaretOut) const {
  if (!composer_ || composer_->isEmpty()) return false;
  PanelContent existing;
  MarkedText marked = markText(std::nullopt, existing);
  composition = Composition{ToUtf8(marked.text), marked.caret, 0, 0, 0};
  sentenceOut.clear();
  for (const std::string& seg : existing.segments) sentenceOut += seg;
  sentenceCaretOut = composition.caret;
  return true;
}

const std::string* ZhuyinSession::activeCompositionSnippet() const {
  if (choosing_ || selectAnchor_ || !composer_ || composer_->isEmpty() || zhuyinEdited_ || capital_ != 0 ||
      zhuyinKeys_.empty()) {
    return nullptr;
  }
  return host_.findTextSnippet(zhuyinKeys_);
}

bool ZhuyinSession::expandCompositionSnippet() {
  const std::string* snippet = activeCompositionSnippet();
  if (!snippet) return false;
  std::string expanded = *snippet;
  zhuyinKeys_.clear();
  zhuyinEdited_ = false;
  capital_ = 0;
  composer_->clear();
  choosing_ = false;
  host_.hidePanel();
  host_.insertText(expanded);
  host_.rememberCommitted(expanded);
  return true;
}

bool ZhuyinSession::addSelectedWord() {
  Environment& env = host_.env();
  size_t from = std::min(*selectAnchor_, composer_->cursor()), to = std::max(*selectAnchor_, composer_->cursor());
  selectAnchor_.reset();
  auto word = composer_->wordIn(from, to);
  if (!word || to - from < 2 || env.userPhrasesPath.empty() ||
      !AppendUniquePhraseLine(env, env.userPhrasesPath, word->first, word->second)) {
    host_.client().beep();
    refresh();
    return true;
  }
  composer_->reloadWords();
  switch (env.settings->get(Setting::kAddWordCursor)) {
    case 0:
      composer_->setCursor(to);
      cursorMoved_ = to < composer_->readingCount();
      break;
    case 1:
      composer_->setCursor(composer_->readingCount());
      cursorMoved_ = false;
      break;
    default:
      break;
  }
  toast_ = "已加入自訂詞「" + word->first + "」";
  refresh();
  return true;
}

void ZhuyinSession::forgetSelectedLearned() {
  Environment& env = host_.env();
  env.refines->cancelAndWait();
  if (!symbolReading_.empty() || !host_.personal() || !env.userChoices) {
    host_.client().beep();
    return;
  }
  auto segment = activeSegment();
  if (!segment || pager_.selection == readingIndex_) {
    host_.client().beep();
    return;
  }
  std::string word = pager_.candidates[pager_.selection];
  if (!composer_->forgetLearnedWord(*segment, word, choosesFromEnd(segment->start))) {
    host_.client().beep();
    return;
  }
  env.userChoicesDirty = true;
  SaveUserChoices(env, /*force=*/true);
  if (choosing_) startChoosingAt(activeStart_, false);
  notice_ = "已忘記學習紀錄「" + word + "」";
  refresh();
}

void ZhuyinSession::excludeSelected() {
  Environment& env = host_.env();
  if (!symbolReading_.empty()) {
    host_.client().beep();
    return;
  }
  auto segment = activeSegment();
  if (!segment || pager_.selection == readingIndex_ || env.userPhrasesPath.empty()) {
    host_.client().beep();
    return;
  }
  std::string word = pager_.candidates[pager_.selection];
  std::string reading = composer_->ownReading(composer_->readingOf(*segment, word, choosesFromEnd(segment->start)), word);
  if (reading.empty() || reading.find('_') != std::string::npos) {
    host_.client().beep();
    return;
  }
  if (!excludeConfirm_) {
    excludeConfirm_ = true;
    refresh();
    return;
  }
  excludeConfirm_ = false;
  std::string path = ExcludedPhrasesPath(env);
  std::string written;
  if (!AppendExclusionLine(env, path, word, reading, &written)) {
    host_.client().beep();
    return;
  }
  composer_->reloadWords();
  int place = pager_.selection;
  bool wasExpanded = pager_.expanded;
  choosing_ = false;
  pinnedRow_.reset();
  startChoosingAt(activeStart_);
  if (choosing_) {
    pager_.selection = std::min(place, static_cast<int>(pager_.candidates.size()) - 1);
    pager_.expanded = wasExpanded;
  }
  notice_ = "已排除「" + word + "」，按 " + env.backspaceKeycap + " 還原";
  undoLine_ = std::move(written);
  undoPath_ = path;
  refresh();
}

void ZhuyinSession::promoteSelected() {
  Environment& env = host_.env();
  auto segment = activeSegment();
  if (!segment || pager_.selection == readingIndex_ || env.userPhrasesPath.empty()) {
    host_.client().beep();
    return;
  }
  std::string word = pager_.candidates[pager_.selection];
  std::string reading = composer_->readingOf(*segment, word, choosesFromEnd(segment->start));
  if (reading.empty() && spec_.fuzzy) {
    notice_ = "「" + word + "」是近似音，不能加入自訂詞";
    refresh();
    return;
  }
  reading = composer_->ownReading(reading, word);
  if (reading.empty() || reading.find('_') != std::string::npos) {
    host_.client().beep();
    return;
  }
  std::string written;
  if (!AppendUniquePhraseLine(env, env.userPhrasesPath, word, reading, &written)) {
    host_.client().beep();
    return;
  }
  composer_->reloadWords();
  bool wasExpanded = pager_.expanded;
  choosing_ = false;
  pinnedRow_.reset();
  startChoosingAt(activeStart_, /*render=*/false, word);
  if (choosing_) pager_.expanded = wasExpanded;
  notice_ = "已加入自訂詞「" + word + "」，按 " + env.backspaceKeycap + " 還原";
  undoLine_ = std::move(written);
  undoPath_ = env.userPhrasesPath;
  refresh();
}

void ZhuyinSession::undoLastLine(const std::string& path, const std::string& line) {
  std::string word;
  if (!UndoPhraseFileLine(host_.env(), path, line, &word)) {
    host_.client().beep();
    return;
  }
  composer_->reloadWords();
  choosing_ = false;
  pinnedRow_.reset();
  startChoosingAt(activeStart_);
  if (choosing_) {
    auto back = std::find(pager_.candidates.begin(), pager_.candidates.end(), word);
    if (back != pager_.candidates.end()) pager_.selection = static_cast<int>(back - pager_.candidates.begin());
  }
  notice_ = "已還原「" + word + "」";
  refresh();
}

// MARK: Display & Rendering

ZhuyinSession::MarkedText ZhuyinSession::markText(std::optional<size_t> typing, PanelContent& proof,
                                                  std::u16string* learning) const {
  Environment& env = host_.env();
  MarkedText marked;
  if (learning) learning->clear();
  if (env.candidatesAlwaysOpen) {
    std::string joined;
    auto appendPiece = [&](std::string_view piece) {
      if (piece.empty()) return;
      if (!joined.empty()) joined.push_back(' ');
      joined.append(piece);
    };
    for (const Segment& segment : composer_->segments()) {
      if (typing && segment.start == *typing) proof.activeSegment = static_cast<int>(proof.segments.size());
      proof.segments.push_back(segment.text);
      proof.doubtful.push_back(segment.doubtful);
      if (learning) *learning += segment.macro ? u" " : ToUtf16(segment.text);
      if (segment.reading == "_emoji_groups_alone") continue;
      if (segment.reading.empty() || segment.reading[0] == '_') {
        appendPiece(segment.text);
      } else {
        for (size_t pos = 0;;) {
          size_t dash = segment.reading.find('-', pos);
          std::string_view syl = dash == std::string::npos
                                     ? std::string_view(segment.reading).substr(pos)
                                     : std::string_view(segment.reading).substr(pos, dash - pos);
          if (!syl.empty() && syl.back() == IComposer::kAnyTone) syl.remove_suffix(1);
          appendPiece(syl);
          if (dash == std::string::npos) break;
          pos = dash + 1;
        }
      }
    }
    marked.pending = ToUtf16(composer_->pendingReading());
    if (!marked.pending.empty()) {
      appendPiece(composer_->pendingReading());
      if (learning) *learning += marked.pending;
    }
    marked.text = ToUtf16(joined);
    marked.caret = static_cast<uint32_t>(marked.text.size());
    marked.openUnits = static_cast<uint32_t>(marked.text.size());
    return marked;
  }
  uint32_t learnCaret = 0;
  const size_t cursor = composer_->cursor();
  const bool showsWord = (choosing_ && !env.candidatesAlwaysOpen) || spec_.openWord;
  const std::u16string open = showsWord ? u"" : ToUtf16(composer_->shownReading());
  for (const Segment& segment : composer_->segments()) {
    std::u16string text = segment.reading == "_emoji_groups_alone" ? u"" : ToUtf16(segment.text);
    std::string shownText = segment.text;
    uint32_t length = static_cast<uint32_t>(text.size());
    size_t at = cursor - 1 - segment.start;
    bool spliced = !open.empty() && cursor > segment.start && at < segment.length && length == segment.length;
    if (cursor >= segment.start + segment.length) {
      marked.caret += length;
    } else if (cursor > segment.start) {
      marked.caret += length == segment.length ? static_cast<uint32_t>(cursor - segment.start) : length;
    }
    if (choosing_ && activeStart_ >= segment.start && activeStart_ < segment.start + segment.length) {
      proof.activeSegment = static_cast<int>(proof.segments.size());
      marked.hasActive = true;
      marked.activeStart = static_cast<uint32_t>(marked.text.size());
      marked.activeLength = length;
      if (activeEnd_ < segment.start + segment.length && length == segment.length) {
        marked.activeLength = static_cast<uint32_t>(activeEnd_ - segment.start);
      }
    }
    if (typing && segment.start == *typing) proof.activeSegment = static_cast<int>(proof.segments.size());
    proof.segments.push_back(std::move(shownText));
    proof.doubtful.push_back(segment.doubtful);
    if (spliced) {
      text.replace(at, 1, open);
      marked.openUnits = static_cast<uint32_t>(open.size());
      marked.openGrowth = marked.openUnits - 1;
      marked.caret += marked.openGrowth;
      if (marked.hasActive && marked.activeStart == marked.text.size()) marked.activeLength += marked.openGrowth;
    }
    marked.text += text;
    if (learning) {
      const std::u16string part = segment.macro ? u" " : text;
      const uint32_t partLen = static_cast<uint32_t>(part.size());
      if (cursor >= segment.start + segment.length) {
        learnCaret += partLen;
      } else if (cursor > segment.start) {
        learnCaret += (!segment.macro && length == segment.length)
                          ? static_cast<uint32_t>(cursor - segment.start) + (spliced ? marked.openGrowth : 0)
                          : partLen;
      }
      *learning += part;
    }
  }
  marked.pending = ToUtf16(composer_->pendingReading());
  const uint32_t pendingUnits = static_cast<uint32_t>(marked.pending.size());
  marked.text.insert(marked.caret, marked.pending);
  if (learning) learning->insert(learnCaret, marked.pending);
  if (marked.hasActive && marked.activeStart >= marked.caret) marked.activeStart += pendingUnits;
  marked.caret += pendingUnits;
  return marked;
}

std::string ZhuyinSession::shownText(std::string* learning) const {
  if (!composer_ || composer_->isEmpty()) {
    if (learning) learning->clear();
    return {};
  }
  PanelContent proof;
  std::u16string learn;
  MarkedText marked = markText(std::nullopt, proof, learning ? &learn : nullptr);
  if (learning) *learning = ToUtf8(learn);
  return ToUtf8(marked.text);
}

std::optional<ZhuyinSession::SyllableSelection> ZhuyinSession::selectedSyllables() const {
  if (!selectAnchor_ || choosing_) return std::nullopt;
  size_t from = std::min(*selectAnchor_, composer_->cursor()), to = std::max(*selectAnchor_, composer_->cursor());
  if (from >= to) return std::nullopt;
  uint32_t start = 0, end = 0;
  for (const Segment& segment : composer_->segments()) {
    if (Utf16Length(segment.text) != segment.length) return std::nullopt;
    for (size_t i = 0; i < segment.length; i++) {
      if (segment.start + i < from) start++;
      if (segment.start + i < to) end++;
    }
  }
  return SyllableSelection{start, end - start, to - from >= 2 && composer_->wordIn(from, to).has_value()};
}

std::optional<PanelContent> ZhuyinSession::conversionHint(const std::string& shown) {
  if (const std::string* snippet = activeCompositionSnippet()) {
    PanelContent hint;
    SayInProof(hint, FormatSnippetPreview(*snippet));
    hint.keyHint = host_.env().tabKeycap + " 展開";
    hint.replacedText = shown;
    return hint;
  }
  auto offer = compositionOffer();
  std::string alreadyShown = (capital_ ? std::string(1, capital_) : "") + shown;
  if (!offer || (offer->mode == InputMode::kEnglish && offer->text == alreadyShown)) return std::nullopt;
  PanelContent hint;
  SayInProof(hint, offer->text);
  hint.keyHint = host_.env().tabKeycap + " 轉換";
  hint.replacedText = shown;
  return hint;
}

void ZhuyinSession::describeChoice(PanelContent& content) {
  Environment& env = host_.env();
  pager_.fillGrid(content, env.settings->flag(Setting::kVertical));
  if (!corrections_.empty()) content.keyHint = "Enter 確認　Esc 返回";
  if (symbolReading_.empty() && notice_.empty() && !excludeConfirm_) {
    if (auto span = activeSegment(); span && span->length &&
        composer_->canCorrect(span->start + (choosesFromEnd(span->start) ? span->length - 1 : 0))) {
      content.keyHint = "Shift+Enter 修正讀音";
    }
  }
  content.labels = SelectionKeys(*env.settings);
  if (static_cast<size_t>(pager_.selection) < corrections_.size() &&
      PreviewCorrection(content, composer_->segments(), corrections_[pager_.selection])) {
    content.keyHint = "局部預覽　" + notice_ + "　Enter 確認　Esc 返回";
  } else if (excludeConfirm_ || !notice_.empty()) {
    SayInProof(content, excludeConfirm_
                            ? "按 " + env.deleteKeycap + " 排除「" + pager_.candidates[pager_.selection] + "」，之後不再出現"
                            : notice_);
    content.excluding = excludeConfirm_;
  } else if (!symbolReading_.empty()) {
    SayInProof(content, symbolReading_.rfind("_emoji_groups", 0) == 0 ? "Emoji"
                        : symbolReading_.rfind("_emoji_list_", 0) == 0
                            ? env.lm->emojiGroupName(std::atoi(symbolReading_.c_str() + std::strlen("_emoji_list_")))
                            : "符號");
  }
}

void ZhuyinSession::showSymbolKeyboardProof(PanelContent& content) const {
  if (!composer_ || composer_->isEmpty() || !proofVisible()) return;
  MarkedText marked = markText(std::nullopt, content);
  const uint32_t pendingUnits = static_cast<uint32_t>(marked.pending.size());
  content.pendingReading = ToUtf8(marked.pending);
  content.caret = marked.caret - pendingUnits - marked.openGrowth;
  content.showsProof = true;
}

void ZhuyinSession::refresh() {
  Environment& env = host_.env();
  rowSegment_.reset();
  if (!composer_ || composer_->isEmpty()) {
    choosing_ = false;
    progressiveFullSpan_ = 0;
    progressivePrefixIndex_ = -1;
    progressivePrefixSpan_ = 0;
    host_.client().setComposition(Composition{});
    host_.hidePanel();
    return;
  }

  PanelContent content;
  content.columns = columns();
  std::optional<size_t> typing;
  if (progressiveTouch() && !choosing_ && composer_->readingCount() > 0) {
    typing = 0;
  } else {
    typing = choosing_ ? std::nullopt : openSegment();
    if (!typing && !choosing_ && typed_ && (!env.candidatesAlwaysOpen || composer_->pendingReading().empty())) {
      typing = segmentBeforeCursor();
    }
  }
  MarkedText marked = markText(typing, content);
  const auto selected = selectedSyllables();
  if (selected) {
    marked.hasActive = true;
    marked.activeStart = selected->start;
    marked.activeLength = selected->length;
  }
  Composition composition{ToUtf8(marked.text), marked.caret, marked.activeStart,
                          marked.hasActive ? marked.activeLength : 0, host_.takeReplacing()};
  composition.typed = composition.text;
  composition.typedCaret = composition.caret;
  std::u16string sentence;
  for (const std::string& seg : content.segments) sentence += ToUtf16(seg);
  const uint32_t pendingUnits = static_cast<uint32_t>(marked.pending.size());
  const uint32_t proofCaret = marked.caret - pendingUnits - marked.openGrowth;
  const bool zhuyinKeys = spec_.zhuyinKeys;
  const std::u16string reading = zhuyinKeys ? ToUtf16(composer_->openSpelling()) : marked.pending;
  sentence.insert(std::min<size_t>(proofCaret, sentence.size()), reading);
  composition.sentence = ToUtf8(sentence);
  Composition shownInApp = composition;
  if (env.settings->flag(Setting::kInputWindow)) {
    shownInApp.text = "\u3000";
    shownInApp.caret = shownInApp.activeStart = shownInApp.activeLength = 0;
  } else {
    shownInApp.pendingZhuyin = marked.openUnits + pendingUnits;
  }
  if (!sameComposition_) host_.client().setComposition(shownInApp);

  if (host_.isSymbolKeyboardOpen()) {
    host_.showSymbolKeyboard();
    return;
  }

  TypingRow row;
  if (typing && !selected && !boBan() && (env.candidatesAlwaysOpen || env.settings->flag(Setting::kTypingCandidates))) {
    row = typingRow(*typing);
  } else if (!choosing_) {
    pinnedRow_.reset();
    if (env.candidatesAlwaysOpen) pager_.candidates.clear();
  }
  if (!choosing_ && env.candidatesAlwaysOpen && row.words.empty()) pager_.candidates.clear();
  rowSegment_ = row.words.empty() ? std::nullopt : typing;

  std::string toast = std::exchange(toast_, {});
  auto indicateToast = [&] {
    if (!toast.empty()) host_.client().showIndicator(toast);
  };
  std::optional<PanelContent> hint = selected ? std::nullopt : conversionHint(composition.text);
  const bool readingHint = !hint && !choosing_ && !proofVisible() && notice_.empty() && zhuyinKeys &&
                           composer_->hasPendingReading();
  if (readingHint) SayInProof(hint.emplace(), composer_->openSpelling());
  bool hintApart = hint && !readingHint && !row.words.empty() && env.hintWindow;
  if (hint && !hintApart) {
    toastHintShown_ = false;
    host_.client().hideHint();
    fillTypingRow(*hint, row);
    host_.showPanel(*hint, sameComposition_);
    indicateToast();
    return;
  }
  bool showsProof = proofVisible() || selected;
  if (!choosing_ && !showsProof && row.words.empty() && notice_.empty()) {
    host_.hidePanel();
    indicateToast();
    return;
  }
  content.pendingReading = ToUtf8(reading);
  content.caret = proofCaret;
  content.showsProof = showsProof;
  if (showsProof && zhuyinKeys && env.settings->flag(Setting::kInputWindow)) {
    std::u16string letters = ToUtf16(composition.text);
    if (composition.caret < letters.size()) letters.insert(composition.caret, u"‸");
    content.spelling = ToUtf8(letters);
  }
  if (showsProof && !choosing_) {
    content.keyHint = !hintApart ? env.tabKeycap + " 送出" : env.shiftTabKeycap + " 送出";
  }
  if (choosing_) {
    describeChoice(content);
  } else {
    fillTypingRow(content, row);
    if (!notice_.empty()) {
      SayInProof(content, notice_);
      content.keyHint.clear();
    } else if (selected) {
      SplitProof(content, selected->start, selected->length);
      content.keyHint = selected->canAddWord ? "Enter 加入自訂詞" : "";
    }
  }
  if (hintApart) {
    toastHintShown_ = false;
    host_.showPanel(content, sameComposition_);
    host_.client().showHint(*hint);
    indicateToast();
  } else if (!toast.empty() && env.hintWindow) {
    PanelContent toastHint;
    SayInProof(toastHint, toast);
    toastHint.transient = true;
    host_.showPanel(content, sameComposition_);
    host_.client().showHint(toastHint);
    toastHintShown_ = true;
  } else {
    if (!toastHintShown_) host_.client().hideHint();
    host_.showPanel(content, sameComposition_);
    indicateToast();
  }
}

// MARK: English-mode Run Recovery

bool ZhuyinSession::isEnglishRunKey(char c) const {
  return composer_ && (composer_->isReadingKey(c) || composer_->isToneKey(c));
}

bool ZhuyinSession::hasToneKeyInEnglishRun(const std::string& englishRun) const {
  return composer_ && HasToneKey(*composer_, ZhuyinAtEnd(*composer_, englishRun, nullptr));
}

std::optional<RunOffer> ZhuyinSession::offerFromEnglishRun(const std::string& englishRun) {
  Environment& env = host_.env();
  if (!composer_) return std::nullopt;
  size_t spaces = 0;
  std::string keys = ZhuyinAtEnd(*composer_, englishRun, &spaces);
  if (ChineseOn(*env.settings) && HasToneKey(*composer_, keys)) {
    composer_->typeKeys(keys);
    std::string text = composer_->text();
    composer_->clear();
    return RunOffer{InputMode::kChinese, std::move(keys), spaces, std::move(text)};
  }
  if (!offersJapanese()) return std::nullopt;
  std::string body = englishRun.substr(0, englishRun.size() - spaces);
  std::string word = body.substr(body.rfind(' ') + 1);
  auto kana = JapaneseComposer::RomajiToKana(env.lm, word);
  if (!kana || !host_.loadJapanese(/*pairs=*/false) || !JapaneseComposer::HasJapaneseWords(*env.japanese, *kana) ||
      MixedWords::ResolveEnglish(word, 0, env.mixedWords.get(), env.isEnglish)) {
    return std::nullopt;
  }
  return RunOffer{InputMode::kJapanese, std::move(word), spaces,
                  JapaneseComposer::ConvertKanaText(env.japanese, env.japaneseBigram, *kana)};
}

bool ZhuyinSession::applyEnglishRun(const RunOffer& offer) {
  syncConfig();
  composer_->typeKeys(offer.keys);
  zhuyinKeys_.clear();
  zhuyinEdited_ = true;
  refresh();
  return true;
}

bool ZhuyinSession::applyConvertedKeys(const std::string& keys) {
  syncConfig();
  composer_->typeKeys(keys);
  zhuyinKeys_ = keys;
  zhuyinEdited_ = false;
  refresh();
  return true;
}

}  // namespace ProjectKey
