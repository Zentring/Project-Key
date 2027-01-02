#include "controller/japanese/JapaneseSession.h"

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
#include "engines/zhuyin/ZhuyinComposer.h"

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

}  // namespace

JapaneseSession::JapaneseSession(SessionHost& host) : host_(host) {
  syncConfig();
}

bool JapaneseSession::isPrivateMode() const {
  return host_.env().settings->flag(Setting::kJapanesePrivate);
}

std::string JapaneseSession::syncConfig() {
  Environment& env = host_.env();
  int keyboardLayout = KeyboardLayoutInUse(env);
  int japanese = env.settings->get(Setting::kJapanese);
  if (japanese == 0) japanese = 1;
  bool rememberChoices = !isPrivateMode() && env.settings->flag(Setting::kRememberChoices);
  bool traditional = env.settings->flag(Setting::kJapaneseTraditional);
  if (!env.settings->flag(Setting::kFullWidthToggle)) env.fullWidth = false;

  uint64_t loaded = env.userPhrasesVersion;
  ReloadUserPhrases(env);
  ReloadLearning(env);
  std::string notice = (env.userPhrasesVersion != loaded && env.lm) ? env.lm->userPhrasesProblem() : std::string();
  if (!notice.empty()) notice_ = notice;

  Spec next{host_.personal(), rememberChoices, japanese, traditional, keyboardLayout,
            env.models, env.userPhrasesVersion};
  if (composer_ && next == spec_) return notice;

  spec_ = next;
  japaneseMode_ = japanese;
  dropMandarin();
  if (env.userModel && !env.japaneseUserModel) env.japaneseUserModel = NewUserModel();
  composer_ = std::make_unique<JapaneseComposer>(env.japanese, env.lm, env.japaneseBigram,
                                                 spec_.rememberChoices && host_.personal() ? env.japaneseUserModel : nullptr,
                                                 japaneseMode_, ZhuyinLayoutOf(spec_.keyboardLayout));
  composer_->setTraditional(spec_.traditional);
  composer_->setProfile(host_.profile());
  if (env.japaneseSentences) composer_->setSentenceModel(env.japaneseSentences);
  if (spec_.rememberChoices && host_.personal()) composer_->setUserChoices(env.userChoices);
  return notice;
}

void JapaneseSession::onPersonalChanged(bool personal) {
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  if (!composer_) return;
  bool active = personal && !isPrivateMode() && host_.env().settings->flag(Setting::kRememberChoices);
  composer_->setUserChoices(active ? host_.env().userChoices : nullptr);
  if (composer_->isEmpty()) {
    composer_.reset();
    syncConfig();
  }
}

void JapaneseSession::setProfile(DecodeProfile profile) {
  if (composer_) composer_->setProfile(profile);
}

bool JapaneseSession::willHandleTab(bool) const {
  return choosing_ || (composer_ && !composer_->isEmpty());
}

Setting JapaneseSession::proofKey() const {
  return choosing_ ? Setting::kChoosingProof : Setting::kProofPreview;
}

JapaneseSession::ProofMode JapaneseSession::proofMode() const {
  return static_cast<ProofMode>(host_.env().settings->get(proofKey()));
}

