// Thin input-method shell shared by every platform: handles system/hardware concerns
// (FieldKind, GameMode, Dictation, SymbolKeyboard, PhraseLookup, CommitReview, mode switching,
// SimplifiedClient) and routes all language-specific composition, candidate selection, and display
// to one of three independent sessions: ZhuyinSession, PinyinSession, or JapaneseSession.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller/CodePointInput.h"
#include "controller/CommitReview.h"
#include "controller/DictationController.h"
#include "controller/Environment.h"
#include "controller/GameMode.h"
#include "controller/IInputSession.h"
#include "controller/PhraseLookup.h"
#include "controller/SymbolKeyboardController.h"
#include "controller/shared/CandidatePager.h"
#include "engines/Composer.h"

namespace ProjectKey {

// The layout Setting::kKeyboardLayout names; 大千 for a value it does not know.
const Formosa::Mandarin::BopomofoKeyboardLayout* KeyboardLayout(int value);

class Controller : private SessionHost {
 public:
  Controller(Environment& environment, Client& client, bool personal = true);
  ~Controller() override;

  bool handleKey(const KeyEvent& event);
  bool resumeZhuyin(const std::string& initial, char next, bool replaceInitial);
  bool willHandleTab(bool shift) const;
  void handleShift(bool down, ShiftKey key = ShiftKey::kEither, GameMode::Clock::time_point now = GameMode::Clock::now());
  void setCapsLock(bool on) { env_.capsLock = on; }
  void handleCapsLock(std::optional<bool> on = std::nullopt);
  void setOpen(bool open);
  void handleOtherModifier();

