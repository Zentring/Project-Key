// What the models take from <sys/mman.h> on Big System, which maps files through <bs/file.h>
// (MemoryMappedFile.cpp beside Sources) instead of a POSIX mmap.
#pragma once

#include <stddef.h>

#define PROT_READ 1
#define MAP_SHARED 1
#define MAP_FAILED ((void*)-1)

#define MADV_WILLNEED 3
#define MADV_DONTNEED 4

// Advice only: Big System reads a mapped page the first time it is touched and keeps it until the
// mapping goes, with no way yet to hand pages back early, so there is nothing to act on.
inline int madvise(void*, size_t, int) { return 0; }