void JapaneseSession::toggleProofAndRefresh() {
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

bool JapaneseSession::proofVisible() const {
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

int JapaneseSession::columns() const {
  return CandidatePager::Columns(*host_.env().settings);
}

bool JapaneseSession::keepsTones() const {
  return japaneseMode_ == 1 && RomanizationOf(spec_.keyboardLayout) == Romanization::kNone;
}

IComposer& JapaneseSession::mandarinScratch() {
  Environment& env = host_.env();
  std::pair<uint64_t, uint64_t> learned{env.userChoices ? env.userChoices->version() : 0,
                                        env.personal ? env.personal->version() : 0};
  if (std::exchange(mandarinLearned_, learned) != learned) dropMandarin();
  if (!mandarin_) {
    bool learns = spec_.rememberChoices && host_.personal();
    bool single = env.settings->flag(Setting::kBoBan);
    bool abbreviated = !single && env.settings->flag(Setting::kAbbreviated);
    bool omitTones = !single && !abbreviated && env.settings->flag(Setting::kOmitTones);
    bool fuzzy = env.settings->flag(Setting::kFuzzySounds);
    auto zhuyin = std::make_unique<ZhuyinComposer>(env.lm, env.bigram, learns ? env.userModel : nullptr,
                                                   LatticeDecoder::kContextWeight, LatticeDecoder::kTrigramWeight,
                                                   env.chars, LatticeDecoder::kCharWeight,
                                                   learns ? env.personal : nullptr, abbreviated,
                                                   omitTones, fuzzy, ZhuyinLayoutOf(spec_.keyboardLayout));
    zhuyin->setScratch(true);
    if (learns && env.userChoices) zhuyin->setUserChoices(env.userChoices);
    if (env.sentences) zhuyin->setSentenceModel(env.sentences);
    if (env.bidirectional) zhuyin->setBidirectionalModel(env.bidirectional);
    if (env.reward) zhuyin->setRewardModel(env.reward);
    if (env.pkbpe) zhuyin->setPKBPEModel(env.pkbpe);
    if (env.shanjieLm) zhuyin->setShanjieLm(env.shanjieLm);
    mandarin_ = std::move(zhuyin);
  }
  return *mandarin_;
}

void JapaneseSession::dropMandarin() {
  mandarin_.reset();
}

void JapaneseSession::clearTransientState() {
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  zhuyinKeys_.clear();
  zhuyinEdited_ = false;
  selectAnchor_.reset();
  kanaForm_.clear();
  symbolReading_.clear();
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  undoPath_.clear();
}

void JapaneseSession::reset() {
  if (composer_) composer_->clear();
  choosing_ = false;
  rowSegment_.reset();
  pinnedRow_.reset();
  pager_.clear();
  clearTransientState();
  host_.hidePanel();
}

void JapaneseSession::rememberCommittedText(const std::string& text) {
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  if (composer_ && host_.personal() && !isPrivateMode() && !composer_->isEmpty() && text == composer_->text() &&
      composer_->readingCount() <= 64 &&
      std::none_of(composer_->segments().begin(), composer_->segments().end(),
                   [](const Segment& s) { return s.reading.starts_with('_'); })) {
    auto count = CharModel::CodePoints(text).size();
    if (count == Utf16Length(text)) {
      lastJapaneseText_ = text;
      lastJapaneseKana_ = composer_->convertKanaForm(Key::kF6);
    }
  }
  host_.rememberCommitted(text);
}

void JapaneseSession::commitText(const std::string& text) {
  std::string sent = host_.composedText(text);
  rememberCommittedText(sent);
  composer_->clear();
  host_.insertText(sent);
  if (!host_.isActiveSession(this) || isComposing() || host_.isCodePointOpen()) return;
  commit();
}

void JapaneseSession::commit(std::string_view suffix, bool) {
  if (!composer_) return;
  composer_->flushPendingInput();
  bool listOpen = choosing_ && !symbolReading_.empty();
  dropSymbolList();
  if (!composer_->isEmpty()) {
    bool hasKanaForm = !kanaForm_.empty();
    std::string text = hasKanaForm ? std::exchange(kanaForm_, "") : composer_->text();
    std::string sent = host_.composedText(text);
    if (!suffix.empty()) sent.append(suffix);
    rememberCommittedText(sent);
    composer_->clear();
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

bool JapaneseSession::reconvertJapanese() {
  if (!composer_ || !host_.personal() || isPrivateMode() || lastJapaneseText_.empty() ||
      !host_.client().knowsTextBeforeCaret() || !host_.client().textBeforeCaret().ends_with(lastJapaneseText_)) {
    return false;
  }
  JapaneseComposer::InsertKana(*composer_, lastJapaneseKana_);
  if (composer_->isEmpty() || composer_->convertKanaForm(Key::kF6) != lastJapaneseKana_) {
    composer_->clear();
    return false;
  }
  composer_->beginConversion();
  auto span = composer_->initialConversion();
  host_.setReplacing(Utf16Length(lastJapaneseText_));
  std::string recent = host_.recentText();
  if (recent.ends_with(lastJapaneseText_)) {
    recent.resize(recent.size() - lastJapaneseText_.size());
    host_.setRecentText(std::move(recent));
  }
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();
  openListAt(span.start, true, "", span.start + span.length);
  return true;
}

bool JapaneseSession::handleKanaForm(const KeyEvent& event) {
  if (!composer_) return false;
  if (!choosing_ && event.key == Key::kTab && event.shift && !event.control && !composer_->isEmpty()) {
    composer_->flushPendingInput();
    auto completion = kanaForm_.empty() ? composer_->correction() : std::string{};
    if (completion.empty()) completion = composer_->nextCompletion(kanaForm_);
    if (!completion.empty()) {
      kanaForm_ = std::move(completion);
      host_.hidePanel();
      host_.client().setComposition(Composition{kanaForm_, Utf16Length(kanaForm_)});
      return true;
    }
  }
  if (composer_->supportsKanaForm(event.key) && !composer_->isEmpty()) {
    composer_->flushPendingInput();
    choosing_ = false;
    kanaForm_ = composer_->convertKanaForm(event.key);
    host_.hidePanel();
    host_.client().setComposition(Composition{kanaForm_, Utf16Length(kanaForm_)});
    return true;
  }
  if (kanaForm_.empty()) return false;
  std::string text = std::exchange(kanaForm_, "");
  if (event.key == Key::kReturn) {
    host_.insertText(text);
    rememberCommittedText(text);
    composer_->clear();
    return true;
  }
  if (event.key != Key::kEscape) return false;
  refresh();
  return true;
}

void JapaneseSession::trackKeys(const KeyEvent& event) {
  char c = SingleCharacter(event);
  bool typing = !choosing_ && !event.control && !event.numpad && !event.shift &&
                c && composer_->isReadingKey(c);
  if (!choosing_ && event.shift && c >= 'A' && c <= 'Z' && !host_.env().fullWidth) {
    zhuyinKeys_.clear();
    zhuyinEdited_ = false;
    dropMandarin();
    return;
  }
  if (composer_->isEmpty()) {
    zhuyinKeys_.clear();
    zhuyinEdited_ = false;
    dropMandarin();
  }
  bool browsing = false;
  switch (event.key) {
    case Key::kDown:
    case Key::kTab:
    case Key::kSpace:
      browsing = true;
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
    zhuyinKeys_ += c;
  } else if (!browsing) {
    zhuyinEdited_ = true;
  }
}

std::optional<CrossModeOffer> JapaneseSession::compositionOffer() {
  Environment& env = host_.env();
  if (choosing_ || !composer_ || composer_->isEmpty() || zhuyinEdited_) return std::nullopt;
  if (japaneseMode_ == 1 && env.settings->flag(Setting::kZhuyinToEnglish)) {
    std::optional<std::string> kana = JapaneseComposer::RomajiToKana(env.lm, zhuyinKeys_);
    bool validJp = kana && env.japanese && JapaneseComposer::HasJapaneseWords(*env.japanese, *kana);
    if (!validJp) {
      if (auto eng = MixedWords::ResolveEnglish(zhuyinKeys_, 0, env.mixedWords.get(), env.isEnglish)) {
        return CrossModeOffer{InputMode::kEnglish, *eng, zhuyinKeys_};
      }
    }
  }
  if (!keepsTones()) return std::nullopt;
  IComposer& chinese = mandarinScratch();
  if (!HasToneKey(chinese, zhuyinKeys_) || ZhuyinAtEnd(chinese, zhuyinKeys_, nullptr) != zhuyinKeys_) {
    return std::nullopt;
  }
  chinese.typeKeys(zhuyinKeys_);
  std::string text = chinese.text();
  chinese.clear();
  return CrossModeOffer{InputMode::kChinese, std::move(text), zhuyinKeys_};
}

bool JapaneseSession::convertComposition() {
  auto offer = compositionOffer();
  if (!offer) return false;
  std::string keys = std::exchange(zhuyinKeys_, "");
  composer_->clear();
  host_.hidePanel();
  if (offer->mode == InputMode::kEnglish) {
    host_.sendComposed(offer->text);
    if (host_.env().settings->flag(Setting::kEnglishMode) &&
        host_.env().settings->flag(Setting::kTabSwitchesMode)) {
      host_.setMode(InputMode::kEnglish);
    } else {
      host_.clearRecentText();
    }
    return true;
  }
  return host_.switchToChineseWithKeys(keys);
}

bool JapaneseSession::handleKey(const KeyEvent& event, const KeyEvent& original) {
  typed_ = false;
  if (composer_->isEmpty()) {
    std::string problem = syncConfig();
    if (!problem.empty()) notice_ = std::move(problem);
  }
  if (original.key == Key::kBackspace && original.shift && !original.control && !original.alt && !original.win &&
      composer_->isEmpty() && reconvertJapanese()) {
    return true;
  }
  lastJapaneseText_.clear();
  lastJapaneseKana_.clear();

  const bool plainTab = event.key == Key::kTab && !event.shift;
  if (plainTab && convertComposition()) return true;
  trackKeys(event);
  if (handleKanaForm(event)) return true;

  return choosing_ ? handleChoosing(event) : handleComposing(event);
}

bool JapaneseSession::handleComposing(const KeyEvent& event) {
  const bool empty = composer_->isEmpty();
  bool extending = event.shift && (event.key == Key::kLeft || event.key == Key::kRight);
  if (!extending && event.key != Key::kReturn) selectAnchor_.reset();
  if (event.key != Key::kCharacter && event.key != Key::kBackspace && event.key != Key::kEscape) {
    composer_->flushPendingInput();
  }
  switch (event.key) {
    case Key::kSpace: return composingSpace(empty);
    case Key::kDown: return !empty && composingDown();
    case Key::kTab:
      if (empty) return false;
      commitText(composer_->text());
      return true;
    case Key::kReturn: return !empty && composingReturn();
    case Key::kBackspace: return !empty && composingBackspace();
    case Key::kEscape:
      if (empty) return false;
      composer_->clear();
      refresh();
      return true;
    case Key::kLeft:
    case Key::kRight:
    case Key::kHome:
    case Key::kEnd: return !empty && moveCursor(event, extending);
    case Key::kForwardDelete:
      if (empty) return false;
      if (composer_->deleteForward()) refresh();
      return true;
    case Key::kUp:
    case Key::kPageUp:
    case Key::kPageDown:
      return !empty;
    default:
      return typeCharacter(event, empty);
  }
}

bool JapaneseSession::composingSpace(bool empty) {
  if (empty) return host_.typeFullWidth(' ');
  composer_->beginConversion();
  if (!cursorMoved_ && composer_->cursor() == composer_->readingCount()) {
    auto initial = composer_->initialConversion();
    openListAt(initial.start, true, "", initial.start + initial.length);
  } else {
    startChoosingAt(defaultSegment());
  }
  return true;
}

bool JapaneseSession::composingDown() {
  if (composer_->readingCount() == 0) return true;
  startChoosingAt(defaultSegment());
  return true;
}

bool JapaneseSession::composingReturn() {
  if (selectAnchor_) return addSelectedWord();
  commitText(composer_->text());
  return true;
}

bool JapaneseSession::composingBackspace() {
  composer_->backspace();
  typed_ = !cursorMoved_;
  refresh();
  return true;
}

bool JapaneseSession::moveCursor(const KeyEvent& event, bool extending) {
  if (event.key == Key::kRight && !extending && composer_->cursor() == composer_->readingCount()) {
    startChoosingAtNext();
    return true;
  }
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
  return true;
}

bool JapaneseSession::typePunctuation(char& key, bool control, bool empty) {
  Environment& env = host_.env();
  if (key == '`' || (key == '~' && env.settings->flag(Setting::kEmojiList))) {
    if (key == '`' && host_.symbolKeyboardSupported() && env.settings->flag(Setting::kSymbolKeyboard)) {
      host_.openSymbolKeyboard();
      return true;
    }
    if (openSymbolList(key == '`' ? "_punctuation_list" : "_emoji_groups")) return true;
  }
  if (key == '\\' && !composer_->isReadingKey('\'')) {
    key = '\'';
    control = false;
  }
  key = composer_->mapPunctuationKey(key);
  std::string reading = composer_->punctuationReading(key, control);
  if (!reading.empty() && composer_->insertSymbols(reading)) {
    refresh();
    return true;
  }
  return false;
}

bool JapaneseSession::typeIntoComposition(const KeyEvent& event, char& key, bool empty) {
  if (keepsTones() && !event.shift && !zhuyinEdited_ && key >= '0' && key <= '9' &&
      mandarinScratch().isToneKey(key) && ZhuyinAtEnd(mandarinScratch(), zhuyinKeys_, nullptr) == zhuyinKeys_) {
    composer_->flushPendingInput();
    composer_->insertLiteral(host_.env().fullWidth ? FullWidth(key) : std::string(1, key));
    refresh();
    return true;
  }
  if (composer_->typeModeKey(event, key)) {
    refresh();
    return true;
  }
  composer_->flushPendingInput();
  return typePunctuation(key, event.control, empty);
}

bool JapaneseSession::typeItself(const KeyEvent& event, char key, bool empty) {
  Environment& env = host_.env();
  if (!empty) {
    if (env.fullWidth) {
      commit(FullWidth(key));
      if (!isComposing()) host_.clearRecentText();
      return true;
    }
    commit();
  }
  if (empty) return host_.typeFullWidth(key);
  host_.clearRecentText();
  if (host_.typeFullWidth(key)) return true;
  if (env.appTypesUnhandledKeys) return false;
  host_.rememberTypedKey(event);
  host_.insertText(event.characters);
  return true;
}

bool JapaneseSession::typeCharacter(const KeyEvent& event, bool empty) {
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
  if (event.numpad && host_.env().settings->flag(Setting::kKeypadPicks) &&
      key >= '1' && key < '1' + columns() && rowSegment_ && !composer_->isEmpty()) {
    pickFromTypingRow(key - '1');
    return true;
  }
  if (!event.numpad && typeIntoComposition(event, key, empty)) return true;
  return typeItself(event, key, empty);
}

bool JapaneseSession::handleJapaneseConversion(const KeyEvent& event) {
  if (!symbolReading_.empty() || event.control) return false;
  if (event.key == Key::kEscape && !pager_.expanded && composer_->cancelConversion()) {
    choosing_ = false;
    refresh();
    return true;
  }
  if (event.key == Key::kSpace || (!pager_.expanded && event.key == Key::kDown)) {
    int count = static_cast<int>(pager_.candidates.size());
    bool previous = event.key == Key::kSpace && event.shift;
    pager_.selection = (pager_.selection + (previous ? count - 1 : 1)) % count;
    if (event.key == Key::kDown && !host_.env().settings->flag(Setting::kVertical)) pager_.expanded = true;
    refresh();
    return true;
  }
  if (event.key == Key::kTab) {
    auto current = activeSegment();
    const auto& segments = composer_->segments();
    if (!current || segments.empty()) return true;
    std::optional<size_t> next;
    if (event.shift) {
      for (const auto& segment : segments) {
        if (segment.start < current->start) next = segment.start;
      }
      if (!next && segments.back().start != current->start) next = segments.back().start;
    } else {
      size_t end = current->start + current->length;
      for (const auto& segment : segments) {
        if (segment.start >= end) {
          next = segment.start;
          break;
        }
      }
      if (!next && segments.front().start != current->start) next = segments.front().start;
    }
    if (next) startChoosingAt(*next);
    return true;
  }
  if (!event.shift || (event.key != Key::kLeft && event.key != Key::kRight)) return false;
  bool right = event.key == Key::kRight;
  auto current = activeSegment();
  if (!current) return true;
  size_t end = current->start + current->length;
  while (right ? end < composer_->readingCount() : end > current->start + 1) {
    if (right) ++end;
    else --end;
    if (composer_->conversionSpan(current->start, end)) {
      openListAt(current->start, true, "", end);
      break;
    }
  }
  return true;
}

bool JapaneseSession::handleChoosing(const KeyEvent& event) {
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
  if (handleJapaneseConversion(event)) return true;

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
      dropSymbolList();
      choosing_ = false;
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
        refresh();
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

size_t JapaneseSession::defaultSegment() const {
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
  if (cursorMoved_) return composer_->segments().back().start;
  for (const Segment& segment : composer_->segments()) {
    if (segment.doubtful) return segment.start;
  }
  return composer_->segments().back().start;
}

std::optional<size_t> JapaneseSession::segmentBeforeCursor() const {
  if (composer_->cursor() == 0) return std::nullopt;
  size_t before = composer_->cursor() - 1;
  for (const Segment& segment : composer_->segments()) {
    if (before >= segment.start && before < segment.start + segment.length) return segment.start;
  }
  return std::nullopt;
}

bool JapaneseSession::choosesFromEnd(size_t) const {
  return host_.env().settings->get(Setting::kCandidatePosition) == 1;
}

bool JapaneseSession::keepPinnedRow(const Segment& segment) const {
  if (host_.env().candidatesAlwaysOpen || !pinnedRow_ || pinnedRow_->start != segment.start ||
      pinnedRow_->length != segment.length || pinnedRow_->columns != columns() || pinnedRow_->reading != segment.reading) {
    return false;
  }
  const auto& words = pinnedRow_->words;
  if (!segment.chosen) return !words.empty() && words.front() == segment.text;
  return std::find(words.begin(), words.end(), segment.text) != words.end();
}

std::optional<Segment> JapaneseSession::activeSegment() const {
  if (activeEnd_ != SIZE_MAX) return composer_->conversionSpan(activeStart_, activeEnd_);
  return composer_->segmentFrom(activeStart_);
}

std::vector<std::string> JapaneseSession::choicesFor(const Segment& segment, int* readingIndex) const {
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
  std::string kana;
  for (char c : segment.reading) {
    if (c != '-' && c != IComposer::kAnyTone) kana += c;
  }
  if (std::find(candidates.begin(), candidates.end(), kana) == candidates.end()) {
    bool vertical = env.settings->flag(Setting::kVertical);
    int limit = columns();
    int firstRow = static_cast<int>(CandidatePager::FirstRowSize(candidates, limit, vertical, env.columnsSpannedBy));
    *readingIndex = firstRow < limit || CandidatePager::Span(kana, limit, vertical, env.columnsSpannedBy) > 1 ? firstRow : limit - 1;
    candidates.insert(candidates.begin() + *readingIndex, kana);
  }
  return candidates;
}

std::vector<std::string> JapaneseSession::passiveRow(const Segment& segment, std::vector<std::string>& all) const {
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

JapaneseSession::TypingRow JapaneseSession::typingRow(size_t start) {
  Environment& env = host_.env();
  bool vertical = env.settings->flag(Setting::kVertical);
  TypingRow row;
  std::optional<Segment> segment = composer_->segmentFrom(start);
  if (!segment || segment->reading[0] == '_') {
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
  }
  if (!env.candidatesAlwaysOpen && !pinned && !row.words.empty()) {
    pinnedRow_ = PinnedRow{segment->start, segment->length, columns(), segment->reading, row.words, row.page};
  }
  return row;
}

void JapaneseSession::fillTypingRow(PanelContent& panel, const TypingRow& row) const {
  if (row.words.empty()) return;
  panel.rows = {row.words};
  panel.columns = columns();
  panel.selectedRow = -1;
  panel.selection = row.guess;
  panel.pageLabel = row.page;
}

void JapaneseSession::openListAt(size_t start, bool render, const std::string& promoted, size_t end) {
  Environment& env = host_.env();
  symbolReading_.clear();
  excludeConfirm_ = false;
  notice_.clear();
  toast_.clear();
  toastHintShown_ = false;
  undoLine_.clear();
  activeStart_ = start;
  activeEnd_ = end;
  if (end == SIZE_MAX && !composer_->segmentFrom(start)) {
    for (const Segment& segment : composer_->segments()) {
      if (start > segment.start && start < segment.start + segment.length) activeEnd_ = segment.start + segment.length;
    }
  }
  std::optional<Segment> segment = activeSegment();
  if (!segment) return;
  if (!promoted.empty()) segment->text = promoted;
  std::vector<std::string> cands = choicesFor(*segment, &readingIndex_);
  if (cands.empty()) return;
  if (keepPinnedRow(*segment)) {
    std::string readingWord = readingIndex_ >= 0 ? cands[readingIndex_] : "";
    std::vector<std::string> ordered;
    ordered.reserve(cands.size());
    std::unordered_set<std::string> remaining(cands.begin(), cands.end());
    for (const std::string& word : pinnedRow_->words) {
      if (remaining.erase(word)) ordered.push_back(word);
    }
    for (const std::string& word : cands) {
      if (remaining.erase(word)) ordered.push_back(word);
    }
    cands = std::move(ordered);
    if (!readingWord.empty()) {
      auto at = std::find(cands.begin(), cands.end(), readingWord);
      readingIndex_ = at != cands.end() ? static_cast<int>(at - cands.begin()) : -1;
    }
  }
  choosing_ = true;
  pager_.expanded = false;
  pager_.firstRow = 0;
  pager_.candidates = std::move(cands);
  pager_.pack(columns(), env.settings->flag(Setting::kVertical), env.columnsSpannedBy);
  auto current = std::find(pager_.candidates.begin(), pager_.candidates.end(), segment->text);
  pager_.selection = current == pager_.candidates.end() || env.candidatesAlwaysOpen
                         ? 0
                         : static_cast<int>(current - pager_.candidates.begin());
  if (render) refresh();
}

void JapaneseSession::startChoosingAt(size_t start, bool render, const std::string& promoted) {
  openListAt(start, render, promoted);
}

void JapaneseSession::startChoosingAtNext() {
  startChoosingAt(defaultSegment(), /*render=*/false);
  if (!choosing_) return;
  pager_.selection = std::min(static_cast<int>(pager_.candidates.size()) - 1, pager_.selection + 1);
  refresh();
}

void JapaneseSession::choose(int index) {
  if (choosing_ && index >= 0 && index < static_cast<int>(pager_.candidates.size())) pick(index);
}

void JapaneseSession::chooseAndCommit(int index) {
  if (!choosing_ && host_.env().candidatesAlwaysOpen && rowSegment_) openListAt(*rowSegment_, /*render=*/false);
  if (!choosing_ || index < 0 || index >= static_cast<int>(pager_.candidates.size())) return;
  pick(index, /*moveOn=*/false);
  if (composer_->isEmpty()) return;
  commitText(composer_->text());
}

void JapaneseSession::clickCandidate(int row, int index) {
  if (row < 0 || index < 0) return;
  if (!choosing_) {
    if (row == 0 && rowSegment_) pickFromTypingRow(index);
    return;
  }
  if (auto at = pager_.hitIndex(row, index)) pick(*at);
}

void JapaneseSession::toggleGrid() {
  if (!choosing_ && rowSegment_) startChoosingAt(*rowSegment_);
  if (!choosing_) return;
  pager_.expanded = !pager_.expanded;
  refresh();
}

bool JapaneseSession::scrollCandidates(int rows) {
  if (!host_.env().settings->flag(Setting::kWheelScroll)) return false;
  if (!choosing_ && rowSegment_) startChoosingAt(*rowSegment_);
  if (!choosing_) return false;
  if (!pager_.scrollRows(rows)) return false;
  refresh();
  return true;
}

void JapaneseSession::pickFromTypingRow(int index) {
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

void JapaneseSession::chooseFor(const Segment& segment, int index) {
  Environment& env = host_.env();
  uint64_t beforeVer = env.userChoices ? env.userChoices->version() : 0;
  composer_->setLearning(host_.personal() && !isPrivateMode() && env.settings->flag(Setting::kRememberChoices));
  composer_->choose(segment, pager_.candidates[index], choosesFromEnd(segment.start));
  if (env.userChoices && env.userChoices->version() != beforeVer) {
    env.userChoicesDirty = true;
    SaveUserChoices(env, /*force=*/false);
  }
}

void JapaneseSession::pick(int index, bool moveOn) {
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
    std::string before, after;
    for (const Segment& other : composer_->segments()) {
      if (other.start + other.length <= segment->start) before += other.text;
      else if (other.start >= segment->start + segment->length) after += other.text;
      else {
        std::u16string segText = ToUtf16(other.text);
        if (segText.size() != other.length) continue;
        size_t end = segment->start + segment->length;
        if (other.start < segment->start) before += ToUtf8(segText.substr(0, segment->start - other.start));
        if (other.start + other.length > end) after += ToUtf8(segText.substr(end - other.start));
      }
    }
    std::string text = before + pager_.candidates[index] + after;
    host_.sendComposed(text);
    composer_->clear();
    choosing_ = false;
    host_.hidePanel();
    return;
  }
  size_t pickedLength = SIZE_MAX;
  if (segment) {
    if (std::string reading = composer_->readingOf(*segment, pager_.candidates[index]); !reading.empty()) {
      pickedLength = IComposer::SyllableCount(reading);
    }
    chooseFor(*segment, index);
  }
  std::optional<size_t> next;
  if (moveOn && env.settings->flag(Setting::kNextDoubtful)) next = doubtfulAfter(activeStart_, false);
  if (!next && moveOn && segment && pickedLength < segment->length) next = segment->start + pickedLength;
  if (next) {
    startChoosingAt(*next);
  } else {
    choosing_ = false;
    refresh();
  }
}

bool JapaneseSession::openSymbolList(const std::string& reading) {
  if (!composer_->insertSymbols(reading)) return false;
  if (reading.starts_with(kKeySymbols)) {
    std::optional<Segment> mark = composer_->segmentFrom(composer_->cursor() - 1);
    if (mark && composer_->candidates(*mark).size() == 1) {
      choosing_ = false;
      refresh();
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

bool JapaneseSession::openEmojiList() {
  return !choosing_ && openSymbolList("_emoji_groups_alone");
}

void JapaneseSession::dropSymbolList() {
  if (!choosing_ || symbolReading_.empty()) return;
  composer_->backspace();
  symbolReading_.clear();
}

bool JapaneseSession::insertSymbolLiteral(const std::string& committed) {
  if (!InsertLiteralSplittingDash(*composer_, committed)) return false;
  zhuyinEdited_ = true;
  return true;
}

bool JapaneseSession::composePreviewForCodePoint(Composition& composition, std::string& sentenceOut,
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

bool JapaneseSession::addSelectedWord() {
  Environment& env = host_.env();
  size_t from = std::min(*selectAnchor_, composer_->cursor()), to = std::max(*selectAnchor_, composer_->cursor());
  selectAnchor_.reset();
  auto word = composer_->wordIn(from, to);
  if (!word || to - from < 2 || env.userPhrasesPath.empty() ||
      !AppendUniquePhraseLine(env, JapanesePhrasesPath(env), word->first, word->second)) {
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

void JapaneseSession::forgetSelectedLearned() {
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
  if (env.japaneseUserModel) {
    *env.japaneseUserModel = *NewUserModel();
    composer_->setUserChoices(env.userChoices);
  }
  env.userChoicesDirty = true;
  SaveUserChoices(env, /*force=*/true);
  if (choosing_) startChoosingAt(activeStart_, false);
  notice_ = "已忘記學習紀錄「" + word + "」";
  refresh();
}

void JapaneseSession::excludeSelected() {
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
  std::string path = JapaneseExcludedPath(env);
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

void JapaneseSession::promoteSelected() {
  Environment& env = host_.env();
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
  std::string path = JapanesePhrasesPath(env);
  std::string written;
  if (!AppendUniquePhraseLine(env, path, word, reading, &written)) {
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
  undoPath_ = path;
  refresh();
}

void JapaneseSession::undoLastLine(const std::string& path, const std::string& line) {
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

std::optional<size_t> JapaneseSession::doubtfulAfter(size_t start, bool backwards) const {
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

std::optional<JapaneseSession::SyllableSelection> JapaneseSession::selectedSyllables() const {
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

JapaneseSession::MarkedText JapaneseSession::markText(std::optional<size_t> typing, PanelContent& proof) const {
  MarkedText marked;
  const size_t cursor = composer_->cursor();
  for (const Segment& segment : composer_->segments()) {
    std::u16string text = segment.reading == "_emoji_groups_alone" ? u"" : ToUtf16(segment.text);
    std::string shownText = segment.text;
    if (!choosing_ && cursor > segment.start && cursor < segment.start + segment.length && text.size() != segment.length) {
      std::string kana = segment.reading;
      std::erase(kana, '-');
      if (std::u16string shown = ToUtf16(kana); shown.size() == segment.length) {
        text = std::move(shown);
        shownText = std::move(kana);
      }
    }
    uint32_t length = static_cast<uint32_t>(text.size());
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
    if (choosing_ && activeEnd_ != SIZE_MAX && segment.start > activeStart_ && segment.start < activeEnd_) {
      marked.activeLength += length;
    }
    if (typing && segment.start == *typing) proof.activeSegment = static_cast<int>(proof.segments.size());
    proof.segments.push_back(std::move(shownText));
    proof.doubtful.push_back(segment.doubtful);
    marked.text += text;
  }
  return marked;
}

std::optional<PanelContent> JapaneseSession::conversionHint(const std::string& shown) {
  auto offer = compositionOffer();
  if (!offer || (offer->mode == InputMode::kEnglish && offer->text == shown)) return std::nullopt;
  PanelContent hint;
  SayInProof(hint, offer->text);
  hint.keyHint = host_.env().tabKeycap + " 轉換";
  hint.replacedText = shown;
  return hint;
}

void JapaneseSession::describeChoice(PanelContent& content) {
  Environment& env = host_.env();
  pager_.fillGrid(content, env.settings->flag(Setting::kVertical));
  content.labels = SelectionKeys(*env.settings);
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
  }
  if (!excludeConfirm_ && notice_.empty() && symbolReading_.empty() &&
      static_cast<size_t>(pager_.selection) < pager_.candidates.size()) {
    if (auto segment = activeSegment()) {
      auto note = composer_->candidateNote(*segment, pager_.candidates[pager_.selection]);
      if (!note.empty()) {
        content.spelling = std::move(note);
        content.showsProof = true;
      }
    }
  }
}

void JapaneseSession::showSymbolKeyboardProof(PanelContent& content) const {
  if (!composer_ || composer_->isEmpty() || !proofVisible()) return;
  MarkedText marked = markText(std::nullopt, content);
  content.caret = marked.caret;
  content.showsProof = true;
}

void JapaneseSession::refresh() {
  Environment& env = host_.env();
  rowSegment_.reset();
  if (!composer_ || composer_->isEmpty()) {
    choosing_ = false;
    host_.client().setComposition(Composition{});
    host_.hidePanel();
    return;
  }

  PanelContent content;
  content.columns = columns();
  std::optional<size_t> typing;
  if (!choosing_ && typed_) typing = segmentBeforeCursor();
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
  std::string sentence;
  for (const std::string& seg : content.segments) sentence += seg;
  composition.sentence = std::move(sentence);
  Composition shownInApp = composition;
  if (env.settings->flag(Setting::kInputWindow)) {
    shownInApp.text = "\u3000";
    shownInApp.caret = shownInApp.activeStart = shownInApp.activeLength = 0;
  }
  host_.client().setComposition(shownInApp);

  if (host_.isSymbolKeyboardOpen()) {
    host_.showSymbolKeyboard();
    return;
  }

  TypingRow row;
  if (typing && !selected && (env.candidatesAlwaysOpen || env.settings->flag(Setting::kTypingCandidates))) {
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
  bool hintApart = hint && !row.words.empty() && env.hintWindow;
  if (hint && !hintApart) {
    toastHintShown_ = false;
    host_.client().hideHint();
    fillTypingRow(*hint, row);
    host_.showPanel(*hint);
    indicateToast();
    return;
  }
  bool showsProof = proofVisible() || selected;
  if (!choosing_ && !showsProof && row.words.empty() && notice_.empty()) {
    host_.hidePanel();
    indicateToast();
    return;
  }
  content.caret = marked.caret;
  content.showsProof = showsProof;
  if (showsProof && !choosing_) {
    content.keyHint = !hintApart ? env.tabKeycap + " 送出" : env.shiftTabKeycap + " 補全／送出";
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
    host_.showPanel(content);
    host_.client().showHint(*hint);
    indicateToast();
  } else if (!toast.empty() && env.hintWindow) {
    PanelContent toastHint;
    SayInProof(toastHint, toast);
    toastHint.transient = true;
    host_.showPanel(content);
    host_.client().showHint(toastHint);
    toastHintShown_ = true;
  } else {
    if (!toastHintShown_) host_.client().hideHint();
    host_.showPanel(content);
    indicateToast();
  }
}

bool JapaneseSession::isEnglishRunKey(char c) const {
  return composer_ && (composer_->isReadingKey(c) || composer_->isToneKey(c));
}

std::optional<RunOffer> JapaneseSession::offerFromEnglishRun(const std::string& englishRun) {
  Environment& env = host_.env();
  if (env.settings->get(Setting::kJapanese) != 1 || !env.settings->flag(Setting::kEnglishMode) ||
      RomanizationOf(KeyboardLayoutInUse(env)) != Romanization::kNone) {
    return std::nullopt;
  }
  size_t spaces = 0;
  while (spaces < englishRun.size() && englishRun[englishRun.size() - 1 - spaces] == ' ') spaces++;
  std::string body = englishRun.substr(0, englishRun.size() - spaces);
  std::string word = body.substr(body.rfind(' ') + 1);
  auto kana = JapaneseComposer::RomajiToKana(env.lm, word);
  if (!kana || !host_.loadJapanese(/*pairs=*/false) ||
      !JapaneseComposer::HasJapaneseWords(*env.japanese, *kana) ||
      MixedWords::ResolveEnglish(word, 0, env.mixedWords.get(), env.isEnglish)) {
    return std::nullopt;
  }
  return RunOffer{InputMode::kJapanese, word, spaces,
                  JapaneseComposer::ConvertKanaText(env.japanese, env.japaneseBigram, *kana)};
}

bool JapaneseSession::applyEnglishRun(const RunOffer& offer) {
  auto kana = JapaneseComposer::RomajiToKana(host_.env().lm, offer.keys);
  if (!kana) return false;
  insertConvertedKana(*kana, offer.keys);
  return true;
}

bool JapaneseSession::applyConvertedKeys(const std::string& keys) {
  auto kana = JapaneseComposer::RomajiToKana(host_.env().lm, keys);
  if (!kana) return false;
  insertConvertedKana(*kana, keys);
  return true;
}

void JapaneseSession::insertConvertedKana(const std::string& kana, const std::string& rawKeys) {
  syncConfig();
  JapaneseComposer::InsertKana(*composer_, kana);
  zhuyinKeys_ = rawKeys;
  zhuyinEdited_ = false;
  refresh();
}

}  // namespace ProjectKey
