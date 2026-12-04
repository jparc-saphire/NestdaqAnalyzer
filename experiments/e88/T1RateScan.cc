#include "e88/T1RateScan.hh"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

#include "format/NestdaqHeaders.hh"
#include "format/TdcWord.hh"
#include "format/WordStream.hh"

namespace nda::e88 {

namespace {

constexpr std::uint64_t kFileSinkBytes = 304;
constexpr std::uint64_t kMaxHeartbeatBytes = 64 * 1024 * 1024;
static_assert(sizeof(::FileSinkHeader::Header) == kFileSinkBytes, "unexpected FileSink header size");
static_assert(sizeof(::FileSinkTrailer::Trailer) == kFileSinkBytes, "unexpected FileSink trailer size");

class HeartbeatSequence {
 public:
  void Observe(std::uint32_t frame, T1RateResult& counts) {
    std::int64_t current = 0;
    if (!fSeen.empty()) {
      std::int64_t delta = format::FrameDistance(fHighRaw, frame);
      if (delta >= (std::int64_t{1} << 23)) delta -= std::int64_t{1} << 24;
      current = fHigh + delta;
      if (current < fHigh) ++counts.outOfOrderFrames;
    }
    auto after = fSeen.upper_bound(current);
    if (after != fSeen.begin() && std::prev(after)->second >= current) {
      ++counts.duplicateFrames;
      return;
    }
    if (fSeen.empty()) {
      fLow = fHigh = current;
      fHighRaw = frame;
    } else {
      fLow = std::min(fLow, current);
      if (current > fHigh) {
        fHigh = current;
        fHighRaw = frame;
      }
    }
    ++fUnique;
    auto at = fSeen.emplace_hint(after, current, current);
    if (at != fSeen.begin()) {
      auto before = std::prev(at);
      if (before->second + 1 == at->first) {
        before->second = at->second;
        fSeen.erase(at);
        at = before;
      }
    }
    after = std::next(at);
    if (after != fSeen.end() && at->second + 1 == after->first) {
      at->second = after->second;
      fSeen.erase(after);
    }
  }

  std::uint64_t Gaps() const {
    return fSeen.empty() ? 0 : static_cast<std::uint64_t>(fHigh - fLow + 1) - fUnique;
  }

 private:
  std::map<std::int64_t, std::int64_t> fSeen;
  std::int64_t fLow = 0;
  std::int64_t fHigh = 0;
  std::uint32_t fHighRaw = 0;
  std::uint64_t fUnique = 0;
};

bool SameFile(const struct stat& a, const struct stat& b) {
  if (a.st_dev != b.st_dev || a.st_ino != b.st_ino || a.st_size != b.st_size) return false;
#ifdef __APPLE__
  return a.st_mtimespec.tv_sec == b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec == b.st_mtimespec.tv_nsec &&
         a.st_ctimespec.tv_sec == b.st_ctimespec.tv_sec && a.st_ctimespec.tv_nsec == b.st_ctimespec.tv_nsec;
#else
  return a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
         a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
#endif
}

enum class ReadStatus { kReady, kTruncated, kError };

class Scanner {
 public:
  Scanner(const std::string& path, const T1RateInput& input, T1RateResult& result,
          std::string& error, const std::atomic<bool>* stop)
      : fPath(path), fInput(input), fResult(result), fError(error), fStop(stop) {}
  ~Scanner() { if (fFd >= 0) ::close(fFd); }

