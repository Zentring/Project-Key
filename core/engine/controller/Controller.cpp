#include "controller/Controller.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <unordered_set>

#include "common/PhraseFile.h"
#include "common/TypingStats.h"
#include "controller/LearningStore.h"
#include "controller/PhraseIndex.h"
#include "controller/Typing.h"
#include "controller/japanese/JapaneseSession.h"
#include "controller/pinyin/PinyinSession.h"
#include "controller/shared/CandidatePager.h"
#include "controller/shared/RefineSlot.h"
#include "controller/zhuyin/ZhuyinSession.h"
#include "engines/cangjie/CangjieTable.h"
#include "model/Punctuation.h"

namespace ProjectKey {

const Formosa::Mandarin::BopomofoKeyboardLayout* KeyboardLayout(int value) {
  using Formosa::Mandarin::BopomofoKeyboardLayout;
  switch (value) {
    case 1: return BopomofoKeyboardLayout::ETenLayout();
    case 2: return BopomofoKeyboardLayout::HsuLayout();
    case 3: return BopomofoKeyboardLayout::ETen26Layout();
    case 4: return BopomofoKeyboardLayout::IBMLayout();
    default: return BopomofoKeyboardLayout::StandardLayout();
  }
}

Controller::Controller(Environment& environment, Client& client, bool personal)
    : env_(environment),
      personal_(personal),
      output_(environment, client),
      client_(output_),
      dictation_(environment.dictation, client_) {
  ensureSession();
}

Controller::~Controller() {
  if (session_) session_->dropRefine();
}

bool Controller::privateJapanese() const {
  return JapaneseModeChosen(env_) && env_.settings->flag(Setting::kJapanesePrivate);
}

SessionKind Controller::desiredSessionKind() const {
  if (JapaneseModeActive(env_)) return SessionKind::kJapanese;
  if (RomanizationOf(KeyboardLayoutInUse(env_)) != Romanization::kNone) return SessionKind::kPinyin;
  return SessionKind::kZhuyin;
}

void Controller::ensureSession() {
  if (!session_) replacing_ = 0;
  if (!ChineseOn(*env_.settings)) loadJapanese(/*pairs=*/true);
  SessionKind target = desiredSessionKind();
  if (!session_ || session_->kind() != target) {
    if (session_) session_->dropRefine();
    SessionHost& host = *this;
    switch (target) {
      case SessionKind::kJapanese:
        session_ = std::make_shared<JapaneseSession>(host);
        break;
      case SessionKind::kPinyin:
        session_ = std::make_shared<PinyinSession>(host);
        break;
      default:
        session_ = std::make_shared<ZhuyinSession>(host);
        break;
    }
  } else {
    session_->syncConfig();
  }
}

void Controller::prepareSession() {
  syncEnglishMode();
  InputMode now = CurrentMode(env_);
  if (now != InputMode::kChinese && !(now == InputMode::kEnglish && env_.systemSwitch) &&
      !SwitchesMode(*env_.settings, Setting::kShiftToggle) && !SwitchesMode(*env_.settings, Setting::kCapsLockToggle)) {
    endCangjie(/*send=*/false);
    env_.englishMode = env_.japaneseMode = env_.cangjieMode = false;
  }
  ReloadTextSnippets(env_);
  ensureSession();
}

void Controller::setPersonalEnabled(bool enabled) {
  if (personal_ == enabled) return;
  if (session_) session_->dropRefine();
  if (!enabled) endLookup();
  personal_ = enabled;
  if (!enabled) finishReview(false);
  if (session_) session_->onPersonalChanged(enabled);
}

void Controller::setFieldKind(FieldKind kind) {
  if (fieldKind_ == kind) return;
  if (kind != FieldKind::kNormal) {
    finishReview(false);
    endLookup();
    closeCodePointInput();
    closeSymbolKeyboard();
    forgetEnglishRun();
    if (kind == FieldKind::kPassword) {
      dictation_.stop();
      dictated_.clear();
    }
    commit();
    clearTransientState();
    recentText_.clear();
  } else if (fieldRestoreEnglish_) {
    fieldRestoreEnglish_ = false;
    if (env_.settings->flag(Setting::kEnglishMode)) env_.englishMode = true;
  }
  fieldKind_ = kind;
  fieldLatin_ = kind == FieldKind::kLatin;
}

void Controller::setProfile(Composer::Profile profile) {
  profile_ = profile;
  if (session_) session_->setProfile(profile_);
}

void Controller::setDeferredRerank(bool deferred) {
  deferRerank_ = deferred;
  if (session_) session_->setDeferredRerank(deferred);
}

const std::vector<std::string>& Controller::candidates() const {
  if (!cangjieKeys_.empty()) return cangjiePager_.candidates;
  static const std::vector<std::string> kEmpty;
  return session_ ? session_->candidates() : kEmpty;
}

void Controller::choose(int index) {
  if (!cangjieKeys_.empty()) {
    if (index >= 0 && index < static_cast<int>(cangjiePager_.candidates.size())) pickCangjie(index);
    flushDictation();
    return;
  }
  if (auto active = session_) active->choose(index);
  flushDictation();
}

void Controller::chooseAndCommit(int index) {
  if (!cangjieKeys_.empty()) {
    choose(index);
    return;
  }
  if (auto active = session_) active->chooseAndCommit(index);
  flushDictation();
}

void Controller::clickCandidate(int row, int index) {
  if (!cangjieKeys_.empty()) {
    if (auto at = cangjiePager_.hitIndex(row, index)) pickCangjie(*at);
    flushDictation();
    return;
  }
  if (auto active = session_) active->clickCandidate(row, index);
  flushDictation();
}

void Controller::toggleGrid() {
  if (!cangjieKeys_.empty()) {
    if (cangjiePager_.candidates.empty()) return;
    cangjiePager_.expanded = !cangjiePager_.expanded;
    showCangjie();
    return;
  }
  if (session_) session_->toggleGrid();
}

bool Controller::scrollCandidates(int rows) {
  if (!cangjieKeys_.empty()) {
    if (!env_.settings->flag(Setting::kWheelScroll) || cangjiePager_.candidates.empty()) return false;
    if (!cangjiePager_.scrollRows(rows)) return false;
    showCangjie();
    return true;
  }
  return session_ && session_->scrollCandidates(rows);
}

bool Controller::resumeZhuyin(const std::string& initial, char next, bool replaceInitial) {
  if (game_.suspended() || isComposing() || englishMode() || !session_) return false;
  return session_->resumeZhuyin(initial, next, replaceInitial);
}

// MARK: Commit Review

bool Controller::canReviewCommit() const {
  return !codePoint_ && session_ && session_->canReviewCommit();
}

bool Controller::handleReviewableCommit(const KeyEvent& event) {
  captureReview_ = (event.key == Key::kReturn || event.key == Key::kTab) &&
                   (!session_ || !session_->isChoosing()) && !event.control && !event.alt && !event.win &&
                   canReviewCommit();
  bool handled = handleKey(event);
  captureReview_ = false;
  return handled;
}

void Controller::chooseReviewableCommit(int index) {
  captureReview_ = canReviewCommit();
  chooseAndCommit(index);
  captureReview_ = false;
}

std::string Controller::reviewText() const {
  return review_ ? review_->sent() : std::string{};
}

void Controller::finishReview(bool applied) {
  if (!review_) return;
  auto review = std::move(*review_);
  review_.reset();
  if (review.showing()) client_.hidePanel();
  auto result = std::move(review).finish(applied);
  if (result.corrected) {
    recentText_ = std::move(result.previous);
    rememberCommitted(*result.corrected);
  }
  learn(result.learningText);
}

bool Controller::reviewKey(const KeyEvent& event, std::string& replacement) {
  replacement.clear();
  if (!review_ || !session_ || session_->kind() != SessionKind::kZhuyin || !personal_ || isComposing() ||
      session_->isChoosing() || symbolKeyboard_ || CurrentMode(env_) != InputMode::kChinese ||
      WritesSimplified(env_) || (event.control && !review_->showing()) || event.alt || event.win ||
      (!review_->showing() && review_->expired(CommitReview::Clock::now()))) {
    return false;
  }
  shiftAlone_ = false;
  auto lookup = [this](const std::string& reading) { return env_.lm->getUnigrams(reading); };
  switch (review_->handle(event, lookup)) {
    case CommitReview::Action::Cancel:
      finishReview(false);
      return true;
    case CommitReview::Action::Confirm:
      replacement = review_->replacement();
      return true;
    case CommitReview::Action::Ignore: return true;
    case CommitReview::Action::PassThrough: return false;
    case CommitReview::Action::Update:
      client_.showPanel(review_->panel());
      return true;
  }
  return false;
}

bool Controller::startCommitReview(const std::string& text, const std::string& sent,
                                   const std::vector<Segment>& segments) {
  if (!captureReview_) return false;
  review_.emplace(text, sent, boundaryOnly_ ? std::string{} : recentText_, segments, CommitReview::Clock::now());
  return true;
}

// MARK: Output, Learning & Stats (SessionHost)

void Controller::learn(const std::string& committed) {
  if (!personal_ || !env_.personal || !env_.settings->flag(Setting::kRememberChoices)) return;
  if (session_ && session_->kind() == SessionKind::kJapanese) return;
  env_.refines->cancel();
  env_.personal->learn(committed);
  env_.personalDirty = true;
  SavePersonal(env_, /*force=*/false);
}

std::string Controller::composedText(const std::string& text) const {
  bool isJapanese = session_ && session_->kind() == SessionKind::kJapanese;
  return !isJapanese && env_.settings->flag(Setting::kCjkSpacing) ? CjkSpaced(text, recentText_) : text;
}

void Controller::sendComposed(const std::string& text) {
  const auto sent = composedText(text);
  insertText(sent);
  rememberCommitted(sent);
}

void Controller::rememberCommitted(const std::string& text) {
  constexpr size_t kMaxRecentBytes = 96;
  if (!text.empty() && std::exchange(boundaryOnly_, false) && recentText_.size() == 1) recentText_.clear();
  recentText_ += text;
  if (recentText_.size() <= kMaxRecentBytes) return;
  size_t cut = recentText_.size() - kMaxRecentBytes;
  while (cut < recentText_.size() && (static_cast<unsigned char>(recentText_[cut]) & 0xC0) == 0x80) cut++;
  recentText_.erase(0, cut);
}

void Controller::rememberTypedKey(const KeyEvent& event) {
  if (event.key != Key::kCharacter || event.control || client_.knowsTextBeforeCaret() ||
      !env_.settings->flag(Setting::kCjkSpacing)) {
    return;
  }
  char c = SingleCharacter(event);
  if (c < '!' || c > '~') return;
  recentText_.assign(1, c);
  boundaryOnly_ = !env_.englishMode;
}

void Controller::showPanel(PanelContent content, bool sameComposition) {
  content.vertical = env_.settings->flag(Setting::kVertical);
  content.gridAligned = !content.vertical && (content.expanded || env_.settings->flag(Setting::kRowWidth));
  if (sameComposition && panel_ == content) return;
  panel_ = content;
  client_.showPanel(content);
}

void Controller::hidePanel() {
  client_.hideHint();
  if (!panel_) return;
  panel_.reset();
  client_.hidePanel();
}

TypingStats* Controller::stats() {
  if (!personal_ || privateJapanese() || env_.userPhrasesPath.empty() || !env_.settings->flag(Setting::kTypingStats)) {
    return nullptr;
  }
  if (!env_.typingStats) {
    auto folder = Path(env_.userPhrasesPath).parent_path();
    if (folder.empty()) return nullptr;
    env_.typingStats = std::make_shared<TypingStats>(Utf8(folder / TypingStats::kFile));
  }
  return env_.typingStats.get();
}

void Controller::insertText(const std::string& text) {
  client_.insertText(text);
  if (auto* counts = stats()) {
    size_t count = std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
    counts->commit(count, TypingStats::localDay());
  }
}

void Controller::clearTransientState() {
  endLookup();
  codePoint_.reset();
  symbolKeyboard_.reset();
  shiftAlone_ = false;
  backToEnglish_ = false;
  replacing_ = 0;
  if (session_) session_->clearTransientState();
}

void Controller::commit(std::string_view suffix, bool recoverEnglish) {
  endLookup();
  endCangjie(/*send=*/true);
  const bool hadCodePoint = codePoint_.has_value();
  const bool hadSymbolKeyboard = symbolKeyboard_.has_value();
  codePoint_.reset();
  symbolKeyboard_.reset();
  if (auto active = session_; active && active->isComposing()) {
    active->commit(suffix, recoverEnglish);
  } else {
    if (hadCodePoint) client_.setComposition(Composition{});
    if (hadCodePoint || hadSymbolKeyboard) hidePanel();
    if (!suffix.empty()) insertText(std::string(suffix));
  }
  flushDictation();
}

void Controller::deactivate() {
  finishReview(false);
  forgetEnglishRun();
  dictation_.interrupt();
  commit();
  if (game_.chatting()) endChat(/*wrongKey=*/false);
  if (fieldRestoreEnglish_) {
    fieldRestoreEnglish_ = false;
    if (env_.settings->flag(Setting::kEnglishMode)) env_.englishMode = true;
  }
  clearTransientState();
  recentText_.clear();
  if (env_.typingStats) env_.typingStats->flush(true);
  SavePersonal(env_, /*force=*/true);
  SaveUserChoices(env_, /*force=*/true);
}

void Controller::reset() {
  finishReview(false);
  if (env_.typingStats) env_.typingStats->flush(true);
  forgetEnglishRun();
  dictation_.interrupt();
  cangjieKeys_.clear();
  cangjiePager_.clear();
  if (session_) session_->reset();
  clearTransientState();
  recentText_.clear();
  hidePanel();
  flushDictation();
}

// MARK: Dictation

void Controller::dictationKey(bool down, std::chrono::steady_clock::time_point now) {
  shiftAlone_ = false;
  if (fieldKind_ == FieldKind::kPassword) return;
  dictation_.key(down, now);
}

void Controller::dictationUnavailable(bool loading) {
  shiftAlone_ = false;
  if (fieldKind_ == FieldKind::kPassword) return;
  dictation_.unavailable(loading);
}

void Controller::dictationTick(float level, std::chrono::steady_clock::time_point now) { dictation_.tick(level, now); }

bool Controller::previewsDictation() const {
  const DictationState& dictation = env_.dictation;
  return (dictation.phase == DictationState::kHolding || dictation.phase == DictationState::kHandsFree) && dictation.previews &&
         !isComposing() && (!session_ || !session_->isChoosing()) && !reviewing() && !symbolKeyboard_ &&
         !env_.settings->flag(Setting::kInputWindow);
}

void Controller::previewDictation(const std::string& text) {
  if (previewsDictation()) dictation_.preview(text);
}

bool Controller::dictationPreviewEnded() {
  if (dictation_.endPreview()) env_.dictation.previews = false;
  return !env_.dictation.previews && !isComposing() && (!session_ || !session_->isChoosing()) && !reviewing();
}

void Controller::insertDictation(const std::string& text) {
  if (fieldKind_ == FieldKind::kPassword) {
    dictation_.stop();
    dictated_.clear();
    return;
  }
  std::string said = dictation_.finish(text);
  if (said.empty()) return;
  dictated_ += said;
  flushDictation();
}

void Controller::dictationFailed() { dictation_.failed(); }

void Controller::flushDictation() {
  if (fieldKind_ == FieldKind::kPassword) {
    dictated_.clear();
    return;
  }
  if (dictated_.empty() || isComposing() || (session_ && session_->isChoosing()) || codePoint_) return;
  std::string text = std::exchange(dictated_, {});
  client_.insertText(text);
  rememberCommitted(text);
  learn(text);
}

// MARK: Code-Point Input, 倉頡, Symbol Keyboard & Phrase Lookup

const std::string* Controller::findTextSnippet(std::string_view code) const {
  if (!personal_ || !env_.textSnippets || !env_.settings || !env_.settings->flag(Setting::kTextSnippets)) {
    return nullptr;
  }
  return env_.textSnippets->find(code);
}

void Controller::openCodePointInput(CodePointInput::Encoding encoding) {
  if (session_) session_->dropSymbolListForOverlay();
  codePoint_.emplace(encoding);
  showCodePointInput();
}

void Controller::showCodePointInput() {
  if (!codePoint_) return;
  const std::string token = codePoint_->inlineText();
  const uint32_t tokenUnits = Utf16Length(token);
  Composition composition;
  std::string inputWindowSpelling;
  if (!session_ || !session_->isComposing()) {
    composition.text = token;
    composition.caret = tokenUnits;
    composition.typed = token;
    composition.typedCaret = tokenUnits;
    composition.sentence = token;
  } else {
    std::string sentence;
    uint32_t sentenceCaret = 0;
    session_->composePreviewForCodePoint(composition, sentence, sentenceCaret);
    composition.replaceBefore = takeReplacing();
    const size_t insertAt = Utf8Bytes(composition.text, composition.caret);
    composition.text.insert(insertAt, token);
    composition.caret += tokenUnits;
    composition.typed = composition.text;
    composition.typedCaret = composition.caret;
    const size_t sentenceAt = Utf8Bytes(sentence, std::min<uint32_t>(Utf16Length(sentence), sentenceCaret));
    sentence.insert(sentenceAt, token);
    composition.sentence = sentence;
    inputWindowSpelling = std::move(sentence);
  }
  Composition shownInApp = composition;
  if (env_.settings->flag(Setting::kInputWindow)) {
    shownInApp.text = "\u3000";
    shownInApp.caret = shownInApp.activeStart = shownInApp.activeLength = 0;
  }
  client_.setComposition(shownInApp);

  PanelContent content;
  content.columns = CandidatePager::Columns(*env_.settings);
  codePoint_->fillPanel(content);
  if (env_.settings->flag(Setting::kInputWindow) && !inputWindowSpelling.empty()) {
    content.spelling = std::move(inputWindowSpelling);
  }
  client_.hideHint();
  showPanel(content);
}

void Controller::closeCodePointInput() {
  if (!codePoint_) return;
  codePoint_.reset();
  if (session_ && session_->isComposing()) {
    session_->refresh();
  } else {
    client_.setComposition(Composition{});
    hidePanel();
  }
}

bool Controller::codePointKey(const KeyEvent& original) {
  if (!codePoint_) return false;
  KeyEvent event = original;
  env_.capsLock = event.capsLock;
  if (std::string unlocked = WithoutCapsLock(event); unlocked != event.characters) {
    event.capsLock = false;
    event.characters = std::move(unlocked);
  }
  std::string committed;
  switch (codePoint_->handle(event, committed)) {
    case CodePointInput::Action::Update:
      showCodePointInput();
      return true;
    case CodePointInput::Action::Ignore:
      return true;
    case CodePointInput::Action::Beep:
      client_.beep();
      return true;
    case CodePointInput::Action::Cancel:
      closeCodePointInput();
      return true;
    case CodePointInput::Action::PassThrough:
      closeCodePointInput();
      return false;
    case CodePointInput::Action::Commit:
      if (!session_ || !session_->isComposing()) {
        codePoint_.reset();
        hidePanel();
        insertText(committed);
        rememberCommitted(committed);
      } else {
        if (!session_->insertHostLiteral(committed)) {
          client_.beep();
          return true;
        }
        codePoint_.reset();
        session_->refresh();
      }
      return true;
  }
  return true;
}

bool Controller::handleCangjie(const KeyEvent& event) {
  using Method = CangjieTable::Method;
  const Method method = env_.settings->get(Setting::kCangjie) == 2 ? Method::kQuick : Method::kCangjie;
  const bool open = !cangjieKeys_.empty();
  const bool plain = !event.shift && !event.control && !event.alt && !event.win;
  const char c = SingleCharacter(event);
  auto search = [&] {
    cangjiePager_.candidates = CangjieTable::Candidates(method, cangjieKeys_);
    cangjiePager_.pack(CandidatePager::Columns(*env_.settings), env_.settings->flag(Setting::kVertical),
                       env_.columnsSpannedBy);
    cangjiePager_.selection = cangjiePager_.firstRow = 0;
    cangjiePager_.expanded = false;
    showCangjie();
  };
  if (event.key == Key::kCharacter && plain && !event.numpad && CangjieTable::IsKey(c)) {
    if (open && cangjieKeys_.size() >= CangjieTable::MaxKeys(method)) {
      client_.beep();
      return true;
    }
    if (!open && recentText_.empty() && env_.settings->flag(Setting::kCjkSpacing)) recentText_ = client_.textBeforeCaret();
    if (!open) cangjieSetting_ = env_.settings->get(Setting::kCangjie);
    cangjieKeys_ += c;
    search();
    return true;
  }
  if (!open) return handleCangjieIdle(event);

  const bool listed = !cangjiePager_.candidates.empty();
  const int count = static_cast<int>(cangjiePager_.candidates.size());
  const int row = listed ? cangjiePager_.rowOf(cangjiePager_.selection) : 0;
  const int rows = cangjiePager_.rowCount();
  const int column = listed ? cangjiePager_.columns[cangjiePager_.selection] : 0;
  Key key = event.key;
  if (env_.settings->flag(Setting::kVertical)) {
    if (key == Key::kDown) key = Key::kRight;
    else if (key == Key::kUp && cangjiePager_.selection > 0) key = Key::kLeft;
    else if (key == Key::kLeft) key = cangjiePager_.expanded ? Key::kUp : Key::kPageUp;
    else if (key == Key::kRight) key = Key::kDown;
  }
  bool moved = true;
  if (plain) {
    switch (key) {
      case Key::kLeft:
        if (listed) cangjiePager_.selection = std::max(0, cangjiePager_.selection - 1);
        break;
      case Key::kRight:
        if (listed) cangjiePager_.selection = std::min(count - 1, cangjiePager_.selection + 1);
        break;
      case Key::kDown:
        if (listed && row + 1 < rows) {
          cangjiePager_.expanded = true;
          cangjiePager_.selection = cangjiePager_.indexInRow(row + 1, column);
        }
        break;
      case Key::kUp:
        if (!listed) break;
        if (cangjiePager_.expanded && row > 0) cangjiePager_.selection = cangjiePager_.indexInRow(row - 1, column);
        else if (cangjiePager_.expanded) cangjiePager_.expanded = false;
        else if (row > 0) cangjiePager_.selection = cangjiePager_.rowStarts[row - 1];
        break;
      case Key::kPageDown:
        if (listed) cangjiePager_.nextPage(/*wrap=*/true);
        break;
      case Key::kPageUp:
        if (listed) cangjiePager_.prevPage();
        break;
      default:
        moved = false;
    }
    if (moved) {
      showCangjie();
      return true;
    }
  }
  if (event.key == Key::kSpace && plain) {
    if (listed) pickCangjie(cangjiePager_.selection);
    else client_.beep();
    return true;
  }
  const bool unmodified = !event.control && !event.alt && !event.win;
  if (event.key == Key::kReturn && unmodified) {
    if (listed && env_.settings->get(Setting::kReturnAction) == 1) {
      pickCangjie(cangjiePager_.selection);
      return true;
    }
    const std::string letters = cangjieKeys_;
    endCangjie(/*send=*/false);
    insertText(letters);
    rememberCommitted(letters);
    return true;
  }
  if (event.key == Key::kBackspace && unmodified) {
    if (cangjieKeys_.size() == 1) {
      endCangjie(/*send=*/false);
    } else {
      cangjieKeys_.pop_back();
      search();
    }
    return true;
  }
  if (event.key == Key::kEscape && unmodified) {
    endCangjie(/*send=*/false);
    return true;
  }
  if (event.key == Key::kCharacter && !event.shift && c >= '1' && c <= '9' &&
      (!event.numpad || env_.settings->flag(Setting::kKeypadPicks))) {
    const int index = listed ? cangjiePager_.rowStarts[row] + (c - '1') : -1;
    if (listed && index < cangjiePager_.rowEnd(row)) pickCangjie(index);
    else client_.beep();
    return true;
  }
  endCangjie(/*send=*/true);
  return handleCangjieIdle(event);
}

bool Controller::handleCangjieIdle(const KeyEvent& event) {
  const char key = event.key == Key::kSpace ? ' ' : event.key == Key::kCharacter ? SingleCharacter(event) : 0;
  if (!key) return false;
  if (!event.numpad && !(key == '\\' && env_.settings->flag(Setting::kBackslashKey))) {
    if (std::string mark(CangjieTable::Punctuation(key)); !mark.empty()) {
      if (std::string half = HalfWidthPunctuation(mark); !half.empty() && TypesHalfWidth(*env_.settings, half)) mark = half;
      insertText(mark);
      rememberCommitted(mark);
      return true;
    }
  }
  recentText_.clear();
  if (typeFullWidth(key)) return true;
  if (env_.appTypesUnhandledKeys) return false;
  insertText(std::string(1, key));
  return true;
}

void Controller::showCangjie() {
  Composition composition;
  composition.text = CangjieTable::Radicals(cangjieKeys_);
  composition.caret = Utf16Length(composition.text);
  client_.setComposition(composition);
  if (cangjiePager_.candidates.empty()) {
    hidePanel();
    return;
  }
  PanelContent content;
  content.columns = CandidatePager::Columns(*env_.settings);
  cangjiePager_.fillGrid(content, env_.settings->flag(Setting::kVertical));
  showPanel(content);
}

void Controller::pickCangjie(int index) {
  cangjiePager_.selection = index;
  endCangjie(/*send=*/true);
}

void Controller::endCangjie(bool send) {
  if (cangjieKeys_.empty()) return;
  const std::string text = send && !cangjiePager_.candidates.empty() ? cangjiePager_.candidates[cangjiePager_.selection] : "";
  cangjieKeys_.clear();
  cangjiePager_.clear();
  hidePanel();
  if (text.empty()) client_.setComposition(Composition{});
  else sendComposed(text);
}

void Controller::endLookup() {
  if (!lookup_) return;
  lookup_.reset();
  client_.setComposition(Composition{});
}

bool Controller::lookupKey(const KeyEvent& event) {
  if (!lookup_) {
    auto text = ReadWholeFile(env_.userPhrasesPath);
    auto index = BuildPhraseIndex(text);
    if (index.empty()) return false;
    lookup_.emplace(std::move(index));
    hidePanel();
  } else {
    switch (lookup_->handle(event)) {
      case PhraseLookup::Action::Cancel:
        endLookup();
        return true;
      case PhraseLookup::Action::PassThrough:
        endLookup();
        return false;
      case PhraseLookup::Action::Commit: {
        auto word = lookup_->selected();
        endLookup();
        insertText(word);
        rememberCommitted(word);
        return true;
      }
      case PhraseLookup::Action::NoMatch:
        client_.beep();
        break;
      case PhraseLookup::Action::Update:
        break;
    }
  }
  auto marked = lookup_->markedText();
  Composition shown;
  shown.text = marked;
  shown.caret = Utf16Length(marked);
  client_.setComposition(shown);
  return true;
}

void Controller::openSymbolKeyboard() {
  ReloadSymbolTable(env_);
  symbolKeyboard_.emplace(env_.symbolTable);
  showSymbolKeyboard();
  if (env_.symbolTable && !env_.symbolTable->problem.empty() &&
      symbolTableProblemVersion_ != env_.symbolTableVersion) {
    symbolTableProblemVersion_ = env_.symbolTableVersion;
    client_.showIndicator(env_.symbolTable->problem);
  }
}

void Controller::showSymbolKeyboard() {
  if (!symbolKeyboard_) return;
  PanelContent content;
  content.columns = CandidatePager::Columns(*env_.settings);
  content.symbolKeyboard = std::make_shared<SymbolKeyboardView>(symbolKeyboard_->view());
  if (session_ && session_->isComposing()) session_->showSymbolKeyboardProof(content);
  client_.hideHint();
  showPanel(content);
}

void Controller::closeSymbolKeyboard() {
  if (!symbolKeyboard_) return;
  symbolKeyboard_.reset();
  if (session_ && session_->isComposing()) session_->refresh();
  else hidePanel();
}

void Controller::applySymbolKeyboardAction(SymbolKeyboardController::Action action, const std::string& committed) {
  switch (action) {
    case SymbolKeyboardController::Action::Update:
      showSymbolKeyboard();
      return;
    case SymbolKeyboardController::Action::Beep:
      client_.beep();
      return;
    case SymbolKeyboardController::Action::Close:
      closeSymbolKeyboard();
      return;
    case SymbolKeyboardController::Action::Commit:
    case SymbolKeyboardController::Action::CommitAndStay: {
      const bool stay = action == SymbolKeyboardController::Action::CommitAndStay;
      if (!session_ || !session_->isComposing()) {
        if (!stay) {
          symbolKeyboard_.reset();
          hidePanel();
        }
        insertText(committed);
        rememberCommitted(committed);
        if (stay) showSymbolKeyboard();
      } else {
        if (!session_->insertSymbolLiteral(committed)) {
          client_.beep();
          return;
        }
        if (!stay) symbolKeyboard_.reset();
        session_->refresh();
      }
      return;
    }
    case SymbolKeyboardController::Action::PassThrough:
      closeSymbolKeyboard();
      return;
  }
}

bool Controller::symbolKeyboardKey(const KeyEvent& event) {
  if (!symbolKeyboard_) return false;
  std::string committed;
  auto action = symbolKeyboard_->handle(event, committed);
  if (action == SymbolKeyboardController::Action::PassThrough) {
    closeSymbolKeyboard();
    return false;
  }
  applySymbolKeyboardAction(action, committed);
  return true;
}

void Controller::clickSymbolTab(int tab) {
  if (!symbolKeyboard_) return;
  applySymbolKeyboardAction(symbolKeyboard_->clickTab(tab), {});
}

void Controller::clickSymbolSlot(int slot) {
  if (!symbolKeyboard_) return;
  std::string committed;
  auto action = symbolKeyboard_->clickSlot(slot, committed);
  applySymbolKeyboardAction(action, committed);
}

void Controller::toggleSymbolPin() {
  if (!symbolKeyboard_) return;
  applySymbolKeyboardAction(symbolKeyboard_->togglePin(), {});
}

void Controller::nextSymbolTab(bool backwards) {
  if (!symbolKeyboard_) return;
  applySymbolKeyboardAction(symbolKeyboard_->nextTab(backwards), {});
}

void Controller::confirmSymbolSelection() {
  if (!symbolKeyboard_) return;
  std::string committed;
  auto action = symbolKeyboard_->confirmSelected(committed);
  applySymbolKeyboardAction(action, committed);
}

// MARK: Main Key Entry Point

bool Controller::normalizeKey(KeyEvent& event) {
  env_.capsLock = event.capsLock;
  std::string unlocked = WithoutCapsLock(event);
  const bool undoesCapsLock = unlocked != event.characters &&
                              (!env_.englishMode || SwitchesMode(*env_.settings, Setting::kCapsLockToggle));
  if (undoesCapsLock) {
    event.capsLock = false;
    event.characters = std::move(unlocked);
  }
  if (session_) session_->normalizeKey(event);
  if (char c = SingleCharacter(event); event.key == Key::kCharacter && c >= 0x20 && !std::isalpha(c) &&
                                       !event.control && !event.alt && !event.win) {
    event.shift = false;
  }
  return undoesCapsLock;
}

bool Controller::handleKey(const KeyEvent& event) {
  if (review_) finishReview(false);
  if (fieldKind_ == FieldKind::kPassword) {
    shiftAlone_ = false;
    return false;
  }
  if (event.key == Key::kEscape && !event.control && !event.alt && !event.win && !isComposing() && !symbolKeyboard_ &&
      dictation_.escape(std::chrono::steady_clock::now())) {
    shiftAlone_ = false;
    return true;
  }
  if (event.chinesePage && fieldLatin_) {
    exitFieldLatin();
  } else if (event.chinesePage && env_.englishMode) {
    switchMode(false);
  }
  if (fieldLatin_) {
    shiftAlone_ = false;
    dictation_.interrupt();
    forgetEnglishRun();
    recentText_.clear();
    env_.capsLock = event.capsLock;
    if (!event.control && !event.alt && !event.win && !event.dead) {
      const std::string unlocked = WithoutCapsLock(event);
      if (unlocked != event.characters && SwitchesMode(*env_.settings, Setting::kCapsLockToggle)) {
        insertText(unlocked);
        return true;
      }
    }
    return false;
  }
  if (game_.chatting() && game_.leftChat(client_.pointerHidden())) endChat(/*wrongKey=*/false);
  if (game_.suspended()) {
    shiftAlone_ = false;
    const auto now = GameMode::Clock::now();
    const bool pointerHidden = client_.pointerHidden();
    const bool opened = game_.openedChat(event, pointerHidden);
    if (opened || game_.opensChat(event, pointerHidden, now)) startChat(/*byKey=*/true, now);
    if (!opened) return false;
  }
  if (event.physicalKey && !event.repeat) {
    if (auto* counts = stats()) {
      counts->resume();
      int limit = env_.settings->get(Setting::kSwitchLife);
      auto reminder = counts->press(event.physicalKey, std::max(0, limit), TypingStats::localDay(),
                                    env_.settings->get(Setting::kStatsShape), env_.settings->get(Setting::kStatsLegends));
      counts->flush(!reminder.empty());
      if (!reminder.empty()) client_.showIndicator(reminder);
    }
  }
  env_.shiftWalk.reset();
  if (InputMode now = CurrentMode(env_); now != env_.typedIn) env_.typedBefore = std::exchange(env_.typedIn, now);
  if (session_) session_->beginKeyStep();
  keyDeadline_ = std::chrono::steady_clock::now() + RefineSlot::kJoinLimit;
  bool handled = handleKeyEvent(event);
  keyDeadline_.reset();
  if (backToEnglish_ && !isComposing()) setMode(InputMode::kEnglish);
  flushDictation();
  if (!handled && game_.chatting() && GameMode::ClosesChat(event)) endChat(/*wrongKey=*/false);
  return handled;
}

bool Controller::handleKeyEvent(const KeyEvent& original) {
  if (!env_.lm) return false;
  if (!cangjieKeys_.empty() &&
      (CurrentMode(env_) != InputMode::kCangjie || cangjieSetting_ != env_.settings->get(Setting::kCangjie))) {
    endCangjie(/*send=*/false);
  }

  const bool lookupShortcut =
      original.control && original.shift && !original.alt && !original.win &&
      (original.characters == ":" || (original.characters == ";" && original.physicalKey == 39));
  const bool lookupOpen = lookup_.has_value();
  if (lookupOpen && lookup_->empty() && lookupShortcut) {
    endLookup();
  } else if (lookupOpen || (lookupShortcut && personal_ && CurrentMode(env_) == InputMode::kChinese && !isComposing() &&
                            (!session_ || !session_->isChoosing()) && !codePoint_ && !symbolKeyboard_ &&
                            !env_.userPhrasesPath.empty())) {
    shiftAlone_ = false;
    dictation_.interrupt();
    const bool handled = lookupKey(original);
    if (handled || lookupOpen) return handled;
  }
  if (codePoint_) {
    shiftAlone_ = false;
    dictation_.interrupt();
    if (codePointKey(original)) return true;
  }
  if (symbolKeyboard_) {
    shiftAlone_ = false;
    dictation_.interrupt();
    if (symbolKeyboardKey(original)) return true;
  }

  KeyEvent event = original;
  shiftAlone_ = false;
  dictation_.interrupt();
  if (!session_ || !session_->isComposing()) prepareSession();

  const char deadAscii = event.dead ? SingleCharacter(event) : 0;
  const bool deadSymbol = event.dead && !env_.englishMode && !event.control && !event.alt && !event.win &&
                          session_ && session_->acceptsDeadKey(deadAscii);
  if (event.dead && !deadSymbol) {
    forgetEnglishRun();
    commit();
    recentText_.clear();
    return false;
  }
  if (deadSymbol) event.dead = false;
  const bool undoesCapsLock = normalizeKey(event);

  if (event.emojiList && !env_.englishMode && CurrentMode(env_) != InputMode::kCangjie && session_ &&
      session_->openEmojiList()) {
    return true;
  }

  const int punctMode = env_.settings->get(Setting::kControlPunctuation);
  bool controlPunctuation = event.control && !event.alt && !event.win && CurrentMode(env_) == InputMode::kChinese &&
                            punctMode != 0 &&
                            session_ && session_->allowsControlPunctuation(SingleCharacter(event));
  bool choosingAltForget = session_ && session_->isChoosing() && event.alt && !event.control && !event.win &&
                           event.key == Key::kBackspace;
  if ((event.control || event.alt || event.win) && !controlPunctuation && !choosingAltForget) {
    forgetEnglishRun();
    bool proofToggle = event.control && event.shift && event.isP;
    if (proofToggle && session_ && session_->isComposing()) {
      session_->toggleProofAndRefresh();
      return true;
    }
    commit();
    recentText_.clear();
    return false;
  }
  if (event.key == Key::kSpace && event.shift && (!session_ || session_->handlesShiftSpaceFullWidth()) &&
      env_.settings->flag(Setting::kFullWidthToggle)) {
    toggleFullWidth();
    return true;
  }
  if (env_.englishMode) return typeEnglish(event, undoesCapsLock);
  if (CurrentMode(env_) == InputMode::kCangjie) {
    const bool handled = handleCangjie(event);
    if (!handled) {
      recentText_.clear();
      rememberTypedKey(event);
    }
    return handled;
  }
  auto active = session_;
  if (event.key == Key::kTab && !event.shift && active && active->expandCompositionSnippet()) return true;

  bool handled = active && active->handleKey(event, original);
  if (!handled) {
    recentText_.clear();
    rememberTypedKey(event);
  }
  return handled;
}

// MARK: Next-Word Predictions

std::vector<std::string> Controller::nextWordPredictions(const std::string& textBefore, size_t maxCount) const {
  if (maxCount == 0 || textBefore.empty()) return {};
  std::vector<uint32_t> cps = CharModel::CodePoints(textBefore);
  size_t hanStart = cps.size();
  while (hanStart > 0 && CharModel::IsHan(cps[hanStart - 1]) && cps.size() - hanStart < 4) --hanStart;
  if (hanStart == cps.size()) return {};

  auto encodeRange = [&](size_t from, size_t to) {
    std::string s;
    for (size_t i = from; i < to; ++i) AppendUtf8(s, cps[i]);
    return s;
  };

  std::vector<std::string> results;
  std::unordered_set<std::string> seen;
  const bool simplify = WritesSimplified(env_);
  auto pushWord = [&](const std::string& word) {
    if (word.empty() || results.size() >= maxCount) return;
    std::string display = simplify ? composedText(word) : word;
    if (seen.insert(display).second) results.push_back(std::move(display));
  };

  if (env_.bigram && env_.bigram->isLoaded()) {
    for (size_t from = hanStart; from < cps.size() && results.size() < maxCount; ++from) {
      for (const std::string& w : env_.bigram->nextWords(encodeRange(from, cps.size()), maxCount)) {
        pushWord(w);
      }
    }
  }
  if (results.size() < maxCount && env_.chars && env_.chars->isLoaded()) {
    const uint32_t c2 = cps.back();
    const uint32_t c1 = (cps.size() - hanStart >= 2) ? cps[cps.size() - 2] : CharModel::kBoundary;
    std::vector<CharModel::Continuation> deltas;
    env_.chars->continuations(c1, c2, deltas);
    std::unordered_map<uint32_t, double> byChar;
    for (const auto& d : deltas) {
      if (CharModel::IsHan(d.codePoint)) byChar[d.codePoint] += d.delta;
    }
    std::vector<std::pair<double, uint32_t>> ranked;
    ranked.reserve(byChar.size());
    for (const auto& [cp, score] : byChar) ranked.emplace_back(score, cp);
    const size_t need = std::min(ranked.size(), maxCount - results.size());
    std::partial_sort(ranked.begin(), ranked.begin() + static_cast<ptrdiff_t>(need), ranked.end(),
                      [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < need; ++i) {
      std::string ch;
      AppendUtf8(ch, ranked[i].second);
      pushWord(ch);
    }
  }
  return results;
}

}  // namespace ProjectKey
