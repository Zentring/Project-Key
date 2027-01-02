// Independent Zhuyin (Bopomofo) IME session.
// Owns ZhuyinComposer, BoBan mode, inline mixed English/number handling, reading correction
// (Shift+Enter), post-commit review eligibility, Zhuyin punctuation, and background reranking.
// Zero dependencies on Pinyin or Japanese session logic.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller/IInputSession.h"
#include "controller/shared/CandidatePager.h"
#include "controller/shared/RefineSlot.h"
#include "engines/zhuyin/ZhuyinComposer.h"

namespace ProjectKey {

class ZhuyinSession final : public IInputSession {
 public:
  explicit ZhuyinSession(SessionHost& host);
  ~ZhuyinSession() override;

  SessionKind kind() const override { return SessionKind::kZhuyin; }

  std::string syncConfig() override;
  void onPersonalChanged(bool personal) override;
  void setProfile(DecodeProfile profile) override;
  void setDeferredRerank(bool deferred) override;

  bool isComposing() const override { return composer_ && !composer_->isEmpty(); }
  bool isChoosing() const override { return choosing_; }
  bool isTypingSyllable() const override { return composer_ && composer_->hasPendingReading(); }
  std::string typingReading() const override {
    return composer_ ? composer_->pendingReading() + composer_->shownReading() : std::string{};
  }
  const std::vector<std::string>& candidates() const override { return pager_.candidates; }
  bool willHandleTab(bool shift) const override;
  bool canReviewCommit() const override;
  bool allowsControlPunctuation(char key) const override;
  bool acceptsDeadKey(char deadAscii) const override { return deadAscii == '~' || deadAscii == '`' || deadAscii == '^'; }

  bool handleKey(const KeyEvent& event, const KeyEvent& original) override;
  void clickCandidate(int row, int index) override;
  void toggleGrid() override;
  bool scrollCandidates(int rows) override;
  void choose(int index) override;
  void chooseAndCommit(int index) override;

  bool insertSymbolLiteral(const std::string& committed) override;
  bool insertHostLiteral(const std::string& committed) override;
  bool openEmojiList() override;
  void dropSymbolListForOverlay() override {
    dropSymbolList();
    choosing_ = false;
  }
  bool composePreviewForCodePoint(Composition& composition, std::string& sentenceOut,
                                  uint32_t& sentenceCaretOut) const override;
  const std::string* activeCompositionSnippet() const override;
  bool expandCompositionSnippet() override;
  void toggleProofAndRefresh() override;
  bool resumeZhuyin(const std::string& initial, char next, bool replaceInitial) override;
  void showSymbolKeyboardProof(PanelContent& content) const override;

  void commit(std::string_view suffix = {}, bool recoverEnglish = false) override;
  void reset() override;
  void refresh() override;
  void clearTransientState() override;

  bool canRefine() const override { return !choosing_ && refinePending(); }
  bool refinePending() const override { return composer_ && composer_->refinePending(); }
  void refine(bool synchronous = false) override;
  void refineAfterKey() override;
  bool pollRefine() override;
  uint64_t prefixTicket() const override;
  bool refining() const override;
  void dropRefine() override;

  bool isEnglishRunKey(char c) const override;
  std::optional<RunOffer> offerFromEnglishRun(const std::string& englishRun) override;
  bool applyEnglishRun(const RunOffer& offer) override;
  bool hasToneKeyInEnglishRun(const std::string& englishRun) const override;
  bool applyConvertedKeys(const std::string& keys) override;

  // Called by Controller before handleKey for key-level number tracking & leading capital reset on mode switch.
  void beginKeyStep() override;
  void clearLeadingCapital() override { capital_ = 0; }

 private:
  enum ProofMode { kProofAlways = 0, kProofWhenDoubtful = 1, kProofOff = 2 };
  enum class NumberKey { kNone, kDigit, kPoint };

  struct Spec {
    bool personal = true;
    bool abbreviated = false;
    bool omitTones = false;
    bool requireTone = false;
    bool fuzzy = false;
    bool rememberChoices = false;
    bool openWord = false;
    bool zhuyinToEnglish = false;
    bool englishPhraseFirst = false;
    bool mixedInput = true;
    bool zhuyinKeys = false;
    bool boBan = false;
    int keyboardLayout = 0;
    unsigned models = 0;
    uint64_t userPhrasesVersion = 0;
    bool operator==(const Spec&) const = default;
  };

  struct PinnedRow {
    size_t start = 0;
    size_t length = 0;
    int columns = 0;
    std::string reading;
    std::vector<std::string> words;
    std::string page;
  };

  struct OriginalGrid {
    std::vector<std::string> words;
    int selection = 0;
    int firstRow = 0;
    bool expanded = false;
    std::string notice;
  };

  struct MarkedText {
    std::u16string text;
    uint32_t caret = 0;
    std::u16string pending;
    uint32_t openUnits = 0;
    uint32_t openGrowth = 0;
    bool hasActive = false;
    uint32_t activeStart = 0;
    uint32_t activeLength = 0;
  };

  struct SyllableSelection {
    uint32_t start = 0;
    uint32_t length = 0;
    bool canAddWord = false;
  };

  struct TypingRow {
    std::vector<std::string> words;
    int guess = -1;
    std::string page;
  };

