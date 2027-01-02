#include "engines/pinyin/PinyinComposer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "model/InputMacro.h"
#include "model/Lexicon.h"
#include "model/Punctuation.h"
#include "common/FileReads.h"
#include "common/Utf8.h"

#ifdef __GLIBC__
#include <malloc.h>
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#endif

namespace ProjectKey {

using Formosa::Gramambular2::LanguageModel;
using Formosa::Mandarin::BopomofoKeyboardLayout;

namespace {

constexpr size_t kMaxWalkWordsPerSpan = 60;  // match LatticeDecoder's kProposalWordsPerNode so SentenceModel proposals see homophones #11..#60
constexpr size_t kMaxCandidateWordsPerSpan = 200;
constexpr char kLiteralPrefix[] = "_literal_";
constexpr char kSeparator = '-';

struct KeepMemo {
  bool& flag;
  explicit KeepMemo(bool& f) : flag(f) { flag = true; }
  ~KeepMemo() { flag = false; }
};

bool IsToneDigit(char c) { return c >= '1' && c <= '5'; }

// Splits a '-' joined reading string into individual syllables.
std::vector<std::string> SplitReading(const std::string& reading) {
  std::vector<std::string> parts;
  if (reading.empty()) return parts;
  if (reading[0] == '_') {
    parts.push_back(reading);
    return parts;
  }
  for (size_t s = 0;;) {
    size_t dash = reading.find(kSeparator, s);
    parts.push_back(reading.substr(s, dash == std::string::npos ? std::string::npos : dash - s));
    if (dash == std::string::npos) break;
    s = dash + 1;
  }
  return parts;
}

}  // namespace

PinyinComposer::PinyinComposer(std::shared_ptr<Lexicon> lm, std::shared_ptr<const Bigram> bigram,
                               std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
                               double contextWeight, double trigramWeight,
                               std::shared_ptr<const CharModel> chars, double charWeight,
                               std::shared_ptr<const PersonalModel> personal,
                               bool abbreviated, bool fuzzy, Romanization romanization)
    : lm_(std::move(lm)),
      bigram_(bigram && bigram->isLoaded() ? std::move(bigram) : nullptr),
      chars_(bigram_ && chars && chars->isLoaded() ? std::move(chars) : nullptr),
      userModel_(std::move(userModel)),
      decoder_(lm_, bigram_, userModel_, contextWeight, trigramWeight, chars_, charWeight, std::move(personal)),
      refiner_(decoder_.newRefiner()),
      abbreviated_(abbreviated),
      fuzzy_(fuzzy),
      romanization_(romanization) {}

// MARK: Helpers

bool PinyinComposer::isLockedAtom(size_t atomPos) const {
  for (const Lock& l : locks_) {
    if (atomPos >= l.atomStart && atomPos < l.atomEnd) return true;
  }
  return false;
}

const PinyinComposer::Lock* PinyinComposer::lockContaining(size_t atomPos) const {
  for (const Lock& l : locks_) {
    if (atomPos >= l.atomStart && atomPos < l.atomEnd) return &l;
  }
  return nullptr;
}

const PinyinComposer::Lock* PinyinComposer::lockEndingAt(size_t atomPos) const {
  for (const Lock& l : locks_) {
    if (l.atomEnd == atomPos) return &l;
  }
  return nullptr;
}

void PinyinComposer::insertAtomAt(size_t pos, Atom atom) {
  std::erase_if(locks_, [&](const Lock& l) { return l.atomStart < pos && pos < l.atomEnd; });
  for (Lock& l : locks_) {
    if (l.atomStart >= pos) {
      l.atomStart++;
      l.atomEnd++;
      for (size_t& e : l.sylEnds) e++;
    }
  }
  atoms_.insert(atoms_.begin() + static_cast<ptrdiff_t>(pos), std::move(atom));
}

void PinyinComposer::eraseAtoms(size_t delStart, size_t delEnd) {
  if (delStart >= delEnd) return;
  const size_t removed = delEnd - delStart;
  std::erase_if(locks_, [&](const Lock& l) { return !(l.atomEnd <= delStart || l.atomStart >= delEnd); });
  atoms_.erase(atoms_.begin() + static_cast<ptrdiff_t>(delStart), atoms_.begin() + static_cast<ptrdiff_t>(delEnd));
  for (Lock& l : locks_) {
    if (l.atomStart >= delEnd) {
      l.atomStart -= removed;
      l.atomEnd -= removed;
      for (size_t& e : l.sylEnds) e -= removed;
    }
  }
}

std::pair<size_t, size_t> PinyinComposer::freeRunBounds(size_t atomPos) const {
  size_t lo = 0, hi = atoms_.size();
  for (const Lock& l : locks_) {
    if (l.atomEnd <= atomPos) lo = std::max(lo, l.atomEnd);
    if (l.atomStart >= atomPos) hi = std::min(hi, l.atomStart);
  }
  for (size_t i = atomPos; i > lo; i--) {
    if (atoms_[i - 1].isSpecial) {
      lo = i;
      break;
    }
  }
  for (size_t i = atomPos; i < hi; i++) {
    if (atoms_[i].isSpecial) {
      hi = i;
      break;
    }
  }
  return {lo, hi};
}

bool PinyinComposer::canParseRun(std::string_view runKeys, size_t localCursor, size_t* pendingStartOut) const {
  const size_t L = runKeys.size();
  if (L == 0) {
    if (pendingStartOut) *pendingStartOut = 0;
    return true;
  }
  auto index = lm_->tonelessIndex();
  SyllableDAG dag = BuildSyllableDAG(runKeys, romanization_, abbreviated_, localCursor);
  std::vector<bool> reach(L + 1, false);
  reach[0] = true;
  for (size_t from = 0; from < L; from++) {
    if (!reach[from]) continue;
    for (const SyllableEdge& edge : dag.edgesFrom[from]) {
      if (index->hasWordsForEdge(edge, fuzzy_, *lm_, userChoices_.get())) {
        reach[edge.to] = true;
      }
    }
  }
  if (reach[L]) {
    if (pendingStartOut) *pendingStartOut = L;
    return true;
  }
  // Allow a trailing valid spelling prefix (e.g. Microsoft Shuangpin `o`, Wade-Giles `ch'`).
  const size_t maxLen = Reading::MaxSpellingLength(romanization_);
  for (size_t len = 1; len <= std::min(maxLen, L); len++) {
    size_t start = L - len;
    if (!reach[start]) continue;
    std::string tail(runKeys.substr(start));
    bool hasDigit = std::any_of(tail.begin(), tail.end(), IsToneDigit);
    if (!hasDigit && Reading::IsPrefix(romanization_, tail)) {
      if (pendingStartOut) *pendingStartOut = start;
      return true;
    }
  }
  return false;
}

std::string PinyinComposer::openKeySlice() const {
  if (!hasOpenSyllable_ || atomCursor_ == 0) return "";
  if (!pendingRaw_.empty()) return pendingRaw_;
  if (!shownRaw_.empty()) return shownRaw_;
  return "";
}

std::string PinyinComposer::openSpelling() const {
  std::string raw = openKeySlice();
  if (raw.empty()) return "";
  return Reading::DisplaySpelling(romanization_, raw);
}

std::string PinyinComposer::typedKeys(size_t index) const {
  if (index >= syllables_.size() || syllables_[index].isSpecial) return "";
  std::string keys;
  for (size_t i = syllables_[index].atomStart; i < syllables_[index].atomEnd; i++) keys += atoms_[i].key;
  return keys;
}

bool PinyinComposer::isReadingKey(char key) const {
  if (key >= 'A' && key <= 'Z') return false;
  if (IsToneDigit(key)) {
    if (romanization_ == Romanization::kGwoyeu || !hasOpenSyllable_ || atomCursor_ == 0) return false;
    const Atom& prev = atoms_[atomCursor_ - 1];
    if (prev.isSpecial || IsToneDigit(prev.key) || prev.key == '\'') return false;
    // Check if the open syllable already has a spelled tone (e.g. Gwoyeu) or isn't valid for tone.
    return !openKeySlice().empty();
  }
  if (key == '\'') {
    if (!hasOpenSyllable_ || atomCursor_ == 0) return false;
    const Atom& prev = atoms_[atomCursor_ - 1];
    if (prev.isSpecial || IsToneDigit(prev.key) || prev.key == '\'') return false;
    return true;
  }
  std::string one(1, key);
  if (Reading::IsPrefix(romanization_, one)) return true;
  // Continuation key for the current run (e.g. Shuangpin `;` after `j`, or a vowel like `i`
  // that forms a valid prefix with the tail of the current free run, e.g. `zua` + `i` -> `zu ai`).
  if (atomCursor_ > 0 && !atoms_[atomCursor_ - 1].isSpecial && !isLockedAtom(atomCursor_ - 1)) {
    if (Reading::IsShuangpin(romanization_)) {
      std::string open = openKeySlice();
      return !open.empty() && Reading::IsPrefix(romanization_, open + key);
    }
    const size_t maxLen = Reading::MaxSpellingLength(romanization_);
    auto [lo, hi] = freeRunBounds(atomCursor_);
    size_t maxBack = std::min(maxLen > 0 ? maxLen - 1 : 0, atomCursor_ - lo);
    std::string tail;
    for (size_t back = 1; back <= maxBack; back++) {
      char c = atoms_[atomCursor_ - back].key;
      if (IsToneDigit(c)) break;
      tail.insert(tail.begin(), c);
      if (Reading::IsPrefix(romanization_, tail + key)) return true;
    }
  }
  return false;
}

bool PinyinComposer::isSyllableKeys(const std::string& keys) const {
  if (keys.empty()) return false;
  bool trailingSpace = keys.back() == ' ';
  std::string typed = trailingSpace ? keys.substr(0, keys.size() - 1) : keys;
  if (typed.empty() || typed.find(' ') != std::string::npos) return false;
  char last = typed.back();
  bool hasToneDigit = IsToneDigit(last);
  if (hasToneDigit && trailingSpace) return false;
  if (hasToneDigit && romanization_ == Romanization::kGwoyeu) return false;
  std::string body = hasToneDigit ? typed.substr(0, typed.size() - 1) : typed;
  // No tone digits allowed in the middle of a single word check (matching ComposerTest `ni3hao` == false).
  for (char c : body) {
    if (IsToneDigit(c) || c == '\'') return false;
  }
  if (body.empty()) return false;

  auto index = lm_->tonelessIndex();
  std::string probeKeys = body;
  if (hasToneDigit) probeKeys += last;
  else if (trailingSpace && romanization_ != Romanization::kGwoyeu) probeKeys += '1';

  SyllableDAG dag = BuildSyllableDAG(probeKeys, romanization_, /*abbreviated=*/false);
  const size_t L = probeKeys.size();
  std::vector<bool> reach(L + 1, false);
  reach[0] = true;
  for (size_t from = 0; from < L; from++) {
    if (!reach[from]) continue;
    for (const SyllableEdge& edge : dag.edgesFrom[from]) {
      if (edge.isInitial || edge.isCompletion) continue;
      if (index->hasWordsForEdge(edge, fuzzy_, *lm_, userChoices_.get())) {
        reach[edge.to] = true;
      }
    }
  }
  return reach[L];
}

// MARK: Editing

PinyinComposer::KeyResult PinyinComposer::typeReadingKey(char key, bool singleSyllable) {
  if (!isReadingKey(key)) return KeyResult::kInvalid;
  if (IsToneDigit(key) && key == '1') return completeWithFirstTone();

  // Reject single-syllable overflow if requested.
  if (singleSyllable && !atoms_.empty()) {
    std::string cur;
    for (const Atom& a : atoms_) {
      if (a.isSpecial) return KeyResult::kInvalid;
      cur.push_back(a.key);
    }
    if (!IsToneDigit(key) && !Reading::IsPrefix(romanization_, cur + key)) return KeyResult::kInvalid;
  }

  // Backup state in case key is invalid for the DAG / dictionary.
  auto savedAtoms = atoms_;
  auto savedLocks = locks_;
  size_t savedCursor = atomCursor_;
  bool savedOpen = hasOpenSyllable_;

  // Explicit apostrophe handling.
  if (key == '\'') {
    std::string open = openKeySlice();
    bool continuesSpelling = !open.empty() && Reading::IsPrefix(romanization_, open + '\'');
    if (!continuesSpelling) {
      // Barrier apostrophe: only valid if current syllable before cursor already parses cleanly.
      auto [lo, hi] = freeRunBounds(atomCursor_);
      std::string runKeys;
      for (size_t i = lo; i < hi; i++) runKeys.push_back(atoms_[i].key);
      runKeys.insert(atomCursor_ - lo, 1, '\'');
      if (!canParseRun(runKeys, atomCursor_ - lo + 1)) return KeyResult::kInvalid;
      insertAtomAt(atomCursor_, Atom{false, '\'', ""});
      atomCursor_++;
      hasOpenSyllable_ = false;
      symbolsHidden_ = false;
      undoStack_.clear();
      KeepMemo keep(keepMemo_);
      walk();
      return KeyResult::kHandled;
    }
  }

  // Tone digit 2..5 handling (with tone-3 sandhi and neutral-tone fallbacks).
  if (IsToneDigit(key)) {
    auto [lo, hi] = freeRunBounds(atomCursor_);
    auto tryTone = [&](char toneChar) -> bool {
      std::string runKeys;
      for (size_t i = lo; i < hi; i++) runKeys.push_back(atoms_[i].key);
      runKeys.insert(atomCursor_ - lo, 1, toneChar);
      size_t pendingStart = runKeys.size();
      return canParseRun(runKeys, atomCursor_ - lo + 1, &pendingStart) && pendingStart == runKeys.size();
    };
    char accepted = 0;
    if (tryTone(key)) {
      accepted = key;
    } else if (key == '2' && tryTone('3')) {
      accepted = '3';
    } else if (key == '5' && syllables_.size() > 1) {
      // Colloquial neutral tone fallback: keep untoned and close the open syllable.
      hasOpenSyllable_ = false;
      symbolsHidden_ = false;
      undoStack_.clear();
      KeepMemo keep(keepMemo_);
      walk();
      return KeyResult::kHandled;
    } else {
      return KeyResult::kInvalid;
    }
    insertAtomAt(atomCursor_, Atom{false, accepted, ""});
    atomCursor_++;
    hasOpenSyllable_ = false;
    symbolsHidden_ = false;
    undoStack_.clear();
    KeepMemo keep(keepMemo_);
    walk();
    return KeyResult::kHandled;
  }

  // Normal letter / Shuangpin key.
  insertAtomAt(atomCursor_, Atom{false, key, ""});
  atomCursor_++;

  auto [lo, hi] = freeRunBounds(atomCursor_);
  std::string runKeys;
  for (size_t i = lo; i < hi; i++) runKeys.push_back(atoms_[i].key);
  if (!canParseRun(runKeys, atomCursor_ - lo)) {
    atoms_ = std::move(savedAtoms);
    locks_ = std::move(savedLocks);
    atomCursor_ = savedCursor;
    hasOpenSyllable_ = savedOpen;
    return KeyResult::kInvalid;
  }

  hasOpenSyllable_ = true;
  symbolsHidden_ = false;
  undoStack_.clear();
  KeepMemo keep(keepMemo_);
  walk();
  return KeyResult::kHandled;
}

PinyinComposer::KeyResult PinyinComposer::completeWithFirstTone() {
  if (!hasOpenSyllable_ || atomCursor_ == 0 || romanization_ == Romanization::kGwoyeu) return KeyResult::kInvalid;
  const Atom& prev = atoms_[atomCursor_ - 1];
  if (prev.isSpecial || IsToneDigit(prev.key) || prev.key == '\'') return KeyResult::kInvalid;

  auto [lo, hi] = freeRunBounds(atomCursor_);
  std::string runKeys;
  for (size_t i = lo; i < hi; i++) runKeys.push_back(atoms_[i].key);
  runKeys.insert(atomCursor_ - lo, 1, '1');
  size_t pendingStart = runKeys.size();
  if (!canParseRun(runKeys, atomCursor_ - lo + 1, &pendingStart) || pendingStart != runKeys.size()) {
    return KeyResult::kInvalid;
  }
  insertAtomAt(atomCursor_, Atom{false, '1', ""});
  atomCursor_++;
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  undoStack_.clear();
  KeepMemo keep(keepMemo_);
  walk();
  return KeyResult::kHandled;
}

std::string PinyinComposer::punctuationReading(char key, bool control) const {
  return Punctuation::Reading(*lm_, BopomofoKeyboardLayout::HanyuPinyinLayout()->name(), key, control);
}

bool PinyinComposer::insertPunctuation(char key, bool control) {
  std::string reading = punctuationReading(key, control);
  return !reading.empty() && insertSymbols(reading);
}

bool PinyinComposer::insertLiteral(const std::string& text) {
  return insertSymbols(std::string(kLiteralPrefix) + text);
}

bool PinyinComposer::insertSymbols(const std::string& reading, const std::string&) {
  if (!lm_->hasUnigrams(reading)) return false;
  insertAtomAt(atomCursor_, Atom{true, 0, reading});
  atomCursor_++;
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  undoStack_.clear();
  walk();
  return true;
}

bool PinyinComposer::backspace() {
  if (atomCursor_ == 0 || atoms_.empty()) return false;
  undoStack_.clear();
  symbolsHidden_ = false;

  // If immediately after or inside a confirmed lock, delete the syllable ending at atomCursor_
  // (unlocking any remaining syllables of that lock).
  if (const Lock* lk = lockContaining(atomCursor_ - 1)) {
    size_t delStart = atomCursor_ - 1;
    size_t delEnd = atomCursor_;
    size_t sylStart = lk->atomStart;
    for (size_t end : lk->sylEnds) {
      if (end == atomCursor_) {
        delStart = sylStart;
        delEnd = end;
        break;
      }
      sylStart = end;
    }
    eraseAtoms(delStart, delEnd);
    atomCursor_ = delStart;
    hasOpenSyllable_ = false;
    walk();
    return true;
  }

  // Otherwise erase exactly one raw key atom (or special atom) before atomCursor_.
  size_t eraseAt = atomCursor_ - 1;
  bool wasSpecial = atoms_[eraseAt].isSpecial;
  eraseAtoms(eraseAt, eraseAt + 1);
  atomCursor_--;
  hasOpenSyllable_ = !wasSpecial && atomCursor_ > 0 && !atoms_[atomCursor_ - 1].isSpecial &&
                     !IsToneDigit(atoms_[atomCursor_ - 1].key) && atoms_[atomCursor_ - 1].key != '\'' &&
                     !lockEndingAt(atomCursor_);
  walk();
  return true;
}

bool PinyinComposer::deleteForward() {
  if (atomCursor_ >= atoms_.size()) return false;
  undoStack_.clear();
  symbolsHidden_ = false;
  // Delete the syllable at cursor_ (whole syllable or lock).
  if (cursor_ >= syllables_.size()) return false;
  size_t delStart = syllables_[cursor_].atomStart;
  size_t delEnd = syllables_[cursor_].atomEnd;
  eraseAtoms(delStart, delEnd);
  atomCursor_ = delStart;
  hasOpenSyllable_ = false;
  walk();
  return true;
}

void PinyinComposer::setCursor(size_t cursor) {
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  if (cursor >= syllables_.size()) {
    atomCursor_ = atoms_.size();
    cursor_ = syllables_.size();
  } else {
    atomCursor_ = syllables_[cursor].atomStart;
    cursor_ = cursor;
  }
  shownRaw_.clear();
}

void PinyinComposer::clearPendingReading() {
  if (!pendingRaw_.empty() && atomCursor_ >= pendingRaw_.size()) {
    size_t delStart = atomCursor_ - pendingRaw_.size();
    eraseAtoms(delStart, atomCursor_);
    atomCursor_ = delStart;
    pendingRaw_.clear();
  }
  hasOpenSyllable_ = false;
  shownRaw_.clear();
  walk();
}

void PinyinComposer::showSymbols() {
  if (!shownRaw_.empty()) {
    symbolsHidden_ = true;
    pendingRaw_ = shownRaw_;
    shownRaw_.clear();
  }
}

void PinyinComposer::endOpenSyllable() {
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  shownRaw_.clear();
  walk();
}

size_t PinyinComposer::overflow(size_t limit) const {
  size_t count = 0;
  for (size_t i = 0; i + 1 < segments_.size() && syllables_.size() - count > limit; i++) {
    count = segments_[i].start + segments_[i].length;
  }
  return count;
}

std::string PinyinComposer::popFront(size_t count) {
  if (count == 0 || count > syllables_.size()) return "";
  std::string text;
  for (const Segment& seg : segments_) {
    if (seg.start >= count) break;
    if (seg.start + seg.length <= count) {
      text += seg.text;
    } else {
      const size_t take = count - seg.start;
      size_t endByte = 0;
      for (size_t i = 0; i < take && endByte < seg.text.size(); ++i) NextCodePoint(seg.text, endByte);
      text.append(seg.text, 0, endByte);
    }
  }
  size_t cutAtom = syllables_[count - 1].atomEnd;
  eraseAtoms(0, cutAtom);
  atomCursor_ = atomCursor_ > cutAtom ? atomCursor_ - cutAtom : 0;
  recentSinglePicks_.clear();
  undoStack_.clear();
  decoder_.popRefined(cutAtom);
  setTextBefore(decoder_.rawTextBefore() + text);
  walk();
  return text;
}

std::optional<size_t> PinyinComposer::undoChoice() {
  if (undoStack_.empty()) return std::nullopt;
  UndoEntry entry = std::move(undoStack_.back());
  undoStack_.pop_back();
  locks_ = std::move(entry.previousLocks);
  atoms_ = std::move(entry.previousAtoms);
  atomCursor_ = entry.previousAtomCursor;
  hasOpenSyllable_ = false;
  recentSinglePicks_.clear();
  walk();
  return entry.startSyllable;
}

// MARK: Context & Lifecycle

void PinyinComposer::setTextBefore(const std::string& text) {
  decoder_.setTextBefore(text);
  refiner_->setTextBefore(text);
  walk();
}

void PinyinComposer::setProfile(Profile profile) {
  decoder_.setProfile(profile);
  refiner_->setProfile(profile);
}

void PinyinComposer::setSentenceModel(std::shared_ptr<const SentenceModel> sentences) {
  sentences_ = sentences && sentences->isCausal() ? std::move(sentences) : nullptr;
  decoder_.setSentenceModel(sentences_);
  refiner_->setSentenceModel(sentences_);
  walk();
}

void PinyinComposer::setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional) {
  bidirectional_ = bidirectional && bidirectional->isLoaded() && bidirectional->isBidirectional()
                       ? std::move(bidirectional)
                       : nullptr;
  decoder_.setBidirectionalModel(bidirectional_);
  refiner_->setBidirectionalModel(bidirectional_);
  walk();
}

