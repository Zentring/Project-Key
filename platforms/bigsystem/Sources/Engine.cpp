#include "Engine.h"

#include "Keys.h"

namespace ProjectKey::BigSystem {

bool PrepareEnvironment(Environment& environment, MemorySettings& settings, const std::string& directory) {
  // No downloaded releases: the installed models are the only ones.
  if (!UseNewestModels(environment, directory, "")) return false;
  environment.userModel = NewUserModel();
  // Empty paths: what the user types is learned for this session only, until a place for it is decided.
  environment.personal = std::make_shared<PersonalModel>();
  environment.userChoices = std::make_shared<UserChoices>();
  environment.settings = &settings;
  return true;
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

void Engine::focusIn(BsImeReader& body) {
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
