#include "format/FileReader.hh"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <thread>

#include "format/NestdaqHeaders.hh"

namespace nda::format {

namespace {

constexpr std::uint64_t kFileSinkBlockBytes = sizeof(::FileSinkHeader::Header);
constexpr std::size_t kResyncChunkWords = 1 << 16;

bool IsTrailerMagic(std::uint64_t magic) {
  return magic == ::FileSinkTrailer::MAGIC || magic == ::FileSinkTrailer::v0::MAGIC;
}
static_assert(sizeof(::FileSinkHeader::Header) == 304, "unexpected FileSink header size");
static_assert(sizeof(::FileSinkTrailer::Trailer) == 304, "unexpected FileSink trailer size");

}  // namespace

FileReader::~FileReader() {
  if (fFd >= 0) ::close(fFd);
}

bool FileReader::Open(const std::string& path, std::string& error) {
  fPath = path;
  fFd = ::open(path.c_str(), O_RDONLY);
  if (fFd < 0) {
    error = "cannot open " + path + ": " + std::strerror(errno);
    return false;
  }
  fOffset = 0;
  fInfo = FileInfo{};
  switch (WaitFor(sizeof(std::uint64_t), error)) {
    case Wait::kReady:
      break;
    case Wait::kEnd:
    case Wait::kTrailer:
      error = "empty file " + path;
      return false;
    case Wait::kStopped:
      error = "stopped while waiting for " + path;
      return false;
    case Wait::kError:
      return false;
  }
  std::uint64_t magic = 0;
  if (!ReadAt(0, &magic, sizeof(magic), error)) return false;
  if (magic == ::FileSinkHeader::MAGIC || magic == ::FileSinkHeader::v0::MAGIC) {
    return ReadFileSinkBlock(true, error);
  }
  if (magic != ::TimeFrame::MAGIC) {
    error = "file does not start with a FileSink header or a time frame";
    return false;
  }
  return true;  // a bare stream of time frames
}

bool FileReader::ReadFileSinkBlock(bool header, std::string& error) {
  switch (WaitFor(kFileSinkBlockBytes, error)) {
    case Wait::kReady:
      break;
    case Wait::kEnd:
    case Wait::kTrailer:
      error = "truncated FileSink block";
      return false;
    case Wait::kStopped:
      error = "stopped";
      return false;
    case Wait::kError:
      return false;
  }
  ::FileSinkHeader::Header block;  // the trailer has the same layout
  if (!ReadAt(fOffset, &block, sizeof(block), error)) return false;
  fOffset += kFileSinkBlockBytes;
  if (header) {
    fInfo.hasFileSinkHeader = true;
    fInfo.runNumber = block.runNumber;
    fInfo.startUnixtime = block.startUnixtime;
    fInfo.comments.assign(block.comments, strnlen(block.comments, sizeof(block.comments)));
  } else {
    fInfo.hasFileSinkTrailer = true;
    fInfo.stopUnixtime = block.stopUnixtime;
  }
  return true;
}

FileReader::Status FileReader::Next(std::vector<std::uint64_t>& buffer, std::size_t& sizeInBytes,
                                    std::string& error) {
  sizeInBytes = 0;
  switch (WaitFor(sizeof(std::uint64_t), error)) {
    case Wait::kReady:
      break;
    case Wait::kEnd:
    case Wait::kTrailer:
      return Status::kEnd;
    case Wait::kStopped:
      return Status::kStopped;
    case Wait::kError:
      return Status::kError;
  }
  std::uint64_t magic = 0;
  if (!ReadAt(fOffset, &magic, sizeof(magic), error)) return Status::kError;
  if (magic != ::TimeFrame::MAGIC && !IsTrailerMagic(magic)) {
    switch (Resync(error)) {
      case Wait::kReady:
        break;
      case Wait::kEnd:
      case Wait::kTrailer:
        return Status::kEnd;
      case Wait::kStopped:
        return Status::kStopped;
      case Wait::kError:
        return Status::kError;
    }
    if (!ReadAt(fOffset, &magic, sizeof(magic), error)) return Status::kError;
  }
  if (IsTrailerMagic(magic)) {
    if (!ReadFileSinkBlock(false, error)) return Status::kError;
    return Status::kEnd;
  }

  ::TimeFrame::Header header;
  switch (WaitFor(sizeof(header), error)) {
    case Wait::kReady:
      break;
    case Wait::kEnd:
    case Wait::kTrailer:
      error = "truncated time frame header at offset " + std::to_string(fOffset);
      return Status::kError;
    case Wait::kStopped:
      return Status::kStopped;
    case Wait::kError:
      return Status::kError;
  }
  if (!ReadAt(fOffset, &header, sizeof(header), error)) return Status::kError;
  if (header.length < sizeof(header) || header.length % 8 != 0) {
    error = "bad time frame length " + std::to_string(header.length) + " at offset " + std::to_string(fOffset);
    return Status::kError;
  }
  switch (WaitFor(header.length, error, true)) {
    case Wait::kReady:
      break;
    case Wait::kTrailer:
      // The FileSink closed the file in the middle of this time frame: drop it and read the trailer.
      ++fInfo.truncatedFrames;
      fInfo.truncatedBytes += fTrailerOffset - fOffset;
      fOffset = fTrailerOffset;
      if (!ReadFileSinkBlock(false, error)) return Status::kError;
      return Status::kEnd;
    case Wait::kEnd:
      error = "truncated time frame at offset " + std::to_string(fOffset);
      return Status::kError;
    case Wait::kStopped:
      return Status::kStopped;
    case Wait::kError:
      return Status::kError;
  }
  buffer.resize(header.length / 8);
  if (!ReadAt(fOffset, buffer.data(), header.length, error)) return Status::kError;
  fOffset += header.length;
  sizeInBytes = header.length;
  return Status::kFrame;
}

FileReader::Wait FileReader::Resync(std::string& error) {
  const std::uint64_t start = fOffset;
  std::uint64_t pos = fOffset + sizeof(std::uint64_t);
  std::vector<std::uint64_t> chunk;
  while (true) {
    // Wait for at least one more word after `pos` (fOffset stays at the start of the skipped data).
    const auto wait = WaitFor(pos + sizeof(std::uint64_t) - fOffset, error);
    if (wait == Wait::kEnd) {
      struct stat st;
      const std::uint64_t size = (::fstat(fFd, &st) == 0) ? static_cast<std::uint64_t>(st.st_size) : pos;
      fInfo.skippedBytes += size - start;
      ++fInfo.skippedRegions;
      fOffset = size;
      return Wait::kEnd;
    }
    if (wait != Wait::kReady) return wait;
    struct stat st;
    if (::fstat(fFd, &st) != 0) {
      error = "cannot stat " + fPath + ": " + std::strerror(errno);
      return Wait::kError;
    }
    const auto size = static_cast<std::uint64_t>(st.st_size);
    const std::uint64_t words = std::min<std::uint64_t>((size - pos) / sizeof(std::uint64_t), kResyncChunkWords);
    chunk.resize(words);
    if (!ReadAt(pos, chunk.data(), words * sizeof(std::uint64_t), error)) return Wait::kError;
    for (std::uint64_t i = 0; i < words; ++i) {
      const std::uint64_t at = pos + i * sizeof(std::uint64_t);
      const bool trailer = IsTrailerMagic(chunk[i]);
      if (!trailer && chunk[i] != ::TimeFrame::MAGIC) continue;
      if (!trailer) {
        // fstat again: the file may have grown since the chunk was read.
        if (::fstat(fFd, &st) != 0) {
          error = "cannot stat " + fPath + ": " + std::strerror(errno);
          return Wait::kError;
        }
        // A time frame magic inside other data is very unlikely; also require a sane length
        // when the header can already be read (otherwise Next() checks it).
        if (at + sizeof(::TimeFrame::Header) <= static_cast<std::uint64_t>(st.st_size)) {
          ::TimeFrame::Header header;
          if (!ReadAt(at, &header, sizeof(header), error)) return Wait::kError;
          if (header.length < sizeof(header) || header.length % 8 != 0) continue;
        }
      }
      fInfo.skippedBytes += at - start;
      ++fInfo.skippedRegions;
      fOffset = at;
      return Wait::kReady;
    }
    pos += words * sizeof(std::uint64_t);
  }
}

FileReader::Wait FileReader::WaitFor(std::uint64_t bytes, std::string& error, bool trailerEnds) {
  using Clock = std::chrono::steady_clock;
  auto lastGrowth = Clock::now();
  std::uint64_t lastSize = 0;
  while (true) {
    struct stat st;
    if (::fstat(fFd, &st) != 0) {
      error = "cannot stat " + fPath + ": " + std::strerror(errno);
      return Wait::kError;
    }
    const auto size = static_cast<std::uint64_t>(st.st_size);
    if (trailerEnds && size >= fOffset + kFileSinkBlockBytes && size - kFileSinkBlockBytes < fOffset + bytes) {
      // The requested range would reach into the last 304 bytes: if they are the trailer, the file
      // was closed before the range was complete.
      std::uint64_t magic = 0;
      if (!ReadAt(size - kFileSinkBlockBytes, &magic, sizeof(magic), error)) return Wait::kError;
      if (IsTrailerMagic(magic)) {
        fTrailerOffset = size - kFileSinkBlockBytes;
        return Wait::kTrailer;
      }
    }
    if (size >= fOffset + bytes) return Wait::kReady;
    if (!fOptions.follow) return Wait::kEnd;
    if (fStop && fStop->load()) return Wait::kStopped;
    if (size != lastSize) {
      lastSize = size;
      lastGrowth = Clock::now();
    } else if (fOptions.idleTimeoutSeconds > 0 &&
               std::chrono::duration<double>(Clock::now() - lastGrowth).count() > fOptions.idleTimeoutSeconds) {
      return Wait::kEnd;
    }
    // Sleep in slices so that the wait callback runs regularly.
    for (int slept = 0; slept < fOptions.pollMilliseconds;) {
      if (fOnWait) fOnWait();
      if (fStop && fStop->load()) return Wait::kStopped;
      const int slice = std::min(100, fOptions.pollMilliseconds - slept);
      std::this_thread::sleep_for(std::chrono::milliseconds(slice));
      slept += slice;
    }
  }
}

bool FileReader::ReadAt(std::uint64_t offset, void* dest, std::size_t bytes, std::string& error) {
  auto* out = static_cast<char*>(dest);
  std::size_t done = 0;
  while (done < bytes) {
    const ssize_t n = ::pread(fFd, out + done, bytes - done, static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR) continue;
      error = "read error in " + fPath + ": " + std::strerror(errno);
      return false;
    }
    if (n == 0) {
      error = "unexpected end of " + fPath;
      return false;
    }
    done += static_cast<std::size_t>(n);
  }
  return true;
}

}  // namespace nda::format