  bool Run() {
    if (fInput.channel < 0 || fInput.channel > 255) return Fail(0, "T1 channel must be between 0 and 255");
    for (auto type : fInput.recordTypes) {
      if (type > 63) return Fail(0, "record types must be between 0 and 63");
      fStream.AddRecordType(type);
    }
    fFd = ::open(fPath.c_str(), O_RDONLY);
    if (fFd < 0) return Fail(0, "cannot open file: " + std::string(std::strerror(errno)));
    struct stat initial{};
    if (::fstat(fFd, &initial) != 0) return Fail(0, "cannot stat file: " + std::string(std::strerror(errno)));
    if (!S_ISREG(initial.st_mode) || initial.st_size < 0) return Fail(0, "input is not a regular file");
    fSize = static_cast<std::uint64_t>(initial.st_size);
    const bool ok = Scan();
    struct stat finalInfo{}, named{};
    if (::fstat(fFd, &finalInfo) != 0) {
      fResult.changed = true;
      if (ok) return Fail(fOffset, "cannot stat file after scan: " + std::string(std::strerror(errno)));
    } else if (!SameFile(initial, finalInfo)) {
      fResult.changed = true;
    }
    if (::stat(fPath.c_str(), &named) != 0 || !SameFile(initial, named)) fResult.changed = true;
    return ok;
  }

 private:
  bool Fail(std::uint64_t offset, const std::string& text) {
    fError = fPath + ": offset " + std::to_string(offset) + ": " + text;
    return false;
  }

  ReadStatus Read(std::uint64_t offset, void* data, std::size_t size) {
    if (offset > fSize || size > fSize - offset) {
      fResult.truncated = true;
      return ReadStatus::kTruncated;
    }
    auto* bytes = static_cast<char*>(data);
    std::size_t done = 0;
    while (done < size) {
      const auto n = ::pread(fFd, bytes + done, size - done, static_cast<off_t>(offset + done));
      if (n < 0) {
        if (errno == EINTR) continue;
        Fail(offset + done, "read failed: " + std::string(std::strerror(errno)));
        return ReadStatus::kError;
      }
      if (n == 0) {
        fResult.truncated = true;
        return ReadStatus::kTruncated;
      }
      done += static_cast<std::size_t>(n);
      fResult.bytesRead += static_cast<std::uint64_t>(n);
    }
    return ReadStatus::kReady;
  }

  bool FileSink(std::uint64_t magic, bool header) {
    ::FileSinkHeader::Header block{};
    block.magic = magic;
    const auto status = Read(fOffset + sizeof(magic), reinterpret_cast<char*>(&block) + sizeof(magic),
                              sizeof(block) - sizeof(magic));
    if (status != ReadStatus::kReady) return status == ReadStatus::kTruncated;
    const bool version0 = magic == ::FileSinkHeader::v0::MAGIC || magic == ::FileSinkTrailer::v0::MAGIC;
    if (version0 ? block.size != kFileSinkBytes : (block.length != kFileSinkBytes || block.hLength != kFileSinkBytes))
      return Fail(fOffset, "invalid FileSink block length");
    if (header) {
      fResult.hasHeader = true;
      fResult.runNumber = block.runNumber;
    } else {
      if (fResult.hasHeader && block.runNumber != fResult.runNumber)
        return Fail(fOffset, "FileSink trailer run number differs from header");
      if (fOffset + kFileSinkBytes != fSize) return Fail(fOffset, "bytes after FileSink trailer");
      if (!fResult.hasHeader) fResult.runNumber = block.runNumber;
      fResult.hasTrailer = true;
    }
    fOffset += kFileSinkBytes;
    return true;
  }

  bool Scan() {
    while (fOffset < fSize) {
      if (fStop && fStop->load()) {
        fResult.stopped = true;
        return true;
      }
      std::uint64_t magic = 0;
      const auto status = Read(fOffset, &magic, sizeof(magic));
      if (status != ReadStatus::kReady) return status == ReadStatus::kTruncated;
      if (magic == ::FileSinkHeader::MAGIC || magic == ::FileSinkHeader::v0::MAGIC) {
        if (fOffset != 0) return Fail(fOffset, "FileSink header is not at the beginning");
        if (!FileSink(magic, true)) return false;
        if (fResult.truncated) return true;
      } else if (magic == ::FileSinkTrailer::MAGIC || magic == ::FileSinkTrailer::v0::MAGIC) {
        return FileSink(magic, false);
      } else if (magic == ::TimeFrame::MAGIC) {
        if (!TimeFrame(magic)) return false;
        if (fResult.truncated) return true;
      } else {
        return Fail(fOffset, "unrecognized top level magic");
      }
    }
    return true;
  }

