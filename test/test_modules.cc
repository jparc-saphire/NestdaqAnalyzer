// Unit tests of the monitor engine and the generic modules.
#include <TH2.h>
#include <TROOT.h>

#include <cmath>
#include <memory>

#include "Builder.hh"
#include "modules/ChannelModule.hh"
#include "modules/DaqHealthModule.hh"
#include "modules/FemTable.hh"
#include "monitor/Engine.hh"
#include "monitor/HistRegistry.hh"

using namespace nda;

namespace {

constexpr std::uint32_t kFemA = 0xc0000210;  // 192.0.2.16
constexpr std::uint32_t kFemB = 0xc000020a;  // 192.0.2.10

ndatest::Stf Frame(std::uint32_t fem, std::uint32_t frame, std::vector<std::uint64_t> data, std::uint16_t flags = 0) {
  ndatest::Stf s;
  s.femId = fem;
  const auto n = static_cast<std::uint32_t>(data.size());
  data.push_back(ndatest::Delimiter1(frame, flags));
  data.push_back(ndatest::Delimiter2(8 * n, 8 * n));
  s.frames.push_back(data);
  return s;
}

struct Setup {
  monitor::HistRegistry registry;
  monitor::Engine engine;
  modules::DaqHealthModule* daq = nullptr;
  modules::ChannelModule* channels = nullptr;
  explicit Setup(std::uint32_t sample = 1, std::vector<std::uint32_t> expected = {},
                 std::vector<std::uint8_t> recordTypes = {})
      : engine(registry, monitor::Engine::Options{sample, recordTypes}) {
    modules::DaqHealthModule::Options o;
    o.expectedFems = expected;
    auto d = std::make_unique<modules::DaqHealthModule>(o);
    auto c = std::make_unique<modules::ChannelModule>(modules::ChannelModule::Options{});
    daq = d.get();
    channels = c.get();
    engine.Add(std::move(d));
    engine.Add(std::move(c));
    engine.Book();
    engine.BeginRun(monitor::RunInfo{1});
  }
  void Feed(const std::vector<std::uint64_t>& tf) {
    CHECK(engine.Process(reinterpret_cast<const std::uint8_t*>(tf.data()), ndatest::Bytes(tf)));
  }
  bool HasWarning(const std::string& text) const {
    for (const auto& w : engine.Warnings()) {
      if (w.text.find(text) != std::string::npos) return true;
    }
    return false;
  }
};

void TestFemLabels() {
  CHECK_EQ(modules::FemLabel(kFemA), std::string("192.0.2.16"));
  std::uint32_t id = 0;
  CHECK(modules::ParseFemId("192.0.2.10", id));
  CHECK_EQ(id, kFemB);
  CHECK(modules::ParseFemId("0xc0000210", id));
  CHECK_EQ(id, kFemA);
  CHECK(!modules::ParseFemId("192.0.2", id));
  CHECK(!modules::ParseFemId("192.0.2.300", id));
}

void TestCountsAndContinuity() {
  Setup s;
  // Frames 100, 101, then 104 for module A (2 missing); module B is continuous.
  const std::uint32_t framesA[] = {100, 101, 104};
  for (int i = 0; i < 3; ++i) {
    const std::uint32_t f = framesA[i];
    auto stfB = Frame(kFemB, 100 + i, {ndatest::Leading(7, 0, 3000)});
    stfB.frameId = 100 + i;
    s.Feed(ndatest::BuildTimeFrame(f, {Frame(kFemA, f, {ndatest::Leading(5, 10, 1000), ndatest::Trailing(5, 2000)}),
                                       stfB}));
  }
  s.engine.Update();
  const auto& t = s.daq->GetTotals();
  CHECK_EQ(t.timeFrames, std::uint64_t{3});
  CHECK_EQ(t.subTimeFrames, std::uint64_t{6});
  CHECK_EQ(t.heartbeatFrames, std::uint64_t{6});
  CHECK_EQ(t.frameIdMismatch, std::uint64_t{1});  // the third frame: A says 104, B says 102
  const int a = s.daq->Fems().Find(kFemA);
  const int b = s.daq->Fems().Find(kFemB);
  CHECK(a >= 0 && b >= 0);
  CHECK_EQ(s.daq->Counters(a).missingFrames, std::uint64_t{2});
  CHECK_EQ(s.daq->Counters(b).missingFrames, std::uint64_t{0});
  CHECK_EQ(s.daq->Counters(a).words[modules::DaqHealthModule::kKindLeading], std::uint64_t{3});
  CHECK_EQ(s.daq->Counters(a).words[modules::DaqHealthModule::kKindTrailing], std::uint64_t{3});
  CHECK_EQ(s.daq->Counters(a).words[modules::DaqHealthModule::kKindHeartbeat2], std::uint64_t{3});
  CHECK(s.HasWarning("192.0.2.16: 2 missing heartbeat frames"));
  CHECK(s.HasWarning("disagree on the frame id"));

  CHECK_EQ(s.channels->NumFems(), 2);
  const auto& ca = s.channels->Fem(0);
  CHECK_EQ(ca.leading[5], std::uint64_t{3});
  CHECK_EQ(ca.trailing[5], std::uint64_t{3});
  CHECK_EQ(ca.frames, std::uint64_t{3});
  const auto& cb = s.channels->Fem(1);
  CHECK_EQ(cb.leadingWithoutTot, std::uint64_t{3});
}

// Pair diagnostics are independent of reconstructed ToT
void TestPairsWithoutTot() {
  Setup s;
  const auto T = [](double ns) { return static_cast<std::uint32_t>(ns * 1024); };
  using ndatest::Leading;
  using ndatest::Trailing;
  s.Feed(ndatest::BuildTimeFrame(
      10, {Frame(kFemA, 10,
                 {Leading(5, 0, T(1000)), Trailing(5, T(1030)),                           // pair, leading first: ToT 30 ns
                  Trailing(6, T(2000)), Leading(6, 0, T(2030)),                           // pair, trailing first: -30 ns
                  Leading(7, 0, T(3000)),                                                 // no trailing
                  Trailing(8, T(4000)),                                                   // no leading
                  Leading(9, 0, T(5000)), Leading(9, 0, T(5010)), Trailing(9, T(5040)),   // first leading unpaired, second pairs
                  Leading(11, 25, T(6000))})}));                                          // ToT given by the firmware: untouched
  const auto& c = s.channels->Fem(0);
  // Words that wait for a partner (ch 7 leading, ch 8 trailing) are kept for the next frame, so they are not counted yet.
  CHECK_EQ(c.pairsLeadingFirst, std::uint64_t{2});
  CHECK_EQ(c.pairsTrailingFirst, std::uint64_t{1});
  CHECK_EQ(c.unpairedLeading, std::uint64_t{1});
  CHECK_EQ(c.unpairedTrailing, std::uint64_t{0});
  CHECK_EQ(c.leading[5], std::uint64_t{1});   // the existing counters are unchanged
  CHECK_EQ(c.trailing[5], std::uint64_t{1});
  CHECK_EQ(c.leadingWithoutTot, std::uint64_t{5});
  CHECK_EQ(static_cast<int>(c.tot->GetEntries()), 2);
  CHECK_EQ(c.rawTot->GetEntries(), 1.0);
  CHECK_EQ(static_cast<int>(c.pairDt->GetEntries()), 3);
  CHECK(std::abs(c.pairDt->GetMean(2) - (30 - 30 + 30) / 3.0) < 1.0);
  CHECK(std::abs(c.tot->GetBinContent(c.tot->FindBin(5.5, 30.5)) - 1) < 1e-9);
  // A frame that does not follow (12 after 10) leaves them unpaired.
  s.Feed(ndatest::BuildTimeFrame(12, {Frame(kFemA, 12, {})}));
  CHECK_EQ(c.unpairedLeading, std::uint64_t{2});
  CHECK_EQ(c.unpairedTrailing, std::uint64_t{1});
  const char* labels[] = {"leading", "trailing", "leading, ToT = 0", "pair: leading, trailing",
                          "pair: trailing, leading", "leading, no trailing", "trailing, no leading"};
  const double counts[] = {6, 4, 5, 2, 1, 2, 1};
  for (int i = 0; i < 7; ++i) {
    CHECK_EQ(std::string(c.kinds->GetXaxis()->GetBinLabel(i + 1)), std::string(labels[i]));
    CHECK_EQ(c.kinds->GetBinContent(i + 1), counts[i]);
  }
  // The next run starts clean.
  s.engine.BeginRun(monitor::RunInfo{2});
  CHECK_EQ(c.pairsLeadingFirst, std::uint64_t{0});
}

// A pair can be split by the end of a heartbeat frame, also between two time frames; the time of the second word is counted from the
// start of the first frame. Words further apart than the window, or with a frame between them, are not a pair.
void TestPairsAcrossFrames() {
  Setup s;
  const auto T = [](double ns) { return static_cast<std::uint32_t>(ns * 1024); };
  const double kFrameNs = 524288;
  using ndatest::Leading;
  using ndatest::Trailing;
  // Frame 20 ends with a leading word (ch 5) and a trailing word (ch 6); frame 21 starts with their partners.
  s.Feed(ndatest::BuildTimeFrame(20, {Frame(kFemA, 20, {Leading(5, 0, T(kFrameNs - 10)), Trailing(6, T(kFrameNs - 5))})}));
  s.Feed(ndatest::BuildTimeFrame(21, {Frame(kFemA, 21, {Trailing(5, T(20)), Leading(6, 0, T(35))})}));
  const auto& c = s.channels->Fem(0);
  CHECK_EQ(c.pairsLeadingFirst, std::uint64_t{1});    // ch 5: 20 + 10 = 30 ns
  CHECK_EQ(c.pairsTrailingFirst, std::uint64_t{1});   // ch 6: -(35 + 5) = -40 ns
  CHECK(std::abs(c.pairDt->GetMean(2) - (30.0 - 40.0) / 2) < 1.0);
  CHECK_EQ(c.unpairedLeading + c.unpairedTrailing, std::uint64_t{0});
  CHECK_EQ(static_cast<int>(c.tot->GetEntries()), 0);
  // Inside one frame: 600 ns apart is outside the window of 500 ns, both stay unpaired (the second becomes the pending word).
  s.Feed(ndatest::BuildTimeFrame(22, {Frame(kFemA, 22, {Leading(7, 0, T(1000)), Trailing(7, T(1600)), Leading(8, 0, T(2000)), Trailing(8, T(2400))})}));
  CHECK_EQ(c.pairsLeadingFirst, std::uint64_t{2});     // ch 8 (400 ns) pairs
  CHECK_EQ(c.unpairedLeading, std::uint64_t{1});       // ch 7 leading
  CHECK_EQ(c.tot->GetEntries(), 2.0);
  CHECK_EQ(c.tot->GetBinContent(c.tot->FindBin(7, 600)), 1.0);
  CHECK_EQ(c.tot->GetBinContent(c.tot->FindBin(8, 400)), 1.0);
  // The trailing word of ch 7 waits; frame 24 (23 is missing) leaves it unpaired, and a word in frame 23 would not meet it.
  s.Feed(ndatest::BuildTimeFrame(24, {Frame(kFemA, 24, {Leading(7, 0, T(10))})}));
  CHECK_EQ(c.unpairedTrailing, std::uint64_t{1});
  CHECK_EQ(c.pairsTrailingFirst, std::uint64_t{1});
  // A frame without delimiters carries nothing over: its words pair inside the frame only.
  s.Feed(ndatest::BuildTimeFrame(30, {ndatest::Stf{kFemA, ::SubTimeFrame::TDC64H, 0, -1, {{Leading(9, 0, T(100)), Trailing(9, T(130))}}}}));
  CHECK_EQ(c.pairsLeadingFirst, std::uint64_t{3});
}

void TestReconstructedTot() {
  Setup s;
  s.Feed(ndatest::BuildTimeFrame(1, {
      Frame(kFemA, 1, {ndatest::Leading(5, 7 * 1024, 100 * 1024), ndatest::Trailing(5, 112 * 1024)}),
      Frame(kFemB, 1, {ndatest::Leading(5, 9 * 1024, 112 * 1024)})}));
  const auto& a = s.channels->Fem(0);
  const auto& b = s.channels->Fem(1);
  CHECK_EQ(a.tot->GetEntries(), 1.0);
  CHECK_EQ(a.tot->GetBinContent(a.tot->FindBin(5, 12)), 1.0);
  CHECK_EQ(a.rawTot->GetBinContent(a.rawTot->FindBin(5, 7)), 1.0);
  CHECK_EQ(b.tot->GetEntries(), 0.0);
  CHECK_EQ(b.rawTot->GetEntries(), 1.0);
  s.Feed(ndatest::BuildTimeFrame(2, {Frame(kFemA, 2, {ndatest::Leading(5, 0, 100)})}));
  s.Feed(ndatest::BuildTimeFrame(3, {Frame(kFemA, 3, {ndatest::Trailing(5, 200)})}));
  CHECK_EQ(a.tot->GetEntries(), 1.0);
}

void TestThrottlingKinds() {
  Setup s(1, {}, {0x2b});
  const std::uint8_t heads[] = {format::kThrottlingT1Start, format::kThrottlingT1End,
                               format::kThrottlingT2Start, format::kThrottlingT2End};
  const char* labels[] = {"throttling T1 start", "throttling T1 end",
                          "throttling T2 start", "throttling T2 end"};
  std::vector<std::uint64_t> words = {
      ndatest::Leading(5, 0, 100), ndatest::Trailing(5, 200),
      ndatest::Leading(6, 10, 100), ndatest::Trailing(6, 200)};
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j <= i; ++j) words.push_back((std::uint64_t{heads[i]} << 58) | (std::uint64_t{5} << 51));
  }
  words.push_back((std::uint64_t{0x2b} << 58) | (std::uint64_t{5} << 44));
  for (auto head : heads) words.push_back((std::uint64_t{head} << 58) | (std::uint64_t{6} << 51));
  s.Feed(ndatest::BuildTimeFrame(1, {Frame(kFemA, 1, words), Frame(kFemB, 1, {})}));
  s.engine.Update();
  const auto& a = s.channels->Fem(0);
  CHECK_EQ(a.kinds->GetNbinsX(), 11);
  CHECK_EQ(a.kinds->GetBinContent(1), 2.0);
  CHECK_EQ(a.kinds->GetBinContent(2), 2.0);
  CHECK_EQ(a.kinds->GetBinContent(3), 1.0);
  CHECK_EQ(a.kinds->GetBinContent(4), 1.0);
  CHECK_EQ(a.pairDt->GetEntries(), 1.0);
  for (int i = 0; i < 4; ++i) {
    CHECK_EQ(a.kinds->GetBinContent(8 + i), double(i + 1));
    CHECK_EQ(std::string(a.kinds->GetXaxis()->GetBinLabel(8 + i)), std::string(labels[i]));
    CHECK_EQ(s.daq->Counters(0).words[modules::DaqHealthModule::kKindThrottlingT1Start + i],
             std::uint64_t(i + 1));
  }
  CHECK_EQ(s.channels->Fem(1).kinds->GetEntries(), 0.0);
  CHECK_EQ(a.time->GetEntries(), 2.0);
  CHECK_EQ(a.hitPattern->GetBinContent(6), 1.0);
  CHECK_EQ(a.frames, std::uint64_t{1});
  CHECK_EQ(a.tot->GetEntries(), 1.0);
  CHECK_EQ(a.tot->GetBinContent(a.tot->FindBin(6, 100 * format::TdcUnitNs(a.kind))), 1.0);
  s.engine.Reset();
  CHECK_EQ(a.kinds->GetEntries(), 0.0);
  s.Feed(ndatest::BuildTimeFrame(2, {Frame(kFemA, 2, {std::uint64_t{heads[0]} << 58})}));
  CHECK_EQ(a.kinds->GetBinContent(8), 1.0);
  CHECK_EQ(a.kinds->GetBinContent(4), 0.0);
  CHECK_EQ(a.kinds->GetEntries(), 1.0);
}

