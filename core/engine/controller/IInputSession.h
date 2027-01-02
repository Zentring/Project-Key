// Language-neutral session contract between the thin Controller shell and the
// three independent IME sessions: ZhuyinSession, PinyinSession, JapaneseSession.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/Client.h"
#include "controller/CodePointInput.h"
#include "controller/Environment.h"
#include "model/LatticeDecoder.h"

namespace ProjectKey {

enum class SessionKind { kNone, kZhuyin, kPinyin, kJapanese };

// What Tab turns an English run into (from English mode back into Zhuyin, Pinyin, or Japanese).
struct RunOffer {
  InputMode mode = InputMode::kChinese;
  std::string keys;
  size_t spaces = 0;
  std::string text;
  bool snippet = false;
};

// What Tab turns a live composition into (between Zhuyin, English, and Japanese).
struct CrossModeOffer {
  InputMode mode = InputMode::kEnglish;
  std::string text;
  std::string keys;
};

class IInputSession;

// Narrow callback interface provided by the Controller shell to the active IInputSession.
class SessionHost {
 public:
  virtual ~SessionHost() = default;

  virtual Environment& env() = 0;
  virtual const Environment& env() const = 0;
  virtual Client& client() = 0;
  virtual bool personal() const = 0;
  virtual DecodeProfile profile() const = 0;
  virtual bool deferRerank() const = 0;
  virtual bool requireSettledRefine() const = 0;
  virtual bool incrementalRefine() const = 0;
  virtual std::optional<std::chrono::steady_clock::time_point> keyDeadline() const = 0;

  // Text output, CJK spacing, learning, and recent-text history.
  virtual void insertText(const std::string& text) = 0;
  virtual std::string composedText(const std::string& text) const = 0;
  virtual void sendComposed(const std::string& text) = 0;
  virtual void rememberCommitted(const std::string& text) = 0;
  virtual void learn(const std::string& committed) = 0;
  virtual bool typeFullWidth(char c) = 0;
  virtual void rememberTypedKey(const KeyEvent& event) = 0;

  virtual const std::string& recentText() const = 0;
  virtual void setRecentText(std::string text, bool boundaryOnly = false) = 0;
  virtual void clearRecentText() = 0;
  virtual bool boundaryOnly() const = 0;
  virtual void setSpacedPrefix(std::string prefix) = 0;

  virtual uint32_t replacing() const = 0;
  virtual void setReplacing(uint32_t n) = 0;
  virtual uint32_t takeReplacing() = 0;

  // Panel & overlays managed by shell.
  virtual void showPanel(PanelContent content, bool sameComposition = false) = 0;
  virtual void hidePanel() = 0;
  virtual const std::optional<PanelContent>& panel() const = 0;
  virtual bool isSymbolKeyboardOpen() const = 0;
  virtual bool symbolKeyboardSupported() const = 0;
  virtual void openSymbolKeyboard() = 0;
  virtual void showSymbolKeyboard() = 0;
  virtual bool isLookupOpen() const = 0;
  virtual bool isCodePointOpen() const = 0;
  virtual void openCodePointInput(CodePointInput::Encoding encoding) = 0;
  virtual const std::string* findTextSnippet(std::string_view code) const = 0;

  // Commit review (Zhuyin post-commit reconversion).
  virtual bool captureReview() const = 0;
  virtual bool startCommitReview(const std::string& text, const std::string& sent,
                                 const std::vector<Segment>& segments) = 0;

  // Mode switches and cross-mode conversion helpers.
  virtual bool isActiveSession(const IInputSession* session) const = 0;
  virtual void setMode(InputMode mode) = 0;
  virtual bool loadJapanese(bool pairs) = 0;
  virtual bool switchToJapaneseWithKana(const std::string& kana, const std::string& rawKeys) = 0;
  virtual bool switchToChineseWithKeys(const std::string& keys) = 0;
  virtual bool handleReenteredKey(const KeyEvent& event) = 0;
};

// Pure polymorphic interface implemented independently by ZhuyinSession, PinyinSession, and JapaneseSession.
class IInputSession {
 public:
  virtual ~IInputSession() = default;

