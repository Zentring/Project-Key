#include "SelfTest.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>

#include "Engine.h"
#include "Models.h"

namespace ProjectKey::BigSystem {

namespace {

using Clock = std::chrono::steady_clock;

constexpr char kTypedKeys[] = "rup wu0 ";  // ㄐㄧㄣ ㄊㄧㄢ in the standard Zhuyin layout
constexpr char kExpected[] = "今天";
constexpr int kExitPassed = 0, kExitFailed = 1;

long long MillisecondsSince(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// A KEY_DOWN request as the host writes it (BsReadImeKey reads it back).
size_t WriteKeyDown(uint8_t* buffer, uint32_t sequence, uint32_t key, char typed) {
  BsImeWriter writer = BsBeginImeMessage(buffer, BS_IME_MAX_MESSAGE_BYTES, static_cast<uint16_t>(BS_IME_MSG_KEY_DOWN), sequence);
  BsWriteImeU32(&writer, key);
  BsWriteImeU32(&writer, 0);  // modifiers
  BsWriteImeU32(&writer, 0);  // digit
  BsWriteImeU32(&writer, static_cast<uint32_t>(typed));
  BsWriteImeString(&writer, &typed, typed ? 1 : 0);
  return BsFinishImeMessage(&writer);
}

// The text of every INSERT_TEXT in a reply.
std::string InsertedBy(const uint8_t* reply, size_t length) {
  BsImeHeader header;
  BsImeReader body;
  std::string inserted;
  if (!BsParseImeHeader(reply, length, &header, &body)) return inserted;
  BsReadImeU32(&body);  // whether the key was taken
  while (body.ok && body.position < body.length) {
    const uint16_t operationLength = BsReadImeU16(&body);
    const uint16_t operation = BsReadImeU16(&body);
    if (operationLength < BS_IME_OPERATION_HEADER_BYTES) break;
    BsImeReader content = BsMakeImeReader(BsTakeImeBytes(&body, operationLength - BS_IME_OPERATION_HEADER_BYTES),
                                          operationLength - BS_IME_OPERATION_HEADER_BYTES);
    if (operation != BS_IME_OP_INSERT_TEXT) continue;
    BsImeString text = BsReadImeString(&content);
    if (content.ok) inserted.append(text.text, text.length);
  }
  return inserted;
}

struct Typing {
  std::string inserted;
  long long slowestMilliseconds = 0;
  std::string keyMilliseconds;  // each key's, in the order typed: the first reads in the model pages it needs
};

// Sends kTypedKeys and then Return, as the host would.
Typing TypeToday(Engine& engine) {
  static uint8_t request[BS_IME_MAX_MESSAGE_BYTES], reply[BS_IME_MAX_MESSAGE_BYTES];
  Typing typing;
  uint32_t sequence = 0;
  auto press = [&](uint32_t key, char typed) {
    const size_t requestLength = WriteKeyDown(request, ++sequence, key, typed);
    const Clock::time_point start = Clock::now();
    const size_t replyLength = engine.answer(request, requestLength, reply, sizeof reply);
    const long long elapsed = MillisecondsSince(start);
    typing.slowestMilliseconds = std::max(typing.slowestMilliseconds, elapsed);
    typing.keyMilliseconds += (typing.keyMilliseconds.empty() ? "" : " ") + std::to_string(elapsed);
    typing.inserted += InsertedBy(reply, replyLength);
  };
  for (const char* key = kTypedKeys; *key; ++key) press(*key == ' ' ? BS_IME_KEY_SPACE : BS_IME_KEY_CHARACTER, *key);
  press(BS_IME_KEY_RETURN, 0);
  return typing;
}

}  // namespace

int SelfTest() {
  Environment environment;
  MemorySettings settings;
  const Clock::time_point loading = Clock::now();
  if (!PrepareEnvironment(environment, settings, kModelDirectory, kDownloadedModels)) {
    std::printf("Project Key selftest FAIL: cannot load %s\\data.txt\n", kModelDirectory);
    return kExitFailed;
  }
  const long long loadMilliseconds = MillisecondsSince(loading);

  Engine engine(environment);
  // As the engine does before serving (main.cpp), so the keys below are timed as the user meets them.
  const Clock::time_point warming = Clock::now();
  engine.warmUp();
  const long long warmUpMilliseconds = MillisecondsSince(warming);
  // Twice: the first time reads in the pages of the models it needs, the second shows typing as it goes on.
  const Typing first = TypeToday(engine);
  const Typing again = TypeToday(engine);
  const bool passed = first.inserted == kExpected && again.inserted == kExpected;
  // Which models were loaded: a downloaded release's date, or the installed ones.
  const std::string release = ModelsVersion(ModelsDirectory(kModelDirectory, kDownloadedModels));
  std::printf("Project Key selftest %s (typed %s; models %s; bigram=%d, chars=%d, sentence=%d; load %lld ms, warm-up %lld ms, slowest key %lld ms; "
              "keys %s ms, again %s ms)\n",
              passed ? "OK" : "FAIL", first.inserted.c_str(), release.empty() ? "installed" : release.c_str(), environment.bigram != nullptr, environment.chars != nullptr,
              environment.sentences != nullptr, loadMilliseconds, warmUpMilliseconds, std::max(first.slowestMilliseconds, again.slowestMilliseconds),
              first.keyMilliseconds.c_str(), again.keyMilliseconds.c_str());
  return passed ? kExitPassed : kExitFailed;
}

}  // namespace ProjectKey::BigSystem
