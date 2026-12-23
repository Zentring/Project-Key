// The dictation key's state machine (Controller::dictationKey): a held key records until released, a
// double tap records hands-free, Escape cancels, and the transcription comes back to be typed. It works
// on the DictationState the sessions share and asks the client to record, transcribe and show the bars.
#pragma once

#include <chrono>
#include <string>

#include "common/Client.h"
#include "speech/Dictation.h"

namespace ProjectKey {

class DictationController {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;

  static constexpr std::chrono::milliseconds kHold{250}, kDoubleTap{400}, kUndo{500}, kSilent{1500};
  static constexpr std::chrono::seconds kConfirm{30}, kCountdown{10};

  DictationController(DictationState& state, Client& client) : state_(state), client_(client) {}

  // The key pressed or released.
  void key(bool down, TimePoint now);
  // The key while the model is not loaded: still loading, or never downloaded.
  void unavailable(bool loading);
  // The microphone's level while recording, for the bars; stops and transcribes at kDictationLimit.
  void tick(float level, TimePoint now);
  // Escape while dictating: true when it was dictation's.
  bool escape(TimePoint now);
  // A key, a modifier or a reset while the key is held: what it recorded is dropped.
  void interrupt();
  // No model could load to transcribe what was recorded, which is lost.
  void failed();
  // The transcription cleaned of fillers; empty when it was cancelled meanwhile or nothing was recognized.
  std::string finish(const std::string& text);

 private:
  void start(DictationState::Phase phase, TimePoint now);
  void transcribe();
  void cancel();
  void show(TimePoint now);

  DictationState& state_;
  Client& client_;
};

}  // namespace ProjectKey