  virtual SessionKind kind() const = 0;

  // Synchronizes internal engine/composer with current Environment settings & phrase files.
  // Returns an optional user-facing notice (e.g. phrases.txt parse problem) when reloaded.
  virtual std::string syncConfig() = 0;
  virtual void onPersonalChanged(bool personal) = 0;
  virtual void setProfile(DecodeProfile profile) = 0;
  virtual void setDeferredRerank(bool deferred) = 0;

  // State queries.
  virtual bool isComposing() const = 0;
  virtual bool isChoosing() const = 0;
  virtual bool isTypingSyllable() const = 0;
  virtual std::string typingReading() const = 0;
  virtual const std::vector<std::string>& candidates() const = 0;
  virtual bool willHandleTab(bool shift) const = 0;
  virtual bool canReviewCommit() const { return false; }
  virtual bool allowsControlPunctuation(char key) const = 0;
  virtual bool acceptsDeadKey(char deadAscii) const = 0;
  virtual bool handlesShiftSpaceFullWidth() const { return true; }
  virtual bool isPrivateMode() const { return false; }

  // Key and mouse/touch handling.
  virtual void beginKeyStep() {}
  virtual void clearLeadingCapital() {}
  virtual void normalizeKey(KeyEvent& event) { (void)event; }
  virtual bool handleKey(const KeyEvent& event, const KeyEvent& original) = 0;
  virtual void clickCandidate(int row, int index) = 0;
  virtual void toggleGrid() = 0;
  virtual bool scrollCandidates(int rows) = 0;
  virtual void choose(int index) = 0;
  virtual void chooseAndCommit(int index) = 0;

  // Shell-initiated actions while composing.
  virtual bool insertSymbolLiteral(const std::string& committed) = 0;
  virtual bool insertHostLiteral(const std::string& committed) { return insertSymbolLiteral(committed); }
  virtual bool openEmojiList() = 0;
  virtual void dropSymbolListForOverlay() {}
  virtual bool composePreviewForCodePoint(Composition& composition, std::string& sentenceOut,
                                          uint32_t& sentenceCaretOut) const {
    (void)composition;
    (void)sentenceOut;
    (void)sentenceCaretOut;
    return false;
  }
  virtual const std::string* activeCompositionSnippet() const { return nullptr; }
  virtual bool expandCompositionSnippet() { return false; }
  virtual void toggleProofAndRefresh() {}
  virtual bool resumeZhuyin(const std::string&, char, bool) { return false; }
  virtual void showSymbolKeyboardProof(PanelContent& content) const { (void)content; }

  // Commit, reset, and lifecycle.
  virtual void commit(std::string_view suffix = {}, bool recoverEnglish = false) = 0;
  virtual void reset() = 0;
  virtual void refresh() = 0;
  virtual void clearTransientState() = 0;

  // Deferred & background sentence reranking.
  virtual bool canRefine() const = 0;
  virtual bool refinePending() const = 0;
  virtual void refine(bool synchronous = false) = 0;
  virtual void refineAfterKey() = 0;
  virtual bool pollRefine() = 0;
  virtual uint64_t prefixTicket() const = 0;
  virtual bool refining() const = 0;
  virtual void dropRefine() = 0;

  // English-mode key tracking & Tab recovery support.
  virtual bool isEnglishRunKey(char c) const = 0;
  virtual std::optional<RunOffer> offerFromEnglishRun(const std::string& englishRun) = 0;
  virtual bool applyEnglishRun(const RunOffer& offer) = 0;
  virtual bool hasToneKeyInEnglishRun(const std::string& englishRun) const = 0;
  virtual bool applyConvertedKeys(const std::string& keys) = 0;
};

}  // namespace ProjectKey
