// ProjectKeySetup.exe: this program with the release zip appended (release.yml copies the two
// together). It unpacks the zip into %TEMP% and opens the settings app from it with --setup, whose
// setup window runs the unpacked install.ps1. The folder is removed once the window closes.
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "Common/Process.h"
#include "Common/Win.h"

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kTitle[] = L"Project Key 安裝程式";

// Where the appended zip starts: the end of the last section of this program's PE image.
std::streamoff PayloadOffset(std::ifstream& self) {
  IMAGE_DOS_HEADER dos{};
  self.read(reinterpret_cast<char*>(&dos), sizeof dos);
  self.seekg(dos.e_lfanew + sizeof(DWORD));  // past the "PE\0\0" signature
  IMAGE_FILE_HEADER file{};
  self.read(reinterpret_cast<char*>(&file), sizeof file);
  self.seekg(file.SizeOfOptionalHeader, std::ios::cur);
  std::streamoff end = 0;
  for (WORD i = 0; i < file.NumberOfSections; ++i) {
    IMAGE_SECTION_HEADER section{};
    self.read(reinterpret_cast<char*>(&section), sizeof section);
    end = std::max<std::streamoff>(end, section.PointerToRawData + section.SizeOfRawData);
  }
  return self ? end : -1;
}

// Runs a command line and returns its exit code, or -1 when it cannot start.
long Run(std::wstring command, DWORD flags) {
  HANDLE process = ProjectKey::LaunchUnpackaged(nullptr, std::move(command), flags);
  if (!process) return -1;
  WaitForSingleObject(process, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(process, &code);
  CloseHandle(process);
  return static_cast<long>(code);
}

std::wstring Quoted(const fs::path& path) { return L"\"" + path.wstring() + L"\""; }

int Fail(const wchar_t* message) {
  MessageBoxW(nullptr, message, kTitle, MB_OK | MB_ICONERROR);
  return 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  std::wstring self(32768, L'\0');
  self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
  std::ifstream in(fs::path(self), std::ios::binary);
  std::streamoff offset = PayloadOffset(in);
  in.seekg(0, std::ios::end);
  if (offset <= 0 || in.tellg() <= offset) return Fail(L"安裝程式不完整，請重新下載。");
  in.seekg(offset);
  fs::path dir = fs::temp_directory_path() / (L"ProjectKey-setup-" + std::to_wstring(GetCurrentProcessId()));
  fs::path zip = dir / L"package.zip";
  std::error_code error;
  fs::remove_all(dir, error);
  fs::create_directories(dir, error);
  {
    std::ofstream out(zip, std::ios::binary);
    out << in.rdbuf();
    if (!out) {
      out.close();
      fs::remove_all(dir, error);
      return Fail(L"無法解壓縮安裝檔案，請確認磁碟空間後重試。");
    }
  }
  in.close();
  // Windows' own tar (libarchive) reads zip files.
  wchar_t system[MAX_PATH];
  GetSystemDirectoryW(system, MAX_PATH);
  // Keep package.zip so SetupWindow passes -Zip + SHA-256 digest to elevated install.ps1, which copies
  // and verifies it inside admin-only Program Files before unpacking.
  long unpacked = Run(Quoted(fs::path(system) / L"tar.exe") + L" -xf " + Quoted(zip) + L" -C " + Quoted(dir), CREATE_NO_WINDOW);
  if (unpacked != 0) {
    fs::remove_all(dir, error);
    return Fail(L"無法解壓縮安裝檔案，請確認磁碟空間後重試。");
  }
  long code = Run(Quoted(dir / ProjectKey::SettingsExe()) + L" --setup " + Quoted(dir), 0);
  // Best effort: a file still open stays for Windows' cleanup of %TEMP%.
  fs::remove_all(dir, error);
  if (code == -1) return Fail(L"無法開啟安裝程式。");
  return static_cast<int>(code);
}