  bool boBan() const { return host_.env().settings->flag(Setting::kBoBan); }
  bool progressiveTouch() const { return host_.env().candidatesAlwaysOpen && !boBan(); }
  int columns() const;
  Setting proofKey() const;
  ProofMode proofMode() const;
  bool proofVisible() const;

  std::unique_ptr<ZhuyinComposer> makeComposerInstance(bool scratch = false) const;
  ZhuyinComposer& scratchComposer();
  void dropScratch();

  bool defersRefine(const KeyEvent& event) const;
  void settleBeforeKey(const KeyEvent& event);
  bool settleRefine();
  bool submitRefine();
  void onRefineReady(RefineCoordinator::Apply apply);
  void showRefined(const std::vector<Segment>& shown);

  void trackZhuyin(const KeyEvent& event);
  std::vector<std::pair<std::string, std::string>> englishTyped();
  std::optional<std::string> englishOf(const std::string& typed) const;
  bool offersJapanese() const;
  std::optional<CrossModeOffer> compositionOffer();
  bool convertComposition();

  bool handleComposing(const KeyEvent& event);
  bool spacesEnglish() const;
  bool composingSpace(bool empty);
  bool composingDown();
  bool composingReturn();
  bool composingBackspace();
  bool moveCursor(const KeyEvent& event, bool extending);
  bool typeCharacter(const KeyEvent& event, bool empty);
  bool typeIntoComposition(const KeyEvent& event, char& key, bool empty);
  void beginComposition();
  void typeReading(char key, char altKey = 0, float altPenalty = 0.0f);
  bool typePunctuation(char& key, bool control, bool empty);
  void finishMark(bool alone);
  bool startsNumber(const KeyEvent& event, char key) const;
  bool typeItself(const KeyEvent& event, char key, bool empty);

  bool handleChoosing(const KeyEvent& event);
  void closeCorrection();
  void pickCorrection(int index);
  bool handleCorrection(const KeyEvent& event);
  size_t defaultSegment() const;
  std::optional<size_t> shownSegment() const;
  size_t lastWordStart() const;
  std::optional<size_t> openSegment() const;
  std::optional<size_t> segmentBeforeCursor() const;
  bool choosesFromEnd(size_t start) const;
  bool keepPinnedRow(const Segment& segment) const;
  std::optional<size_t> doubtfulAfter(size_t start, bool backwards) const;
  std::optional<Segment> activeSegment() const;
  bool buildProgressiveCandidates(std::vector<std::string>& out, int* readingIndex);
  void commitProgressivePrefix(size_t count, const std::string& text, const std::string& learnChunk);
  std::vector<std::string> choicesFor(const Segment& segment, int* readingIndex) const;
  std::vector<std::string> passiveRow(const Segment& segment, std::vector<std::string>& all) const;
  TypingRow typingRow(size_t start);
  void fillTypingRow(PanelContent& panel, const TypingRow& row) const;
  void openListAt(size_t start, bool render, const std::string& promoted = "", size_t end = SIZE_MAX);
  void startChoosingAt(size_t start, bool render = true, const std::string& promoted = {});
  void startChoosingAtNext();
  void pick(int index, bool moveOn = true);
  void chooseFor(const Segment& segment, int index);
  void pickFromTypingRow(int index);

  bool openSymbolList(const std::string& reading);
  void dropSymbolList();
  bool addSelectedWord();
  void excludeSelected();
  void forgetSelectedLearned();
  void promoteSelected();
  void undoLastLine(const std::string& path, const std::string& line);

  MarkedText markText(std::optional<size_t> typing, PanelContent& proof, std::u16string* learning = nullptr) const;
  std::string shownText(std::string* learning = nullptr) const;
  std::optional<SyllableSelection> selectedSyllables() const;
  std::optional<PanelContent> conversionHint(const std::string& shown);
  void describeChoice(PanelContent& content);

  void commitSentence();
  void commitText(const std::string& text, std::string learning);

  SessionHost& host_;
  std::unique_ptr<ZhuyinComposer> composer_;
  Spec spec_;
  RefineSlot refine_;
  CandidatePager pager_;

  bool choosing_ = false;
  std::vector<ZhuyinComposer::Correction> corrections_;
  OriginalGrid originalGrid_;
  size_t activeStart_ = 0;
  size_t activeEnd_ = SIZE_MAX;
  int readingIndex_ = -1;
  size_t progressiveFullSpan_ = 0;
  int progressivePrefixIndex_ = -1;
  size_t progressivePrefixSpan_ = 0;
  bool cursorMoved_ = false;
  bool typed_ = false;
  bool sameComposition_ = false;
  std::optional<size_t> rowSegment_;
  std::optional<PinnedRow> pinnedRow_;
  std::optional<size_t> selectAnchor_;

  std::string zhuyinKeys_;
  bool zhuyinEdited_ = false;
  char capital_ = 0;
  NumberKey lastKey_ = NumberKey::kNone;
  NumberKey thisKey_ = NumberKey::kNone;

  std::unique_ptr<ZhuyinComposer> scratch_;
  std::string scratchKeys_;
  std::vector<std::pair<std::string, std::string>> scratchWords_;
  std::pair<uint64_t, uint64_t> scratchLearned_{};

  std::string symbolReading_;
  std::string emojiGroups_;
  bool excludeConfirm_ = false;
  std::string notice_;
  std::string toast_;
  bool toastHintShown_ = false;
  std::string undoLine_;
  std::string undoPath_;
  std::string pendingLearn_;
};

}  // namespace ProjectKey