void PinyinComposer::setRewardModel(std::shared_ptr<const SentenceModel> reward) {
  auto ok = reward && reward->isLoaded() && reward->isRewardReranker() ? std::move(reward) : nullptr;
  decoder_.setRewardModel(ok);
  refiner_->setRewardModel(std::move(ok));
  walk();
}

void PinyinComposer::setPKBPEModel(std::shared_ptr<const PKBPEModel> pkbpe) {
  auto ok = pkbpe && pkbpe->isLoaded() ? std::move(pkbpe) : nullptr;
  decoder_.setPKBPEModel(ok);
  refiner_->setPKBPEModel(std::move(ok));
  walk();
}

void PinyinComposer::setShanjieLm(std::shared_ptr<const ShanjieLm> shanjieLm) {
  auto ok = shanjieLm && shanjieLm->isLoaded() ? std::move(shanjieLm) : nullptr;
  decoder_.setShanjieLm(ok);
  refiner_->setShanjieLm(std::move(ok));
  walk();
}

bool PinyinComposer::refine() {
  if (!refinePending()) return false;
  std::string before = text();
  WalkSnapshot snap = buildWalkSnapshot(/*forRefine=*/true, usedRawFallback_);
  if (snap.lattice.length == 0) return false;
  DecodeResult res = refiner_->decode(snap.lattice);
  if (res.segments.empty()) {
    refined_ = true;
    return false;
  }
  decoder_.keepRefined(snap.lattice, res);
  runs_ = std::move(snap.runs);
  pendingRaw_ = snap.pendingRaw;
  applyDecodeResult(std::move(res), snap);
  refined_ = true;
  return text() != before;
}

