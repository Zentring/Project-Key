// Independent Japanese IME session (romaji / Zhuyin-kana / JIS kana).
// Owns JapaneseComposer, bunsetsu conversion, F6-F10 form conversion, Shift+Tab completion,
// Shift+Backspace reconversion, and Japanese candidate UI — zero coupling to Zhuyin or Pinyin.
#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller/IInputSession.h"
#include "controller/shared/CandidatePager.h"
#include "engines/japanese/JapaneseComposer.h"

namespace ProjectKey {

class JapaneseSession final : public IInputSession {
 public:
  explicit JapaneseSession(SessionHost& host);
  ~JapaneseSession() override = default;

  SessionKind kind() const override { return SessionKind::kJapanese; }

  std::string syncConfig() override;
  void onPersonalChanged(bool personal) override;
  void setProfile(DecodeProfile profile) override;
  void setDeferredRerank(bool) override {}

  bool isComposing() const override { return composer_ && !composer_->isEmpty(); }
  bool isChoosing() const override { return choosing_; }
  bool isTypingSyllable() const override { return false; }
  std::string typingReading() const override { return {}; }
  const std::vector<std::string>& candidates() const override { return pager_.candidates; }
  bool willHandleTab(bool shift) const override;
  bool allowsControlPunctuation(char) const override { return false; }
  bool acceptsDeadKey(char deadAscii) const override { return deadAscii == '~' && japaneseMode_ != 3; }
  bool handlesShiftSpaceFullWidth() const override { return !choosing_; }
  bool isPrivateMode() const override;

  void beginKeyStep() override {
    if (!choosing_) {
      notice_.clear();
      toast_.clear();
      toastHintShown_ = false;
    }
  }
  bool handleKey(const KeyEvent& event, const KeyEvent& original) override;
  void clickCandidate(int row, int index) override;
  void toggleGrid() override;
  bool scrollCandidates(int rows) override;
  void choose(int index) override;
  void chooseAndCommit(int index) override;

  bool insertSymbolLiteral(const std::string& committed) override;
  bool openEmojiList() override;
  void dropSymbolListForOverlay() override {
    dropSymbolList();
    choosing_ = false;
  }
  bool composePreviewForCodePoint(Composition& composition, std::string& sentenceOut,
                                  uint32_t& sentenceCaretOut) const override;
  void toggleProofAndRefresh() override;
  void showSymbolKeyboardProof(PanelContent& content) const override;

  void commit(std::string_view suffix = {}, bool recoverEnglish = false) override;
  void reset() override;
  void refresh() override;
  void clearTransientState() override;

  bool canRefine() const override { return false; }
  bool refinePending() const override { return false; }
  void refine(bool = false) override {}
  void refineAfterKey() override {}
  bool pollRefine() override { return false; }
  uint64_t prefixTicket() const override { return 0; }
  bool refining() const override { return false; }
  void dropRefine() override {}

  bool isEnglishRunKey(char c) const override;
  std::optional<RunOffer> offerFromEnglishRun(const std::string& englishRun) override;
  bool applyEnglishRun(const RunOffer& offer) override;
  bool hasToneKeyInEnglishRun(const std::string&) const override { return false; }
  bool applyConvertedKeys(const std::string& keys) override;

  // Called by Controller::switchToJapaneseWithKana when Tab converts English/Zhuyin romaji to Japanese.
  void insertConvertedKana(const std::string& kana, const std::string& rawKeys);

 private:
  enum ProofMode { kProofAlways = 0, kProofWhenDoubtful = 1, kProofOff = 2 };

  struct Spec {
    bool personal = true;
    bool rememberChoices = false;
    int japanese = 0;
    bool traditional = false;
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

  struct MarkedText {
    std::u16string text;
    uint32_t caret = 0;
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

  Setting proofKey() const;
  ProofMode proofMode() const;
  bool proofVisible() const;
  int columns() const;
  bool keepsTones() const;
  IComposer& mandarinScratch();
  void dropMandarin();
  void trackKeys(const KeyEvent& event);
  std::optional<CrossModeOffer> compositionOffer();
  bool convertComposition();

  bool reconvertJapanese();
  bool handleKanaForm(const KeyEvent& event);
  bool handleComposing(const KeyEvent& event);
  bool handleChoosing(const KeyEvent& event);
  bool handleJapaneseConversion(const KeyEvent& event);
  bool composingSpace(bool empty);
  bool composingDown();
  bool composingReturn();
  bool composingBackspace();
  bool moveCursor(const KeyEvent& event, bool extending);
  bool typeCharacter(const KeyEvent& event, bool empty);
  bool typeIntoComposition(const KeyEvent& event, char& key, bool empty);
  bool typePunctuation(char& key, bool control, bool empty);
  bool typeItself(const KeyEvent& event, char key, bool empty);

  size_t defaultSegment() const;
  std::optional<size_t> segmentBeforeCursor() const;
  bool choosesFromEnd(size_t start) const;
  bool keepPinnedRow(const Segment& segment) const;
  std::optional<Segment> activeSegment() const;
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
  std::optional<size_t> doubtfulAfter(size_t start, bool backwards) const;
  std::optional<SyllableSelection> selectedSyllables() const;

  MarkedText markText(std::optional<size_t> typing, PanelContent& proof) const;
  std::optional<PanelContent> conversionHint(const std::string& shown);
  void describeChoice(PanelContent& content);
  void rememberCommittedText(const std::string& text);
  void commitText(const std::string& text);

  SessionHost& host_;
  std::unique_ptr<JapaneseComposer> composer_;
  Spec spec_;
  int japaneseMode_ = 0;

  CandidatePager pager_;
  bool choosing_ = false;
  size_t activeStart_ = 0;
  size_t activeEnd_ = SIZE_MAX;
  int readingIndex_ = -1;
  bool cursorMoved_ = false;
  bool typed_ = false;
  std::optional<size_t> rowSegment_;
  std::optional<PinnedRow> pinnedRow_;
  std::optional<size_t> selectAnchor_;

  std::string kanaForm_;
  std::string lastJapaneseText_;
  std::string lastJapaneseKana_;

  std::string zhuyinKeys_;
  bool zhuyinEdited_ = false;
  std::unique_ptr<IComposer> mandarin_;
  std::pair<uint64_t, uint64_t> mandarinLearned_{};

  std::string symbolReading_;
  std::string emojiGroups_;
  bool excludeConfirm_ = false;
  std::string notice_;
  std::string toast_;
  bool toastHintShown_ = false;
  std::string undoLine_;
  std::string undoPath_;
};

}  // namespace ProjectKey
