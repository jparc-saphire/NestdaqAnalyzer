#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace nda::e88 {

struct T1RateInput {
  std::uint32_t femId = 0;
  int channel = -1;
  std::vector<std::uint8_t> recordTypes;
};

struct T1RateResult {
  std::uint64_t runNumber = 0;
  std::uint64_t t1 = 0;
  std::uint64_t heartbeatFrames = 0;
  std::uint64_t timeFrames = 0;
  std::uint64_t missingT1Frames = 0;
  std::uint64_t duplicateFrames = 0;
  std::uint64_t outOfOrderFrames = 0;
  std::uint64_t gapFrames = 0;
  std::uint64_t flaggedFrames = 0;
  std::uint64_t recordOverruns = 0;
  std::uint64_t invalidHeartbeatFrames = 0;
  std::uint64_t incompleteFrames = 0;
  std::uint64_t bytesRead = 0;
  std::uint64_t bytesSkipped = 0;
  bool hasHeader = false;
  bool hasTrailer = false;
  bool changed = false;
  bool truncated = false;
  bool stopped = false;

  double ExposureSeconds() const;
};

bool ScanT1Rate(const std::string& path, const T1RateInput& input, T1RateResult& result,
                std::string& error, const std::atomic<bool>* stop = nullptr);

}  // namespace nda::e88