IComposer::RefineJob PinyinComposer::refineJob() {
  if (!refinePending()) return {};
  auto snap = std::make_shared<WalkSnapshot>(buildWalkSnapshot(/*forRefine=*/true, usedRawFallback_));
  if (snap->lattice.length == 0) return {};
  return [this, refiner = refiner_, snap, revision = revision_](const CancelToken& cancel) -> std::function<bool()> {
    DecodeResult res = refiner->decode(snap->lattice, &cancel);
    return [this, revision, snap, res = std::move(res)]() mutable {
      if (revision != revision_) return false;
      if (res.segments.empty()) {
        refined_ = true;
        return false;
      }
      std::string before = text();
      decoder_.keepRefined(snap->lattice, res);
      runs_ = snap->runs;
      pendingRaw_ = snap->pendingRaw;
      applyDecodeResult(std::move(res), *snap);
      refined_ = true;
      return text() != before;
    };
  };
}

void PinyinComposer::setUserChoices(std::shared_ptr<UserChoices> userChoices) {
  userChoices_ = std::move(userChoices);
  decoder_.setUserChoices(userChoices_);
  refiner_->setUserChoices(userChoices_);
  walk();
}

void PinyinComposer::clear() {
  ++revision_;
  refined_ = false;
  atoms_.clear();
  atomCursor_ = 0;
  locks_.clear();
  undoStack_.clear();
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  usedRawFallback_ = false;
  pendingRaw_.clear();
  shownRaw_.clear();
  syllables_.clear();
  segments_.clear();
  segmentAtomSpans_.clear();
  segmentWords_.clear();
  sentenceAlternatives_.clear();
  runs_.clear();
  cursor_ = 0;
  recentSinglePicks_.clear();
  if (!FileReads::kComposersKeepPages) {
    decoder_.releaseNgramPages();
    if (chars_) chars_->releasePages();
    if (sentences_) sentences_->releaseComposedPages();
    if (bidirectional_) bidirectional_->releaseComposedPages();
    if (lm_) lm_->releasePages();
  }
  FileReads::DropCache();
  if (refiner_.use_count() > 1) refiner_ = decoder_.newRefiner();
  else refiner_->clearMemory();
  decoder_.clearMemory();
#ifdef __GLIBC__
  malloc_trim(0);
#elif defined(__APPLE__)
  malloc_zone_pressure_relief(nullptr, 0);
#endif
}

std::string PinyinComposer::text() const {
  std::string result;
  for (const Segment& seg : segments_) result += seg.text;
  return result;
}

// MARK: Decoding (Syllable DAG -> Word Lattice -> Shared LatticeDecoder)

