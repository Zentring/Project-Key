// The text service's side of the pipe against a server that answers late, not
// at all, or drops the connection: a late reply is waited for, a key a busy
// server holds is not sent twice, and one a restarted server dropped is.
// The client talks only to a ProjectKeyServer.exe beside it, so this program is
// built under that name, in a folder of its own.
#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>

#include "TextService/EngineClient.h"
#include "TextService/Globals.h"

namespace ProjectKey {
HINSTANCE gInstance = nullptr;  // the program's own folder
}

using namespace ProjectKey;
using std::chrono::milliseconds;

namespace {

constexpr milliseconds kSlowReply{1200};  // past a hung server's wait, within a busy one's
constexpr milliseconds kNoReply{2600};    // past both
constexpr DWORD kBufferBytes = 4096;

std::atomic<int> gRequests{0};
std::atomic<long long> gDelayMs{0};
std::atomic<bool> gDropNext{false};

void Serve(HANDLE pipe) {
  char buffer[kBufferBytes];
  DWORD read = 0, written = 0;
  while (ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr)) {
    gRequests++;
    if (gDropNext.exchange(false)) break;
    std::this_thread::sleep_for(milliseconds(gDelayMs.load()));
    std::string reply = Protocol::WriteReply(Protocol::Reply{});
    if (!WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr)) break;
  }
  DisconnectNamedPipe(pipe);
  CloseHandle(pipe);
}

HANDLE CreateInstance(const std::wstring& name) {
  HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                 PIPE_UNLIMITED_INSTANCES, kBufferBytes, kBufferBytes, 0, nullptr);
  assert(pipe != INVALID_HANDLE_VALUE);
  return pipe;
}

void Listen(std::wstring name, HANDLE pipe) {
  for (;;) {
    if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
      std::thread(Serve, pipe).detach();
    } else {
      CloseHandle(pipe);
    }
    pipe = CreateInstance(name);
  }
}

struct Outcome {
  bool answered;
  int requests;  // as the server counted them
  milliseconds took;
};

Outcome Send(EngineClient& client) {
  int before = gRequests;
  auto start = std::chrono::steady_clock::now();
  bool answered = client.send({Protocol::Request::kState}).has_value();
  auto took = std::chrono::duration_cast<milliseconds>(std::chrono::steady_clock::now() - start);
  return {answered, gRequests - before, took};
}

}  // namespace

int main() {
  std::wstring name = L"\\\\.\\pipe\\ProjectKeyClientTest-" + std::to_wstring(GetCurrentProcessId());
  std::thread(Listen, name, CreateInstance(name)).detach();
  EngineClient client(name);

  gDelayMs = kSlowReply.count();
  Outcome slow = Send(client);
  assert(slow.answered && slow.requests == 1);

  gDelayMs = kNoReply.count();
  Outcome unanswered = Send(client);
  assert(!unanswered.answered && unanswered.requests == 1);

  Outcome stalled = Send(client);
  assert(!stalled.answered && stalled.requests == 1 && stalled.took < kSlowReply);

  gDelayMs = 0;
  assert(Send(client).answered);
  gDelayMs = kSlowReply.count();
  assert(Send(client).answered);  // an answer brought the long wait back

  gDelayMs = 0;
  gDropNext = true;
  Outcome dropped = Send(client);
  assert(dropped.answered && dropped.requests == 2);

  std::puts("EngineClientTest passed");
  return 0;
}