  bool TimeFrame(std::uint64_t magic) {
    ::TimeFrame::Header tf{};
    tf.magic = magic;
    auto status = Read(fOffset + sizeof(magic), reinterpret_cast<char*>(&tf) + sizeof(magic), sizeof(tf) - sizeof(magic));
    if (status != ReadStatus::kReady) return status == ReadStatus::kTruncated;
    if (tf.length < sizeof(tf) || tf.hLength < sizeof(tf) || tf.hLength > tf.length ||
        tf.length % 8 != 0 || tf.hLength % 8 != 0)
      return Fail(fOffset, "invalid time frame length");
    if (tf.length > fSize - fOffset) {
      fResult.truncated = true;
      return true;
    }
    const std::uint64_t end = fOffset + tf.length;
    std::uint64_t pos = fOffset + tf.hLength;
    fResult.bytesSkipped += tf.hLength - sizeof(tf);
    T1RateResult counts;
    std::vector<std::uint32_t> frameNumbers;
    std::uint64_t sources = 0;
    bool haveT1 = false;
    std::uint64_t t1HeartbeatBlocks = 0;
    while (pos < end) {
      if (end - pos < sizeof(::SubTimeFrame::Header)) return Fail(pos, "truncated sub time frame header inside time frame");
      ::SubTimeFrame::Header stf{};
      status = Read(pos, &stf, sizeof(stf));
      if (status != ReadStatus::kReady) return status == ReadStatus::kTruncated;
      if (stf.magic != ::SubTimeFrame::MAGIC) return Fail(pos, "invalid sub time frame magic");
      if (stf.length < sizeof(stf) || stf.hLength < sizeof(stf) || stf.hLength > stf.length ||
          stf.length > end - pos || stf.length % 8 != 0 || stf.hLength % 8 != 0)
        return Fail(pos, "invalid sub time frame length");
      ++sources;
      const bool selected = stf.femId == fInput.femId;
      auto kind = format::TdcKind::kUnknown;
      if (selected) {
        if (haveT1) return Fail(pos, "duplicate T1 module in time frame");
        haveT1 = true;
        kind = format::KindOfFemType(stf.femType);
        if (kind == format::TdcKind::kUnknown) return Fail(pos, "unsupported T1 module type");
        if (fInput.channel >= format::NumChannelBins(kind)) return Fail(pos, "T1 channel outside module range");
      }
      const auto stfEnd = pos + stf.length;
      fResult.bytesSkipped += stf.hLength - sizeof(stf);
      pos += stf.hLength;
      while (pos < stfEnd) {
        if (stfEnd - pos < sizeof(::HeartbeatFrame::Header)) return Fail(pos, "truncated heartbeat header inside sub time frame");
        ::HeartbeatFrame::Header hbf{};
        status = Read(pos, &hbf, sizeof(hbf));
        if (status != ReadStatus::kReady) return status == ReadStatus::kTruncated;
        if (hbf.magic != ::HeartbeatFrame::MAGIC) return Fail(pos, "invalid heartbeat frame magic");
        if (hbf.length < sizeof(hbf) || hbf.hLength < sizeof(hbf) || hbf.hLength > hbf.length ||
            hbf.length > stfEnd - pos || hbf.length % 8 != 0 || hbf.hLength % 8 != 0)
          return Fail(pos, "invalid heartbeat frame length");
        const auto payload = hbf.length - hbf.hLength;
        if (selected) {
          ++t1HeartbeatBlocks;
          if (payload > kMaxHeartbeatBytes) return Fail(pos, "T1 heartbeat payload exceeds the 64 MiB buffer limit");
          fWords.resize(payload / sizeof(std::uint64_t));
          status = Read(pos + hbf.hLength, fWords.data(), payload);
          if (status != ReadStatus::kReady) return status == ReadStatus::kTruncated;
          CountHeartbeat(kind, counts, frameNumbers);
        } else {
          fResult.bytesSkipped += payload;
        }
        fResult.bytesSkipped += hbf.hLength - sizeof(hbf);
        pos += hbf.length;
      }
    }
    // Commit analysis counts only after the complete time frame has been checked
    for (auto frame : frameNumbers) fSequence.Observe(frame, counts);
    ++fResult.timeFrames;
    if (!haveT1 || t1HeartbeatBlocks == 0) ++fResult.missingT1Frames;
    if (sources != tf.numSource || (tf.type & (::TimeFrame::TF_INCOMPLETE | ::TimeFrame::TF_TIMEOUT | ::TimeFrame::TF_DEPTH_LIMIT)))
      ++fResult.incompleteFrames;
    fResult.t1 += counts.t1;
    fResult.heartbeatFrames += counts.heartbeatFrames;
    fResult.duplicateFrames += counts.duplicateFrames;
    fResult.outOfOrderFrames += counts.outOfOrderFrames;
    fResult.flaggedFrames += counts.flaggedFrames;
    fResult.recordOverruns += counts.recordOverruns;
    fResult.invalidHeartbeatFrames += counts.invalidHeartbeatFrames;
    fResult.gapFrames = fSequence.Gaps();
    fOffset = end;
    return true;
  }