  void dictationKey(bool down, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  void dictationUnavailable(bool loading);
  void dictationTick(float level, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  bool previewsDictation() const;
  void previewDictation(const std::string& text);
  bool dictationPreviewEnded();
  void insertDictation(const std::string& text);
  void dictationFailed();

  void toggleMode();
  bool setJapaneseMode(bool japanese);
  void toggleFullWidth();
  void toggleSimplified();
  void deactivate();
  // 螢幕鍵盤 types text the app takes as it is: what is composed or under review goes in first.
  void yieldToDirectText() {
    if (isComposing() || reviewing()) deactivate();
  }

  bool handleReviewableCommit(const KeyEvent& event);
  void chooseReviewableCommit(int index);
  std::string reviewText() const;
  bool reviewReady() const { return review_ && !review_->showing() && !review_->expired(CommitReview::Clock::now()); }
  bool reviewing() const { return review_ && review_->showing(); }
  size_t reviewStart() const { return review_->start(); }
  bool reviewKey(const KeyEvent& event, std::string& replacement);
  void finishReview(bool applied);

  void setPersonalEnabled(bool enabled);
  bool personalEnabled() const { return personal_; }
  using FieldKind = ProjectKey::FieldKind;
  void setFieldKind(FieldKind kind);
  FieldKind fieldKind() const { return fieldKind_; }
  bool fieldDirect() const { return fieldKind_ == FieldKind::kPassword || fieldLatin_; }
  void setProfile(Composer::Profile profile);
  Composer::Profile profile() const override { return profile_; }
  void setApp(std::string app, bool game = false) {
    app_ = std::move(app);
    game_.setApp(app_, game);
    game_.refresh(*env_.settings, /*managesKeyboard=*/false);
  }
  GameState gameState() const { return game_.state(); }
  void toggleGameMode();
  void showMode(bool managesKeyboard = false);
  void reset();

  void setDeferredRerank(bool deferred);
  bool pollRefine() { return session_ && session_->pollRefine(); }
  void requireSettledRefine(bool incremental = false) {
    requireSettledRefine_ = true;
    incrementalRefine_ = incremental;
  }
  bool canRefine() const { return !codePoint_ && session_ && session_->canRefine(); }
  bool refinePending() const { return session_ && session_->refinePending(); }
  void refine(bool synchronous = false) {
    if (!codePoint_ && session_) session_->refine(synchronous);
  }
  void refineAfterKey() {
    if (!codePoint_ && session_) session_->refineAfterKey();
  }
  uint64_t prefixTicket() const { return session_ ? session_->prefixTicket() : 0; }
  bool refining() const { return session_ && session_->refining(); }
  void dropRefine() { if (session_) session_->dropRefine(); }

  bool isComposing() const {
    return lookup_.has_value() || codePoint_.has_value() || !cangjieKeys_.empty() || (session_ && session_->isComposing());
  }
  bool isTypingSyllable() const { return session_ && session_->isTypingSyllable(); }
  std::string typingReading() const { return session_ ? session_->typingReading() : std::string{}; }
  bool englishMode() const { return fieldKind_ == FieldKind::kPassword || fieldLatin_ || EnglishModeActive(env_); }
  const std::optional<PanelContent>& panel() const override { return panel_; }
  const std::vector<std::string>& candidates() const;
  void choose(int index);
  void chooseAndCommit(int index);
  std::vector<std::string> nextWordPredictions(const std::string& textBefore, size_t maxCount = 16) const;
  void clickCandidate(int row, int index);
  void toggleGrid();

  void setSymbolKeyboardSupported(bool supported) { symbolKeyboardSupported_ = supported; }
  bool isSymbolKeyboardOpen() const override { return symbolKeyboard_.has_value(); }
  void clickSymbolTab(int tab);
  void clickSymbolSlot(int slot);
  void toggleSymbolPin();
  void nextSymbolTab(bool backwards = false);
  void confirmSymbolSelection();
  void closeSymbolKeyboard();
  bool scrollCandidates(int rows);

  static constexpr int kExpandedRows = 5;

 private:
  // SessionHost implementation.
  Environment& env() override { return env_; }
  const Environment& env() const override { return env_; }
  Client& client() override { return client_; }
  bool personal() const override { return personal_; }
  bool deferRerank() const override { return deferRerank_; }
  bool requireSettledRefine() const override { return requireSettledRefine_; }
  bool incrementalRefine() const override { return incrementalRefine_; }
  std::optional<std::chrono::steady_clock::time_point> keyDeadline() const override { return keyDeadline_; }

  void insertText(const std::string& text) override;
  std::string composedText(const std::string& text) const override;
  void sendComposed(const std::string& text) override;
  void rememberCommitted(const std::string& text) override;
  void learn(const std::string& committed) override;
  bool typeFullWidth(char c) override;
  void rememberTypedKey(const KeyEvent& event) override;

  const std::string& recentText() const override { return recentText_; }
  void setRecentText(std::string text, bool boundaryOnly = false) override {
    recentText_ = std::move(text);
    boundaryOnly_ = boundaryOnly;
  }
  void clearRecentText() override { recentText_.clear(); }
  bool boundaryOnly() const override { return boundaryOnly_; }
  void setSpacedPrefix(std::string prefix) override { spacedPrefix_ = std::move(prefix); }

  uint32_t replacing() const override { return replacing_; }
  void setReplacing(uint32_t n) override { replacing_ = n; }
  uint32_t takeReplacing() override { return std::exchange(replacing_, 0); }

  void showPanel(PanelContent content, bool sameComposition = false) override;
  void hidePanel() override;
  bool symbolKeyboardSupported() const override { return symbolKeyboardSupported_; }
  void openSymbolKeyboard() override;
  void showSymbolKeyboard() override;
  bool isLookupOpen() const override { return lookup_.has_value(); }
  bool isCodePointOpen() const override { return codePoint_.has_value(); }
  void openCodePointInput(CodePointInput::Encoding encoding) override;
  const std::string* findTextSnippet(std::string_view code) const override;

  bool captureReview() const override { return captureReview_; }
  bool startCommitReview(const std::string& text, const std::string& sent,
                         const std::vector<Segment>& segments) override;

  bool isActiveSession(const IInputSession* session) const override { return session_.get() == session; }
  void setMode(InputMode mode) override;
  bool loadJapanese(bool pairs) override;
  bool switchToJapaneseWithKana(const std::string& kana, const std::string& rawKeys) override;
  bool switchToChineseWithKeys(const std::string& keys) override;
  bool handleReenteredKey(const KeyEvent& event) override { return handleKeyEvent(event); }

  // Shell internal helpers.
  SessionKind desiredSessionKind() const;
  void ensureSession();
  void prepareSession();
  void syncEnglishMode();
  bool normalizeKey(KeyEvent& event);
  bool handleKeyEvent(const KeyEvent& original);
  void commit(std::string_view suffix = {}, bool recoverEnglish = false);
  void commitForModeSwitch(InputMode target);
  bool canReviewCommit() const;
  bool privateJapanese() const;
  void clearTransientState();
  void flushDictation();
  TypingStats* stats();

  bool lookupKey(const KeyEvent& event);
  void endLookup();
  void showCodePointInput();
  void closeCodePointInput();
  bool codePointKey(const KeyEvent& original);
  bool handleCangjie(const KeyEvent& event);
  bool handleCangjieIdle(const KeyEvent& event);
  void showCangjie();
  void pickCangjie(int index);
  void endCangjie(bool send);
  bool symbolKeyboardKey(const KeyEvent& event);
  void applySymbolKeyboardAction(SymbolKeyboardController::Action action, const std::string& committed);

  // ModeSwitch.cpp
  void forgetEnglishRun();
  bool typeEnglish(const KeyEvent& event, bool undoesCapsLock);
  bool takeBackSpace(const KeyEvent& event);
  char trackEnglish(const KeyEvent& event);
  std::optional<RunOffer> englishRunOffer();
  void showEnglishHint(char deleted);
  bool convertEnglishRun();
  void switchMode(bool english);
  InputMode modeBeforeEnglish() const;
  void exitFieldLatin();
  void startChat(bool byKey, GameMode::Clock::time_point now);
  void endChat(bool wrongKey);
  void restoreModeBeforeChat();
  void showModeBadge();

  Environment& env_;
  bool personal_;
  FieldKind fieldKind_ = FieldKind::kNormal;
  bool fieldLatin_ = false;
  bool fieldRestoreEnglish_ = false;
  Composer::Profile profile_ = Composer::Profile::kDefault;
  bool deferRerank_ = false;
  bool requireSettledRefine_ = false;
  bool incrementalRefine_ = false;
  std::optional<std::chrono::steady_clock::time_point> keyDeadline_;
  std::string app_;
  GameMode game_;
  SimplifiedClient output_;
  Client& client_;
  DictationController dictation_;
  std::string dictated_;
  std::shared_ptr<IInputSession> session_;
  std::optional<CommitReview> review_;
  bool captureReview_ = false;
  std::optional<PhraseLookup> lookup_;
  std::optional<CodePointInput> codePoint_;
  std::string cangjieKeys_;
  int cangjieSetting_ = 0;
  CandidatePager cangjiePager_;
  std::optional<SymbolKeyboardController> symbolKeyboard_;
  uint64_t symbolTableProblemVersion_ = 0;
  bool symbolKeyboardSupported_ = true;

  bool shiftAlone_ = false;
  GameMode::Clock::time_point shiftDown_;
  std::string englishRun_;
  std::string englishSnippetRun_;
  std::string spacedPrefix_;
  bool englishHintReplaceable_ = false;
  bool englishHintJapanese_ = false;
  bool englishHintSnippet_ = false;
  bool backToEnglish_ = false;
  uint32_t replacing_ = 0;
  std::string recentText_;
  bool boundaryOnly_ = false;
  std::optional<PanelContent> panel_;
};

}  // namespace ProjectKey
