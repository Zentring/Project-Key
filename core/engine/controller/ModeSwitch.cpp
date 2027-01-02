// Controller: switching 中, 英 and 日, full-width and 繁/簡, GameMode transitions, and
// English-mode key tracking + Tab recovery into the active IME session.
#include "controller/Controller.h"

#include <algorithm>
#include <cctype>

#include "controller/Typing.h"
#include "controller/shared/CandidatePager.h"

namespace ProjectKey {

namespace {

bool WordStarts(const std::string& before, size_t length) {
  return before.size() <= length || !std::isalnum(static_cast<unsigned char>(before[before.size() - length - 1]));
}

}  // namespace

void Controller::syncEnglishMode() {
  if (env_.englishMode && !env_.settings->flag(Setting::kEnglishMode)) {
    env_.englishMode = false;
    forgetEnglishRun();
  }
}

void Controller::showMode(bool managesKeyboard) {
  if (fieldRestoreEnglish_) {
    fieldRestoreEnglish_ = false;
    if (env_.settings->flag(Setting::kEnglishMode)) env_.englishMode = true;
  }
  game_.refresh(*env_.settings, managesKeyboard);
  if (!game_.chatting()) restoreModeBeforeChat();
  if (!env_.settings->flag(Setting::kModePerApp)) {
    if (env_.appTraditional && SwitchesScript(*env_.settings) &&
        *env_.appTraditional != env_.settings->flag(Setting::kTraditional)) {
      env_.settings->set(Setting::kTraditional, *env_.appTraditional);
    }
    env_.appTraditional.reset();
    env_.modeApp.clear();
    env_.appModes.clear();
  } else if (!app_.empty() && app_ != env_.modeApp) {
    bool traditional = env_.settings->flag(Setting::kTraditional);
    if (env_.modeApp.empty()) {
      env_.appTraditional = traditional;
    } else {
      env_.appModes[env_.modeApp] = {CurrentMode(env_), env_.fullWidth, env_.appTraditional.value_or(traditional)};
      auto [it, inserted] = env_.appModes.try_emplace(app_, Environment::AppMode{InputMode::kChinese, false, traditional});
      const auto& mode = it->second;
      env_.englishMode = mode.language == InputMode::kEnglish;
      env_.japaneseMode = mode.language == InputMode::kJapanese && env_.settings->flag(Setting::kJapanese) && loadJapanese(true);
      env_.cangjieMode = mode.language == InputMode::kCangjie && CangjieOn(*env_.settings);
      env_.fullWidth = mode.fullWidth;
      env_.appTraditional = mode.traditional;
    }
    env_.modeApp = app_;
  }
  syncEnglishMode();
  if (!env_.settings->flag(Setting::kFullWidthToggle)) env_.fullWidth = false;
  env_.shiftWalk.reset();
  recentText_.clear();
  if (!ChineseOn(*env_.settings)) loadJapanese(/*pairs=*/true);
  if (fieldKind_ == FieldKind::kPassword) return;
  if (fieldKind_ == FieldKind::kLatin) {
    fieldLatin_ = true;
    fieldRestoreEnglish_ = false;
    if (env_.settings->flag(Setting::kShowModeOnFocus)) showModeBadge();
    return;
  }
  if (game_.suspended()) {
    if (game_.firstTime(*env_.settings)) client_.showIndicator("遊戲模式（Alpha）：聊天時請按右 Shift");
    return;
  }
  if (env_.settings->flag(Setting::kShowModeOnFocus)) showModeBadge();
}

// MARK: 遊戲模式

void Controller::toggleGameMode() {
  if (game_.chatting()) endChat(/*wrongKey=*/false);
  commit();
  forgetEnglishRun();
  game_.toggle(*env_.settings);
  if (!game_.suspended()) showModeBadge();
}

void Controller::startChat(bool byKey, GameMode::Clock::time_point now) {
  env_.beforeChat = {CurrentMode(env_), env_.fullWidth};
  game_.startChat(*env_.settings, byKey, now);
  if (EnglishModeActive(env_)) setMode(modeBeforeEnglish());
  else showModeBadge();
}

void Controller::endChat(bool wrongKey) {
  commit();
  forgetEnglishRun();
  game_.endChat(*env_.settings, wrongKey);
  restoreModeBeforeChat();
}

void Controller::restoreModeBeforeChat() {
  if (!env_.beforeChat) return;
  const Environment::ChatMode before = *env_.beforeChat;
  env_.beforeChat.reset();
  env_.englishMode = before.language == InputMode::kEnglish;
  env_.japaneseMode = before.language == InputMode::kJapanese;
  env_.cangjieMode = before.language == InputMode::kCangjie;
  env_.fullWidth = before.fullWidth;
  env_.shiftWalk.reset();
}

// MARK: Mode Switching

bool Controller::loadJapanese(bool pairs) {
  if (!env_.japanese && !env_.japanesePath.empty()) {
    auto japanese = std::make_shared<Lexicon>();
    japanese->loadLanguageModel(env_.japanesePath.c_str());
    japanese->setJapanese(Utf8(Path(env_.japanesePath).parent_path() / "japanese-readings.tsv"));
    if (japanese->isDataModelLoaded()) {
      env_.japanese = japanese;
      env_.userPhrasesStamp.reset();
    }
    if (!env_.japanese) env_.japanesePath.clear();
  }
  if (pairs && env_.japanese && !env_.japaneseBigram) {
    auto bigram = std::make_shared<Bigram>();
    if (bigram->load(Utf8(Path(env_.japanesePath).parent_path() / "japanese-bigram.bin"))) env_.japaneseBigram = bigram;
    auto sentences = std::make_shared<SentenceModel>();
    if (sentences->load(Utf8(Path(env_.japanesePath).parent_path() / "japanese-sentence.bin"))) env_.japaneseSentences = sentences;
  }
  return env_.japanese != nullptr;
}

bool Controller::setJapaneseMode(bool japanese) {
  finishReview(false);
  commit();
  if (japanese && !loadJapanese(/*pairs=*/true)) return false;
  env_.japaneseMode = japanese;
  if (japanese) env_.cangjieMode = false;
  ensureSession();
  return true;
}

void Controller::setMode(InputMode mode) {
  finishReview(false);
  endLookup();
  closeCodePointInput();
  closeSymbolKeyboard();
  endCangjie(/*send=*/true);
  env_.cangjieMode = mode == InputMode::kCangjie && CangjieOn(*env_.settings);
  if (mode == InputMode::kJapanese && env_.settings->flag(Setting::kJapanese)) {
    env_.japaneseMode = loadJapanese(/*pairs=*/true);
  } else {
    env_.japaneseMode = false;
  }
  switchMode(mode == InputMode::kEnglish);
}

void Controller::showModeBadge() {
  if (fieldKind_ == FieldKind::kPassword) return;
  if (env_.settings->flag(Setting::kShowModeBadge)) client_.showIndicator(ModeLabel(env_, fieldLatin_));
}

void Controller::switchMode(bool english) {
  backToEnglish_ = false;
  env_.englishMode = english && env_.settings->flag(Setting::kEnglishMode);
  if (session_) session_->clearLeadingCapital();
  if (env_.englishMode && !env_.settings->flag(Setting::kCjkSpacing)) recentText_.clear();
  showModeBadge();
}

bool Controller::typeFullWidth(char c) {
  if (!env_.fullWidth || c < ' ' || c > '~') return false;
  recentText_.clear();
  insertText(FullWidth(c));
  return true;
}

void Controller::exitFieldLatin() {
  fieldLatin_ = false;
  if (env_.englishMode) fieldRestoreEnglish_ = true;
  forgetEnglishRun();
  env_.shiftWalk.reset();
  InputMode target = modeBeforeEnglish();
  setMode(target == InputMode::kEnglish ? (ChineseOn(*env_.settings) ? InputMode::kChinese : InputMode::kJapanese) : target);
}

void Controller::commitForModeSwitch(InputMode target) {
  const bool toEnglish = CurrentMode(env_) == InputMode::kChinese &&
                         target == InputMode::kEnglish &&
                         env_.settings->flag(Setting::kEnglishMode);
  forgetEnglishRun();
  commit({}, toEnglish);
}

void Controller::handleCapsLock(std::optional<bool> on) {
  shiftAlone_ = false;
  dictation_.interrupt();
  if (on) env_.capsLock = *on;
  if (fieldKind_ == FieldKind::kPassword || game_.suspended()) return;
  if (!SwitchesMode(*env_.settings, Setting::kCapsLockToggle)) {
    if (fieldLatin_ || EnglishModeActive(env_)) showModeBadge();
    return;
  }
  if (fieldLatin_) {
    exitFieldLatin();
    return;
  }
  InputMode now = CurrentMode(env_);
  InputMode target;
  const bool others = env_.settings->flag(Setting::kJapanese) || CangjieOn(*env_.settings);
  if (others && ChineseOn(*env_.settings) && !SwitchesMode(*env_.settings, Setting::kShiftToggle)) {
    std::vector<InputMode> cycle = {InputMode::kChinese, InputMode::kEnglish};
    if (env_.settings->flag(Setting::kJapanese)) cycle.push_back(InputMode::kJapanese);
    if (CangjieOn(*env_.settings)) cycle.push_back(InputMode::kCangjie);
    target = cycle[(std::ranges::find(cycle, now) - cycle.begin() + 1) % cycle.size()];
  } else {
    target = now != InputMode::kEnglish ? InputMode::kEnglish : modeBeforeEnglish();
  }
  commitForModeSwitch(target);
  env_.shiftWalk.reset();
  setMode(target);
}

InputMode Controller::modeBeforeEnglish() const {
  return env_.typedIn != InputMode::kEnglish ? env_.typedIn : env_.typedBefore;
}

void Controller::setOpen(bool open) {
  if (fieldKind_ == FieldKind::kPassword) return;
  if (fieldLatin_) {
    if (open) exitFieldLatin();
    return;
  }
  if (game_.suspended()) {
    if (!open) return;
    game_.forgetPressed();
    startChat(/*byKey=*/false, GameMode::Clock::now());
    return;
  }
  if (game_.chatting() && !open) {
    if (!game_.justOpenedByKey(GameMode::Clock::now())) endChat(/*wrongKey=*/false);
    return;
  }
  if (!env_.settings->flag(Setting::kEnglishMode) || open != EnglishModeActive(env_)) return;
  InputMode target = open ? modeBeforeEnglish() : InputMode::kEnglish;
  commitForModeSwitch(target);
  env_.shiftWalk.reset();
  setMode(target);
}

void Controller::handleShift(bool down, ShiftKey key, GameMode::Clock::time_point now) {
  if (down) dictation_.breakHold();
  if (fieldKind_ == FieldKind::kPassword) {
    shiftAlone_ = false;
    return;
  }
  if (game_.suspended() || (game_.chatting() && key == ShiftKey::kRight)) {
    constexpr std::chrono::milliseconds kTap{500};
    if (down) {
      shiftAlone_ = key == ShiftKey::kRight;
      shiftDown_ = now;
    } else if (std::exchange(shiftAlone_, false) && now - shiftDown_ <= kTap) {
      if (game_.justOpenedByKey(now)) return;
      if (game_.chatting()) endChat(/*wrongKey=*/!game_.leftChat(client_.pointerHidden()));
      else startChat(/*byKey=*/false, now);
    }
    return;
  }
  int side = env_.settings->get(Setting::kShiftSide);
  bool switches = side == static_cast<int>(ShiftKey::kEither) || key == ShiftKey::kEither || static_cast<int>(key) == side;
  if (!SwitchesMode(*env_.settings, Setting::kShiftToggle) || !switches) {
    shiftAlone_ = false;
  } else if (down) {
    shiftAlone_ = true;
  } else if (shiftAlone_) {
    shiftAlone_ = false;
    toggleMode();
  }
}

void Controller::handleOtherModifier() {
  shiftAlone_ = false;
  dictation_.breakHold();
}

void Controller::toggleFullWidth() {
  if (fieldKind_ == FieldKind::kPassword || fieldLatin_) return;
  if (!env_.settings->flag(Setting::kFullWidthToggle)) {
    env_.fullWidth = false;
    return;
  }
  commit();
  forgetEnglishRun();
  syncEnglishMode();
  env_.fullWidth = !env_.fullWidth;
  showModeBadge();
}

void Controller::toggleSimplified() {
  shiftAlone_ = false;
  if (!SwitchesScript(*env_.settings)) return;
  int own = env_.settings->get(Setting::kSimplifiedKeyboardLayout);
  bool layoutChanges = own >= 0 && own != env_.settings->get(Setting::kKeyboardLayout);
  if (layoutChanges) {
    commit();
    forgetEnglishRun();
  }
  finishReview(false);
  syncEnglishMode();
  if (env_.appTraditional) env_.appTraditional = WritesSimplified(env_);
  else env_.settings->set(Setting::kTraditional, WritesSimplified(*env_.settings));
  showModeBadge();
  if (codePoint_) showCodePointInput();
  else if (!cangjieKeys_.empty()) showCangjie();
  else if (session_ && session_->isComposing()) session_->refresh();
}

void Controller::toggleMode() {
  if (fieldKind_ == FieldKind::kPassword) return;
  if (fieldLatin_) {
    exitFieldLatin();
    return;
  }
  if (game_.suspended()) {
    startChat(/*byKey=*/false, GameMode::Clock::now());
    return;
  }
  syncEnglishMode();
  if (!CanSwitchModes(*env_.settings)) {
    env_.shiftWalk.reset();
    return;
  }
  std::vector<InputMode> modes;
  if (ChineseOn(*env_.settings)) modes.push_back(InputMode::kChinese);
  if (env_.settings->flag(Setting::kEnglishMode)) modes.push_back(InputMode::kEnglish);
  if (env_.settings->flag(Setting::kJapanese)) modes.push_back(InputMode::kJapanese);
  if (CangjieOn(*env_.settings)) modes.push_back(InputMode::kCangjie);
  auto at = [](const std::vector<InputMode>& list, InputMode mode) { return std::ranges::find(list, mode) - list.begin(); };
  InputMode now = CurrentMode(env_);
  if (env_.shiftWalk && (!std::ranges::count(modes, env_.shiftWalk->first) || !std::ranges::count(modes, env_.shiftWalk->second))) {
    env_.shiftWalk.reset();
  }
  if (!env_.shiftWalk) {
    InputMode back = env_.typedIn != now ? env_.typedIn : env_.typedBefore;
    env_.shiftWalk = {now, back != now && std::ranges::count(modes, back) ? back : modes[(at(modes, now) + 1) % modes.size()]};
  }
  auto [start, first] = *env_.shiftWalk;
  std::vector<InputMode> walk = {start, first};
  for (InputMode mode : modes) {
    if (mode != start && mode != first) walk.push_back(mode);
  }
  InputMode target = walk[(at(walk, now) + 1) % walk.size()];
  commitForModeSwitch(target);
  setMode(target);
}

// MARK: Cross-Mode Switching (called by SessionHost)

bool Controller::switchToJapaneseWithKana(const std::string&, const std::string& rawKeys) {
  setMode(InputMode::kJapanese);
  ensureSession();
  return session_ && session_->applyConvertedKeys(rawKeys);
}

bool Controller::switchToChineseWithKeys(const std::string& keys) {
  setMode(InputMode::kChinese);
  ensureSession();
  return session_ && session_->applyConvertedKeys(keys);
}

// MARK: English Mode & Tab Recovery

void Controller::forgetEnglishRun() {
  spacedPrefix_.clear();
  englishRun_.clear();
  englishSnippetRun_.clear();
  englishHintReplaceable_ = false;
  englishHintSnippet_ = false;
  if (panel_ && !panel_->keyHint.empty()) hidePanel();
}

char Controller::trackEnglish(const KeyEvent& event) {
  char c = SingleCharacter(event);
  if (event.key == Key::kBackspace) {
    char deleted = 0;
    if (!englishRun_.empty()) {
      deleted = englishRun_.back();
      englishRun_.pop_back();
    }
    if (!englishSnippetRun_.empty()) {
      if (!deleted) deleted = englishSnippetRun_.back();
      englishSnippetRun_.pop_back();
    }
    return deleted;
  }
  if (!event.shift && !event.numpad &&
      (c == ' ' || (c >= 'a' && c <= 'z') || (c && session_ && session_->isEnglishRunKey(c)))) {
    englishRun_ += c;
  } else {
    englishRun_.clear();
  }
  if (event.key == Key::kCharacter && !event.numpad && c >= 0x21 && c <= 0x7E) {
    if (englishSnippetRun_.size() <= kMaxSnippetCodeBytes) englishSnippetRun_ += c;
  } else {
    englishSnippetRun_.clear();
  }
  return 0;
}

bool Controller::takeBackSpace(const KeyEvent& event) {
  char c = SingleCharacter(event);
  if (event.key != Key::kCharacter || env_.fullWidth || spacedPrefix_.size() >= 96 ||
      !env_.settings->flag(Setting::kCjkSpacing)) {
    spacedPrefix_.clear();
  } else if (c == '@' || (c == '/' && spacedPrefix_.ends_with(":/"))) {
    auto prefix = std::exchange(spacedPrefix_, "");
    auto before = client_.textBeforeCaret();
    if (before.ends_with(" " + prefix) &&
        CjkSpaced(prefix, before.substr(0, before.size() - prefix.size() - 1)).starts_with(' ')) {
      Composition replacement;
      replacement.text = prefix + c;
      replacement.caret = static_cast<uint32_t>(replacement.text.size());
      replacement.replaceBefore = replacement.caret;
      client_.setComposition(replacement);
      client_.insertText(replacement.text);
      forgetEnglishRun();
      recentText_.clear();
      return true;
    }
  } else if ((c > 0 && std::isalnum(static_cast<unsigned char>(c))) ||
             (c && std::string_view("._+-:").find(c) != std::string_view::npos) ||
             (c == '/' && spacedPrefix_.ends_with(':'))) {
    spacedPrefix_ += c;
  } else {
    spacedPrefix_.clear();
  }
  return false;
}

bool Controller::typeEnglish(const KeyEvent& event, bool undoesCapsLock) {
  if (!env_.fullWidth && !recentText_.empty() && event.key == Key::kCharacter &&
      SingleCharacter(event) && composedText(event.characters) != event.characters) {
    insertText(" ");
    if (client_.knowsTextBeforeCaret()) spacedPrefix_ = event.characters;
  } else if (!spacedPrefix_.empty() && takeBackSpace(event)) {
    return true;
  }
  recentText_.clear();
  if (typeFullWidth(SingleCharacter(event))) return true;
  if (event.key == Key::kTab && !event.shift && convertEnglishRun()) return true;
  rememberTypedKey(event);
  char deleted = trackEnglish(event);
  if (undoesCapsLock) insertText(event.characters);
  showEnglishHint(deleted);
  return undoesCapsLock;
}

std::optional<RunOffer> Controller::englishRunOffer() {
  if (env_.settings->flag(Setting::kTextSnippetsInEnglish) && !englishSnippetRun_.empty()) {
    if (const std::string* snippet = findTextSnippet(englishSnippetRun_)) {
      return RunOffer{InputMode::kEnglish, englishSnippetRun_, 0, *snippet, /*snippet=*/true};
    }
  }
  if (!env_.settings->flag(Setting::kEnglishToZhuyin) || !session_) return std::nullopt;
  return session_->offerFromEnglishRun(englishRun_);
}

void Controller::showEnglishHint(char deleted) {
  englishHintReplaceable_ = false;
  englishHintSnippet_ = false;
  std::optional<RunOffer> offer = englishRunOffer();
  if (!offer) {
    if (panel_ && !panel_->keyHint.empty()) hidePanel();
    return;
  }
  std::string typed = offer->keys + std::string(offer->spaces, ' ');
  std::string before = client_.textBeforeCaret();
  size_t shown = 0;
  if (before.ends_with(typed)) {
    shown = typed.size();
  } else if (deleted && before.ends_with(typed + deleted)) {
    shown = typed.size() + 1;
  } else if (!deleted && typed.size() > 1 && before.ends_with(typed.substr(0, typed.size() - 1))) {
    shown = typed.size() - 1;
  } else if (!deleted && offer->snippet && typed.size() == 1 && client_.knowsTextBeforeCaret() &&
             (before.empty() || !std::isalnum(static_cast<unsigned char>(before.back())))) {
    englishHintReplaceable_ = true;
    englishHintJapanese_ = false;
    englishHintSnippet_ = true;
    PanelContent content;
    content.columns = CandidatePager::Columns(*env_.settings);
    content.segments = {FormatSnippetPreview(offer->text)};
    content.doubtful = {false};
    content.caret = Utf16Length(content.segments[0]);
    content.showsProof = true;
    content.keyHint = env_.tabKeycap + " 展開";
    content.replacedText = typed;
    showPanel(content);
    return;
  }
  bool replaceable = shown && ((offer->mode != InputMode::kJapanese && !offer->snippet) || WordStarts(before, shown));
  if (!replaceable) {
    if (panel_ && !panel_->keyHint.empty()) hidePanel();
    return;
  }
  englishHintReplaceable_ = true;
  englishHintJapanese_ = !offer->snippet && offer->mode == InputMode::kJapanese;
  englishHintSnippet_ = offer->snippet;
  PanelContent content;
  content.columns = CandidatePager::Columns(*env_.settings);
  content.segments = {offer->snippet ? FormatSnippetPreview(offer->text) : offer->text};
  content.doubtful = {false};
  content.caret = Utf16Length(content.segments[0]);
  content.showsProof = true;
  content.keyHint = env_.tabKeycap + (offer->snippet ? " 展開" : " 轉換");
  content.replacedText = typed;
  showPanel(content);
}

bool Controller::convertEnglishRun() {
  std::optional<RunOffer> offer = englishRunOffer();
  englishRun_.clear();
  englishSnippetRun_.clear();
  englishHintReplaceable_ = false;
  englishHintSnippet_ = false;
  if (!offer) return false;
  std::string typed = offer->keys + std::string(offer->spaces, ' ');
  std::string before = client_.textBeforeCaret();
  if (!before.ends_with(typed) || ((offer->mode == InputMode::kJapanese || offer->snippet) && !WordStarts(before, typed.size()))) {
    return false;
  }
  if (offer->snippet) {
    Composition replacement;
    replacement.text = offer->text;
    replacement.caret = Utf16Length(offer->text);
    replacement.replaceBefore = Utf16Length(typed);
    client_.setComposition(replacement);
    insertText(offer->text);
    rememberCommitted(offer->text);
    hidePanel();
    return true;
  }
  replacing_ = static_cast<uint32_t>(typed.size());
  if (offer->mode == InputMode::kJapanese) {
    setMode(InputMode::kJapanese);
    backToEnglish_ = !env_.settings->flag(Setting::kTabSwitchesMode);
    ensureSession();
    return session_ && session_->applyEnglishRun(*offer);
  }
  env_.englishMode = false;
  backToEnglish_ = !env_.settings->flag(Setting::kTabSwitchesMode);
  ensureSession();
  bool ok = session_ && session_->applyEnglishRun(*offer);
  showModeBadge();
  return ok;
}

bool Controller::willHandleTab(bool shift) const {
  if (fieldKind_ == FieldKind::kPassword || fieldLatin_ || game_.suspended()) return false;
  if (lookup_ || symbolKeyboard_ || codePoint_) return true;
  if (!env_.lm) return false;
  const bool inEnglish = EnglishModeActive(env_) &&
                         (isComposing() || env_.systemSwitch || SwitchesMode(*env_.settings, Setting::kShiftToggle) ||
                          SwitchesMode(*env_.settings, Setting::kCapsLockToggle));
  if (inEnglish) {
    if (!shift && englishHintReplaceable_ && englishHintSnippet_) return true;
    return !shift && englishHintReplaceable_ && env_.settings->flag(Setting::kEnglishToZhuyin) &&
           (englishHintJapanese_ || (ChineseOn(*env_.settings) && session_ && session_->hasToneKeyInEnglishRun(englishRun_)));
  }
  if (!shift && session_ && session_->activeCompositionSnippet()) return true;
  return session_ && session_->willHandleTab(shift);
}

}  // namespace ProjectKey