PinyinComposer::WalkSnapshot PinyinComposer::buildWalkSnapshot(bool forRefine, bool allowRawFallback) const {
  WalkSnapshot snap;
  snap.pendingStart = atoms_.size();
  snap.pendingEnd = atoms_.size();
  if (atoms_.empty()) return snap;

  auto index = lm_->tonelessIndex();

  // Check if the trailing run ending at atomCursor_ has an unmatched prefix (e.g. Microsoft Shuangpin `o`).
  if (atomCursor_ > 0 && !atoms_[atomCursor_ - 1].isSpecial && !isLockedAtom(atomCursor_ - 1)) {
    auto [lo, hi] = freeRunBounds(atomCursor_);
    if (hi == atomCursor_) {
      std::string runKeys;
      for (size_t i = lo; i < hi; i++) runKeys.push_back(atoms_[i].key);
      size_t localPending = runKeys.size();
      if (canParseRun(runKeys, runKeys.size(), &localPending) && localPending < runKeys.size()) {
        snap.pendingStart = lo + localPending;
        snap.pendingEnd = hi;
        snap.pendingRaw = runKeys.substr(localPending);
      }
    }
  }

  const size_t pendingLen = snap.pendingEnd - snap.pendingStart;
  const size_t latticeLen = atoms_.size() - pendingLen;
  if (latticeLen == 0) return snap;

  auto toLat = [&](size_t atomPos) -> size_t {
    return atomPos >= snap.pendingEnd ? atomPos - pendingLen : std::min(atomPos, snap.pendingStart);
  };

  Lattice& lattice = snap.lattice;
  lattice.length = latticeLen;
  lattice.memoKeys.resize(latticeLen);
  for (size_t li = 0; li < latticeLen; ++li) {
    const size_t ai = snap.toAtom(li);
    std::string& key = lattice.memoKeys[li];
    if (const Lock* lk = lockContaining(ai)) {
      key = "\x01" + std::to_string(ai - lk->atomStart) + ":" + lk->reading + "\x02" + lk->text;
      if (lk->isMacro) key.push_back('\x03');
    } else if (atoms_[ai].isSpecial) {
      key = "\x04" + atoms_[ai].reading;
    } else {
      key.assign(1, atoms_[ai].key);
    }
    if (ai == atomCursor_) key.push_back('\x05');
  }
  lattice.allowPickExtension = false;
  lattice.allowSandhi = false;
  lattice.markDoubtful = false;
  lattice.softSingleToneless = true;
  lattice.isRomanized = true;
  lattice.readingShown = false;
  lattice.keepMemo = forRefine ? true : keepMemo_;
  lattice.refining = forRefine ? true : refining_;

  auto metaKey = [](size_t latStart, size_t latLen, const std::string& reading) {
    return std::to_string(latStart) + ':' + std::to_string(latLen) + ':' + reading;
  };

  size_t pos = 0;
  while (pos < atoms_.size()) {
    if (pos == snap.pendingStart && pendingLen > 0) {
      pos = snap.pendingEnd;
      continue;
    }
    if (const Lock* lk = lockContaining(pos)) {
      LatticeNode ln;
      ln.start = toLat(lk->atomStart);
      ln.length = toLat(lk->atomEnd) - ln.start;
      ln.unitCount = std::max<size_t>(1, lk->sylEnds.size());
      ln.reading = lk->reading;
      ln.punctuation = !lk->reading.empty() && lk->reading[0] == '_';
      ln.overridden = true;
      ln.overrideMacro = lk->isMacro;
      ln.overrideValue = lk->text;
      ln.overrideScore = 0.0;
      lattice.nodes.push_back(std::move(ln));

      SpanMeta meta;
      meta.atomStart = lk->atomStart;
      meta.atomEnd = lk->atomEnd;
      meta.reading = lk->reading;
      meta.sylEnds = lk->sylEnds.empty() ? std::vector<size_t>{lk->atomEnd} : lk->sylEnds;
      meta.letters.assign(meta.sylEnds.size(), "");
      meta.isSpecial = !lk->reading.empty() && lk->reading[0] == '_';
      meta.isChosen = true;
      snap.metaKeyToIdx[metaKey(toLat(lk->atomStart), toLat(lk->atomEnd) - toLat(lk->atomStart), lk->reading)] = snap.metaTable.size();
      snap.metaTable.push_back(std::move(meta));
      pos = lk->atomEnd;
      continue;
    }
    if (atoms_[pos].isSpecial) {
      size_t ls = toLat(pos);
      LatticeNode ln;
      ln.start = ls;
      ln.length = 1;
      ln.unitCount = 1;
      ln.reading = atoms_[pos].reading;
      ln.punctuation = true;
      ln.unigramsOwned = lm_->getUnigrams(atoms_[pos].reading);
      lattice.nodes.push_back(std::move(ln));

      SpanMeta meta;
      meta.atomStart = pos;
      meta.atomEnd = pos + 1;
      meta.reading = atoms_[pos].reading;
      meta.sylEnds = {pos + 1};
      meta.letters = {""};
      meta.isSpecial = true;
      snap.metaKeyToIdx[metaKey(ls, 1, atoms_[pos].reading)] = snap.metaTable.size();
      snap.metaTable.push_back(std::move(meta));
      pos++;
      continue;
    }
    size_t runStart = pos;
    size_t runEnd = pos;
    while (runEnd < atoms_.size() && !atoms_[runEnd].isSpecial && !isLockedAtom(runEnd) &&
           !(pendingLen > 0 && runEnd == snap.pendingStart)) {
      runEnd++;
    }
    std::string runKeys;
    runKeys.reserve(runEnd - runStart);
    for (size_t i = runStart; i < runEnd; i++) runKeys.push_back(atoms_[i].key);

    size_t localCursor = (atomCursor_ >= runStart && atomCursor_ <= runEnd) ? (atomCursor_ - runStart) : SIZE_MAX;
    RunInfo run;
    run.atomStart = runStart;
    run.atomEnd = runEnd;
    run.dag = BuildSyllableDAG(runKeys, romanization_, abbreviated_, localCursor);

    for (size_t localPos = 0; localPos < runKeys.size(); localPos++) {
      auto harvested = index->harvestFrom(run.dag, localPos, runKeys.size(), fuzzy_, kMaxWalkWordsPerSpan,
                                          *lm_, userChoices_.get());
      if (allowRawFallback && harvested.empty()) {
        // Mid-word Delete/Backspace can leave an unparseable prefix atom (e.g. "ihao").
        // Only used when normal lattice decoding finds no path, so valid Pinyin is untouched.
        size_t aStart = runStart + localPos;
        size_t aEnd = aStart + 1;
        size_t ls = toLat(aStart);
        std::string rawChar(1, runKeys[localPos]);
        LatticeNode ln;
        ln.start = ls;
        ln.length = 1;
        ln.unitCount = 1;
        ln.reading = "_raw";
        ln.punctuation = true;
        ln.unigramsOwned.emplace_back(rawChar, -1e4, rawChar);
        lattice.nodes.push_back(std::move(ln));

        SpanMeta meta;
        meta.atomStart = aStart;
        meta.atomEnd = aEnd;
        meta.reading = "_raw";
        meta.sylEnds = {aEnd};
        meta.letters = {rawChar};
        meta.isSpecial = true;
        snap.metaKeyToIdx[metaKey(ls, 1, "_raw")] = snap.metaTable.size();
        snap.metaTable.push_back(std::move(meta));
        continue;
      }
      for (HarvestedSpan& span : harvested) {
        size_t aStart = runStart + span.from;
        size_t aEnd = runStart + span.to;
        size_t ls = toLat(aStart);
        size_t ll = toLat(aEnd) - ls;

        LatticeNode ln;
        ln.start = ls;
        ln.length = ll;
        ln.unitCount = span.syllableCount;
        ln.reading = span.canonicalReading;
        ln.punctuation = false;
        ln.abbreviated = span.hasInitial;
        ln.extraPenalty = span.splitPenalty;
        ln.unigramsOwned.reserve(span.words.size());
        for (const MatchedWord& mw : span.words) {
          ln.unigramsOwned.emplace_back(mw.word, mw.score, mw.rawValue);
        }
        lattice.nodes.push_back(std::move(ln));

        SpanMeta meta;
        meta.atomStart = aStart;
        meta.atomEnd = aEnd;
        meta.reading = span.canonicalReading;
        meta.letters = span.syllableLetters;
        meta.sylEnds.reserve(span.syllableEnds.size());
        for (size_t e : span.syllableEnds) meta.sylEnds.push_back(runStart + e);
        snap.metaKeyToIdx[metaKey(ls, ll, span.canonicalReading)] = snap.metaTable.size();
        snap.metaTable.push_back(std::move(meta));
        run.spans.push_back(std::move(span));
      }
    }
    snap.runs.push_back(std::move(run));
    pos = runEnd;
  }

  std::stable_sort(lattice.nodes.begin(), lattice.nodes.end(), [](const LatticeNode& a, const LatticeNode& b) {
    if (a.start != b.start) return a.start < b.start;
    return a.length < b.length;
  });
  return snap;
}

