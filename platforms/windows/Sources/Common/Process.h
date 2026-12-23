// Starts unpackaged child processes without inheriting a host MSIX app's package identity.
// Shared by the text service, the engine server, and the setup stub.
#pragma once

#include <windows.h>
#include <appmodel.h>

#include <cstddef>
#include <memory>
#include <string>

namespace ProjectKey {

// Whether the current process carries an MSIX/AppX package identity (including full-trust
// packaged desktop apps such as Microsoft Teams, which are not AppContainers).
inline bool HasPackageIdentity() {
  UINT32 length = 0;
  LONG result = GetCurrentPackageFullName(&length, nullptr);
  return result == ERROR_SUCCESS || result == ERROR_INSUFFICIENT_BUFFER;
}

// Starts a process outside any MSIX desktop-app runtime environment so it does not inherit the
// caller's package identity or file/registry virtualization. Returns the new process handle
// (owned by the caller), or nullptr on failure.
inline HANDLE LaunchUnpackaged(const wchar_t* application, std::wstring command, DWORD creationFlags = 0) {
  wchar_t* commandLine = command.empty() ? nullptr : command.data();
  PROCESS_INFORMATION process{};
  if (!HasPackageIdentity()) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (!CreateProcessW(application, commandLine, nullptr, nullptr, FALSE, creationFlags, nullptr, nullptr, &startup, &process)) {
      return nullptr;
    }
    CloseHandle(process.hThread);
    return process.hProcess;
  }

  SIZE_T attributeBytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
  if (attributeBytes == 0) return nullptr;

  auto storage = std::make_unique<std::byte[]>(attributeBytes);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.get());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes)) return nullptr;

  // Declared before the guard so reverse destruction runs DeleteProcThreadAttributeList while
  // `policy` is still alive (UpdateProcThreadAttribute stores the pointer).
  DWORD policy = PROCESS_CREATION_DESKTOP_APP_BREAKAWAY_ENABLE_PROCESS_TREE;
  struct AttributeListGuard {
    LPPROC_THREAD_ATTRIBUTE_LIST list;
    ~AttributeListGuard() { DeleteProcThreadAttributeList(list); }
  } cleanup{attributes};

  if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_DESKTOP_APP_POLICY, &policy, sizeof(policy), nullptr, nullptr)) {
    return nullptr;
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.lpAttributeList = attributes;
  if (!CreateProcessW(application, commandLine, nullptr, nullptr, FALSE,
                      creationFlags | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &process)) {
    return nullptr;
  }
  CloseHandle(process.hThread);
  return process.hProcess;
}

}  // namespace ProjectKey
