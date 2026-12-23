// Keep layout and aggregation in the same C++ code as the other settings apps.
// The CLR frees the returned UTF-8 buffer with CoTaskMemFree.
#include <windows.h>
#include <objbase.h>
#include <cstring>
#include "common/TypingStats.h"

extern "C" __declspec(dllexport) char* TypingReport(const wchar_t* path, int shape, int legends) noexcept {
  ProjectKey::LearningFile::lastFailure = nullptr;
  try {
    ProjectKey::TypingStats stats(ProjectKey::Utf8(std::filesystem::path(path)));
    if (!stats.saved()) return nullptr;
    auto json = stats.report(shape, legends);
    auto* result = static_cast<char*>(CoTaskMemAlloc(json.size() + 1));
    if (result) std::memcpy(result, json.c_str(), json.size() + 1);
    return result;
  } catch (...) {
    return nullptr;
  }
}
