// Optional offline regression test. Link with BlackBear.cpp and the same
// llama/ggml libraries as the app. Arguments: model directory, 16 kHz mono
// float32 PCM file (native byte order), expected transcript without hotwords.
#include "speech/BlackBear.h"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
  if (argc != 4) return 2;
  std::ifstream input(argv[2], std::ios::binary | std::ios::ate);
  const std::streamoff bytes = input.tellg();
  if (bytes <= 0 || bytes % sizeof(float)) return 2;
  std::vector<float> samples(bytes / sizeof(float));
  input.seekg(0);
  if (!input.read(reinterpret_cast<char*>(samples.data()), bytes)) return 2;
  auto model = ProjectKey::BlackBear::Load(argv[1], 4);
  if (!model || !model->transcribe({}, {}).empty()) return 1;

  // Each cold model supplies the reference for a change in the prompt.
  // Reusing the model must also work when the list becomes empty again.
  for (const auto& words : std::vector<std::vector<std::string>>{{}, {"公園", "123"}, {"散步"}, {}}) {
    std::string expected = argv[3];
    if (!words.empty()) {
      auto reference = ProjectKey::BlackBear::Load(argv[1], 4);
      if (!reference) return 1;
      expected = reference->transcribe(samples, words);
    }
    if (expected.empty()) return 1;
    for (int i = 0; i < 2; ++i) {
      if (model->transcribe(samples, words) != expected) return 1;
    }
  }
  std::cout << "BlackBearTest passed\n";
}
