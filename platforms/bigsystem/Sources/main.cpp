// Project Key on Big System: an input method engine bs-imhost starts, which hears its requests on the
// channel the host hands it (<bs/ime.h>) and answers each, until the host goes away.

#include <cstdio>
#include <cstring>

#include "Engine.h"
#include "SelfTest.h"

namespace {

constexpr int kExitDeparted = 0, kExitBroken = 1;
constexpr char kSelfTestArgument[] = "--selftest";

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

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], kSelfTestArgument) == 0) return ProjectKey::BigSystem::SelfTest();

  ProjectKey::Environment environment;
  ProjectKey::BigSystem::MemorySettings settings;
  if (!ProjectKey::BigSystem::PrepareEnvironment(environment, settings, ProjectKey::BigSystem::kModelDirectory,
                                                 ProjectKey::BigSystem::kDownloadedModels)) {
    std::fprintf(stderr, "Project Key: cannot load the models in %s\n", ProjectKey::BigSystem::kModelDirectory);
    return kExitBroken;
  }
  ProjectKey::BigSystem::Engine engine(environment);
  engine.warmUp();
  return Serve(engine);
}
