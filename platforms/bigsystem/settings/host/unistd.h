// Only what Rows.h names, so Describe.cpp builds on a Windows host; it never touches a file.
#pragma once
#include <sys/stat.h>
#include <cstddef>
#include <fcntl.h>
#define O_WRONLY 1
#define O_EXCL 128
#define O_NOFOLLOW 0
#define O_RDONLY 0
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#endif
using ssize_t = long long;
using uid_t = short;
inline int unlink(const char*) { return -1; }
inline ssize_t write(int, const void*, std::size_t) { return -1; }
inline ssize_t read(int, void*, std::size_t) { return -1; }
inline uid_t getuid() { return 0; }
inline int fsync(int) { return -1; }
// A Windows path's c_str() is wide.
inline int open(const wchar_t*, int, int = 0) { return -1; }
inline int unlink(const wchar_t*) { return -1; }
// LearningFile.h names these only off Windows; RemoveUserData, never called here, walks them.
namespace ProjectKey::LearningFile {
inline constexpr const char* kLearningFiles[] = {""};
}