void PinyinComposer::applyDecodeResult(DecodeResult res, const WalkSnapshot& snap) {
  syllables_.clear();
  segments_.clear();
  segmentAtomSpans_.clear();
  segmentWords_.clear();
  sentenceAlternatives_.clear();
  shownRaw_.clear();
  cursor_ = 0;

  auto metaKey = [](size_t latStart, size_t latLen, const std::string& reading) {
    return std::to_string(latStart) + ':' + std::to_string(latLen) + ':' + reading;
  };

  for (size_t i = 0; i < res.segments.size(); i++) {
    Segment seg = res.segments[i];
    size_t latStart = seg.start;
    size_t latLen = seg.length;
    auto it = snap.metaKeyToIdx.find(metaKey(latStart, latLen, seg.reading));
    size_t sylStart = syllables_.size();
    size_t aStart = snap.toAtom(latStart);
    size_t aEnd = snap.toAtom(latStart + latLen);

    if (it != snap.metaKeyToIdx.end()) {
      const SpanMeta& meta = snap.metaTable[it->second];
      aStart = meta.atomStart;
      aEnd = meta.atomEnd;
      auto readingParts = SplitReading(meta.reading);
      size_t prevAtom = meta.atomStart;
      for (size_t k = 0; k < meta.sylEnds.size(); k++) {
        SyllableSpan ss;
        ss.atomStart = prevAtom;
        ss.atomEnd = meta.sylEnds[k];
        ss.reading = k < readingParts.size() ? readingParts[k] : meta.reading;
        ss.letters = k < meta.letters.size() ? meta.letters[k] : "";
        ss.isSpecial = meta.isSpecial;
        ss.isChosen = meta.isChosen;
        syllables_.push_back(std::move(ss));
        prevAtom = meta.sylEnds[k];
      }
    } else {
      SyllableSpan ss;
      ss.atomStart = aStart;
      ss.atomEnd = aEnd;
      ss.reading = seg.reading;
      ss.isChosen = seg.chosen;
      syllables_.push_back(std::move(ss));
    }

    seg.start = sylStart;
    seg.length = syllables_.size() - sylStart;
    segments_.push_back(std::move(seg));
    segmentAtomSpans_.emplace_back(aStart, aEnd);
    segmentWords_.push_back(i < res.segmentWords.size() ? std::move(res.segmentWords[i]) : std::vector<std::string>{});
  }

  for (SentenceAlternative& alt : res.sentenceAlternatives) {
    size_t aStart = snap.toAtom(alt.start);
    size_t aEnd = snap.toAtom(alt.start + alt.length);
    sentenceAlternatives_.push_back({aStart, aEnd - aStart, std::move(alt.text), std::move(alt.reading)});
  }

  cursor_ = syllables_.size();
  for (size_t i = 0; i < syllables_.size(); i++) {
    if (atomCursor_ <= syllables_[i].atomStart) {
      cursor_ = i;
      break;
    }
    if (atomCursor_ < syllables_[i].atomEnd) {
      cursor_ = i + 1;
      break;
    }
  }

  if (hasOpenSyllable_ && pendingRaw_.empty() && !symbolsHidden_ && cursor_ > 0 && cursor_ <= syllables_.size()) {
    const SyllableSpan& openSyl = syllables_[cursor_ - 1];
    if (!openSyl.isSpecial && !openSyl.isChosen) {
      std::string raw;
      for (size_t p = openSyl.atomStart; p < openSyl.atomEnd && p < atoms_.size(); p++) {
        if (!atoms_[p].isSpecial && atoms_[p].key != '\'') raw.push_back(atoms_[p].key);
      }
      shownRaw_ = std::move(raw);
    }
  }
}

void PinyinComposer::walk() {
  ++revision_;
  refined_ = false;
  if (lm_ && !FileReads::kComposersKeepPages) lm_->releasePages();
  syllables_.clear();
  segments_.clear();
  segmentAtomSpans_.clear();
  segmentWords_.clear();
  sentenceAlternatives_.clear();
  runs_.clear();
  pendingRaw_.clear();
  shownRaw_.clear();
  usedRawFallback_ = false;
  cursor_ = 0;

  if (atoms_.empty()) return decoder_.forgetRefined();

  WalkSnapshot snap = buildWalkSnapshot(/*forRefine=*/false, /*allowRawFallback=*/false);
  pendingRaw_ = snap.pendingRaw;
  if (snap.lattice.length == 0) return decoder_.forgetRefined();

  DecodeResult res = decoder_.decode(snap.lattice);
  if (res.segments.empty()) {
    usedRawFallback_ = true;
    snap = buildWalkSnapshot(/*forRefine=*/false, /*allowRawFallback=*/true);
    pendingRaw_ = snap.pendingRaw;
    if (snap.lattice.length == 0) return decoder_.forgetRefined();
    res = decoder_.decode(snap.lattice);
  }
  runs_ = std::move(snap.runs);
  applyDecodeResult(std::move(res), snap);
}

// MARK: Segment & Candidate Lookup

std::optional<Segment> PinyinComposer::segmentFrom(size_t start) const {
  for (const Segment& seg : segments_) {
    if (start < seg.start || start >= seg.start + seg.length) continue;
    if (start == seg.start) return seg;
    std::string reading;
    for (size_t i = start; i < seg.start + seg.length; i++) {
      if (i > start) reading += kSeparator;
      reading += syllables_[i].reading;
    }
    return Segment{"", std::move(reading), start, seg.start + seg.length - start, false, false};
  }
  return std::nullopt;
}

std::vector<PinyinComposer::CandidateInfo> PinyinComposer::gatherCandidates(const Segment& segment, bool fromEnd) const {
  std::vector<CandidateInfo> found;
  if (syllables_.empty() || segment.start >= syllables_.size() || segment.length == 0) return found;
  size_t segEndSyl = std::min(segment.start + segment.length, syllables_.size());
  size_t segAtomStart = syllables_[segment.start].atomStart;
  size_t segAtomEnd = syllables_[segEndSyl - 1].atomEnd;

  // Special / punctuation / symbol-list segment.
  if (syllables_[segment.start].isSpecial) {
    for (const auto& u : lm_->getUnigrams(syllables_[segment.start].reading)) {
      found.push_back({segAtomStart, segAtomEnd, u.value(), syllables_[segment.start].reading,
                       syllables_[segment.start].reading, {""}, {segAtomEnd}, true, false, false});
    }
    return found;
  }

  auto index = lm_->tonelessIndex();
  // Determine the free-run bounds for candidate expansion. If segment is locked (re-choosing), allow re-choosing
  // within its own atom range [segAtomStart, segAtomEnd) (or free neighbors).
  size_t runStart = segAtomStart, runEnd = segAtomEnd;
  if (!isLockedAtom(segAtomStart)) {
    std::tie(runStart, runEnd) = freeRunBounds(segAtomStart);
    // Don't extend into pending unmatched tail.
    if (!pendingRaw_.empty() && atomCursor_ <= runEnd && atomCursor_ >= pendingRaw_.size()) {
      size_t pStart = atomCursor_ - pendingRaw_.size();
      if (pStart >= runStart && pStart < runEnd) runEnd = pStart;
    }
  }
  std::string runKeys;
  for (size_t i = runStart; i < runEnd; i++) runKeys.push_back(atoms_[i].key);
  if (runKeys.empty()) return found;

  size_t localCursor = (atomCursor_ >= runStart && atomCursor_ <= runEnd) ? (atomCursor_ - runStart) : SIZE_MAX;
  SyllableDAG dag = BuildSyllableDAG(runKeys, romanization_, abbreviated_, localCursor);

  // Locate contextual ranking order from walk() if this matches a winning segment.
  const std::vector<std::string>* contextOrder = nullptr;
  for (size_t i = 0; i < segments_.size(); i++) {
    if (segments_[i].start == segment.start && segments_[i].length == segment.length && i < segmentWords_.size()) {
      (refined_ ? *refiner_ : decoder_).rankSegmentFollowing(i, segmentWords_[i]);
      contextOrder = &segmentWords_[i];
      break;
    }
  }

  auto emitSpanWords = [&](const HarvestedSpan& span, const std::string* skipWord, bool applyContextRank) {
    size_t aStart = runStart + span.from;
    size_t aEnd = runStart + span.to;
    std::vector<size_t> absEnds;
    absEnds.reserve(span.syllableEnds.size());
    for (size_t e : span.syllableEnds) absEnds.push_back(runStart + e);

    std::vector<size_t> order(span.words.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    if (applyContextRank && contextOrder && !contextOrder->empty()) {
      std::vector<ptrdiff_t> ranks(span.words.size(), static_cast<ptrdiff_t>(contextOrder->size()));
      for (size_t i = 0; i < span.words.size(); i++) {
        auto it = std::find(contextOrder->begin(), contextOrder->end(), span.words[i].word);
        if (it != contextOrder->end()) ranks[i] = it - contextOrder->begin();
      }
      std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return ranks[a] < ranks[b]; });
    }
    for (size_t idx : order) {
      const MatchedWord& mw = span.words[idx];
      if (skipWord && mw.word == *skipWord) continue;
      found.push_back({aStart, aEnd, mw.word, span.canonicalReading, mw.tonedReading, span.syllableLetters, absEnds, false, mw.isFuzzy, IsMacro(mw.rawValue)});
    }
  };

  auto promoteSentenceAlts = [&] {
    if (sentenceAlternatives_.empty() || found.empty()) return;
    std::vector<CandidateInfo> promoted;
    std::vector<bool> taken(found.size(), false);
    for (const SentenceAlternative& alt : sentenceAlternatives_) {
      bool matches = fromEnd ? (alt.start + alt.length == segAtomEnd) : (alt.start == segAtomStart);
      if (!matches || alt.text == segment.text) continue;
      size_t matchIdx = found.size();
      for (size_t i = 0; i < found.size(); i++) {
        if (found[i].atomStart == alt.start && found[i].text == alt.text) {
          matchIdx = i;
          break;
        }
      }
      if (matchIdx == 0) continue;
      if (matchIdx < found.size() && !taken[matchIdx]) {
        taken[matchIdx] = true;
        promoted.push_back(found[matchIdx]);
      }
    }
    if (promoted.empty()) return;
    std::vector<CandidateInfo> reordered;
    reordered.reserve(found.size());
    reordered.push_back(found[0]);
    for (auto& p : promoted) reordered.push_back(std::move(p));
    for (size_t i = 1; i < found.size(); i++) {
      if (!taken[i]) reordered.push_back(std::move(found[i]));
    }
    found.swap(reordered);
  };

  // Every span from the segment's start or, with fromEnd, to its end: with that end the same, the wider one is longer.
  const size_t localStart = segAtomStart - runStart, localEnd = segAtomEnd - runStart;
  std::vector<HarvestedSpan> spans;
  if (!fromEnd) {
    spans = index->harvestFrom(dag, localStart, runKeys.size(), fuzzy_, kMaxCandidateWordsPerSpan, *lm_, userChoices_.get());
  } else {
    for (size_t from = 0; from < localEnd; from++) {
      for (HarvestedSpan& sp : index->harvestFrom(dag, from, localEnd, fuzzy_, kMaxCandidateWordsPerSpan, *lm_, userChoices_.get())) {
        if (sp.to == localEnd) spans.push_back(std::move(sp));
      }
    }
  }
  auto width = [](const HarvestedSpan& sp) { return sp.to - sp.from; };
  const size_t segmentWidth = localEnd - localStart;

  // Find the winning span matching [localStart, localEnd) and segment.reading.
  const HarvestedSpan* winningSpan = nullptr;
  for (const HarvestedSpan& sp : spans) {
    if (width(sp) == segmentWidth && sp.canonicalReading == segment.reading) {
      winningSpan = &sp;
      break;
    }
  }

  // A split more of a guess than the segment's own (hua n… for huan, its n completed as any syllable)
  // waits until the segment's own words are offered.
  auto moreGuessed = [&](const HarvestedSpan* sp) { return winningSpan && sp->splitPenalty < winningSpan->splitPenalty; };

  // 1. Lead with engine's predicted word (#1) unless overridden.
  std::optional<std::string> leadWord;
  if (!segment.chosen && !segment.text.empty() && winningSpan) {
    for (const MatchedWord& mw : winningSpan->words) {
      if (mw.word == segment.text) {
        leadWord = mw.word;
        std::vector<size_t> absEnds;
        for (size_t e : winningSpan->syllableEnds) absEnds.push_back(runStart + e);
        found.push_back({segAtomStart, segAtomEnd, mw.word, winningSpan->canonicalReading, mw.tonedReading,
                         winningSpan->syllableLetters, absEnds, false, mw.isFuzzy, IsMacro(mw.rawValue)});
        break;
      }
    }
  }

  // 2. Longer spans, longest atom span first, then highest top score.
  std::vector<const HarvestedSpan*> longer, sameAlt, shorter;
  for (const HarvestedSpan& sp : spans) {
    if (&sp == winningSpan) continue;
    if (width(sp) > segmentWidth) longer.push_back(&sp);
    else if (width(sp) == segmentWidth) sameAlt.push_back(&sp);
    else shorter.push_back(&sp);
  }
  auto bySpanThenScore = [&](const HarvestedSpan* a, const HarvestedSpan* b) {
    if (width(*a) != width(*b)) return width(*a) > width(*b);
    double sa = a->words.empty() ? -1e9 : a->words[0].score + a->splitPenalty;
    double sb = b->words.empty() ? -1e9 : b->words[0].score + b->splitPenalty;
    return sa > sb;
  };
  std::stable_sort(longer.begin(), longer.end(), bySpanThenScore);
  std::stable_sort(sameAlt.begin(), sameAlt.end(), bySpanThenScore);
  std::stable_sort(shorter.begin(), shorter.end(), bySpanThenScore);

  for (const HarvestedSpan* sp : longer) emitSpanWords(*sp, nullptr, false);
  // 3. Alternative syllable splits covering the exact same atom span (e.g. 西安 for xian, 餘額 for yue, 反感 for fangan, 幫手 for bangs).
  for (const HarvestedSpan* sp : sameAlt) {
    if (!moreGuessed(sp)) emitSpanWords(*sp, nullptr, false);
  }
  // 4. Remaining words of the winning segment (contextual order).
  if (winningSpan) emitSpanWords(*winningSpan, leadWord ? &*leadWord : nullptr, true);
  for (const HarvestedSpan* sp : sameAlt) {
    if (moreGuessed(sp)) emitSpanWords(*sp, nullptr, false);
  }
  // 5. Shorter spans (e.g. 這 from 這是).
  for (const HarvestedSpan* sp : shorter) emitSpanWords(*sp, nullptr, false);
  promoteSentenceAlts();
  return found;
}

