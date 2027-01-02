#include "controller/pinyin/PinyinSession.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <unordered_set>

#include "common/PanelMetrics.h"
#include "common/PhraseFile.h"
#include "common/Utf8.h"
#include "controller/LearningStore.h"
#include "controller/Typing.h"
#include "controller/shared/PanelHelpers.h"
#include "controller/shared/UserPhraseActions.h"
#include "model/MixedWords.h"
#include "model/Punctuation.h"

namespace ProjectKey {

namespace {

constexpr char kKeySymbols[] = "_punctuation_list_";

bool MatchesAbbreviatedWord(const PinyinComposer& composer, const std::string& keys) {
  const auto& segments = composer.segments();
  if (keys.size() < 4 || segments.size() != 1 || segments.front().length != 2) return false;
  const auto first = composer.typedLetters(0);
  const auto last = composer.typedLetters(1);
  return last.size() == 1 && first + last == keys &&
         !Reading::WholeSyllables(Romanization::kHanyu, first).empty() &&
         !Reading::InitialsFor(Romanization::kHanyu, last).empty();
}

std::string KeysAfter(const std::string& keys, const std::vector<std::string>& sent, bool paired) {
  size_t at = 0;
  for (const std::string& letters : sent) {
    size_t length = paired ? 2 : letters.size();
    if (length == 0 || at + length > keys.size() || (!paired && keys.compare(at, length, letters) != 0)) return {};
    at += length;
    while (at < keys.size() && (std::isdigit(static_cast<unsigned char>(keys[at])) || keys[at] == '\'')) at++;
  }
  return keys.substr(at);
}

bool InsertRomanLiteral(PinyinComposer& composer, const std::string& text) {
  composer.clear();
  if (!InsertLiteralSplittingDash(composer, text)) {
    composer.clear();
    return false;
  }
  return true;
}

bool IsMixedJoiner(char key) {
  return key == '@' || key == '_' || key == '+';
}

bool HasToneKey(const IComposer& composer, const std::string& keys) {
  return std::any_of(keys.begin(), keys.end(), [&](char key) { return composer.isToneKey(key); });
}

}  // namespace

PinyinSession::PinyinSession(SessionHost& host) : host_(host) {
  syncConfig();
}

PinyinSession::~PinyinSession() {
  refine_.drop(*host_.env().refines);
}

std::string PinyinSession::syncConfig() {
  Environment& env = host_.env();
  int keyboardLayout = KeyboardLayoutInUse(env);
  Romanization rom = RomanizationOf(keyboardLayout);
  if (rom == Romanization::kNone) {
    keyboardLayout = 5;
    rom = Romanization::kHanyu;
  }
  // Pinyin uses its own independent abbreviated setting (on by default), decoupled from Zhuyin's kAbbreviated.
  bool abbreviated = env.settings->flag(Setting::kPinyinAbbreviated);
  bool fuzzy = env.settings->flag(Setting::kFuzzySounds);
  bool rememberChoices = env.settings->flag(Setting::kRememberChoices);
  bool openWord = env.settings->get(Setting::kReturnAction) == 1;
  bool mixedInput = env.settings->flag(Setting::kMixedInput);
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

  Spec next{host_.personal(), abbreviated, fuzzy, rememberChoices, openWord, mixedInput,
            keyboardLayout, env.models, env.userPhrasesVersion};
  if (composer_ && next == spec_) return notice;

  refine_.drop(*env.refines);
  spec_ = next;
  EnsurePinyinLearning(env);
  bool learns = spec_.rememberChoices && host_.personal();
  composer_ = std::make_unique<PinyinComposer>(env.lm, env.bigram, learns ? env.pinyinUserModel : nullptr,
                                               LatticeDecoder::kContextWeight, LatticeDecoder::kTrigramWeight,
                                               env.chars, LatticeDecoder::kCharWeight,
                                               learns ? env.personal : nullptr, spec_.abbreviated, spec_.fuzzy, rom);
  composer_->setProfile(host_.profile());
  composer_->setDeferredRerank(host_.deferRerank());
  composer_->setRerankOpen(host_.deferRerank() && env.refines->background());
  composer_->setOpenWord(spec_.openWord);
  if (learns && env.pinyinUserChoices) composer_->setUserChoices(env.pinyinUserChoices);
  if (env.sentences) composer_->setSentenceModel(env.sentences);
  if (env.bidirectional) composer_->setBidirectionalModel(env.bidirectional);
  if (env.reward) composer_->setRewardModel(env.reward);
  if (env.pkbpe) composer_->setPKBPEModel(env.pkbpe);
  if (env.shanjieLm) composer_->setShanjieLm(env.shanjieLm);
  return notice;
}

void PinyinSession::onPersonalChanged(bool personal) {
  refine_.drop(*host_.env().refines);
  if (!composer_) return;
  bool active = personal && host_.env().settings->flag(Setting::kRememberChoices);
  composer_->setUserChoices(active ? host_.env().pinyinUserChoices : nullptr);
  if (composer_->isEmpty()) {
    composer_.reset();
    syncConfig();
  }
}

void PinyinSession::setProfile(DecodeProfile profile) {
  if (composer_) composer_->setProfile(profile);
}

void PinyinSession::setDeferredRerank(bool deferred) {
  if (!composer_) return;
  composer_->setDeferredRerank(deferred);
  composer_->setRerankOpen(deferred && host_.env().refines->background());
}

int PinyinSession::columns() const {
  return CandidatePager::Columns(*host_.env().settings);
}

bool PinyinSession::willHandleTab(bool) const {
  return choosing_ || (composer_ && !composer_->isEmpty());
}

bool PinyinSession::allowsControlPunctuation(char key) const {
  return composer_ && composer_->hasPunctuation(key, /*control=*/true);
}

bool PinyinSession::hasPendingPunctuation() const {
  if (!composer_ || composer_->isEmpty() || composer_->segments().size() != 1) return false;
  const std::string& r = composer_->segments().front().reading;
  return (r.starts_with("_punctuation_") && !r.starts_with("_punctuation_list")) ||
         r.starts_with("_ctrl_punctuation_");
}

void PinyinSession::normalizeKey(KeyEvent& event) {
  // 全拼 types ü as v, so a physical ü key (e.g. German QWERTZ) maps to v within a syllable (lü -> lv).
  if (composer_ && !Reading::IsShuangpin(composer_->romanization()) && event.characters == "ü" &&
      composer_->hasPendingReading() && composer_->isReadingKey('v')) {
    event.characters = "v";
  }
}

// MARK: Background & Deferred Refine

bool PinyinSession::defersRefine(const KeyEvent& event) const {
  if (choosing_ || host_.env().englishMode || !composer_ || composer_->isEmpty() ||
      event.control || event.alt || event.win || event.numpad || event.dead) {
    return false;
  }
  if (event.key != Key::kCharacter) return false;
  char c = SingleCharacter(event);
  if (c < 0x20 || c > 0x7e) return !event.emojiList;
  return (!event.shift && std::isalpha(static_cast<unsigned char>(c)));
}

void PinyinSession::settleBeforeKey(const KeyEvent& event) {
  RefineCoordinator& refines = *host_.env().refines;
  const bool commitsDirectly = !choosing_ && !selectAnchor_ &&
                               !event.control && !event.alt && !event.win &&
                               (event.key == Key::kReturn || event.key == Key::kSpace ||
                                (event.key == Key::kTab && !event.shift));
  if (!refines.background()) {
    if (!defersRefine(event) && !LeavesCompositionUnsent(event) && !MovesInCandidates(event)) {
      if (commitsDirectly) refineComposer();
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

bool PinyinSession::refineComposer() {
  if (!composer_) return false;
  const bool checkWord = composer_->refinePending() && roman_.known && !roman_.literal &&
                         spec_.abbreviated && composer_->romanization() == Romanization::kHanyu;
  const bool wasWord = checkWord && MatchesAbbreviatedWord(*composer_, roman_.keys);
  const bool changed = composer_->refine();
  if (checkWord && wasWord != MatchesAbbreviatedWord(*composer_, roman_.keys)) {
    updateRomanOffers();
    return true;
  }
  return changed;
}

void PinyinSession::showRefined(const std::vector<Segment>& shown) {
  sameComposition_ = composer_->segments() == shown;
  if (!sameComposition_ || !pager_.candidates.empty()) refresh();
  sameComposition_ = false;
}

bool PinyinSession::submitRefine() {
  if (!composer_) return false;
  return refine_.submit(*host_.env().refines, composer_->refineJob(),
                        [this](RefineCoordinator::Apply apply) { onRefineReady(std::move(apply)); },
                        host_.incrementalRefine(), this);
}

void PinyinSession::onRefineReady(RefineCoordinator::Apply apply) {
  refine_.clearGeneration();
  if (choosing_ || host_.isCodePointOpen() || !composer_ || composer_->isEmpty()) return;
  const std::vector<Segment> shown = composer_->segments();
  apply();
  if (roman_.known && !roman_.literal && spec_.abbreviated && composer_->romanization() == Romanization::kHanyu) {
    updateRomanOffers();
  }
  showRefined(shown);
}

bool PinyinSession::settleRefine() {
  if (!composer_) return false;
  return refine_.settle(*host_.env().refines,
                        [this] { return submitRefine(); },
                        [this] { return refineComposer(); },
                        [this] { return composer_->refinePending(); },
                        this, host_.keyDeadline(), host_.requireSettledRefine());
}

void PinyinSession::refine(bool synchronous) {
  if (choosing_ || !composer_) return;
  RefineCoordinator& refines = *host_.env().refines;
  if (!synchronous && refines.background() && (refining() || submitRefine())) return;
  if (synchronous && refines.background()) {
    dropRefine();
    refines.waitOwner(this);
  }
  const bool pending = composer_->refinePending();
  const std::vector<Segment> shown = composer_->segments();
  if (refineComposer() || pending) showRefined(shown);
}

void PinyinSession::refineAfterKey() {
  const bool queued = refining();
  refine();
  if (!queued) host_.env().refines->waitForPrefix(prefixTicket());
}

bool PinyinSession::pollRefine() {
  return refine_.poll(*host_.env().refines);
}

uint64_t PinyinSession::prefixTicket() const {
  return host_.incrementalRefine() && refining() && composer_ && composer_->cursor() >= 5 ? refine_.generation() : 0;
}

bool PinyinSession::refining() const {
  return refine_.current(*host_.env().refines);
}

void PinyinSession::dropRefine() {
  refine_.drop(*host_.env().refines);
}

// MARK: Transient State, Reset & Commit

void PinyinSession::clearTransientState() {
  roman_ = {};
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

void PinyinSession::reset() {
  dropRefine();
  if (composer_) composer_->clear();
  choosing_ = false;
  cursorMoved_ = false;
  pager_.clear();
  progCandidates_.clear();
  candToProg_.clear();
  clearTransientState();
  host_.hidePanel();
}

void PinyinSession::commit(std::string_view suffix, bool) {
  if (!composer_) return;
  if (roman_.preferred && !composer_->isEmpty()) {
    sendRoman(roman_.offers.front() + std::string(suffix));
    return;
  }
  roman_ = {};
  if (!choosing_) settleRefine();
  bool listOpen = choosing_ && !symbolReading_.empty();
  dropSymbolList();
  if (!composer_->isEmpty()) {
    std::string text = composer_->text();
    std::string sent = host_.composedText(text);
    std::string learning = std::exchange(pendingLearn_, "") + LearningText(composer_->segments());
    if (!suffix.empty()) sent.append(suffix);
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
  cursorMoved_ = false;
  pager_.clear();
  progCandidates_.clear();
  candToProg_.clear();
  host_.hidePanel();
}

void PinyinSession::commitSentence() {
  composer_->endOpenSyllable();
  settleRefine();
  commitText(composer_->text() + composer_->pendingReading(), LearningText(composer_->segments()));
}

void PinyinSession::commitText(const std::string& text, std::string learning) {
  roman_ = {};
  std::string sent = host_.composedText(text);
  std::string combined = std::exchange(pendingLearn_, "") + learning;
  host_.rememberCommitted(sent);
  composer_->clear();
  host_.learn(combined);
  host_.insertText(sent);
  if (!host_.isActiveSession(this) || isComposing() || host_.isCodePointOpen()) return;
  commit();
}

// MARK: Mixed English / Roman Run

bool PinyinSession::isRomanCandidate(int index) const {
  if (!symbolReading_.empty() || index < 0 || index >= static_cast<int>(candToProg_.size())) return false;
  return candToProg_[index] < 0;
}

void PinyinSession::updateRomanOffers() {
  Environment& env = host_.env();
  roman_.offers.clear();
  roman_.snippet.clear();
  roman_.preferred = roman_.known = roman_.tabOnly = false;
  const auto& keys = roman_.keys;
  if (keys.empty()) return;
  if (const std::string* snippet = host_.findTextSnippet(keys)) {
    roman_.snippet = *snippet;
  }
  std::string lower = Lowercase(keys);
  if (lower.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != std::string::npos) {
    if (roman_.literal) {
      roman_.offers.push_back(keys);
      roman_.preferred = true;
    }
    return;
  }
  if (keys.size() == 1 && !roman_.literal) return;
  if (!spec_.mixedInput && !roman_.literal) return;
  static const MixedWords defaults;
  const MixedWords& words = env.mixedWords ? *env.mixedWords : defaults;
  bool mixed = false;
  bool whole = false;
  if (keys.size() <= 64) {
    whole = !roman_.literal && composer_->isSyllableKeys(lower);
    roman_.offers = words.pinyinMatches(composer_->romanization(), lower);
    mixed = !roman_.offers.empty();
    if (auto name = words.officialCase(lower)) roman_.offers.push_back(*name);
    static constexpr std::string_view common[] = {
        "hello", "world", "test", "can", "english", "thanks", "good", "morning", "please", "sorry", "yes", "no",
        "computer", "email", "project", "key", "code", "open", "file", "input", "method", "keyboard", "git"};
    if (roman_.offers.empty() && !roman_.literal && !whole) {
      std::string prefix, typed;
      for (const auto& segment : composer_->segments()) {
        prefix += segment.text;
        for (size_t i = segment.start; i < segment.start + segment.length; ++i) typed += composer_->typedLetters(i);
        if (typed.empty() || !lower.starts_with(typed) || typed.size() + 4 > lower.size()) break;
        std::string tail = lower.substr(typed.size());
        auto brand = words.officialCase(tail);
        if (brand || std::find(std::begin(common), std::end(common), tail) != std::end(common)) {
          roman_.offers.push_back(prefix + brand.value_or(tail));
          mixed = true;
          break;
        }
      }
    }
    bool builtIn = !roman_.offers.empty() || std::find(std::begin(common), std::end(common), lower) != std::end(common);
    roman_.known = builtIn || (env.isEnglish && env.isEnglish(lower));
    roman_.tabOnly = !builtIn && roman_.known && !whole && !roman_.literal && keys == lower &&
                     spec_.abbreviated && composer_->romanization() == Romanization::kHanyu &&
                     MatchesAbbreviatedWord(*composer_, lower);
  }
  bool explicitCase = keys != lower;
  std::erase(roman_.offers, keys);
  if (explicitCase) roman_.offers.insert(roman_.offers.begin(), keys);
  else roman_.offers.push_back(keys);
  roman_.preferred = roman_.literal || explicitCase || mixed || (roman_.known && !whole && !roman_.tabOnly);
  if (!explicitCase && roman_.known && host_.personal() && spec_.rememberChoices && env.userChoices) {
    double best = 0;
    for (auto it = roman_.offers.begin(); it != roman_.offers.end(); ++it) {
      double score = env.userChoices->boost("", "", "latin:" + lower, *it);
      if (score > best) {
        best = score;
        std::rotate(roman_.offers.begin(), it, it + 1);
        roman_.preferred = true;
        roman_.tabOnly = false;
      }
    }
  }
}

void PinyinSession::sendRoman(std::string word, bool learn) {
  Environment& env = host_.env();
  if (learn && roman_.known && host_.personal() && spec_.rememberChoices && env.userChoices) {
    env.refines->cancelAndWait();
    env.userChoices->observe("", "", "latin:" + Lowercase(roman_.keys), word, roman_.offers.front());
    env.userChoicesDirty = true;
    SaveUserChoices(env, false);
  }
  host_.sendComposed(word);
  composer_->clear();
  roman_ = {};
  choosing_ = false;
  cursorMoved_ = false;
  pager_.clear();
  progCandidates_.clear();
  candToProg_.clear();
  host_.hidePanel();
}

bool PinyinSession::acceptRoman(const KeyEvent& event) {
  Environment& env = host_.env();
  const bool plainTab = event.key == Key::kTab && !event.shift;
  const bool acceptPreferred = roman_.preferred &&
      (event.key == Key::kSpace || plainTab || (event.key == Key::kTab && roman_.literal) ||
       (event.key == Key::kReturn && (env.settings->get(Setting::kReturnAction) == 1 || event.sendsSentence)));
  if (!selectAnchor_ && (acceptPreferred || (roman_.tabOnly && plainTab))) {
    bool english = plainTab && roman_.known &&
                   (spec_.mixedInput || env.settings->flag(Setting::kZhuyinToEnglish)) &&
                   env.settings->flag(Setting::kEnglishMode) &&
                   env.settings->flag(Setting::kTabSwitchesMode) &&
                   roman_.offers.front().find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") == std::string::npos;
    sendRoman(roman_.offers.front());
    if (english) host_.setMode(InputMode::kEnglish);
    return true;
  }
  return false;
}

void PinyinSession::commitOverflow() {
  int limit = host_.env().settings->get(Setting::kCompositionLimit);
  if (limit <= 0 || choosing_ || selectAnchor_ || roman_.literal || roman_.preferred) return;
  if (!composer_->isAtEnd()) return;
  settleRefine();
  size_t count = composer_->overflow(static_cast<size_t>(limit));
  if (!count) return;
  std::vector<std::string> sent;
  for (size_t i = 0; i < count; i++) sent.push_back(composer_->typedLetters(i));
  std::string learnChunk = LearningText(composer_->segments(), count);
  std::string text = composer_->popFront(count);
  host_.sendComposed(text);
  pendingLearn_ += learnChunk;
  roman_.keys = KeysAfter(roman_.keys, sent, Reading::IsShuangpin(composer_->romanization()));
  updateRomanOffers();
}

// MARK: Key Dispatch

bool PinyinSession::handleKey(const KeyEvent& event, const KeyEvent& original) {
  settleBeforeKey(original);
  if (composer_->isEmpty()) {
    roman_ = {};
    cursorMoved_ = false;
    std::string problem = syncConfig();
    if (!problem.empty()) notice_ = std::move(problem);
  }
  // Sync quote-pairing state from the app before the first character of a new composition.
  if (composer_->isEmpty() && event.key == Key::kCharacter && !event.control && host_.client().knowsTextBeforeCaret()) {
    std::string before = host_.client().textBeforeCaret();
    if (Punctuation::LeavesQuoteOpen(before) != Punctuation::LeavesQuoteOpen(host_.recentText())) {
      host_.setRecentText(std::move(before), /*boundaryOnly=*/false);
    }
  }
  return choosing_ ? handleChoosing(event) : handleComposing(event);
}

// MARK: Composing

bool PinyinSession::handleComposing(const KeyEvent& event) {
  const bool empty = composer_->isEmpty();
  if (acceptRoman(event)) return true;
  bool extending = event.shift && (event.key == Key::kLeft || event.key == Key::kRight);
  if (!extending && event.key != Key::kReturn) selectAnchor_.reset();
  switch (event.key) {
    case Key::kSpace: return composingSpace(empty);
    case Key::kDown: return !empty && composingDown();
    case Key::kTab:
      if (empty) return false;
      commitSentence();
      return true;
    case Key::kReturn: return !empty && composingReturn(event);
    case Key::kBackspace: return !empty && composingBackspace();
    case Key::kEscape:
      if (empty) return false;
      composer_->clear();
      roman_ = {};
      symbolReading_.clear();
      cursorMoved_ = false;
      refresh();
      return true;
    case Key::kLeft:
    case Key::kRight:
    case Key::kHome:
    case Key::kEnd: return !empty && moveCursor(event, extending);
    case Key::kForwardDelete:
      if (empty) return false;
      if (composer_->pendingReading().empty() && composer_->deleteForwardAtom()) {
        roman_ = {};
        refresh();
      }
      return true;
    case Key::kPageDown:
      if (empty) return false;
      if (pager_.nextPage(/*wrap=*/true)) {
        choosing_ = true;
        refresh();
      }
      return true;
    case Key::kPageUp:
      if (empty) return false;
      if (pager_.prevPage()) {
        choosing_ = true;
        refresh();
      }
      return true;
    case Key::kUp:
      return !empty;
    default:
      return typeCharacter(event, empty);
  }
}

bool PinyinSession::composingSpace(bool empty) {
  if (empty) return host_.typeFullWidth(' ');
  // In digit-picking progressive mode (default), Space confirms the highlighted candidate
  // (Candidate 1 = full sentence by default, or a prefix word if user paged/selected one).
  // In tone-digit mode (kDigitPicks=0) or mid-sentence cursor edits, Space commits the full sentence.
  if (digitsPick() && choosingPrefix() && !pager_.candidates.empty() && !hasPendingPunctuation()) {
    int idx = std::clamp(pager_.selection, 0, static_cast<int>(pager_.candidates.size()) - 1);
    pickProgressiveCandidate(idx);
    return true;
  }
  commitSentence();
  return true;
}

bool PinyinSession::composingDown() {
  if (!composer_->pendingReading().empty() || composer_->readingCount() == 0) return true;
  if (!composer_->hasPendingReading()) composer_->clearPendingReading();
  settleRefine();
  bool verticalNumbered = digitsPick() && !pager_.candidates.empty() && host_.env().settings->flag(Setting::kVertical);
  openChoosing(/*selectSecond=*/verticalNumbered);
  return true;
}

bool PinyinSession::composingReturn(const KeyEvent& event) {
  if (selectAnchor_) return addSelectedWord();
  if (host_.env().settings->get(Setting::kReturnAction) == 1 || event.sendsSentence) {
    commitSentence();
    return true;
  }
  if (!roman_.keys.empty()) {
    sendRoman(roman_.keys);
    return true;
  }
  // Sends confirmed words + remaining unconfirmed letters concatenated without spaces.
  auto preedit = composer_->formatPreedit(shuangpinKeys());
  std::string text;
  std::copy_if(preedit.text.begin(), preedit.text.end(), std::back_inserter(text), [](char c) { return c != ' '; });
  commitText(text, std::move(preedit.learning));
  return true;
}

bool PinyinSession::undoChoice() {
  if (!choosingPrefix() || !composer_->hasUnlockedSegments()) return false;
  std::optional<size_t> start = composer_->undoChoice();
  if (!start) return false;
  bool reopen = std::exchange(choosing_, false);
  roman_ = {};
  if (!composer_->hasLocks()) {
    roman_.keys = composer_->rawAtomKeys();
    updateRomanOffers();
  }
  if (reopen) openChoosing(/*selectSecond=*/false);
  else refresh();
  return true;
}

bool PinyinSession::composingBackspace() {
  if (undoChoice()) return true;
  if (!roman_.keys.empty()) {
    roman_.keys.pop_back();
    if (roman_.literal) {
      composer_->clear();
      roman_.literal = false;
      for (char c : roman_.keys) {
        if (composer_->typeReadingKey(c) == IComposer::KeyResult::kInvalid) {
          InsertRomanLiteral(*composer_, roman_.keys);
          roman_.literal = true;
          break;
        }
      }
    } else {
      composer_->backspace();
    }
    updateRomanOffers();
  } else {
    composer_->backspace();
  }
  refresh();
  return true;
}

bool PinyinSession::moveCursor(const KeyEvent& event, bool extending) {
  if (extending) {
    // Shift+Left / Shift+Right select whole syllables for adding custom words.
    if (composer_->pendingReading().empty()) {
      size_t cursor = composer_->cursor();
      if (!selectAnchor_) selectAnchor_ = cursor;
      size_t next = event.key == Key::kLeft ? (cursor > 0 ? cursor - 1 : 0) : cursor + 1;
      roman_ = {};
      composer_->setCursor(next);
      cursorMoved_ = true;
      refresh();
    }
    return true;
  }
  // At end, Right opens candidates and moves to the second candidate.
  if (event.key == Key::kRight && composer_->pendingReading().empty() && composer_->isAtEnd()) {
    settleRefine();
    openChoosing(/*selectSecond=*/true);
    return true;
  }
  // True letter-level cursor movement inside free Pinyin runs!
  roman_ = {};
  switch (event.key) {
    case Key::kLeft: composer_->moveAtomCursor(-1); break;
    case Key::kRight: composer_->moveAtomCursor(1); break;
    case Key::kHome: composer_->setAtomCursor(0); break;
    default: composer_->setAtomCursor(composer_->atomCount()); break;
  }
  cursorMoved_ = true;
  refresh();
  return true;
}

void PinyinSession::beginComposition() {
  std::string before = host_.client().textBeforeCaret();
  if (before.empty() && !host_.client().knowsTextBeforeCaret()) before = host_.recentText();
  if (host_.recentText().empty()) host_.setRecentText(before);
  composer_->setTextBefore(before);
}

void PinyinSession::typeRoman(char key) {
  roman_.keys += key;
  if (roman_.literal || composer_->typeReadingKey(key) == IComposer::KeyResult::kInvalid) {
    if (!InsertRomanLiteral(*composer_, roman_.keys)) {
      roman_.keys.pop_back();
      InsertRomanLiteral(*composer_, roman_.keys);
    }
    roman_.literal = true;
  }
  updateRomanOffers();
}

bool PinyinSession::handlePagingKey(char key) {
  if (composer_->isEmpty() || hasPendingPunctuation() || !symbolReading_.empty() ||
      roman_.literal || roman_.preferred) {
    return false;
  }
  // Don't hijack '-' or '.' when typing an email address (e.g. a@b-c.com).
  if (!roman_.keys.empty() && roman_.keys.find('@') != std::string::npos && (key == '-' || key == '.')) return false;
  const bool next = key == '=' || (commaPeriodPaging() && key == '.');
  const bool prev = key == '-' || (commaPeriodPaging() && key == ',');
  if (!next && !prev) return false;
  if (pager_.candidates.empty()) return false;
  if (pager_.rowCount() <= 1 && !choosing_) {
    // Only hijack ,/. when there actually is another page or when explicitly paging; -/= always page while composing.
    if (key == ',' || key == '.') return false;
    return true;
  }
  settleRefine();
  if (next) pager_.nextPage(/*wrap=*/true);
  else pager_.prevPage();
  choosing_ = true;
  refresh();
  return true;
}

bool PinyinSession::handleBracketEdgeChar(char key) {
  if (!bracketFirstLast() || composer_->isEmpty() || hasPendingPunctuation() || !symbolReading_.empty() ||
      roman_.preferred || (key != '[' && key != ']')) {
    return false;
  }
  if (pager_.candidates.empty()) return false;
  int idx = std::clamp(pager_.selection, 0, static_cast<int>(pager_.candidates.size()) - 1);
  if (idx < 0 || idx >= static_cast<int>(candToProg_.size()) || candToProg_[idx] < 0) return false;
  const auto& cand = progCandidates_[candToProg_[idx]];
  if (CharModel::CodePoints(cand.text).size() < 2) return false;
  host_.env().refines->cancelAndWait();
  if (!composer_->chooseEdgeChar(cand, /*last=*/key == ']')) return false;
  roman_ = {};
  choosing_ = false;
  if (!composer_->hasUnlockedSegments() && composer_->pendingReading().empty()) {
    commitText(composer_->text(), LearningText(composer_->segments()));
  } else {
    refresh();
  }
  return true;
}

bool PinyinSession::typePunctuation(char& key, bool control, bool empty, bool hadEmptyComposition) {
  Environment& env = host_.env();
  if (!composer_->hasPendingReading() &&
      (key == '`' || (key == '~' && env.settings->flag(Setting::kEmojiList)))) {
    if (hasPendingPunctuation() && composer_->isAtEnd()) {
      commit();
      empty = true;
    }
    if (key == '`' && host_.symbolKeyboardSupported() && env.settings->flag(Setting::kSymbolKeyboard)) {
      host_.openSymbolKeyboard();
      return true;
    }
    if (openSymbolList(key == '`' ? "_punctuation_list" : "_emoji_groups")) return true;
  }
  const bool typesItself = !control && key == '\\' && env.settings->flag(Setting::kBackslashKey);
  const bool backslashPause = key == '\\' && !typesItself;
  std::string reading;
  if (backslashPause) {
    reading = env.lm->hasUnigrams("_ctrl_punctuation_'") ? "_ctrl_punctuation_'" : "";
  } else if (!typesItself) {
    reading = composer_->punctuationReading(key, control);
  }
  std::string literal;
  if (!reading.empty()) {
    const std::string mark = env.lm->getUnigrams(reading).front().value();
    if (std::string half = HalfWidthPunctuation(mark); !half.empty() && TypesHalfWidth(*env.settings, half)) {
      literal = half;
    } else if (!control && key == '_' && !env.lm->isUserPhrase(reading, mark) &&
               TypesHalfWidth(*env.settings, "_")) {
      literal = "_";
    }
  }
  if (reading == "_punctuation_HanyuPinyin_\"" && literal.empty()) {
    std::string before = host_.recentText();
    if (!empty) {
      for (const Segment& seg : composer_->segments()) {
        if (seg.start + seg.length <= composer_->cursor()) before += seg.text;
      }
    }
    if (Punctuation::LeavesQuoteOpen(before)) reading = "_punctuation_HanyuPinyin_\"_close";
  }
  const bool atEnd = empty || composer_->isAtEnd();
  const bool keepCandidates = atEnd && !env.candidatesAlwaysOpen && !reading.empty() &&
                              literal.empty() && env.lm->getUnigrams(reading).size() > 1;
  if (keepCandidates && hadEmptyComposition && host_.client().knowsTextBeforeCaret()) {
    host_.setRecentText(host_.client().textBeforeCaret(), /*boundaryOnly=*/false);
  }
  if (!reading.empty() && !empty && (keepCandidates || (hasPendingPunctuation() && atEnd))) {
    commit();
    empty = true;
  }
  if (!typesItself && !reading.empty() &&
      (literal.empty() ? composer_->insertSymbols(reading) : composer_->insertLiteral(literal))) {
    if (literal.empty()) MatchUnclosedBracket(*composer_, reading);
    if (keepCandidates) {
      refresh();
    } else {
      commit();
    }
    return true;
  }
  return false;
}

bool PinyinSession::typeIntoComposition(const KeyEvent& event, char& key, bool empty) {
  Environment& env = host_.env();
  const bool hadEmptyComposition = empty;
  bool committedPendingPunct = false;
  bool letter = (key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z');

  // Mainstream Pinyin paging (-/= and optional ,/.) & 以詞定字 ([/]) while composing.
  if (!empty && !event.control && !event.shift) {
    if (handlePagingKey(key)) return true;
    if (handleBracketEdgeChar(key)) return true;
  }

  if (hasPendingPunctuation() && composer_->isAtEnd() && !event.control &&
      (letter || composer_->isReadingKey(key))) {
    commit();
    empty = true;
    committedPendingPunct = true;
  }
  bool romanEmail = spec_.mixedInput && !event.control && !env.fullWidth && !roman_.keys.empty() &&
                    roman_.keys.find('@') != std::string::npos &&
                    ((key >= '0' && key <= '9') || key == '.' || key == '-');
  bool romanMixed = spec_.mixedInput && !event.control && !env.fullWidth && !roman_.keys.empty() &&
                    (key == '@' ||
                     ((roman_.literal || roman_.preferred) &&
                      (IsMixedJoiner(key) ||
                       ((key >= '0' && key <= '9') && (roman_.literal || !composer_->isReadingKey(key))))));
  bool run = !event.control && (empty || !roman_.keys.empty()) &&
             (letter || romanEmail || romanMixed || (!roman_.literal && !empty && composer_->isReadingKey(key)));
  if (run || (!event.shift && !event.control && composer_->isReadingKey(key))) {
    if (empty) {
      beginComposition();
      if (committedPendingPunct && !host_.recentText().empty()) composer_->setTextBefore(host_.recentText());
    }
    if (run) {
      typeRoman(key);
    } else {
      if (composer_->typeReadingKey(key) == IComposer::KeyResult::kInvalid) host_.client().beep();
    }
    commitOverflow();
    refresh();
    return true;
  }
  if (roman_.preferred) {
    sendRoman(roman_.offers.front());
    empty = true;
  }
  roman_ = {};
  return typePunctuation(key, event.control, empty, hadEmptyComposition);
}

bool PinyinSession::typeItself(const KeyEvent& event, char key, bool empty) {
  Environment& env = host_.env();
  if (!empty) {
    composer_->endOpenSyllable();
    if (env.fullWidth) {
      commit(FullWidth(key));
      if (!isComposing()) host_.clearRecentText();
      return true;
    }
    commit();
  }
  if (!env.fullWidth && env.settings->flag(Setting::kCjkSpacing) &&
      CjkSpaced(std::string(1, key), host_.recentText()).starts_with(' ')) {
    host_.insertText(" ");
  }
  if (empty) return host_.typeFullWidth(key);
  host_.clearRecentText();
  if (host_.typeFullWidth(key)) return true;
  if (env.appTypesUnhandledKeys) return false;
  host_.rememberTypedKey(event);
  host_.insertText(event.characters);
  return true;
}

bool PinyinSession::typeCharacter(const KeyEvent& event, bool empty) {
  Environment& env = host_.env();
  char key = SingleCharacter(event);
  if (key < 0x20 || key > 0x7e) {
    if (hasPendingPunctuation() && composer_->isAtEnd() && IsTypedCharacter(event.characters)) {
      commit();
      return false;
    }
    if (empty || !IsTypedCharacter(event.characters)) return !empty;
    cursorMoved_ = false;
    roman_ = {};
    composer_->insertLiteral(event.characters);
    refresh();
    return true;
  }
  // Digit selection from the live candidate row (enabled by default in Pinyin!).
  // While typing a literal/English alphanumeric token (e.g. MyPass123, user123@gmail.com), digits extend the token.
  // Digits only pick when the candidate row is actually visible; otherwise digits stay as tone keys.
  const bool candidatesVisible = env.candidatesAlwaysOpen || env.settings->flag(Setting::kTypingCandidates);
  bool picks = candidatesVisible &&
               (event.numpad ? env.settings->flag(Setting::kKeypadPicks)
                             : !event.shift && digitsPick() && !roman_.literal && !roman_.preferred);
  if (picks && !empty && !event.control && key >= '1' && key < '1' + columns() &&
      !pager_.candidates.empty() && !hasPendingPunctuation()) {
    int row = pager_.rowOf(pager_.selection);
    int index = pager_.rowStarts[row] + (key - '1');
    if (index < pager_.rowEnd(row)) {
      pickProgressiveCandidate(index);
      return true;
    }
  }
  if (!event.numpad && typeIntoComposition(event, key, empty)) {
    if (composer_->isAtEnd()) cursorMoved_ = false;
    return true;
  }
  return typeItself(event, key, empty);
}

// MARK: Choosing & Candidate Navigation

std::optional<size_t> PinyinSession::targetSegmentStart() const {
  if (!composer_ || composer_->segments().empty()) return std::nullopt;
  if (roman_.literal) return 0;
  if (choosingPrefix()) {
    size_t first = composer_->firstUnlockedSegment();
    if (first != SIZE_MAX) return first;
    return composer_->segments().back().start;
  }
  size_t cursor = composer_->cursor();
  if (host_.env().settings->get(Setting::kCandidatePosition) == 1) {
    for (const Segment& seg : composer_->segments()) {
      if (cursor <= seg.start + seg.length) return seg.start;
    }
    return composer_->segments().back().start;
  }
  if (cursor < composer_->readingCount()) {
    for (const Segment& seg : composer_->segments()) {
      if (cursor < seg.start + seg.length) return std::max(cursor, seg.start);
    }
  }
  if (cursorMoved_ && composer_->readingCount() > 0) return composer_->readingCount() - 1;
  return composer_->segments().back().start;
}

std::optional<Segment> PinyinSession::activeSegment() const {
  std::optional<Segment> seg = composer_->segmentFrom(activeStart_);
  if (!seg || activeEnd_ >= seg->start + seg->length) return seg;
  return seg;
}

void PinyinSession::rebuildLiveCandidates() {
  Environment& env = host_.env();
  pager_.candidates.clear();
  progCandidates_.clear();
  candToProg_.clear();

  if (!composer_ || composer_->isEmpty()) return;

  if (!symbolReading_.empty()) {
    if (auto seg = composer_->segmentFrom(activeStart_)) {
      for (const std::string& w : composer_->candidates(*seg, false)) {
        pager_.candidates.push_back(w);
        candToProg_.push_back(-2);
      }
    }
    pager_.pack(columns(), env.settings->flag(Setting::kVertical), env.columnsSpannedBy);
    pager_.selection = std::clamp(pager_.selection, 0, std::max(0, static_cast<int>(pager_.candidates.size()) - 1));
    return;
  }

  auto target = targetSegmentStart();
  if (!target) {
    if (hasPendingPunctuation()) target = 0;
    else return;
  }
  activeStart_ = *target;
  activeEnd_ = SIZE_MAX;

  const bool autoPrefix = choosingPrefix() && !hasPendingPunctuation() && composer_->hasUnlockedSegments();
  const bool fromEnd = !autoPrefix && host_.env().settings->get(Setting::kCandidatePosition) == 1;
  progCandidates_ = composer_->progressiveCandidates(autoPrefix ? SIZE_MAX : *target, fromEnd);

  for (size_t i = 0; i < progCandidates_.size(); ++i) {
    pager_.candidates.push_back(progCandidates_[i].text);
    candToProg_.push_back(static_cast<int>(i));
  }

  // Merge Roman/English/brand offers cleanly (zero Zhuyin strings ever inserted!).
  if (!roman_.offers.empty() && activeStart_ == 0) {
    for (const auto& word : roman_.offers) {
      for (size_t i = 0; i < pager_.candidates.size();) {
        if (pager_.candidates[i] == word) {
          pager_.candidates.erase(pager_.candidates.begin() + static_cast<ptrdiff_t>(i));
          candToProg_.erase(candToProg_.begin() + static_cast<ptrdiff_t>(i));
        } else {
          ++i;
        }
      }
    }
    size_t at = roman_.preferred ? 0 : std::min<size_t>(roman_.known ? 1 : 3, pager_.candidates.size());
    pager_.candidates.insert(pager_.candidates.begin() + static_cast<ptrdiff_t>(at),
                             roman_.offers.begin(), roman_.offers.end());
    candToProg_.insert(candToProg_.begin() + static_cast<ptrdiff_t>(at), roman_.offers.size(), -1);
  }

  pager_.pack(columns(), env.settings->flag(Setting::kVertical), env.columnsSpannedBy);
  pager_.selection = 0;
  pager_.firstRow = 0;
  pager_.expanded = false;
}

void PinyinSession::openChoosing(bool selectSecond) {
  settleRefine();
  if (symbolReading_.empty()) rebuildLiveCandidates();
  if (pager_.candidates.empty()) return;
  choosing_ = true;
  if (selectSecond && pager_.candidates.size() > 1) pager_.selection = 1;
  refresh();
}

bool PinyinSession::handleChoosing(const KeyEvent& event) {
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
  if (count == 0) {
    choosing_ = false;
    return handleComposing(event);
  }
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
        dropSymbolList();
        choosing_ = false;
      }
      break;
    case Key::kSpace:
    case Key::kReturn:
      pick(pager_.selection);
      return true;
    case Key::kPageDown:
      pager_.nextPage(/*wrap=*/true);
      break;
    case Key::kPageUp:
      pager_.prevPage();
      break;
    case Key::kTab:
      return true;
    case Key::kEscape:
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
      if (symbolReading_.empty() && undoChoice()) return true;
      dropSymbolList();
      choosing_ = false;
      break;
    case Key::kForwardDelete:
      excludeSelected();
      return true;
    default: {
      char c = SingleCharacter(event);
      if (!event.numpad && !event.control && !event.shift && symbolReading_.empty()) {
        if (handlePagingKey(c)) return true;
        if (handleBracketEdgeChar(c)) return true;
      }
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
        if (auto mark = composer_->segmentFrom(activeStart_)) {
          composer_->choose(*mark, pager_.candidates[pager_.selection], false);
        }
        roman_ = {};
        symbolReading_.clear();
        choosing_ = false;
        commit();
        return choosing_ || host_.isLookupOpen() ? host_.handleReenteredKey(event) : handleComposing(event);
      }
      if (!symbolReading_.empty()) {
        bool symbols = symbolReading_ == "_punctuation_list";
        composer_->backspace();
        symbolReading_.clear();
        if (!event.numpad && symbols && c && openSymbolList(kKeySymbols + std::string(1, c))) return true;
        choosing_ = false;
        refresh();
      }
      choosing_ = false;
      return handleComposing(event);
    }
  }
  refresh();
  return true;
}

void PinyinSession::pick(int index) {
  if (index < 0 || index >= static_cast<int>(pager_.candidates.size())) return;
  if (!symbolReading_.empty()) {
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
    if (auto seg = composer_->segmentFrom(activeStart_)) {
      composer_->choose(*seg, pager_.candidates[index], false);
    }
    symbolReading_.clear();
    choosing_ = false;
    commit();
    return;
  }
  pickProgressiveCandidate(index);
}

void PinyinSession::pickProgressiveCandidate(int index) {
  Environment& env = host_.env();
  if (index < 0 || index >= static_cast<int>(pager_.candidates.size())) return;
  env.refines->cancelAndWait();

  if (isRomanCandidate(index)) {
    sendRoman(pager_.candidates[index], /*learn=*/true);
    return;
  }
  // Explicit Chinese pick undoes a remembered English preference for these keys.
  if (roman_.known && host_.personal() && spec_.rememberChoices && env.userChoices && activeStart_ == 0) {
    std::string reading = "latin:" + Lowercase(roman_.keys);
    for (const auto& word : roman_.offers) {
      if (env.userChoices->boost("", "", reading, word) > 0 && env.userChoices->forget(reading, word)) {
        env.userChoicesDirty = true;
      }
    }
    if (env.userChoicesDirty) SaveUserChoices(env, false);
  }
  roman_ = {};
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();

  const int progIdx = candToProg_[index];
  if (progIdx < 0 || progIdx >= static_cast<int>(progCandidates_.size())) {
    choosing_ = false;
    refresh();
    return;
  }

  const bool wasChoosing = choosing_;
  const auto cand = progCandidates_[progIdx];
  const std::optional<Segment> beforeSeg = symbolReading_.empty() ? activeSegment() : std::nullopt;
  const uint64_t beforeVer = env.pinyinUserChoices ? env.pinyinUserChoices->version() : 0;
  const bool chosen = composer_->chooseProgressive(cand);
  if (chosen && beforeSeg) SyncPairedBracket(*composer_, *beforeSeg, beforeSeg->text, cand.text);
  if (env.pinyinUserChoices && env.pinyinUserChoices->version() != beforeVer) {
    env.pinyinUserChoicesDirty = true;
    SaveUserChoices(env, /*force=*/false);
  }

  if (hasPendingPunctuation()) {
    commit();
    return;
  }

  // When all pinyin syllables have been confirmed (including picking Candidate #1 full sentence),
  // commit immediately in digit-picking prefix mode — matching mainstream Pinyin IMEs!
  if (digitsPick() && choosingPrefix() && !composer_->hasUnlockedSegments() && composer_->pendingReading().empty()) {
    choosing_ = false;
    commitText(composer_->text(), LearningText(composer_->segments()));
    return;
  }
  if (wasChoosing && choosingPrefix() && composer_->hasUnlockedSegments()) {
    choosing_ = true;
    rebuildLiveCandidates();
    refresh();
    return;
  }
  choosing_ = false;
  refresh();
}

void PinyinSession::choose(int index) {
  if (index >= 0 && index < static_cast<int>(pager_.candidates.size())) pick(index);
}

void PinyinSession::chooseAndCommit(int index) {
  if (index < 0 || index >= static_cast<int>(pager_.candidates.size())) return;
  pick(index);
  if (!composer_->isEmpty()) commitSentence();
}

void PinyinSession::clickCandidate(int row, int index) {
  if (row < 0 || index < 0) return;
  if (auto at = pager_.hitIndex(row, index)) pick(*at);
}

void PinyinSession::toggleGrid() {
  if (pager_.candidates.empty()) return;
  choosing_ = true;
  pager_.expanded = !pager_.expanded;
  refresh();
}

bool PinyinSession::scrollCandidates(int rows) {
  if (!host_.env().settings->flag(Setting::kWheelScroll) || pager_.candidates.empty()) return false;
  choosing_ = true;
  if (!pager_.scrollRows(rows)) return false;
  refresh();
  return true;
}

// MARK: Symbols, User Phrases & Learning

bool PinyinSession::openSymbolList(const std::string& reading) {
  if (!composer_->insertSymbols(reading)) return false;
  if (reading.starts_with(kKeySymbols)) {
    std::optional<Segment> mark = composer_->segmentFrom(composer_->cursor() - 1);
    if (mark && composer_->candidates(*mark).size() == 1) {
      choosing_ = false;
      commit();
      return true;
    }
  }
  activeStart_ = composer_->cursor() - 1;
  activeEnd_ = SIZE_MAX;
  symbolReading_ = reading;
  if (reading.rfind("_emoji_groups", 0) == 0) emojiGroups_ = reading;
  rebuildLiveCandidates();
  if (pager_.candidates.empty()) {
    symbolReading_.clear();
    composer_->backspace();
    refresh();
    return true;
  }
  choosing_ = true;
  pager_.expanded = true;
  refresh();
  return true;
}

bool PinyinSession::openEmojiList() {
  return !choosing_ && !composer_->hasPendingReading() && openSymbolList("_emoji_groups_alone");
}

void PinyinSession::dropSymbolList() {
  if (!choosing_ || symbolReading_.empty()) return;
  composer_->backspace();
  symbolReading_.clear();
}

bool PinyinSession::insertSymbolLiteral(const std::string& committed) {
  if (!InsertLiteralSplittingDash(*composer_, committed)) return false;
  roman_ = {};
  return true;
}

bool PinyinSession::insertHostLiteral(const std::string& committed) {
  if (!composer_->insertLiteral(committed)) return false;
  roman_ = {};
  return true;
}

namespace {

uint32_t SentenceCaretOf(const PinyinComposer& composer) {
  if (composer.segments().empty()) {
    const uint32_t pendingLen = Utf16Length(composer.pendingReading());
    return std::min<uint32_t>(pendingLen, static_cast<uint32_t>(composer.atomCursor()));
  }
  const size_t sylCursor = composer.cursor();
  uint32_t caret = 0;
  for (const Segment& seg : composer.segments()) {
    if (sylCursor <= seg.start) break;
    if (sylCursor >= seg.start + seg.length) {
      caret += Utf16Length(seg.text);
    } else {
      size_t pos = 0;
      for (size_t i = seg.start; i < sylCursor && pos < seg.text.size(); ++i) {
        NextCodePoint(seg.text, pos);
      }
      caret += Utf16Length(seg.text.substr(0, pos));
      break;
    }
  }
  const std::string pending = composer.pendingReading();
  if (!pending.empty() && sylCursor >= composer.readingCount()) {
    caret += Utf16Length(pending);
  }
  return caret;
}

}  // namespace

bool PinyinSession::composePreviewForCodePoint(Composition& composition, std::string& sentenceOut,
                                               uint32_t& sentenceCaretOut) const {
  if (!composer_ || composer_->isEmpty()) return false;
  auto preedit = composer_->formatPreedit(shuangpinKeys());
  if (roman_.preferred) {
    composition = Composition{roman_.keys, Utf16Length(roman_.keys), 0, 0, 0};
    sentenceOut = roman_.offers.front();
    sentenceCaretOut = Utf16Length(sentenceOut);
  } else {
    composition = Composition{preedit.text, preedit.caret, 0, 0, 0};
    sentenceOut = composer_->text() + composer_->pendingReading();
    sentenceCaretOut = SentenceCaretOf(*composer_);
  }
  return true;
}

const std::string* PinyinSession::activeCompositionSnippet() const {
  const Environment& env = host_.env();
  if (choosing_ || selectAnchor_ || !composer_ || composer_->isEmpty() || !host_.personal() ||
      !env.textSnippets || !env.settings || !env.settings->flag(Setting::kTextSnippets)) {
    return nullptr;
  }
  return roman_.snippet.empty() ? nullptr : &roman_.snippet;
}

bool PinyinSession::expandCompositionSnippet() {
  const std::string* snippet = activeCompositionSnippet();
  if (!snippet) return false;
  std::string expanded = *snippet;
  roman_ = {};
  composer_->clear();
  choosing_ = false;
  cursorMoved_ = false;
  pager_.clear();
  progCandidates_.clear();
  candToProg_.clear();
  host_.hidePanel();
  host_.insertText(expanded);
  host_.rememberCommitted(expanded);
  return true;
}

bool PinyinSession::addSelectedWord() {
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

void PinyinSession::forgetSelectedLearned() {
  Environment& env = host_.env();
  env.refines->cancelAndWait();
  if (!symbolReading_.empty() || !host_.personal() || !env.pinyinUserChoices || pager_.candidates.empty()) {
    host_.client().beep();
    return;
  }
  std::string word = pager_.candidates[pager_.selection];
  bool isRoman = isRomanCandidate(pager_.selection);
  bool forgotten = false;
  if (isRoman) {
    forgotten = env.userChoices && env.userChoices->forget("latin:" + Lowercase(roman_.keys), word);
  } else if (auto seg = activeSegment()) {
    forgotten = composer_->forgetLearnedWord(*seg, word, !choosingPrefix() && env.settings->get(Setting::kCandidatePosition) == 1);
  }
  if (!forgotten) {
    host_.client().beep();
    return;
  }
  if (isRoman) env.userChoicesDirty = true;
  else env.pinyinUserChoicesDirty = true;
  SaveUserChoices(env, /*force=*/true);
  if (isRoman) updateRomanOffers();
  rebuildLiveCandidates();
  notice_ = "已忘記學習紀錄「" + word + "」";
  refresh();
}

void PinyinSession::excludeSelected() {
  Environment& env = host_.env();
  if (!symbolReading_.empty() || isRomanCandidate(pager_.selection) || env.userPhrasesPath.empty() || pager_.candidates.empty()) {
    host_.client().beep();
    return;
  }
  std::string word = pager_.candidates[pager_.selection];
  std::string reading;
  if (int pi = candToProg_[pager_.selection]; pi >= 0 && pi < static_cast<int>(progCandidates_.size())) {
    const auto& c = progCandidates_[pi];
    if (c.kind == PinyinComposer::PinyinCandidate::Kind::kFullSentence) {
      host_.client().beep();
      return;
    }
    reading = composer_->ownReading(!c.tonedReading.empty() ? c.tonedReading : c.canonicalReading, word);
  }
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
  rebuildLiveCandidates();
  if (!pager_.candidates.empty()) {
    pager_.selection = std::min(place, static_cast<int>(pager_.candidates.size()) - 1);
    pager_.expanded = wasExpanded;
  }
  notice_ = "已排除「" + word + "」，按 " + env.backspaceKeycap + " 還原";
  undoLine_ = std::move(written);
  undoPath_ = path;
  refresh();
}

void PinyinSession::promoteSelected() {
  Environment& env = host_.env();
  if (isRomanCandidate(pager_.selection) || env.userPhrasesPath.empty() || pager_.candidates.empty()) {
    host_.client().beep();
    return;
  }
  std::string word = pager_.candidates[pager_.selection];
  std::string reading;
  if (int pi = candToProg_[pager_.selection]; pi >= 0 && pi < static_cast<int>(progCandidates_.size())) {
    const auto& c = progCandidates_[pi];
    if (c.isFuzzy && spec_.fuzzy) {
      notice_ = "「" + word + "」是近似音，不能加入自訂詞";
      refresh();
      return;
    }
    reading = composer_->ownReading(!c.tonedReading.empty() ? c.tonedReading : c.canonicalReading, word);
  }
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
  rebuildLiveCandidates();
  if (!pager_.candidates.empty()) pager_.expanded = wasExpanded;
  notice_ = "已加入自訂詞「" + word + "」，按 " + env.backspaceKeycap + " 還原";
  undoLine_ = std::move(written);
  undoPath_ = env.userPhrasesPath;
  refresh();
}

void PinyinSession::undoLastLine(const std::string& path, const std::string& line) {
  std::string word;
  if (!UndoPhraseFileLine(host_.env(), path, line, &word)) {
    host_.client().beep();
    return;
  }
  composer_->reloadWords();
  rebuildLiveCandidates();
  auto back = std::find(pager_.candidates.begin(), pager_.candidates.end(), word);
  if (back != pager_.candidates.end()) pager_.selection = static_cast<int>(back - pager_.candidates.begin());
  notice_ = "已還原「" + word + "」";
  refresh();
}

std::optional<PinyinSession::SyllableSelection> PinyinSession::selectedSyllables() const {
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

// MARK: Display & Rendering (Both Preedit Styles!)

void PinyinSession::showSymbolKeyboardProof(PanelContent& content) const {
  if (!composer_ || composer_->isEmpty()) return;
  for (const Segment& seg : composer_->segments()) {
    content.segments.push_back(seg.text);
    content.doubtful.push_back(false);
  }
  content.caret = Utf16Length(composer_->text());
  content.showsProof = true;
  if (host_.env().settings->flag(Setting::kInputWindow)) {
    auto preedit = composer_->formatPreedit(shuangpinKeys());
    std::u16string letters = ToUtf16(preedit.text);
    if (preedit.caret < letters.size()) letters.insert(preedit.caret, u"‸");
    content.spelling = ToUtf8(letters);
  }
}

void PinyinSession::refresh() {
  Environment& env = host_.env();
  if (!composer_ || composer_->isEmpty()) {
    roman_ = {};
    choosing_ = false;
    cursorMoved_ = false;
    pager_.clear();
    progCandidates_.clear();
    candToProg_.clear();
    host_.client().setComposition(Composition{});
    host_.hidePanel();
    return;
  }

  // Keep live progressive candidates synchronized while typing (unless navigating pages/candidates in choosing_).
  if (!choosing_) rebuildLiveCandidates();

  // Check if the highlighted candidate has an alternative syllable cut (e.g. bangs: 辦公室 ban g s vs 幫手 bang s).
  const std::vector<std::string>* activeSpell = nullptr;
  if (pager_.selection >= 0 && pager_.selection < static_cast<int>(candToProg_.size())) {
    int pi = candToProg_[pager_.selection];
    if (pi >= 0 && pi < static_cast<int>(progCandidates_.size()) && !progCandidates_[pi].syllableLetters.empty()) {
      activeSpell = &progCandidates_[pi].syllableLetters;
    }
  }

  size_t selFrom = SIZE_MAX, selTo = SIZE_MAX;
  const auto selected = selectedSyllables();
  if (selected && selectAnchor_) {
    selFrom = std::min(*selectAnchor_, composer_->cursor());
    selTo = std::max(*selectAnchor_, composer_->cursor());
  }

  auto preedit = composer_->formatPreedit(shuangpinKeys(), activeSpell,
                                          choosing_ ? activeStart_ : SIZE_MAX,
                                          choosing_ ? activeEnd_ : SIZE_MAX,
                                          selFrom, selTo);
  std::string decodedSentence = composer_->text() + composer_->pendingReading();

  Composition composition;
  if (roman_.preferred) {
    composition = Composition{roman_.keys, Utf16Length(roman_.keys), 0, 0, host_.takeReplacing()};
    decodedSentence = roman_.offers.front();
  } else if (inlineHanziStyle()) {
    // Style 1 (微軟 / macOS 拼音風格): inline displays live decoded Hanzi; candidate panel top line displays segmented Pinyin.
    composition.text = decodedSentence;
    composition.caret = SentenceCaretOf(*composer_);
    composition.replaceBefore = host_.takeReplacing();
  } else {
    // Style 0 (搜狗 / Rime / Fcitx5 風格，預設): inline displays confirmed Hanzi + segmented Pinyin; Candidate 1 = full sentence.
    composition.text = preedit.text;
    composition.caret = preedit.caret;
    composition.activeStart = preedit.activeStart;
    composition.activeLength = preedit.activeLength;
    composition.replaceBefore = host_.takeReplacing();
  }
  composition.typed = preedit.text;
  composition.typedCaret = preedit.caret;
  composition.sentence = decodedSentence;

  Composition shownInApp = composition;
  if (env.settings->flag(Setting::kInputWindow)) {
    shownInApp.text = "\u3000";
    shownInApp.caret = shownInApp.activeStart = shownInApp.activeLength = 0;
  }
  if (!sameComposition_) host_.client().setComposition(shownInApp);

  if (host_.isSymbolKeyboardOpen()) {
    host_.showSymbolKeyboard();
    return;
  }

  PanelContent content;
  content.columns = columns();
  content.labels = SelectionKeys(*env.settings);
  if (roman_.preferred) {
    content.segments = {roman_.offers.front()};
    content.doubtful = {false};
    content.caret = Utf16Length(roman_.offers.front());
    content.activeSegment = 0;
  } else {
    for (const Segment& seg : composer_->segments()) {
      if (activeStart_ >= seg.start && activeStart_ < seg.start + seg.length) {
        content.activeSegment = static_cast<int>(content.segments.size());
      }
      content.segments.push_back(seg.text);
      content.doubtful.push_back(false);
    }
    content.pendingReading = composer_->pendingReading();
    content.caret = Utf16Length(decodedSentence);
  }

  // Spelling line over candidates: shown in Style 1 (inline Hanzi) AND in 獨立輸入視窗 (kInputWindow).
  const bool showSpellingBar = inlineHanziStyle() || env.settings->flag(Setting::kInputWindow);
  if (showSpellingBar && !roman_.preferred && !hasPendingPunctuation() && symbolReading_.empty()) {
    std::u16string letters = ToUtf16(preedit.text);
    if (preedit.caret < letters.size()) letters.insert(preedit.caret, u"‸");
    content.spelling = ToUtf8(letters);
  }

  // Fill candidate grid/row.
  const bool showCandidates = !pager_.candidates.empty() && !selected &&
                              (choosing_ || env.candidatesAlwaysOpen || env.settings->flag(Setting::kTypingCandidates));
  if (showCandidates) {
    pager_.fillGrid(content, env.settings->flag(Setting::kVertical));
    if (!choosing_ && !digitsPick()) content.selectedRow = -1;
  }

  // Proof row policy:
  // - Always show when kInputWindow is on, when selecting syllables, when showing a notice/exclusion/symbol title,
  //   or when user explicitly set kProofPreview == 0 (Always) or kDigitPicks == 0 (legacy tone-digit mode).
  // - In default mainstream inline-Pinyin + digit-picking mode, Candidate 1 is already the full sentence,
  //   so we avoid a redundant proof row unless spelling/notice/selection requires it!
  const std::string* snippet = selected ? nullptr : activeCompositionSnippet();
  const bool explicitProof = env.settings->get(choosing_ ? Setting::kChoosingProof : Setting::kProofPreview) == 0;
  const bool needsProof = env.settings->flag(Setting::kInputWindow) || selected.has_value() ||
                          excludeConfirm_ || !notice_.empty() || !symbolReading_.empty() ||
                          !content.spelling.empty() || roman_.tabOnly || snippet != nullptr ||
                          explicitProof || (!digitsPick() && !choosing_);
  content.showsProof = needsProof;

  if (excludeConfirm_ || !notice_.empty()) {
    SayInProof(content, excludeConfirm_
                            ? "按 " + env.deleteKeycap + " 排除「" + pager_.candidates[pager_.selection] + "」，之後不再出現"
                            : notice_);
    content.excluding = excludeConfirm_;
  } else if (!symbolReading_.empty()) {
    SayInProof(content, symbolReading_.rfind("_emoji_groups", 0) == 0 ? "Emoji"
                        : symbolReading_.rfind("_emoji_list_", 0) == 0
                            ? env.lm->emojiGroupName(std::atoi(symbolReading_.c_str() + std::strlen("_emoji_list_")))
                            : "符號");
  } else if (selected) {
    SplitProof(content, selected->start, selected->length);
    content.keyHint = selected->canAddWord ? "Enter 加入自訂詞" : "";
  } else if (snippet) {
    if (showCandidates && env.hintWindow) {
      // Keep the candidate row intact and display the snippet preview in the hint window below.
      content.showsProof = env.settings->flag(Setting::kInputWindow) || !content.spelling.empty() || explicitProof || (!digitsPick() && !choosing_);
    } else {
      SayInProof(content, FormatSnippetPreview(*snippet));
      content.keyHint = env.tabKeycap + " 展開";
      content.replacedText = composition.text;
    }
  } else if (needsProof && !choosing_ && roman_.tabOnly) {
    content.keyHint = env.shiftTabKeycap + " 送出　" + env.tabKeycap + " " + roman_.keys;
  } else if (needsProof && !choosing_) {
    content.keyHint = env.tabKeycap + " 送出";
  }

  std::string toast = std::exchange(toast_, {});
  auto indicateToast = [&] {
    if (!toast.empty()) host_.client().showIndicator(toast);
  };

  if (!showCandidates && !content.showsProof && !snippet) {
    host_.hidePanel();
    indicateToast();
    return;
  }

  if (snippet && showCandidates && env.hintWindow) {
    PanelContent snippetHint;
    SayInProof(snippetHint, FormatSnippetPreview(*snippet));
    snippetHint.keyHint = env.tabKeycap + " 展開";
    snippetHint.replacedText = composition.text;
    host_.showPanel(content, sameComposition_);
    host_.client().showHint(snippetHint);
    toastHintShown_ = true;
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

bool PinyinSession::isEnglishRunKey(char c) const {
  return composer_ && (composer_->isReadingKey(c) || composer_->isToneKey(c));
}

bool PinyinSession::hasToneKeyInEnglishRun(const std::string& englishRun) const {
  return composer_ && HasToneKey(*composer_, ZhuyinAtEnd(*composer_, englishRun, nullptr));
}

std::optional<RunOffer> PinyinSession::offerFromEnglishRun(const std::string& englishRun) {
  Environment& env = host_.env();
  if (!composer_ || !ChineseOn(*env.settings)) return std::nullopt;
  size_t spaces = 0;
  std::string keys = ZhuyinAtEnd(*composer_, englishRun, &spaces);
  if (!HasToneKey(*composer_, keys)) return std::nullopt;
  composer_->typeKeys(keys);
  std::string text = composer_->text();
  composer_->clear();
  return RunOffer{InputMode::kChinese, std::move(keys), spaces, std::move(text)};
}

bool PinyinSession::applyEnglishRun(const RunOffer& offer) {
  syncConfig();
  composer_->typeKeys(offer.keys);
  roman_ = {};
  refresh();
  return true;
}

bool PinyinSession::applyConvertedKeys(const std::string& keys) {
  syncConfig();
  composer_->typeKeys(keys);
  roman_ = {};
  refresh();
  return true;
}

}  // namespace ProjectKey
