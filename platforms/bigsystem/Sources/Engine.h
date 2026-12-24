// Project Key as a Big System input method engine: one request of the contract (<bs/ime.h>) in, one
// reply out, until the host goes away.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "ContractClient.h"
#include "controller/Controller.h"
#include "MemorySettings.h"
#include "StoredSettings.h"
#include "bs/ime.h"

namespace ProjectKey::BigSystem {

// Where the models are installed: McBopomofo's dictionary with this project's context models.
inline constexpr char kModelDirectory[] = "Apps:\\ProjectKey\\ProjectKey";
// Where the system's downloader puts this project's full models, one folder per release (Models.h).
inline constexpr char kDownloadedModels[] = "Apps:\\ProjectKey\\ProjectKey\\Models";
// 日's lexicon, word pairs and readings as fetch downloads them (CC BY-SA, so not installed with the
// system): one folder per release, named and stamped like the models. Without one, 日 is not offered.
inline constexpr char kDownloadedJapanese[] = "Apps:\\ProjectKey\\ProjectKey\\Japanese";
// The user's own data: what was learned (personal.txt, choices.txt) and the user's phrases (phrases.txt,
// exclude-phrases.txt), in the user's data folder for this program.
inline constexpr char kUserDataDirectory[] = "Me:\\Data\\ProjectKey\\ProjectKey";
// The name the engine gives the host.
inline constexpr char kEngineName[] = "Project Key";

// Loads the newest models, downloaded under `downloaded` or installed in `installed`, into `environment`,
// with `settings`, learning into and reading the user's phrases from `userData` (empty: this run only);
// false when no data.txt can be read.
// Learns into, and reads the user's phrases from, files in `folder`, made when missing.
void UseUserData(Environment& environment, const std::filesystem::path& folder);

class ModelSources;
bool PrepareEnvironment(Environment& environment, Settings& settings, ModelSources& models, const std::string& userData);

class Engine {
 public:
  explicit Engine(Environment& environment) : environment_(environment), controller_(environment, client_) {}

  // Run each time focus enters a field, before the Controller hears of it: the moment to take up what
  // other programs changed meanwhile (models fetch installed, settings the settings page wrote), as
  // Big System has no notification for either. Focus changes are rare enough to look every time.
  void onFocusIn(std::function<void()> refresh) { refresh_ = std::move(refresh); }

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
  void textBeforeCaret(BsImeReader& body);
  bool clickCandidate(BsImeReader& body);
  bool scrollCandidates(BsImeReader& body);
  // Acts on a request other than the greeting: whether the key or click was taken.
  bool handle(uint16_t kind, BsImeReader& body);

  Environment& environment_;
  ContractClient client_;
  Controller controller_;
  std::function<void()> refresh_;
};

// The models folder in use, and what to do when a newer one is downloaded while the engine runs.
class ModelSources {
 public:
  ModelSources(std::string installed, std::string downloaded, std::string japanese)
      : installed_(std::move(installed)), downloaded_(std::move(downloaded)), japanese_(std::move(japanese)) {}

  // Loads the newest models into `environment`; false when none can be read.
  bool use(Environment& environment);
  // Loads a newer download, if one came since. A damaged one is tried once: the models in use stay.
  void useNewer(Environment& environment);

 private:
  // Points 日 at the newest downloaded release, read the next time the mode is switched to.
  void useJapanese(Environment& environment);

  std::string installed_, downloaded_, japanese_;
  std::filesystem::path chosen_;
  // Unset until the first look, so that "nothing downloaded" also clears upstream's default path.
  std::optional<std::filesystem::path> chosenJapanese_;
};

}  // namespace ProjectKey::BigSystem