std::vector<std::string> PinyinComposer::candidates(const Segment& segment, bool fromEnd) {
  std::vector<std::string> values;
  std::unordered_set<std::string> seen;
  for (const CandidateInfo& cand : gatherCandidates(segment, fromEnd)) {
    if (seen.insert(cand.text).second) values.push_back(cand.text);
  }
  return values;
}

std::vector<std::string> PinyinComposer::candidateSpelling(const Segment& segment, const std::string& word, bool fromEnd) const {
  for (const CandidateInfo& cand : gatherCandidates(segment, fromEnd)) {
    if (cand.text == word) return cand.syllableLetters;
  }
  return {};
}

std::string PinyinComposer::readingOf(const Segment& segment, const std::string& value, bool fromEnd) {
  for (const CandidateInfo& cand : gatherCandidates(segment, fromEnd)) {
    if (cand.text != value) continue;
    if (fuzzy_ && cand.isFuzzy) return "";
    return !cand.tonedReading.empty() ? cand.tonedReading : cand.canonicalReading;
  }
  return "";
}

std::string PinyinComposer::ownReading(const std::string& reading, const std::string& word,
                                       std::vector<std::string>* spelling) const {
  if (reading.empty() || word.empty()) return "";
  if (reading.find(kAnyTone) == std::string::npos && reading.find(Reading::kOr) == std::string::npos) {
    return reading;
  }
  auto index = lm_->tonelessIndex();
  std::string found = index->ownReading(reading, word, *lm_);
  if (!found.empty()) return found;
  // Fallback: check current composition's DAG candidates (handles alternative syllable splits like bangs -> 辦公室).
  for (const Segment& seg : segments_) {
    if (seg.reading != reading) continue;
    for (const CandidateInfo& cand : gatherCandidates(seg, false)) {
      if (cand.text == word && !cand.tonedReading.empty()) {
        if (spelling) *spelling = cand.syllableLetters;
        return cand.tonedReading;
      }
    }
  }
  return "";
}

std::optional<std::pair<std::string, std::string>> PinyinComposer::wordIn(size_t from, size_t to) const {
  if (from >= to || to > syllables_.size()) return std::nullopt;
  for (size_t i = from; i < to; i++) {
    if (syllables_[i].isSpecial) return std::nullopt;
  }
  std::string word, reading;
  for (const Segment& seg : segments_) {
    if (seg.start + seg.length <= from || seg.start >= to) continue;
    std::string own = ownReading(seg.reading, seg.text);
    if (own.empty()) return std::nullopt;
    if (fuzzy_) {
      auto words = lm_->getUnigrams(own);
      if (std::none_of(words.begin(), words.end(), [&](const auto& u) { return u.value() == seg.text; })) return std::nullopt;
    }
    auto syls = SplitReading(own);
    if (syls.size() != seg.length) return std::nullopt;
    std::vector<size_t> starts;
    for (size_t at = 0; at < seg.text.size();) {
      starts.push_back(at);
      NextCodePoint(seg.text, at);
    }
    starts.push_back(seg.text.size());
    if (starts.size() - 1 != seg.length) return std::nullopt;
    size_t first = std::max(from, seg.start) - seg.start;
    size_t last = std::min(to, seg.start + seg.length) - seg.start;
    word += seg.text.substr(starts[first], starts[last] - starts[first]);
    for (size_t i = first; i < last; i++) reading += (reading.empty() ? "" : std::string(1, kSeparator)) + syls[i];
  }
  return std::make_pair(word, reading);
}

void PinyinComposer::reloadWords() {
  decoder_.forgetRefined();
  locks_.clear();
  undoStack_.clear();
  walk();
}

bool PinyinComposer::forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd) {
  if (!userChoices_) return false;
  std::string reading = readingOf(segment, value, fromEnd);
  if (reading.empty()) reading = segment.reading;
  bool ok = userChoices_->forget(reading, value);
  if (!ok && reading != segment.reading) ok = userChoices_->forget(segment.reading, value);
  if (!ok) return false;
  decoder_.forgetRefined();
  walk();
  return true;
}

bool PinyinComposer::applyLockChoice(size_t segStartSyl, size_t segAtomStart, size_t segAtomEnd,
                                     const std::string& displaced, size_t candAtomStart, size_t candAtomEnd,
                                     const std::string& text, const std::string& canonicalReading,
                                     const std::string& tonedReading, const std::vector<size_t>& sylEnds,
                                     bool isSpecial, bool isMacro) {
  UndoEntry undo{segStartSyl, locks_, atoms_, atomCursor_};

  std::erase_if(locks_, [&](const Lock& l) {
    return !(l.atomEnd <= candAtomStart || l.atomStart >= candAtomEnd);
  });

  Lock lk;
  lk.atomStart = candAtomStart;
  lk.atomEnd = candAtomEnd;
  lk.text = text;
  lk.reading = !tonedReading.empty() ? tonedReading : canonicalReading;
  lk.sylEnds = sylEnds.empty() ? std::vector<size_t>{candAtomEnd} : sylEnds;
  lk.isMacro = isMacro;
  locks_.push_back(std::move(lk));
  std::sort(locks_.begin(), locks_.end(), [](const Lock& a, const Lock& b) { return a.atomStart < b.atomStart; });

  undoStack_.push_back(std::move(undo));
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  walk();

  if (isSpecial || isMacro || (!canonicalReading.empty() && canonicalReading[0] == '_')) {
    recentSinglePicks_.clear();
    return true;
  }

  bool isDefaultPick = (candAtomStart == segAtomStart && candAtomEnd == segAtomEnd && text == displaced);
  if (isDefaultPick) return true;

  std::string learnReading = canonicalReading;
  size_t chosenStartSyl = 0;
  std::string previousReading, previousValue, hanContext = decoder_.hanBefore();
  for (size_t i = 0; i < segments_.size(); i++) {
    if (segmentAtomSpans_[i].second <= candAtomStart) hanContext += segments_[i].text;
    if (segmentAtomSpans_[i].second == candAtomStart) {
      previousReading = segments_[i].reading;
      previousValue = segments_[i].text;
    }
    if (segmentAtomSpans_[i].first == candAtomStart) chosenStartSyl = segments_[i].start;
  }

  if (userModel_) {
    userModel_->observe(LatticeDecoder::UserKey(previousReading, previousValue, learnReading), text, LatticeDecoder::Now());
  }
  if (userChoices_) {
    size_t sylLen = std::max<size_t>(1, sylEnds.size());
    std::string nextSyl = (chosenStartSyl + sylLen < syllables_.size()) ? syllables_[chosenStartSyl + sylLen].reading : "";
    userChoices_->observe(hanContext, nextSyl, learnReading, text, displaced);

    if (sylLen == 1 && CharModel::CodePoints(text).size() == 1) {
      if (!recentSinglePicks_.empty() && recentSinglePicks_.back().pos + 1 != chosenStartSyl) {
        recentSinglePicks_.clear();
      }
      recentSinglePicks_.push_back({chosenStartSyl, tonedReading.empty() ? learnReading : tonedReading, text});
      if (recentSinglePicks_.size() > 4) recentSinglePicks_.erase(recentSinglePicks_.begin());
      if (recentSinglePicks_.size() >= 2) {
        std::string joinedReading, joinedWord;
        for (size_t i = 0; i < recentSinglePicks_.size(); i++) {
          if (i > 0) joinedReading += kSeparator;
          joinedReading += recentSinglePicks_[i].reading;
          joinedWord += recentSinglePicks_[i].word;
        }
        userChoices_->learnNewWord(joinedReading, joinedWord, false);
      }
    } else {
      recentSinglePicks_.clear();
    }
  }
  return true;
}

