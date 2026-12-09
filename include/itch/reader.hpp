#pragma once
// MappedFile + frame walker for NASDAQ BinaryFILE 1.00 (the container of the daily ITCH files).
//
// BinaryFILE §1.1: each record is a 2-byte big-endian payload length, then the payload (one ITCH message).
// BinaryFILE §1.2: a zero length marks the end of the session; a file without it is incomplete.
//
// Why mmap: zero copies, the kernel's page cache is the buffer. Why windows: the day is 11.25 GB, so we
// populate the next 64 MiB window in one call before the loop reaches it (page faults stay out of the
// per-message path and out of latency numbers) and drop the window behind us with MADV_DONTNEED (it only
// unmaps our view; the page cache keeps the data). That keeps peak RSS near one window instead of 11 GB.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "itch/endian.hpp"

#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22  // Linux 5.14+; older kernels return EINVAL and we fall back to touching pages
#endif

namespace itch {

class MappedFile {
 public:
  explicit MappedFile(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) throw std::runtime_error("open failed: " + path);
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
      ::close(fd);
      throw std::runtime_error("fstat failed: " + path);
    }
    size_ = static_cast<size_t>(st.st_size);
    if (size_ > 0) {  // mmap of length 0 is EINVAL; an empty file is just zero messages
      void* m = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
      if (m == MAP_FAILED) {
        ::close(fd);
        throw std::runtime_error("mmap failed: " + path);
      }
      data_ = static_cast<const char*>(m);
    }
    ::close(fd);  // the mapping keeps the file alive
  }
  ~MappedFile() {
    if (data_) ::munmap(const_cast<char*>(data_), size_);
  }
  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;

  const char* data() const { return data_; }
  size_t size() const { return size_; }

  // Map [off, off+len) into our page table now. off must be page aligned.
  void populate(size_t off, size_t len) const {
    char* a = const_cast<char*>(data_) + off;
    if (::madvise(a, len, MADV_POPULATE_READ) == 0) return;
    volatile char sink = 0;  // fallback: touch one byte per page
    for (size_t i = 0; i < len; i += 4096) sink = sink + a[i];
  }
  // Drop [off, off+len) from our page table (page cache untouched). off must be page aligned.
  void release(size_t off, size_t len) const {
    if (len) ::madvise(const_cast<char*>(data_) + off, len, MADV_DONTNEED);
  }

 private:
  const char* data_ = nullptr;
  size_t size_ = 0;
};

struct WalkStats {
  uint64_t messages = 0;        // complete frames handed to the callback (the zero-length end frame excluded)
  uint64_t bytes = 0;           // bytes consumed, including the 2-byte length prefixes
  bool end_of_session = false;  // saw the zero-length frame (BinaryFILE §1.2)
  bool truncated = false;       // the file ended inside a frame
  uint64_t populate_ns = 0;     // time spent mapping windows (lets callers report compute time without it)
};

inline constexpr size_t kDefaultWindow = size_t(64) << 20;
inline constexpr size_t kMaxFrame = 2 + 65535;  // a length prefix can claim at most this many bytes

// Calls on_msg(const char* payload, uint16_t len) for every frame, in file order, until the end-of-session
// frame, the end of the file, or `limit` messages. window must be a multiple of the page size.
template <class F>
WalkStats walk(const MappedFile& file, F&& on_msg, uint64_t limit = UINT64_MAX, size_t window = kDefaultWindow) {
  using clock = std::chrono::steady_clock;
  WalkStats st;
  const char* const base = file.data();
  const size_t size = file.size();
  size_t pos = 0, ready = 0, dropped = 0;  // [0, ready) is populated, [0, dropped) was released
  while (st.messages < limit) {
    // One compare per message. The window ahead is populated before any frame can reach past `ready`.
    if (pos + kMaxFrame > ready && ready < size) {
      const size_t keep = pos & ~size_t(4095);  // first page still in use
      file.release(dropped, keep - dropped);
      dropped = keep;
      const size_t end = std::min(size, ready + window);
      auto t0 = clock::now();
      file.populate(ready, end - ready);
      st.populate_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now() - t0).count());
      ready = end;
    }
    if (pos + 2 > size) {
      st.truncated = pos != size;  // a single dangling byte cannot hold a length
      break;
    }
    const uint16_t len = be16(base + pos);
    if (len == 0) {
      st.end_of_session = true;
      pos += 2;
      break;
    }
    if (pos + 2 + len > size) {
      st.truncated = true;
      break;
    }
    on_msg(base + pos + 2, len);
    pos += 2 + size_t(len);
    ++st.messages;
  }
  st.bytes = pos;
  return st;
}

}  // namespace itch
