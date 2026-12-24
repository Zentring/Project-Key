#include "Engine.h"

#include <cstdio>

#include "Keys.h"
#include "model/Models.h"

namespace ProjectKey::BigSystem {

bool ModelSources::use(Environment& environment) {
  chosen_ = ModelsDirectory(installed_, downloaded_);
  if (!UseNewestModels(environment, installed_, downloaded_)) return false;
  // UseNewestModels points 日 beside the bundled models, where Big System has none.
  chosenJapanese_.reset();
  useJapanese(environment);
  return true;
}

void ModelSources::useJapanese(Environment& environment) {
  const std::filesystem::path newest = NewestDownload(japanese_);
  if (newest == chosenJapanese_) return;
  chosenJapanese_ = newest;
  environment.japanesePath = newest.empty() ? std::string() : (newest / "japanese.txt").string();
  environment.japanese.reset();
  environment.japaneseBigram.reset();
  if (!newest.empty()) std::fprintf(stderr, "Project Key: Japanese from %s\n", newest.string().c_str());
}

void ModelSources::useNewer(Environment& environment) {
  if (ModelsDirectory(installed_, downloaded_) != chosen_) {
    if (use(environment)) std::fprintf(stderr, "Project Key: models now from %s\n", chosen_.string().c_str());
    return;
  }
  useJapanese(environment);
}

bool PrepareEnvironment(Environment& environment, Settings& settings, ModelSources& models, const std::string& userData) {
  if (!models.use(environment)) return false;
  environment.userModel = NewUserModel();
  environment.personal = std::make_shared<PersonalModel>();
  environment.userChoices = std::make_shared<UserChoices>();
  if (!userData.empty()) UseUserData(environment, userData);
  environment.settings = &settings;
  return true;
}

void UseUserData(Environment& environment, const std::filesystem::path& folder) {
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) {
    std::fprintf(stderr, "Project Key: cannot make %s; learning for this run only\n", folder.string().c_str());
    return;
  }
  environment.personalPath = (folder / "personal.txt").string();
  environment.userChoicesPath = (folder / "choices.txt").string();
  environment.userPhrasesPath = (folder / "phrases.txt").string();
  environment.personal->load(environment.personalPath);
  environment.userChoices->load(environment.userChoicesPath);
}

size_t Engine::answer(const uint8_t* request, size_t length, uint8_t* reply, size_t capacity) {
  BsImeHeader header;
  BsImeReader body;
  // Unreadable, even its sequence number cannot be trusted; the host lets the key through when no reply comes.
  if (!BsParseImeHeader(request, length, &header, &body)) return 0;

  if (header.kind == BS_IME_MSG_HELLO) {
    BsImeWriter writer = BsBeginImeHelloReply(reply, capacity, header.sequence, kEngineName, sizeof kEngineName - 1);
    controller_.showMode();
    client_.writeOperations(writer);
    return BsFinishImeMessage(&writer);
  }

  const bool handled = handle(header.kind, body);
  BsImeWriter writer = BsBeginImeReply(reply, capacity, header.sequence, handled ? 1 : 0);
  client_.writeOperations(writer);
  return BsFinishImeMessage(&writer);
}

bool Engine::handle(uint16_t kind, BsImeReader& body) {
  switch (kind) {
    case BS_IME_MSG_KEY_DOWN:
      return keyDown(body);
    case BS_IME_MSG_KEY_UP:
      keyUp(body);
      return false;
    case BS_IME_MSG_FOCUS_IN:
      focusIn(body);
      return false;
    case BS_IME_MSG_FOCUS_OUT:
      controller_.deactivate();
      return false;
    case BS_IME_MSG_RESET:
      controller_.reset();
      return false;
    case BS_IME_MSG_CLICK_CANDIDATE:
      return clickCandidate(body);
    case BS_IME_MSG_SCROLL_CANDIDATES:
      return scrollCandidates(body);
    case BS_IME_MSG_TOGGLE_MODE:
      controller_.toggleMode();
      return true;
    case BS_IME_MSG_TEXT_BEFORE_CARET:
      textBeforeCaret(body);
      return false;
    default:
      // A kind from a later version of the contract: answered, and left alone.
      return false;
  }
}

bool Engine::keyDown(BsImeReader& body) {
  BsImeKey key;
  if (!BsReadImeKey(&body, &key)) return false;
  // Modifiers go on to the app either way: the Controller only watches them.
  switch (ModifierOf(key)) {
    case ModifierKey::kShift:
      controller_.handleShift(true);
      return false;
    case ModifierKey::kCapsLock:
      controller_.handleCapsLock();
      return false;
    case ModifierKey::kOther:
      controller_.handleOtherModifier();
      return false;
    case ModifierKey::kNone:
      return controller_.handleKey(KeyEventOf(key));
  }
  return false;
}

void Engine::warmUp() {
  constexpr char kSyllable[] = "rup ";  // ㄐㄧㄣ, then Space to compose it
  for (const char* typed = kSyllable; *typed; ++typed) {
    BsImeKey key{};
    key.key = *typed == ' ' ? BS_IME_KEY_SPACE : BS_IME_KEY_CHARACTER;
    key.physical = static_cast<uint32_t>(*typed);
    key.text = BsImeString{typed, 1};
    controller_.handleKey(KeyEventOf(key));
  }
  controller_.reset();
  client_.discardOperations();
}

void Engine::keyUp(BsImeReader& body) {
  BsImeKey key;
  // A lone Shift switches 中/英 when it is released.
  if (BsReadImeKey(&body, &key) && ModifierOf(key) == ModifierKey::kShift) controller_.handleShift(false);
}

void Engine::textBeforeCaret(BsImeReader& body) {
  BsImeString text = BsReadImeString(&body);
  if (body.ok) client_.setTextBeforeCaret(std::string(text.text, text.length));
}

void Engine::focusIn(BsImeReader& body) {
  if (refresh_) refresh_();
  client_.forgetTextBeforeCaret();
  BsImeString app = BsReadImeString(&body);
  if (!body.ok) return;
  controller_.setApp(std::string(app.text, app.length));
  controller_.showMode();
}

bool Engine::clickCandidate(BsImeReader& body) {
  const int32_t row = BsReadImeI32(&body);
  const int32_t cell = BsReadImeI32(&body);
  if (!body.ok) return false;
  controller_.clickCandidate(row, cell);
  return true;
}

bool Engine::scrollCandidates(BsImeReader& body) {
  const int32_t rows = BsReadImeI32(&body);
  return body.ok && controller_.scrollCandidates(rows);
}

}  // namespace ProjectKey::BigSystem