bool PinyinComposer::choose(const Segment& segment, const std::string& value, bool fromEnd) {
  if (syllables_.empty() || segment.start >= syllables_.size()) return false;
  std::string displaced = segment.text;
  size_t segEndSyl = std::min(segment.start + segment.length, syllables_.size());
  size_t segAtomStart = syllables_[segment.start].atomStart;
  size_t segAtomEnd = syllables_[segEndSyl - 1].atomEnd;

  auto cands = gatherCandidates(segment, fromEnd);
  for (const CandidateInfo& cand : cands) {
    if (cand.text != value) continue;
    return applyLockChoice(segment.start, segAtomStart, segAtomEnd, displaced,
                           cand.atomStart, cand.atomEnd, cand.text, cand.canonicalReading,
                           cand.tonedReading, cand.syllableEnds, cand.isSpecial, cand.isMacro);
  }
  return false;
}

// MARK: Native Pinyin APIs

bool PinyinComposer::moveAtomCursor(int delta) {
  if (atoms_.empty() || delta == 0) return false;
  size_t next = atomCursor_;
  if (delta < 0) {
    if (next == 0) return false;
    next--;
    if (const Lock* lk = lockContaining(next)) next = lk->atomStart;
  } else {
    if (next >= atoms_.size()) return false;
    if (const Lock* lk = lockContaining(next)) next = lk->atomEnd;
    else next++;
  }
  if (next == atomCursor_) return false;
  atomCursor_ = next;
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  walk();
  return true;
}

void PinyinComposer::setAtomCursor(size_t pos) {
  pos = std::min(pos, atoms_.size());
  if (const Lock* lk = lockContaining(pos)) {
    pos = (pos - lk->atomStart) <= (lk->atomEnd - pos) ? lk->atomStart : lk->atomEnd;
  }
  atomCursor_ = pos;
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  walk();
}

bool PinyinComposer::deleteForwardAtom() {
  if (atomCursor_ >= atoms_.size()) return false;
  undoStack_.clear();
  symbolsHidden_ = false;
  if (const Lock* lk = lockContaining(atomCursor_)) {
    size_t delStart = lk->atomStart;
    size_t delEnd = lk->sylEnds.empty() ? lk->atomEnd : lk->sylEnds.front();
    eraseAtoms(delStart, delEnd);
    atomCursor_ = delStart;
  } else {
    eraseAtoms(atomCursor_, atomCursor_ + 1);
  }
  hasOpenSyllable_ = false;
  walk();
  return true;
}

std::string PinyinComposer::rawAtomKeys() const {
  std::string out;
  out.reserve(atoms_.size());
  for (const Atom& a : atoms_) {
    if (a.isSpecial) return {};
    out.push_back(a.key);
  }
  return out;
}

size_t PinyinComposer::firstUnlockedSegment() const {
  for (const Segment& seg : segments_) {
    if (!seg.chosen && !seg.reading.starts_with('_')) return seg.start;
  }
  return SIZE_MAX;
}

bool PinyinComposer::hasUnlockedSegments() const {
  return firstUnlockedSegment() != SIZE_MAX;
}

std::vector<PinyinComposer::PinyinCandidate> PinyinComposer::progressiveCandidates(size_t targetStartSyl, bool fromEnd) const {
  std::vector<PinyinCandidate> out;
  if (segments_.empty()) return out;

  const bool autoPrefix = (targetStartSyl == SIZE_MAX);
  size_t startSyl = autoPrefix ? firstUnlockedSegment() : targetStartSyl;
  if (startSyl == SIZE_MAX) return out;
  std::optional<Segment> targetSeg = segmentFrom(startSyl);
  if (!targetSeg) return out;

  std::unordered_set<std::string> seen;
  // 1. In progressive prefix mode (fromEnd == false), offer the full decoded sentence over all remaining
  //    unlocked non-special segments as Candidate #1 when >= 2 such segments exist.
  if (autoPrefix && !fromEnd && !targetSeg->reading.starts_with('_')) {
    std::string fullText;
    size_t fullStartAtom = SIZE_MAX, fullEndAtom = 0;
    size_t segCount = 0;
    for (size_t i = 0; i < segments_.size(); ++i) {
      const Segment& seg = segments_[i];
      if (seg.start < startSyl) continue;
      if (seg.chosen || seg.reading.starts_with('_')) break;
      if (fullStartAtom == SIZE_MAX) fullStartAtom = segmentAtomSpans_[i].first;
      fullEndAtom = segmentAtomSpans_[i].second;
      fullText += seg.text;
      ++segCount;
    }
    if (segCount >= 2 && !fullText.empty() && seen.insert(fullText).second) {
      PinyinCandidate full;
      full.kind = PinyinCandidate::Kind::kFullSentence;
      full.atomStart = fullStartAtom;
      full.atomEnd = fullEndAtom;
      full.text = std::move(fullText);
      out.push_back(std::move(full));
    }
  }

  // 2. Prefix words, alternative syllable splits, homophones, and single characters from gatherCandidates.
  for (const CandidateInfo& ci : gatherCandidates(*targetSeg, fromEnd)) {
    if (!seen.insert(ci.text).second) continue;
    PinyinCandidate pc;
    if (ci.isSpecial) pc.kind = PinyinCandidate::Kind::kSpecial;
    else if (ci.isMacro) pc.kind = PinyinCandidate::Kind::kMacro;
    else if (CharModel::CodePoints(ci.text).size() <= 1) pc.kind = PinyinCandidate::Kind::kSingleChar;
    else pc.kind = PinyinCandidate::Kind::kPhrase;
    pc.atomStart = ci.atomStart;
    pc.atomEnd = ci.atomEnd;
    pc.text = ci.text;
    pc.canonicalReading = ci.canonicalReading;
    pc.tonedReading = ci.tonedReading;
    pc.syllableLetters = ci.syllableLetters;
    pc.syllableEnds = ci.syllableEnds;
    pc.isFuzzy = ci.isFuzzy;
    out.push_back(std::move(pc));
  }
  return out;
}

bool PinyinComposer::chooseProgressive(const PinyinCandidate& cand) {
  if (atoms_.empty()) return false;
  if (cand.kind == PinyinCandidate::Kind::kFullSentence) {
    UndoEntry undo{firstUnlockedSegment() == SIZE_MAX ? 0 : firstUnlockedSegment(), locks_, atoms_, atomCursor_};
    std::vector<Lock> newLocks;
    for (size_t i = 0; i < segments_.size(); ++i) {
      const auto [aStart, aEnd] = segmentAtomSpans_[i];
      if (aStart < cand.atomStart || aEnd > cand.atomEnd) continue;
      if (segments_[i].chosen) continue;
      Lock lk;
      lk.atomStart = aStart;
      lk.atomEnd = aEnd;
      lk.text = segments_[i].text;
      lk.reading = ownReading(segments_[i].reading, segments_[i].text);
      if (lk.reading.empty()) lk.reading = segments_[i].reading;
      lk.isMacro = segments_[i].macro;
      for (size_t s = segments_[i].start; s < segments_[i].start + segments_[i].length && s < syllables_.size(); ++s) {
        lk.sylEnds.push_back(syllables_[s].atomEnd);
      }
      if (lk.sylEnds.empty()) lk.sylEnds.push_back(aEnd);
      newLocks.push_back(std::move(lk));
    }
    if (newLocks.empty()) return false;
    std::erase_if(locks_, [&](const Lock& l) { return !(l.atomEnd <= cand.atomStart || l.atomStart >= cand.atomEnd); });
    for (Lock& lk : newLocks) locks_.push_back(std::move(lk));
    std::sort(locks_.begin(), locks_.end(), [](const Lock& a, const Lock& b) { return a.atomStart < b.atomStart; });
    undoStack_.push_back(std::move(undo));
    hasOpenSyllable_ = false;
    symbolsHidden_ = false;
    recentSinglePicks_.clear();
    walk();
    return true;
  }

  size_t segStartSyl = 0;
  size_t segAtomStart = cand.atomStart;
  size_t segAtomEnd = cand.atomEnd;
  std::string displaced;
  for (size_t i = 0; i < segments_.size(); ++i) {
    if (segmentAtomSpans_[i].first == cand.atomStart) {
      segStartSyl = segments_[i].start;
      segAtomStart = segmentAtomSpans_[i].first;
      segAtomEnd = segmentAtomSpans_[i].second;
      displaced = segments_[i].text;
      break;
    }
  }
  return applyLockChoice(segStartSyl, segAtomStart, segAtomEnd, displaced,
                         cand.atomStart, cand.atomEnd, cand.text, cand.canonicalReading,
                         cand.tonedReading, cand.syllableEnds,
                         cand.kind == PinyinCandidate::Kind::kSpecial,
                         cand.kind == PinyinCandidate::Kind::kMacro);
}

