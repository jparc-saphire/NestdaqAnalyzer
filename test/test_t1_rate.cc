#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

#include "Builder.hh"
#include "e88/T1RateScan.hh"

using namespace nda;

namespace {

constexpr std::uint32_t kT1Fem = 0xc0000210;
constexpr std::uint32_t kOtherFem = 0xc0000220;
constexpr int kT1Channel = 6;
using Raw = std::vector<std::uint8_t>;
using Tf = std::vector<std::uint64_t>;
std::string gDir;
std::vector<std::string> gFiles;

template <class T>
void Append(Raw& data, const T& value) {
  const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
  data.insert(data.end(), begin, begin + sizeof(value));
}

void AppendTf(Raw& data, const Tf& tf) {
  const auto* begin = reinterpret_cast<const std::uint8_t*>(tf.data());
  data.insert(data.end(), begin, begin + ndatest::Bytes(tf));
}

Raw File(const std::vector<Tf>& frames, bool footer = true, std::uint64_t trailerRun = 108) {
  Raw data;
  ::FileSinkHeader::Header header{};
  header.length = sizeof(header);
  header.hLength = sizeof(header);
  header.runNumber = 108;
  header.startUnixtime = 1000;
  Append(data, header);
  for (const auto& tf : frames) AppendTf(data, tf);
  if (footer) {
    ::FileSinkTrailer::Trailer trailer{};
    trailer.length = sizeof(trailer);
    trailer.hLength = sizeof(trailer);
    trailer.runNumber = trailerRun;
    trailer.startUnixtime = 1000;
    trailer.stopUnixtime = 1010;
    Append(data, trailer);
  }
  return data;
}

std::string Write(const Raw& data) {
  const auto path = gDir + "/input-" + std::to_string(gFiles.size()) + ".dat";
  std::ofstream stream(path, std::ios::binary);
  stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  CHECK(stream.good());
  stream.close();
  gFiles.push_back(path);
  return path;
}

e88::T1RateInput Input() {
  e88::T1RateInput input;
  input.femId = kT1Fem;
  input.channel = kT1Channel;
  input.recordTypes = {0x2b};
  return input;
}

std::vector<std::uint64_t> Heartbeat(std::uint32_t frame, std::vector<std::uint64_t> words = {},
                                     std::uint16_t flags = 0) {
  const auto bytes = static_cast<std::uint32_t>(words.size() * 8);
  words.push_back(ndatest::Delimiter1(frame, flags));
  words.push_back(ndatest::Delimiter2(bytes, bytes));
  return words;
}

ndatest::Stf Board(std::uint32_t fem, std::vector<std::vector<std::uint64_t>> frames,
                   std::uint32_t kind = ::SubTimeFrame::TDC64H) {
  ndatest::Stf board;
  board.femId = fem;
  board.femType = kind;
  board.frames = std::move(frames);
  return board;
}

Tf TriggerFrame(std::uint32_t frame, std::vector<std::uint64_t> words = {}) {
  return ndatest::BuildTimeFrame(frame, {Board(kT1Fem, {Heartbeat(frame, std::move(words))})});
}

void Exposure(const e88::T1RateResult& result, std::uint64_t frames) {
  CHECK_EQ(result.heartbeatFrames, frames);
  CHECK(std::fabs(result.ExposureSeconds() - frames * 0.000524288) < 1e-12);
}

void TestCountsAndSkippedPayload() {
  std::vector<std::uint64_t> noise(65536, ndatest::Leading(kT1Channel, 0, 10));
  const auto record = (std::uint64_t{0x2b} << 58) | (std::uint64_t{3} << 44);
  auto first = ndatest::BuildTimeFrame(500, {
      Board(kOtherFem, {Heartbeat(70, std::move(noise))}),
      Board(kT1Fem, {Heartbeat(70, {ndatest::Leading(kT1Channel, 0, 10),
          ndatest::Trailing(kT1Channel, 30), ndatest::Leading(7, 99, 20),
          std::uint64_t{format::kThrottlingT1Start} << 58, record,
          ndatest::Leading(kT1Channel, 0, 40), ndatest::Delimiter1(999)}), Heartbeat(71)})});
  auto second = ndatest::BuildTimeFrame(10, {
      Board(kT1Fem, {Heartbeat(72, {ndatest::Leading(kT1Channel, 0, 10),
                                    ndatest::Leading(kT1Channel, 99, 20)})})});
  const auto data = File({first, second});
  e88::T1RateResult result;
  std::string error;
  CHECK(e88::ScanT1Rate(Write(data), Input(), result, error));
  CHECK(error.empty());
  CHECK_EQ(result.runNumber, std::uint64_t{108});
  CHECK(result.hasHeader && result.hasTrailer);
  CHECK(!result.changed && !result.truncated && !result.stopped);
  CHECK_EQ(result.t1, std::uint64_t{3});
  CHECK_EQ(result.timeFrames, std::uint64_t{2});
  Exposure(result, 3);
  CHECK_EQ(result.missingT1Frames, std::uint64_t{0});
  CHECK_EQ(result.recordOverruns, std::uint64_t{0});
  CHECK_EQ(result.invalidHeartbeatFrames, std::uint64_t{0});
  CHECK_EQ(result.duplicateFrames, std::uint64_t{0});
  CHECK_EQ(result.outOfOrderFrames, std::uint64_t{0});
  CHECK_EQ(result.gapFrames, std::uint64_t{0});
  CHECK(result.bytesSkipped >= 65536 * 8);
  CHECK(result.bytesRead < 4096);
  CHECK(result.bytesRead < data.size() / 100);
}

void TestEmptyHeartbeatAndMissingBoard() {
  auto unrelated = ndatest::BuildTimeFrame(1, {Board(kOtherFem, {Heartbeat(1)})});
  e88::T1RateResult result;
  std::string error;
  CHECK(e88::ScanT1Rate(Write(File({unrelated, TriggerFrame(2)}, false)), Input(), result, error));
  CHECK(result.hasHeader && !result.hasTrailer && !result.truncated);
  CHECK_EQ(result.t1, std::uint64_t{0});
  CHECK_EQ(result.timeFrames, std::uint64_t{2});
  CHECK_EQ(result.missingT1Frames, std::uint64_t{1});
  Exposure(result, 1);
}

void TestHeartbeatCoverage() {
  e88::T1RateResult result;
  std::string error;
  std::vector<Tf> frames;
  for (std::uint32_t frame : {100u, 102u, 101u, 103u})
    frames.push_back(TriggerFrame(frame, {ndatest::Leading(kT1Channel, 0, 10)}));
  CHECK(e88::ScanT1Rate(Write(File(frames)), Input(), result, error));
  Exposure(result, 4);
  CHECK_EQ(result.t1, std::uint64_t{4});
  CHECK_EQ(result.outOfOrderFrames, std::uint64_t{1});
  CHECK_EQ(result.gapFrames, std::uint64_t{0});
  CHECK_EQ(result.duplicateFrames, std::uint64_t{0});

  frames.clear();
  for (std::uint32_t frame : {0xfffffeu, 0xffffffu, 0u, 1u}) frames.push_back(TriggerFrame(frame));
  CHECK(e88::ScanT1Rate(Write(File(frames)), Input(), result, error));
  Exposure(result, 4);
  CHECK_EQ(result.outOfOrderFrames, std::uint64_t{0});
  CHECK_EQ(result.gapFrames, std::uint64_t{0});
  CHECK_EQ(result.duplicateFrames, std::uint64_t{0});

  CHECK(e88::ScanT1Rate(Write(File({TriggerFrame(100), TriggerFrame(103)})), Input(), result, error));
  Exposure(result, 2);
  CHECK_EQ(result.gapFrames, std::uint64_t{2});

  const auto duplicate = TriggerFrame(100, {ndatest::Leading(kT1Channel, 0, 10)});
  CHECK(e88::ScanT1Rate(Write(File({duplicate, duplicate, TriggerFrame(101)})), Input(), result, error));
  Exposure(result, 3);
  CHECK_EQ(result.t1, std::uint64_t{2});
  CHECK_EQ(result.duplicateFrames, std::uint64_t{1});
  CHECK_EQ(result.gapFrames, std::uint64_t{0});
}

void TestInvalidHeartbeatsAndRecords() {
  const auto lead = ndatest::Leading(kT1Channel, 0, 10);
  const auto bad = ndatest::BuildTimeFrame(1, {Board(kT1Fem, {
      {lead, ndatest::Delimiter1(1)},
      Heartbeat(2, {lead, ndatest::Delimiter1(999)}),
      Heartbeat(3, {lead}, 0x200)})});
  e88::T1RateResult result;
  std::string error;
  CHECK(e88::ScanT1Rate(Write(File({bad})), Input(), result, error));
  Exposure(result, 1);
  CHECK_EQ(result.t1, std::uint64_t{1});
  CHECK_EQ(result.invalidHeartbeatFrames, std::uint64_t{2});
  CHECK_EQ(result.flaggedFrames, std::uint64_t{1});

  const auto record = (std::uint64_t{0x2b} << 58) | (std::uint64_t{5} << 44);
  CHECK(e88::ScanT1Rate(Write(File({TriggerFrame(1, {lead, record, lead})})), Input(), result, error));
  Exposure(result, 1);
  CHECK_EQ(result.t1, std::uint64_t{1});
  CHECK_EQ(result.recordOverruns, std::uint64_t{1});

  const auto board = Board(kT1Fem, {Heartbeat(1, {lead})});
  CHECK(!e88::ScanT1Rate(Write(File({ndatest::BuildTimeFrame(1, {board, board})})), Input(), result, error));
  CHECK(!error.empty());
}

void TestLowResolution() {
  const auto lead = (std::uint64_t{format::kLeading} << 58) |
                    (std::uint64_t{kT1Channel} << 50) | (std::uint64_t{10} << 15);
  const auto other = (std::uint64_t{format::kLeading} << 58) |
                     (std::uint64_t{kT1Channel + 1} << 50) | (std::uint64_t{20} << 15);
  const auto trailing = (std::uint64_t{format::kTrailing} << 58) |
                        (std::uint64_t{kT1Channel} << 50) | (std::uint64_t{30} << 15);
  auto frame = ndatest::BuildTimeFrame(1, {Board(kT1Fem, {Heartbeat(1, {lead, other, trailing})},
                                                      ::SubTimeFrame::TDC64L_V2)});
  e88::T1RateResult result;
  std::string error;
  CHECK(e88::ScanT1Rate(Write(File({frame})), Input(), result, error));
  CHECK_EQ(result.t1, std::uint64_t{1});
  Exposure(result, 1);
}

void TestSnapshotAndMalformedFiles() {
  const auto frame = TriggerFrame(1, {ndatest::Leading(kT1Channel, 0, 10)});
  e88::T1RateResult result;
  std::string error;
  auto data = File({frame}, false);
  AppendTf(data, TriggerFrame(2, {ndatest::Leading(kT1Channel, 0, 20)}));
  data.resize(data.size() - 8);
  CHECK(e88::ScanT1Rate(Write(data), Input(), result, error));
  CHECK(result.truncated && !result.hasTrailer);
  CHECK_EQ(result.timeFrames, std::uint64_t{1});
  CHECK_EQ(result.t1, std::uint64_t{1});
  Exposure(result, 1);

  data = File({frame}, true, 109);
  CHECK(!e88::ScanT1Rate(Write(data), Input(), result, error));
  CHECK(!error.empty());
  data = File({frame});
  data.push_back(0);
  CHECK(!e88::ScanT1Rate(Write(data), Input(), result, error));
  CHECK(!error.empty());

  for (int corruption = 0; corruption < 6; ++corruption) {
    auto broken = frame;
    auto* tf = reinterpret_cast<::TimeFrame::Header*>(broken.data());
    auto* stf = reinterpret_cast<::SubTimeFrame::Header*>(reinterpret_cast<std::uint8_t*>(broken.data()) + sizeof(*tf));
    auto* hbf = reinterpret_cast<::HeartbeatFrame::Header*>(reinterpret_cast<std::uint8_t*>(stf) + sizeof(*stf));
    if (corruption == 0) tf->magic ^= 1;
    if (corruption == 1) tf->hLength = sizeof(*tf) - 8;
    if (corruption == 2) stf->magic ^= 1;
    if (corruption == 3) stf->length = sizeof(*stf) - 8;
    if (corruption == 4) hbf->magic ^= 1;
    if (corruption == 5) hbf->hLength = sizeof(*hbf) - 8;
    CHECK(!e88::ScanT1Rate(Write(File({broken})), Input(), result, error));
    CHECK(!error.empty());
  }
  CHECK(!e88::ScanT1Rate(gDir + "/missing.dat", Input(), result, error));
  CHECK(!error.empty());
  auto input = Input();
  input.channel = -1;
  CHECK(!e88::ScanT1Rate(Write(File({frame})), input, result, error));
  CHECK(!error.empty());
  std::atomic<bool> stop{true};
  CHECK(e88::ScanT1Rate(Write(File({frame})), Input(), result, error, &stop));
  CHECK(result.stopped);
  CHECK_EQ(result.t1, std::uint64_t{0});
  Exposure(result, 0);
}

}  // namespace

int main() {
  char path[] = "/tmp/nda-t1-rate-XXXXXX";
  const auto* dir = mkdtemp(path);
  if (!dir) {
    std::cerr << "cannot create temporary directory\n";
    return 1;
  }
  gDir = dir;
  TestCountsAndSkippedPayload();
  TestEmptyHeartbeatAndMissingBoard();
  TestHeartbeatCoverage();
  TestInvalidHeartbeatsAndRecords();
  TestLowResolution();
  TestSnapshotAndMalformedFiles();
  for (const auto& file : gFiles) std::remove(file.c_str());
  rmdir(gDir.c_str());
  if (gFailures) {
    std::cerr << gFailures << " checks failed\n";
    return 1;
  }
  std::cout << "test_t1_rate: all checks passed\n";
  return 0;
}
