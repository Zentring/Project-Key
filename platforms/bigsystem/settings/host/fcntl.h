// Only what Rows.h names, so Describe.cpp builds on a Windows host; it never opens or renames.
#pragma once
#define O_RDWR 2
#define O_CREAT 64
#define O_CLOEXEC 0
#define AT_FDCWD (-100)
#define RENAME_EXCHANGE 2
inline int open(const char*, int, int = 0) { return -1; }
inline int close(int) { return 0; }
template <class... Arguments> int renameat2(Arguments...) { return -1; }