bool PinyinComposer::chooseEdgeChar(const PinyinCandidate& cand, bool last) {
  if (atoms_.empty() || cand.kind == PinyinCandidate::Kind::kSpecial || cand.kind == PinyinCandidate::Kind::kMacro) {
    return false;
  }
  std::vector<size_t> starts;
  for (size_t pos = 0; pos < cand.text.size();) {
    starts.push_back(pos);
    NextCodePoint(cand.text, pos);
  }
  starts.push_back(cand.text.size());
  if (starts.size() - 1 < 2) return false;

  const size_t idx = last ? (starts.size() - 2) : 0;
  std::string ch = cand.text.substr(starts[idx], starts[idx + 1] - starts[idx]);

  size_t segStartSyl = 0;
  for (size_t i = 0; i < segments_.size(); ++i) {
    if (segmentAtomSpans_[i].first == cand.atomStart) {
      segStartSyl = segments_[i].start;
      break;
    }
  }
  UndoEntry undo{segStartSyl, locks_, atoms_, atomCursor_};
  std::erase_if(locks_, [&](const Lock& l) {
    return !(l.atomEnd <= cand.atomStart || l.atomStart >= cand.atomEnd);
  });
  Lock lk;
  lk.atomStart = cand.atomStart;
  lk.atomEnd = cand.atomEnd;
  lk.text = std::move(ch);
  lk.reading = std::string(kLiteralPrefix) + lk.text;
  lk.sylEnds = {cand.atomEnd};
  lk.isMacro = false;
  locks_.push_back(std::move(lk));
  std::sort(locks_.begin(), locks_.end(), [](const Lock& a, const Lock& b) { return a.atomStart < b.atomStart; });
  undoStack_.push_back(std::move(undo));
  hasOpenSyllable_ = false;
  symbolsHidden_ = false;
  recentSinglePicks_.clear();
  walk();
  return true;
}

PinyinComposer::PreeditView PinyinComposer::formatPreedit(bool shuangpinKeys,
                                                          const std::vector<std::string>* activeCandSpelling,
                                                          size_t activeSegStart, size_t activeSegEnd,
                                                          size_t selectFromSyl, size_t selectToSyl) const {
  PreeditView view;
  const size_t count = syllables_.size();
  const bool rawShuangpin = shuangpinKeys && Reading::IsShuangpin(romanization_);
  std::u16string text;
  std::vector<uint32_t> starts(count), ends(count);
  std::vector<bool> spelled(count, false);
  std::string open = shownRaw_.empty() ? "" : (rawShuangpin ? shownRaw_ : openSpelling());

  bool caretPlaced = false;
  uint32_t caret = 0;
  size_t learnCaret = 0;

  for (const Segment& segment : segments_) {
    std::vector<std::string> letters;
    if (!segment.chosen && segment.reading[0] != '_') {
      std::istringstream syls(segment.reading);
      size_t at = segment.start;
      for (std::string syl; std::getline(syls, syl, '-'); at++) {
        std::string typed = rawShuangpin ? typedKeys(at) : typedLetters(at);
        letters.push_back(typed.empty() && !rawShuangpin ? Reading::Spell(romanization_, syl) : typed);
      }
    }
    if (letters.size() == segment.length && !open.empty() && cursor_ > segment.start && cursor_ <= segment.start + segment.length) {
      letters[cursor_ - 1 - segment.start] = open;
    }
    bool asLetters = letters.size() == segment.length &&
                     std::none_of(letters.begin(), letters.end(), [](const std::string& l) { return l.empty(); });
    if (asLetters) {
      view.learning += ' ';
      if (cursor_ > segment.start) learnCaret = view.learning.size();

      if (activeCandSpelling && !activeCandSpelling->empty() && !rawShuangpin && activeSegStart == segment.start) {
        if (segment.start > 0 && spelled[segment.start - 1]) text += u' ';
        uint32_t spanStart = static_cast<uint32_t>(text.size());
        for (size_t k = 0; k < activeCandSpelling->size(); k++) {
          if (k > 0) text += u' ';
          text += ToUtf16((*activeCandSpelling)[k]);
        }
        uint32_t spanEnd = static_cast<uint32_t>(text.size());
        for (size_t i = 0; i < segment.length; i++) {
          size_t at = segment.start + i;
          starts[at] = spanStart;
          ends[at] = spanEnd;
          spelled[at] = true;
        }
        continue;
      }

      if (segment.length > 1 && !rawShuangpin && Utf16Length(segment.text) > segment.length) {
        ownReading(segment.reading, segment.text, &letters);
      }

      for (size_t i = 0; i < segment.length; i++) {
        size_t at = segment.start + i;
        if (at > 0 && spelled[at - 1] && !rawShuangpin) text += u' ';
        starts[at] = static_cast<uint32_t>(text.size());
        std::u16string piece = ToUtf16(letters[i]);
        // Exact letter-level caret inside this syllable when atomCursor_ falls within [atomStart, atomEnd].
        if (!caretPlaced && at < syllables_.size()) {
          const SyllableSpan& ss = syllables_[at];
          if (atomCursor_ <= ss.atomStart) {
            caret = starts[at];
            caretPlaced = true;
          } else if (atomCursor_ < ss.atomEnd) {
            size_t offset = atomCursor_ - ss.atomStart;
            size_t atomSpan = ss.atomEnd - ss.atomStart;
            uint32_t u16Offset = (piece.size() == atomSpan)
                                     ? static_cast<uint32_t>(offset)
                                     : static_cast<uint32_t>((offset * piece.size()) / std::max<size_t>(1, atomSpan));
            caret = starts[at] + std::min<uint32_t>(u16Offset, static_cast<uint32_t>(piece.size()));
            caretPlaced = true;
          }
        }
        text += piece;
        ends[at] = static_cast<uint32_t>(text.size());
        spelled[at] = true;
      }
    } else {
      uint32_t start = static_cast<uint32_t>(text.size());
      std::u16string word = ToUtf16(segment.text);
      bool perSyllable = word.size() == segment.length;
      if (!caretPlaced && segment.start < syllables_.size() && atomCursor_ <= syllables_[segment.start].atomStart) {
        caret = start;
        caretPlaced = true;
      }
      text += word;
      for (size_t i = 0; i < segment.length; i++) {
        starts[segment.start + i] = perSyllable ? start + static_cast<uint32_t>(i) : start;
        ends[segment.start + i] = perSyllable ? start + static_cast<uint32_t>(i) + 1 : static_cast<uint32_t>(text.size());
      }
      view.learning += (segment.macro || segment.reading == "_raw") ? " " : segment.text;
      if (cursor_ >= segment.start + segment.length || (segment.macro && cursor_ > segment.start)) {
        learnCaret = view.learning.size();
      } else if (cursor_ > segment.start) {
        size_t pos = 0;
        for (size_t i = segment.start; i < cursor_ && pos < segment.text.size(); ++i) {
          NextCodePoint(segment.text, pos);
        }
        learnCaret = view.learning.size() - segment.text.size() + pos;
      }
    }
  }

  if (!caretPlaced) caret = static_cast<uint32_t>(text.size());

  if (std::u16string pending = ToUtf16(pendingRaw_.empty() || rawShuangpin ? pendingRaw_ : openSpelling()); !pending.empty()) {
    bool before = !rawShuangpin && cursor_ > 0 && cursor_ <= count && spelled[cursor_ - 1];
    bool after = !rawShuangpin && !before && cursor_ < count && spelled[cursor_];
    std::u16string inserted = (before ? u" " : u"") + pending + (after ? u" " : u"");
    text.insert(caret, inserted);
    caret += static_cast<uint32_t>(inserted.size()) - (after ? 1 : 0);
    view.learning.insert(learnCaret, 1, ' ');
  }

  view.text = ToUtf8(text);
  view.caret = caret;

  size_t from = SIZE_MAX, to = SIZE_MAX;
  if (selectFromSyl < selectToSyl && selectToSyl <= count) {
    from = selectFromSyl;
    to = selectToSyl;
  } else if (activeSegStart != SIZE_MAX) {
    from = activeSegStart;
    to = activeSegEnd;
    if (to == SIZE_MAX) {
      for (const Segment& seg : segments_) {
        if (activeSegStart >= seg.start && activeSegStart < seg.start + seg.length) {
          to = seg.start + seg.length;
          break;
        }
      }
    }
  }
  if (from < to && to <= count) {
    view.activeStart = starts[from];
    view.activeLength = ends[to - 1] - starts[from];
  }
  return view;
}

}  // namespace ProjectKey