void TestFlagsAndExpected() {
  Setup s(1, {kFemA, kFemB});
  s.Feed(ndatest::BuildTimeFrame(1, {Frame(kFemA, 1, {}, 0x0200)}, 2, ::TimeFrame::TF_INCOMPLETE));
  s.engine.Update();
  CHECK(s.HasWarning("expected module 192.0.2.10 sends no data"));
  CHECK(s.HasWarning("delimiters with flags (bits seen 0x200)"));
  CHECK(s.HasWarning("1 incomplete time frames"));
  CHECK(s.HasWarning("fewer sub time frames than numSource"));
}

void TestSamplingDoesNotCountGaps() {
  Setup s(2);
  for (std::uint32_t f = 0; f < 6; ++f) s.Feed(ndatest::BuildTimeFrame(f, {Frame(kFemA, f, {})}));
  s.engine.Update();
  CHECK_EQ(s.engine.Received(), std::uint64_t{6});
  CHECK_EQ(s.engine.Processed(), std::uint64_t{3});
  CHECK_EQ(s.daq->Counters(0).missingFrames, std::uint64_t{0});
}

void TestMalformed() {
  Setup s;
  auto tf = ndatest::BuildTimeFrame(1, {Frame(kFemA, 1, {})});
  tf[0] = 0;  // destroy the magic
  CHECK(!s.engine.Process(reinterpret_cast<const std::uint8_t*>(tf.data()), 8 * tf.size()));
  s.engine.Update();
  CHECK_EQ(s.engine.Malformed(), std::uint64_t{1});
  CHECK(s.HasWarning("malformed"));
}

void TestHotChannel() {
  Setup s;
  for (std::uint32_t f = 0; f < 4; ++f) {
    std::vector<std::uint64_t> words = {ndatest::Leading(1, 5, 10), ndatest::Leading(2, 5, 10), ndatest::Leading(3, 5, 10)};
    for (int i = 0; i < 40; ++i) words.push_back(ndatest::Leading(9, 5, 100 + i));
    s.Feed(ndatest::BuildTimeFrame(f, {Frame(kFemA, f, words)}));
  }
  s.engine.Update();
  CHECK(s.HasWarning("hot channels 9"));
}

}  // namespace

int main() {
  gROOT->SetBatch(true);
  TestFemLabels();
  TestCountsAndContinuity();
  TestPairsWithoutTot();
  TestPairsAcrossFrames();
  TestReconstructedTot();
  TestThrottlingKinds();
  TestFlagsAndExpected();
  TestSamplingDoesNotCountGaps();
  TestMalformed();
  TestHotChannel();
  if (gFailures) {
    std::cerr << gFailures << " check(s) failed\n";
    return 1;
  }
  std::cout << "test_modules: all checks passed\n";
  return 0;
}
