// Project Key on Big System: an input method engine bs-imhost starts, which hears its requests on the
// channel the host hands it (<bs/ime.h>) and answers each, until the host goes away.

#include <cstdio>
#include <cstring>

#include "Engine.h"
#include "SelfTest.h"

namespace {

constexpr int kExitDeparted = 0, kExitBroken = 1;
constexpr char kSelfTestArgument[] = "--selftest";
constexpr char kRegisterArgument[] = "--register";
constexpr char kUnregisterArgument[] = "--unregister";

// The name Big System lists this input method under, and where its image lives.
constexpr char kRegistrationName[] = "ProjectKey";
constexpr char kImagePath[] = "Apps:\\ProjectKey\\ProjectKey\\projectkey.pgm";

uint8_t gRequest[BS_IME_MAX_MESSAGE_BYTES];
uint8_t gReply[BS_IME_MAX_MESSAGE_BYTES];

// One request, one reply, until the host closes the channel.
int Serve(ProjectKey::BigSystem::Engine& engine) {
  for (;;) {
    uint32_t length = 0;
    const BsStatus received = BsReceiveImeRequest(gRequest, sizeof gRequest, &length);
    if (received == BS_STATUS_PEER_CLOSED) return kExitDeparted;
    if (BS_FAILED(received)) return kExitBroken;
    const size_t replyLength = engine.answer(gRequest, length, gReply, sizeof gReply);
    if (replyLength > 0 && BS_FAILED(BsSendImeReply(gReply, static_cast<uint32_t>(replyLength)))) return kExitBroken;
  }
}

// Installing an input method on Big System means registering it, so the shell starts it at boot.
int Register() {
  const BsStatus status = BsRegisterInputMethod(kRegistrationName, sizeof kRegistrationName - 1, kImagePath,
                                                sizeof kImagePath - 1);
  std::printf("Project Key: register %s -> %d\n", kImagePath, static_cast<int>(status));
  return BS_FAILED(status) ? kExitBroken : kExitDeparted;
}

int Unregister() {
  const BsStatus status = BsUnregisterInputMethod(kRegistrationName, sizeof kRegistrationName - 1);
  std::printf("Project Key: unregister -> %d\n", static_cast<int>(status));
  return BS_FAILED(status) ? kExitBroken : kExitDeparted;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], kSelfTestArgument) == 0) return ProjectKey::BigSystem::SelfTest();
  if (argc > 1 && std::strcmp(argv[1], kRegisterArgument) == 0) return Register();
  if (argc > 1 && std::strcmp(argv[1], kUnregisterArgument) == 0) return Unregister();

  using namespace ProjectKey::BigSystem;
  ProjectKey::Environment environment;
  StoredSettings settings;
  ModelSources models(kModelDirectory, kDownloadedModels, kDownloadedJapanese);
  if (!PrepareEnvironment(environment, settings, models, kUserDataDirectory)) {
    std::fprintf(stderr, "Project Key: cannot load the models in %s\n", kModelDirectory);
    return kExitBroken;
  }
  Engine engine(environment);
  engine.onFocusIn([&] {
    settings.forget();
    models.useNewer(environment);
  });
  engine.warmUp();
  return Serve(engine);
}
