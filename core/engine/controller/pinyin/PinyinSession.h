// Independent Pinyin & Shuangpin IME session built around mainstream Pinyin UX:
// - Digit keys 1-9 direct candidate selection by default (optional tone-digit mode when kDigitPicks=0)
// - Progressive candidate list (Candidate 1 = full decoded sentence, then longest prefixes, alt splits, single chars; never Zhuyin)
// - -/= paging by default (optional ,/. via kPinyinCommaPeriodPaging) and [/] first/last char (以詞定字)
// - True letter-level cursor movement & mid-word typo editing via PinyinComposer::moveAtomCursor
// - Both preedit styles: inline segmented Pinyin (Sogou/Rime/Fcitx5, default) and inline Hanzi + top Pinyin row (Microsoft/macOS)
// - Built-in English/brand/email mixed input and non-blocking background reranking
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
#include "engines/pinyin/PinyinComposer.h"

namespace ProjectKey {

class PinyinSession final : public IInputSession {
 public:
  explicit PinyinSession(SessionHost& host);
  ~PinyinSession() override;

  SessionKind kind() const override { return SessionKind::kPinyin; }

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
  bool allowsControlPunctuation(char key) const override;
  bool acceptsDeadKey(char deadAscii) const override { return deadAscii == '~' || deadAscii == '`' || deadAscii == '^'; }

  void beginKeyStep() override {
    if (!choosing_) {
      notice_.clear();
      toast_.clear();
      toastHintShown_ = false;
    }
  }
  void normalizeKey(KeyEvent& event) override;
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

 private:
  struct Spec {
    bool personal = true;
    bool abbreviated = true;
    bool fuzzy = false;
    bool rememberChoices = false;
    bool openWord = false;
    bool mixedInput = true;
    int keyboardLayout = 5;
    unsigned models = 0;
    uint64_t userPhrasesVersion = 0;
    bool operator==(const Spec&) const = default;
  };

  struct RomanRun {
    std::string keys;
    std::vector<std::string> offers;
    std::string snippet;
    bool literal = false;
    bool preferred = false;
    bool tabOnly = false;
    bool known = false;
  };

  struct SyllableSelection {
    uint32_t start = 0;
    uint32_t length = 0;
    bool canAddWord = false;
  };

  int columns() const;
  bool digitsPick() const { return host_.env().settings->flag(Setting::kDigitPicks); }
  bool inlineHanziStyle() const { return host_.env().settings->get(Setting::kPinyinPreeditStyle) == 1; }
  bool commaPeriodPaging() const { return host_.env().settings->flag(Setting::kPinyinCommaPeriodPaging); }
  bool bracketFirstLast() const { return host_.env().settings->flag(Setting::kPinyinBracketFirstLast); }
  bool shuangpinKeys() const {
    return Reading::IsShuangpin(composer_->romanization()) && host_.env().settings->flag(Setting::kShuangpinKeys);
  }
  bool hasPendingPunctuation() const;
  bool choosingPrefix() const { return !cursorMoved_ && composer_->isAtEnd(); }

  bool defersRefine(const KeyEvent& event) const;
  void settleBeforeKey(const KeyEvent& event);
  bool refineComposer();
  bool settleRefine();
  bool submitRefine();
  void onRefineReady(RefineCoordinator::Apply apply);
  void showRefined(const std::vector<Segment>& shown);

  bool acceptRoman(const KeyEvent& event);
  void updateRomanOffers();
  bool isRomanCandidate(int index) const;
  void sendRoman(std::string word, bool learn = false);
  void commitOverflow();

  bool handleComposing(const KeyEvent& event);
  bool handleChoosing(const KeyEvent& event);
  bool composingSpace(bool empty);
  bool composingDown();
  bool composingReturn(const KeyEvent& event);
  bool composingBackspace();
  bool moveCursor(const KeyEvent& event, bool extending);
  bool typeCharacter(const KeyEvent& event, bool empty);
  bool typeIntoComposition(const KeyEvent& event, char& key, bool empty);
  void beginComposition();
  void typeRoman(char key);
  bool typePunctuation(char& key, bool control, bool empty, bool hadEmptyComposition);
  bool typeItself(const KeyEvent& event, char key, bool empty);
  bool handlePagingKey(char key);
  bool handleBracketEdgeChar(char key);
  bool undoChoice();

  void rebuildLiveCandidates();
  std::optional<size_t> targetSegmentStart() const;
  std::optional<Segment> activeSegment() const;
  void openChoosing(bool selectSecond = false);
  void pick(int index);
  void pickProgressiveCandidate(int index);

  bool openSymbolList(const std::string& reading);
  void dropSymbolList();
  bool addSelectedWord();
  void excludeSelected();
  void forgetSelectedLearned();
  void promoteSelected();
  void undoLastLine(const std::string& path, const std::string& line);
  std::optional<SyllableSelection> selectedSyllables() const;

  void commitSentence();
  void commitText(const std::string& text, std::string learning);

  SessionHost& host_;
  std::unique_ptr<PinyinComposer> composer_;
  Spec spec_;
  RefineSlot refine_;
  CandidatePager pager_;
  std::vector<PinyinComposer::PinyinCandidate> progCandidates_;
  // Maps each index in pager_.candidates to either an index in progCandidates_ (>= 0) or -1 (roman_.offers).
  std::vector<int> candToProg_;

  bool choosing_ = false;
  size_t activeStart_ = 0;
  size_t activeEnd_ = SIZE_MAX;
  bool cursorMoved_ = false;
  bool sameComposition_ = false;
  std::optional<size_t> selectAnchor_;
  RomanRun roman_;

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
