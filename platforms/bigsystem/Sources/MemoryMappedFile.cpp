// McBopomofo's MemoryMappedFile on Big System: the file mapped read-only through <bs/file.h>, its
// pages read in the first time they are touched. Built in place of McBopomofo's own, which needs a
// POSIX mmap; the header is McBopomofo's. fd_ only marks the file open.

#include "MemoryMappedFile.h"

#include <cstring>
#include <utility>

#include "bs/file.h"

namespace McBopomofo {

namespace {
constexpr int kMapped = 0;  // what fd_ holds while a file is mapped; -1 while none is
}  // namespace

MemoryMappedFile::MemoryMappedFile(MemoryMappedFile&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      data_(std::exchange(other.data_, nullptr)),
      length_(std::exchange(other.length_, 0)) {}

MemoryMappedFile& MemoryMappedFile::operator=(MemoryMappedFile&& other) noexcept {
  close();
  fd_ = std::exchange(other.fd_, -1);
  data_ = std::exchange(other.data_, nullptr);
  length_ = std::exchange(other.length_, 0);
  return *this;
}

MemoryMappedFile::~MemoryMappedFile() { close(); }

bool MemoryMappedFile::open(const char* path) {
  if (fd_ != -1) return false;

  const void* view = nullptr;
  uint64_t length = 0;
  if (BS_FAILED(BsMapFile(path, static_cast<uint32_t>(std::strlen(path)), &view, &length))) return false;

  fd_ = kMapped;
  data_ = const_cast<void*>(view);
  length_ = static_cast<size_t>(length);
  return true;
}

void MemoryMappedFile::close() {
  if (fd_ == -1) return;
  BsUnmapFile(data_);
  fd_ = -1;
  length_ = 0;
  data_ = nullptr;
}

}  // namespace McBopomofo
