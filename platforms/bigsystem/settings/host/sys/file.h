// Only what Rows.h names, so Describe.cpp builds on a Windows host; it never locks a file.
#pragma once
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8
inline int flock(int, int) { return -1; }