  void CountHeartbeat(format::TdcKind kind, T1RateResult& counts, std::vector<std::uint32_t>& frameNumbers) {
    std::uint64_t leading = 0;
    std::size_t index = 0, firstCount = 0, secondCount = 0;
    bool firstAtEnd = false, secondAtEnd = false;
    format::Heartbeat1 delimiter;
    counts.recordOverruns += fStream.ForEach({fWords.data(), fWords.size()},
        [&](std::uint64_t word, format::WordRole role, std::size_t) {
          const auto at = index++;
          if (role != format::WordRole::kWord) return;
          const auto head = format::HeadOf(word);
          if (head == format::kHeartbeat1) {
            ++firstCount;
            delimiter = format::DecodeHeartbeat1(word);
            firstAtEnd = fWords.size() >= 2 && at == fWords.size() - 2;
          } else if (head == format::kHeartbeat2) {
            ++secondCount;
            secondAtEnd = at + 1 == fWords.size();
          } else if (head == format::kLeading && format::DecodeTdc(word, kind).channel == static_cast<unsigned>(fInput.channel)) {
            ++leading;
          }
        });
    if (firstCount != 1 || secondCount != 1 || !firstAtEnd || !secondAtEnd) {
      ++counts.invalidHeartbeatFrames;
      return;
    }
    ++counts.heartbeatFrames;
    counts.t1 += leading;
    if (delimiter.flags != 0) ++counts.flaggedFrames;
    frameNumbers.push_back(delimiter.frameNumber);
  }

  const std::string& fPath;
  const T1RateInput& fInput;
  T1RateResult& fResult;
  std::string& fError;
  const std::atomic<bool>* fStop;
  int fFd = -1;
  std::uint64_t fSize = 0;
  std::uint64_t fOffset = 0;
  format::WordStream fStream;
  HeartbeatSequence fSequence;
  std::vector<std::uint64_t> fWords;
};

}  // namespace

double T1RateResult::ExposureSeconds() const {
  return static_cast<double>(heartbeatFrames) * format::kHeartbeatFrameSeconds;
}

bool ScanT1Rate(const std::string& path, const T1RateInput& input, T1RateResult& result,
                std::string& error, const std::atomic<bool>* stop) {
  result = T1RateResult{};
  error.clear();
  Scanner scanner(path, input, result, error, stop);
  return scanner.Run();
}

}  // namespace nda::e88
