// Project Key as a Big System input method engine: one request of the contract (<bs/ime.h>) in, one
// reply out, until the host goes away.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "ContractClient.h"
#include "Controller.h"
#include "MemorySettings.h"
#include "bs/ime.h"

namespace ProjectKey::BigSystem {

// Where the models are installed: McBopomofo's dictionary with this project's context models.
inline constexpr char kModelDirectory[] = "Apps:\\ProjectKey\\ProjectKey";
// Where the system's downloader puts this project's full models, one folder per release (Models.h).
inline constexpr char kDownloadedModels[] = "Apps:\\ProjectKey\\ProjectKey\\Models";
// The name the engine gives the host.
inline constexpr char kEngineName[] = "Project Key";

// Loads the newest models, downloaded under `downloaded` or installed in `installed`, into `environment`,
// with `settings` and nothing saved per user; false when no data.txt can be read.
bool PrepareEnvironment(Environment& environment, MemorySettings& settings, const std::string& installed,
                        const std::string& downloaded);

class Engine {
 public:
  explicit Engine(Environment& environment) : environment_(environment), controller_(environment, client_) {}

  // Answers the request of `length` bytes in `request`, writing the reply into `reply`; the reply's
  // length, 0 when the request cannot be read and goes unanswered.
  size_t answer(const uint8_t* request, size_t length, uint8_t* reply, size_t capacity);

  // Types one syllable and forgets it, before the host sends anything. The first composition builds the
  // dictionary's reading penalties (a scan of all of data.txt) and runs the sentence model once; done on the
  // first key the user types, that takes longer than the host waits for a reply. Nothing is committed, so
  // nothing is learned.
  void warmUp();

 private:
  bool keyDown(BsImeReader& body);
  void keyUp(BsImeReader& body);
  void focusIn(BsImeReader& body);
  bool clickCandidate(BsImeReader& body);
  bool scrollCandidates(BsImeReader& body);
  // Acts on a request other than the greeting: whether the key or click was taken.
  bool handle(uint16_t kind, BsImeReader& body);

  Environment& environment_;
  ContractClient client_;
  Controller controller_;
};

}  // namespace ProjectKey::BigSystem
