// Unit tests of the E88 parameters, the B2TT record decoding and the E88 monitor module.
#include <TCanvas.h>
#include <TROOT.h>
#include <TMemFile.h>
#include <TLine.h>
#include <TList.h>
#include <THttpCallArg.h>
#include <TRootSniffer.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <unistd.h>

#include "Builder.hh"
#include "e88/B2ttRecord.hh"
#include "e88/E88Module.hh"
#include "e88/Params.hh"
#include "e88/Setup.hh"
#include "modules/DaqHealthModule.hh"
#include "monitor/Engine.hh"
#include "monitor/ControlServer.hh"
#include "monitor/HistRegistry.hh"

#include <TH1D.h>
#include <TH2D.h>
#include "util/Sha256.hh"

using namespace nda;

namespace {

constexpr std::uint32_t kFem = 0xc0000210;       // 192.0.2.16: detectors
constexpr std::uint32_t kReceiver = 0xc000020a;  // 192.0.2.10: B2TT records
constexpr double kLsb = 1.0 / 1024;              // ns

std::string gDir;

std::string WriteFile(const std::string& name, const std::string& text) {
  const std::string path = gDir + "/" + name;
  std::ofstream(path) << text;
  return path;
}

const char* kDetectors =
    "#! format detector_def v1\n"
    "# detector module layer n_segment n_side edges description\n"
    "SC    0 0 2 2 LT  test counters\n"
    "MRPC  0 0 1 2 LT  test strip\n"
    "AC    0 0 9 1 LT  3 x 3\n"
    "TRIG  0 0 1 1 LT  T1\n";

const char* kChannels =
    "#! format channel_map v1\n"
    "#! valid_runs 0 100\n"
    "#! description \"test # map\"\n"
    "192.0.2.16  0 SC   0 0 0 0 SC-0-U\n"
    "192.0.2.16  1 SC   0 0 0 1 SC-0-D\n"
    "192.0.2.16  2 SC   0 0 1 0 SC-1-U\n"
    "192.0.2.16  3 SC   0 0 1 1 SC-1-D\n"
    "192.0.2.16  4 MRPC 0 0 0 0 MRPC-0-0\n"
    "192.0.2.16  5 MRPC 0 0 0 1 MRPC-0-1\n"
    "192.0.2.16  6 TRIG 0 0 0 0 T1\n"
    "192.0.2.16  8 AC   0 0 4 0 AC-4   # only one AC segment is mapped\n";

const char* kSettings =
    "#! format settings v1\n"
    "tdc_lsb_ns        0.0009765625\n"
    "b2tt_data_type    0x2b\n"
    "sc_pair_window    50\n"
    "mrpc_pair_window  50\n"
    "e88sw_mrpc        -50 50\n"
    "t1_search         0 400\n"
    "b2tt_search       -100 2000\n";

// The reserved test marker is expanded by Frame and never enters the parser.
std::uint64_t Hit(int ch, double tNs, double totNs = 20) {
  return (std::uint64_t{0x3e} << 58) | (ndatest::Leading(ch, static_cast<std::uint32_t>(std::lround(totNs / kLsb)),
                          static_cast<std::uint32_t>(std::lround(tNs / kLsb))) & ((std::uint64_t{1} << 58) - 1));
}

std::vector<std::uint64_t> TriggerRecord(std::uint32_t seq, std::uint16_t spill, std::uint32_t event,
                                         std::uint32_t frame, std::uint16_t count, std::uint8_t resync = 3) {
  const std::uint64_t h = (std::uint64_t{0x2b} << 58) | (std::uint64_t{2} << 54) | (std::uint64_t{1} << 50) |
                          (std::uint64_t{5} << 44) | (std::uint64_t{seq} << 12);
  const std::uint64_t w1 = (std::uint64_t{0xABCD} << 32) | (std::uint64_t{1} << 24) | (std::uint64_t{1} << 22) |
                           (std::uint64_t{1} << 21) | (std::uint64_t{1} << 20) | (std::uint64_t{1} << 19);
  const std::uint64_t w2 = (std::uint64_t{spill} << 48) | (std::uint64_t{event} << 16);
  const std::uint64_t w3 = (std::uint64_t{0x123456789} << 16) | count;
  const std::uint64_t w4 = (std::uint64_t{frame & 0xFFFFFF} << 40) | (std::uint64_t{resync} << 32) | seq;
  return {h, w1, w2, w3, w4};
}

ndatest::Stf Frame(std::uint32_t fem, std::uint32_t femType, std::uint32_t frame, std::vector<std::uint64_t> data) {
  ndatest::Stf s;
  s.femId = fem;
  s.femType = femType;
  // Expand test pulse specifications into separate raw edges with zero encoded ToT.
  std::vector<std::uint64_t> raw;
  for (auto word : data) {
    if (format::HeadOf(word) != 0x3e) {
      raw.push_back(word);
      continue;
    }
    const auto hit = format::DecodeTdc(word, format::TdcKind::kHighResolution);
    raw.push_back(ndatest::Leading(hit.channel, 0, hit.tdc));
    if (hit.tot > 0 && hit.tdc + hit.tot < (1u << 29))
      raw.push_back(ndatest::Trailing(hit.channel, hit.tdc + hit.tot));
  }
  data = std::move(raw);
  const auto n = static_cast<std::uint32_t>(data.size());
  data.push_back(ndatest::Delimiter1(frame));
  data.push_back(ndatest::Delimiter2(8 * n, 8 * n));
  s.frames.push_back(data);
  return s;
}

void TestParams() {
  e88::DetectorDef def;
  std::string error;
  CHECK(e88::ReadDetectorDef(WriteFile("det.txt", kDetectors), def, error));
  CHECK_EQ(def.planes.size(), std::size_t{4});
  CHECK_EQ(def.Find("MRPC", 0, 0), 1);
  e88::ChannelMap map;
  CHECK(e88::ReadChannelMap(WriteFile("map.txt", kChannels), def, map, error));
  CHECK_EQ(map.channels.size(), std::size_t{8});
  CHECK_EQ(map.lastRun, std::uint64_t{100});
  const auto* t1 = map.Find(kFem, 6);
  CHECK(t1 && t1->name == "T1");
  CHECK(map.Find(kFem, 7) == nullptr);
  CHECK_EQ(map.warnings.size(), std::size_t{1});  // AC: 8 segments missing
  CHECK(map.warnings.size() == 1 && map.warnings[0].find("AC: 8") != std::string::npos);

  std::string bad = std::string(kChannels) + "192.0.2.16  1 SC 0 0 1 1 SC-X\n";
  CHECK(!e88::ReadChannelMap(WriteFile("bad1.txt", bad), def, map, error));
  CHECK(error.find("appears twice") != std::string::npos);
  bad = std::string(kChannels) + "192.0.2.16  9 SC 0 0 2 0 SC-2-U\n";
  CHECK(!e88::ReadChannelMap(WriteFile("bad2.txt", bad), def, map, error));
  CHECK(error.find("out of range") != std::string::npos);
  bad = std::string(kChannels) + "192.0.2.16  9 HODO 0 0 0 0 H0\n";
  CHECK(!e88::ReadChannelMap(WriteFile("bad3.txt", bad), def, map, error));

  e88::Settings settings;
  CHECK(e88::ReadSettings(WriteFile("settings.txt", kSettings), settings, error));
  CHECK_EQ(settings.Integer("b2tt_data_type", 0, -1), 0x2bL);
  CHECK_EQ(settings.Number("b2tt_search", 1, 0), 2000.0);

  WriteFile("index.txt",
            "#! format param_index v1\n"
            "#! run_series test\n"
            "detector_def 0 999 yes det.txt\n"
            "channel_map  0 100 yes map.txt\n"
            "channel_map  101 999 yes other-map.txt\n"
            "settings     0 999 yes settings.txt\n");
  e88::ParamFiles files;
  CHECK(e88::ReadParamIndex(gDir + "/index.txt", 50, files, error));
  CHECK_EQ(files.channelMap, gDir + "/map.txt");
  CHECK(e88::ReadParamIndex(gDir + "/index.txt", 200, files, error));
  CHECK_EQ(files.channelMap, gDir + "/other-map.txt");

  CHECK_EQ(files.runSeries, std::string("test"));
  CHECK(!e88::ReadParamIndex(gDir + "/index.txt", 1000, files, error));  // required rows do not cover run 1000
  CHECK(error.find("required") != std::string::npos);

  e88::ParamOptions options;
  options.index = gDir + "/index.txt";
  e88::E88Config config;
  e88::LoadReport report;
  CHECK(e88::LoadConfig(options, 50, config, report, error));
  CHECK_EQ(config.b2ttDataType, 0x2b);
  CHECK_EQ(config.b2ttSearchNs[0], -100.0);
  CHECK_EQ(report.runSeries, std::string("test"));
  CHECK_EQ(report.files.size(), std::size_t{4});  // index, detector definition, channel map, settings
  std::string sha;
  CHECK(util::Sha256File(gDir + "/map.txt", sha, error));
  CHECK(report.files.size() == 4 && report.files[2].kind == "channel_map" && report.files[2].sha256 == sha);
  CHECK(report.Text().find("file channel_map " + gDir + "/map.txt sha256 " + sha) != std::string::npos);
  CHECK(!e88::LoadConfig(options, 200, config, report, error));  // other-map.txt does not exist

  // Unassigned rows ('-' in fem_ip and ch) are read only when allowed; '-' in one column is always an error.
  const std::string unassigned = std::string(kChannels) + "-  -  AC 0 0 5 0 AC-5\n";
  CHECK(!e88::ReadChannelMap(WriteFile("unassigned.txt", unassigned), def, map, error));
  CHECK(e88::ReadChannelMap(gDir + "/unassigned.txt", def, map, error, true));
  CHECK_EQ(map.unassigned, 1);
  CHECK_EQ(map.channels.size(), std::size_t{8});
  CHECK(!e88::ReadChannelMap(WriteFile("half.txt", std::string(kChannels) + "-  9  AC 0 0 5 0 AC-5\n"), def, map,
                             error, true));

  // Unknown setting keys are warnings.
  CHECK(e88::ReadSettings(WriteFile("settings-unknown.txt", std::string(kSettings) + "tdc_lbs_ns 1\n"), settings, error));
  CHECK_EQ(settings.warnings.size(), std::size_t{1});
  CHECK(e88::Settings::KnownKey("window.SC") && !e88::Settings::KnownKey("window."));
}

void TestSha256() {
  CHECK_EQ(util::Sha256Hex(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  CHECK_EQ(util::Sha256Hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(util::Sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
           std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
  CHECK_EQ(util::Sha256Hex(std::string(1000000, 'a')),
           std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

void TestMatrixBoundaryConfig() {
  std::string matrix;
  for (int tof = 0; tof < 28; ++tof) {
    matrix += "# TOF segment " + std::to_string(tof) + "\n";
    for (int sch = 0; sch < 64; ++sch) {
      const bool enabled = (tof == 1 && sch == 1) || (tof == 12 && (sch == 0 || sch == 17 || sch == 22));
      matrix += "SCH" + std::string(sch < 10 ? "0" : "") + std::to_string(sch) + (enabled ? " 1\n" : " 0\n");
    }
  }
  e88::ParamOptions options;
  options.index = gDir + "/index.txt";
  options.matrix2dFile = WriteFile("matrix2d.txt", matrix);
  e88::E88Config config;
  e88::LoadReport report;
  std::string error, sha;
  CHECK(e88::LoadConfig(options, 50, config, report, error));
  CHECK_EQ(config.matrixAcceptance.count(), std::size_t{4});
  for (int cell : {0, 15 * 12 + 11, 16 * 12 + 11, 21 * 12 + 11}) CHECK(config.matrixAcceptance.test(cell));
  CHECK_EQ(report.files.size(), std::size_t{5});
  CHECK(util::Sha256File(options.matrix2dFile, sha, error));
  CHECK(report.Text().find("file matrix2d " + options.matrix2dFile + " sha256 " + sha) != std::string::npos);
  options.matrix2dFile = WriteFile("matrix2d-bad.txt", "SCH00 1\n");
  CHECK(!e88::LoadConfig(options, 50, config, report, error));
  options.matrix2dFile = gDir + "/matrix2d-missing.txt";
  CHECK(!e88::LoadConfig(options, 50, config, report, error));
  options.matrix2dFile.clear();
  CHECK(e88::LoadConfig(options, 50, config, report, error));
  CHECK(config.matrixAcceptance.none());
}

void TestRecordDecoding() {
  const auto w = TriggerRecord(7, 3, 1234, 0x700001, 182);
  e88::B2ttRecord r;
  CHECK(e88::DecodeB2ttRecord(w.data(), w.size(), r));
  CHECK_EQ(r.formatVersion, 2);
  CHECK_EQ(r.recordType, int(e88::B2ttRecord::kTrigger));
  CHECK_EQ(r.localSequence, 7u);
  CHECK_EQ(r.triggerTag, 0xABCDu);
  CHECK(r.hasId && r.hasTime && r.timeValid && r.timestampValid);
  CHECK(!r.sourceInternal && !r.synchronized && !r.standalone);
  CHECK_EQ(r.eventKind, 1);
  {
    auto f = w;
    f[1] |= (std::uint64_t{1} << 23) | (std::uint64_t{1} << 18) | (std::uint64_t{1} << 17);
    e88::B2ttRecord g;
    CHECK(e88::DecodeB2ttRecord(f.data(), f.size(), g));
    CHECK(g.sourceInternal && g.synchronized && g.standalone);
  }
  CHECK_EQ(r.spillId, 3);
  CHECK_EQ(r.eventId, 1234u);
  CHECK_EQ(r.timestamp, std::uint64_t{0x123456789});
  CHECK_EQ(r.heartbeatCount, 182);
  CHECK_EQ(r.frameNumber, 0x700001u);
  CHECK_EQ(int(r.resyncCount), 3);
  CHECK_EQ(r.streamSequence, 7u);
  CHECK(!e88::DecodeB2ttRecord(w.data(), 3, r));  // too short
  auto v3 = w;
  v3[0] = (v3[0] & ~(std::uint64_t{0xF} << 54)) | (std::uint64_t{3} << 54);
  CHECK(!e88::DecodeB2ttRecord(v3.data(), v3.size(), r));  // unknown version
}

void TestModule() {
  e88::ParamOptions options;
  options.detectorDef = gDir + "/det.txt";
  options.channelMap = gDir + "/map.txt";
  options.settings = gDir + "/settings.txt";
  e88::E88Config config;
  e88::LoadReport report;
  std::string error;
  CHECK(e88::LoadConfig(options, 1, config, report, error));

  monitor::HistRegistry registry;
  monitor::Engine engine(registry, monitor::Engine::Options{1, {0x2b}});
  auto daq = std::make_unique<modules::DaqHealthModule>(modules::DaqHealthModule::Options{});
  auto mod = std::make_unique<e88::E88Module>(std::move(config));
  auto* daqPtr = daq.get();
  auto* e = mod.get();
  engine.Add(std::move(daq));
  engine.Add(std::move(mod));
  engine.Book();
  engine.BeginRun(monitor::RunInfo{1});

  // Frame numbers from 0x700000: the upper bits of record word 4 look like a delimiter (0x1C).
  const std::uint32_t f0 = 0x700000;
  // SC segment 0: up at 1000 ns, down at 1010 ns -> mean time 1005 ns. T1 at 1155 ns (T1 - SC = 150 ns).
  // The B2TT record time is 182 x 8 ns = 1456 ns (record - T1 = 301 ns). Channel 60 is not in the map.
  auto tf0 = ndatest::BuildTimeFrame(
      f0, {Frame(kFem, ::SubTimeFrame::TDC64H, f0, {Hit(0, 1000), Hit(1, 1010), Hit(6, 1155), Hit(4, 1006), Hit(60, 50)}),
           Frame(kReceiver, ::SubTimeFrame::TDC64L_V2, f0, TriggerRecord(1, 5, 100, f0, 182))});
  // Next frame: a record with the same event id (repeated), no T1.
  auto tf1 = ndatest::BuildTimeFrame(f0 + 1, {Frame(kFem, ::SubTimeFrame::TDC64H, f0 + 1, {}),
                                               Frame(kReceiver, ::SubTimeFrame::TDC64L_V2, f0 + 1,
                                                     TriggerRecord(2, 5, 100, f0 + 1, 10))});
  // Third frame: the local sequence jumps from 2 to 5 (two records lost) and the resync count changes (3 -> 4).
  auto tf2 = ndatest::BuildTimeFrame(f0 + 2, {Frame(kFem, ::SubTimeFrame::TDC64H, f0 + 2, {}),
                                               Frame(kReceiver, ::SubTimeFrame::TDC64L_V2, f0 + 2,
                                                     TriggerRecord(5, 5, 101, f0 + 2, 20, 4))});
  for (const auto* tf : {&tf0, &tf1, &tf2}) {
    CHECK(engine.Process(reinterpret_cast<const std::uint8_t*>(tf->data()), ndatest::Bytes(*tf)));
  }
  engine.EndRun();

  const auto& c = e->GetCounts();
  CHECK_EQ(c.t1, std::uint64_t{1});
  CHECK_EQ(c.b2ttTrigger, std::uint64_t{3});
  // A raw SC pair without an MRPC pair is not an accepted reference.
  CHECK_EQ(e->TimeFrames(), std::uint64_t{3});
  CHECK_EQ(c.timeFramesWithScPair, std::uint64_t{0});
  CHECK_EQ(c.b2ttMissing, std::uint64_t{2});
  CHECK_EQ(c.b2ttResyncChanges, std::uint64_t{1});
  CHECK_EQ(c.b2ttUndecodable, std::uint64_t{0});
  CHECK_EQ(c.repeatedEventIds, std::uint64_t{1});
  CHECK_EQ(c.unmappedHits, std::uint64_t{1});
  CHECK_EQ(c.t1WithRecord, std::uint64_t{1});
  CHECK_EQ(c.recordsWithT1, std::uint64_t{1});
  CHECK_EQ(e->Pairs(0), std::uint64_t{1});  // SC
  CHECK_EQ(e->Pairs(1), std::uint64_t{0});  // MRPC: only one end
  // Hits per side before any coincidence, labelled with the channel names; unmapped channels are not shown.
  const TH1D* scUp = e->SideHits(0, 0);
  const TH1D* scDown = e->SideHits(0, 1);
  const TH1D* mrpcUp = e->SideHits(1, 0);
  const TH1D* mrpcDown = e->SideHits(1, 1);
  const TH1D* ac = e->SideHits(2, 0);
  CHECK(std::string(scUp->GetName()) == "hits_up");
  CHECK(std::string(scDown->GetName()) == "hits_down");
  CHECK(std::string(ac->GetName()) == "hits");
  CHECK_EQ(scUp->GetBinContent(1), 1.0);
  CHECK_EQ(scDown->GetBinContent(1), 1.0);
  CHECK_EQ(scUp->GetBinContent(2), 0.0);
  CHECK_EQ(mrpcUp->GetBinContent(1), 1.0);   // channel 4: one end only, no pair
  CHECK_EQ(mrpcDown->GetBinContent(1), 0.0);
  CHECK(std::string(scUp->GetXaxis()->GetBinLabel(2)) == "SC-1-U");
  CHECK(std::string(scDown->GetXaxis()->GetBinLabel(1)) == "SC-0-D");
  CHECK(std::string(ac->GetXaxis()->GetBinLabel(5)) == "AC-4");
  CHECK(std::string(ac->GetXaxis()->GetBinLabel(1)) == "0");  // segment without a channel
  CHECK_EQ(ac->GetEntries(), 0.0);
  CHECK(std::string(mrpcUp->GetXaxis()->GetBinLabel(1)) == "MRPC-0-0");

  // Folders named as in the detector definition: SC module m -> SC<m+1>, AC by module and layer.
  auto plane = [](const char* det, int module, int layer) {
    e88::Plane p;
    p.detector = det;
    p.module = module;
    p.layer = layer;
    return p;
  };
  CHECK(e88::E88Module::DisplayFolder(plane("SC", 0, 0)) == "SC1");
  CHECK(e88::E88Module::DisplayFolder(plane("SC", 1, 0)) == "SC2");
  CHECK(e88::E88Module::DisplayFolder(plane("MRPC", 0, 0)) == "MRPC");
  CHECK(e88::E88Module::DisplayFolder(plane("AC", 0, 0)) == "AC/SUM");
  CHECK(e88::E88Module::DisplayFolder(plane("AC", 0, 1)) == "AC/SUM_QTC");
  // Range of the time relative to the SC mean time: a window of the folder (window.AC_SUM_QTC) wins over the detector's.
  {
    e88::Settings w;
    CHECK(e88::E88Module::TimeWindow(w, plane("AC", 0, 1)) == std::make_pair(-200.0, 200.0));
    w.Set("window.AC", {"-100", "100"});
    CHECK(e88::E88Module::TimeWindow(w, plane("AC", 0, 1)) == std::make_pair(-100.0, 100.0));
    w.Set("window.AC_SUM_QTC", {"-100", "300"});
    CHECK(e88::E88Module::TimeWindow(w, plane("AC", 0, 1)) == std::make_pair(-100.0, 300.0));
    CHECK(e88::E88Module::TimeWindow(w, plane("AC", 0, 0)) == std::make_pair(-100.0, 100.0));  // AC/SUM keeps window.AC
    CHECK(e88::E88Module::TimeWindow(w, plane("AC", 2, 0)) == std::make_pair(-100.0, 100.0));
    CHECK(e88::Settings::KnownKey("window.AC_SUM_QTC"));
  }
  CHECK(e88::E88Module::DisplayFolder(plane("AC", 2, 0)) == "AC/AC2_CH");
  CHECK(e88::E88Module::DisplayFolder(plane("REFC", 0, 1)) == "REFC/layer1");
  CHECK(e88::E88Module::DisplayFolder(plane("SC", 0, 1)) == "SC_m0_l1");  // not in the definition: generic label
  const std::string json = e->JsonSummary();
  CHECK(json.find("\"t1_minus_sc_entries\": 0") != std::string::npos);
  CHECK(json.find("\"b2tt_minus_t1_mean\": 301") != std::string::npos);
  CHECK(json.find("\"time_frames_with_sc_pair\": 0") != std::string::npos);
  CHECK(json.find("\"b2tt_missing\": 2") != std::string::npos);

  // The record words are not taken as delimiters or hits.
  const int rx = daqPtr->Fems().Find(kReceiver);
  CHECK(rx >= 0);
  CHECK_EQ(daqPtr->Counters(rx).frames, std::uint64_t{3});
  CHECK_EQ(daqPtr->Counters(rx).records, std::uint64_t{3});
  CHECK_EQ(daqPtr->Counters(rx).missingFrames, std::uint64_t{0});
  CHECK_EQ(daqPtr->Counters(rx).words[modules::DaqHealthModule::kKindLeading], std::uint64_t{0});

  bool unmappedWarning = false, repeatWarning = false, missingWarning = false, resyncWarning = false;
  for (const auto& w : engine.Warnings()) {
    missingWarning |= w.text.find("2 B2TT records missing from the local sequence") != std::string::npos;
    resyncWarning |= w.text.find("resynchronisation count changed 1 times") != std::string::npos;
    unmappedWarning |= w.text.find("1 hits on channels not in the channel map: 192.0.2.16/60(1)") != std::string::npos;
    repeatWarning |= w.text.find("repeated 1 times") != std::string::npos;
  }
  CHECK(unmappedWarning);
  CHECK(repeatWarning);
  CHECK(missingWarning);
  CHECK(resyncWarning);
}

// SC and MRPC pairs: MRPC pair - SC pair mean time and the coincidence counts.
void TestScMrpc() {
  e88::ParamOptions options;
  options.detectorDef = gDir + "/det.txt";
  options.channelMap = gDir + "/map.txt";
  options.settings = gDir + "/settings.txt";
  e88::E88Config config;
  e88::LoadReport report;
  std::string error;
  CHECK(e88::LoadConfig(options, 1, config, report, error));
  monitor::HistRegistry registry;
  monitor::Engine engine(registry, monitor::Engine::Options{1, {0x2b}});
  auto mod = std::make_unique<e88::E88Module>(std::move(config));
  auto* e = mod.get();
  engine.Add(std::move(mod));
  engine.Book();
  engine.BeginRun(monitor::RunInfo{1});
  const std::uint32_t f0 = 0x700000;
  auto frame = [&](std::uint32_t id, std::vector<std::uint64_t> hits) {
    return ndatest::BuildTimeFrame(id, {Frame(kFem, ::SubTimeFrame::TDC64H, id, hits)});
  };
  // SC pair (ch 0, 1) mean 1005. MRPC pair (ch 4, 5): mean 1030 (difference +25: coincidence), then mean 1305 (+300:
  // outside the range of the histogram and the window), then only one end.
  auto tf0 = frame(f0, {Hit(0, 1000), Hit(1, 1010), Hit(4, 1020), Hit(5, 1040)});
  auto tf1 = frame(f0 + 1, {Hit(0, 1000), Hit(1, 1010), Hit(4, 1300), Hit(5, 1310)});
  auto tf2 = frame(f0 + 2, {Hit(0, 1000), Hit(1, 1010), Hit(4, 1020)});
  auto tf3 = frame(f0 + 3, {Hit(4, 1020), Hit(5, 1040)});  // MRPC pair, no SC pair
  for (const auto* tf : {&tf0, &tf1, &tf2, &tf3}) {
    CHECK(engine.Process(reinterpret_cast<const std::uint8_t*>(tf->data()), ndatest::Bytes(*tf)));
  }
  const TH1D* d = e->MrpcMinusSc();
  CHECK_EQ(d->GetEntries(), 1.0);                       // only the +25 ns difference is inside the range
  CHECK_EQ(d->GetBinContent(const_cast<TH1D*>(d)->FindBin(25.5)), 1.0);
  const TH1D* c = e->ScMrpcTf();
  CHECK_EQ(c->GetBinContent(1), 4.0);                    // time frames
  CHECK_EQ(c->GetBinContent(2), 1.0);                    // accepted SC reference and MRPC pair
  CHECK_EQ(c->GetBinContent(3), 1.0);                    // with a coincidence (tf0)
  CHECK(std::string(e->MrpcMinusSc()->GetName()) == "mrpc_minus_sc_pair");
  engine.EndRun();
}

void TestNoise() {
  e88::ParamOptions options;
  options.detectorDef = gDir + "/det.txt";
  options.channelMap = gDir + "/map.txt";
  options.settings = gDir + "/settings.txt";
  e88::E88Config config;
  e88::LoadReport report;
  std::string error;
  CHECK(e88::LoadConfig(options, 1, config, report, error));
  monitor::HistRegistry registry;
  monitor::Engine engine(registry, monitor::Engine::Options{1, {0x2b}});
  auto mod = std::make_unique<e88::E88Module>(std::move(config));
  auto* e = mod.get();
  engine.Add(std::move(mod));
  engine.Book();
  engine.BeginRun(monitor::RunInfo{1});
  const std::uint32_t f0 = 0x700000;
  auto frame = [&](std::uint32_t id, std::vector<std::uint64_t> hits) {
    return ndatest::BuildTimeFrame(id, {Frame(kFem, ::SubTimeFrame::TDC64H, id, hits)});
  };
  // SC pair mean 1005. MRPC pair mean 1030 (+25: sideband, inside +-50), mean 1305 (+300: outside every window), SC pair only,
  // MRPC pair only, and MRPC pair mean 1008 (+3: signal window, inside every window) with a T1.
  auto tf0 = frame(f0, {Hit(0, 1000), Hit(1, 1010), Hit(4, 1020), Hit(5, 1040)});
  auto tf1 = frame(f0 + 1, {Hit(0, 1000), Hit(1, 1010), Hit(4, 1300), Hit(5, 1310)});
  auto tf2 = frame(f0 + 2, {Hit(0, 1000), Hit(1, 1010)});
  auto tf3 = frame(f0 + 3, {Hit(4, 1020), Hit(5, 1040)});
  auto tf4 = frame(f0 + 4, {Hit(0, 1000), Hit(1, 1010), Hit(4, 1003), Hit(5, 1013), Hit(6, 1100)});
  for (const auto* tf : {&tf0, &tf1, &tf2, &tf3, &tf4}) {
    CHECK(engine.Process(reinterpret_cast<const std::uint8_t*>(tf->data()), ndatest::Bytes(*tf)));
  }
  engine.Update();
  const TH1D* w = e->PassVsWindow();
  const double expected[6] = {0.2, 0.2, 0.2, 0.4, 0.4, 0.4};  // windows 5, 10, 20, 50, 100, 200 ns; 5 time frames
  for (int i = 0; i < 6; ++i) CHECK_EQ(w->GetBinContent(i + 1), expected[i]);
  const TH1D* s = e->ExcessSummary();
  CHECK_EQ(s->GetBinContent(1), 1.0);                       // signal window -10..+6: the +3 ns pair
  CHECK_EQ(s->GetBinContent(2), 1.0 * 16.0 / 80.0);         // one pair in the sidebands (+25), scaled by 16 / 80
  CHECK_EQ(e->ScPairsPerTf()->GetEntries(), 5.0);
  // SC counter against MRPC strip: the +3 ns pair is in the signal window, the +25 ns pair in a sideband (weight 16 / 80).
  const TH2D* cs = e->CorrSignal();
  CHECK(cs && cs->GetNbinsX() == 2 && cs->GetNbinsY() == 1);
  CHECK_EQ(cs->GetBinContent(1, 1), 1.0);
  CHECK_EQ(cs->GetEntries(), 1.0);
  CHECK_EQ(e->CorrSideband()->GetBinContent(1, 1), 16.0 / 80.0);
  CHECK_EQ(e->CorrExcess()->GetBinContent(1, 1), 1.0 - 16.0 / 80.0);
  CHECK_EQ(e->CorrExcess()->GetBinContent(2, 1), 0.0);
  // One MRPC strip only: it is its own median, so none is left out.
  CHECK_EQ(e->CorrExcessQuiet()->GetBinContent(1, 1), 1.0 - 16.0 / 80.0);
  CHECK(std::string(e->CorrExcessQuiet()->GetTitle()).find("no strip left out") != std::string::npos);
  CHECK(std::string(w->GetName()) == "pass_fraction_vs_window");
  engine.EndRun();
}

e88::E88Config LeadingConfig() {
  e88::ParamOptions options;
  options.detectorDef = gDir + "/det.txt";
  options.channelMap = gDir + "/map.txt";
  options.settings = gDir + "/settings.txt";
  e88::E88Config config;
  e88::LoadReport report;
  std::string error;
  CHECK(e88::LoadConfig(options, 1, config, report, error));
  return config;
}

class HierarchyServer : public monitor::ControlServer {
 public:
  HierarchyServer() : ControlServer("basic_sniffer", false) {}
  std::string Request(const std::string& path) {
    auto arg = std::make_shared<THttpCallArg>();
    arg->SetPathAndFileName(path.c_str());
    auto* previous = GetSniffer()->SetCurrentCallArg(arg.get());
    ProcessRequest(arg);
    GetSniffer()->SetCurrentCallArg(previous);
    CHECK(!arg->Is404());
    return std::string(static_cast<const char*>(arg->GetContent()), arg->GetContentLength());
  }
};


std::vector<std::string> HierarchyNames(const std::string& response) {
  const auto children = response.find("\"_childs\"");
  CHECK(children != std::string::npos);
  if (children == std::string::npos) return {};
  // Leaf hierarchy requests do not expand the contents of individual canvases
  const std::regex namePattern(R"json("_name"\s*:\s*"([^"]*)")json");
  std::vector<std::string> names;
  for (std::sregex_iterator it(response.begin() + children, response.end(), namePattern), end; it != end; ++it)
    names.push_back((*it)[1].str());
  return names;
}

struct LeadingSetup {
  monitor::HistRegistry registry;
  monitor::Engine engine;
  e88::E88Module* module;
  explicit LeadingSetup(e88::E88Config config = LeadingConfig(), unsigned sample = 1, THttpServer* server = nullptr)
      : registry(server), engine(registry, monitor::Engine::Options{sample, {0x2b}}) {
    auto m = std::make_unique<e88::E88Module>(std::move(config));
    module = m.get();
    engine.Add(std::move(m));
    engine.Book();
    engine.BeginRun(monitor::RunInfo{1});
  }
  void Feed(std::uint32_t id, const std::vector<ndatest::Stf>& frames, std::uint16_t flags = 0) {
    const auto tf = ndatest::BuildTimeFrame(id, frames, 0xFFFFFFFF, flags);
    CHECK(engine.Process(reinterpret_cast<const std::uint8_t*>(tf.data()), ndatest::Bytes(tf)));
  }
  void FeedHits(std::uint32_t id, std::vector<std::uint64_t> hits) {
    Feed(id, {Frame(kFem, ::SubTimeFrame::TDC64H, id, std::move(hits))});
  }
};

void TestAnalysisWithChannelPlots() {
  std::string detectors = kDetectors;
  const std::string trigger = "TRIG  0 0 1 1 LT";
  detectors.replace(detectors.find(trigger), trigger.size(), "TRIG  0 0 3 1 LT");
  e88::ParamOptions options;
  options.detectorDef = WriteFile("analysis-det.txt", detectors);
  options.channelMap = WriteFile("analysis-map.txt", std::string(kChannels) +
      "192.0.2.16 9 TRIG 0 0 1 0 SC-OR\n192.0.2.16 10 TRIG 0 0 2 0 MRPC-OR\n");
  options.settings = gDir + "/settings.txt";
  e88::E88Config config;
  e88::LoadReport report;
  std::string error;
  CHECK(e88::LoadConfig(options, 1, config, report, error));
  LeadingSetup s(config);
  s.FeedHits(1, {Hit(0, 1995), Hit(1, 2005), Hit(2, 995), Hit(3, 1005),
                 Hit(4, 995), Hit(5, 1005), Hit(6, 1100), Hit(9, 1050), Hit(10, 1050)});
  s.engine.Update();
  CHECK_EQ(s.module->CorrSignal()->GetBinContent(1, 1), 0.0);
  CHECK_EQ(s.module->CorrSignal()->GetBinContent(2, 1), 1.0);
  CHECK_EQ(s.module->LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 1.0);
  TMemFile output("analysis-with-channels.root", "RECREATE");
  s.registry.Write(&output);
  for (const char* name : {"sc_or_vs_time", "mrpc_or_vs_time", "t1_minus_sc_meantime",
                           "b2tt_minus_t1", "mrpc_minus_sc_pair", "counts", "excess_summary",
                           "significance_vs_time", "pass_fraction_vs_window", "sc_mrpc_correlation"}) {
    auto* hist = output.Get<TH1>((std::string("DAQ/analysis/") + name).c_str());
    CHECK(hist);
    if (hist && (std::string(name) == "sc_or_vs_time" || std::string(name) == "mrpc_or_vs_time"))
      CHECK_EQ(hist->Integral(), 1.0);
  }
  CHECK(output.Get("Channels/192.0.2.16/t1_minus_leading/ch00"));
  CHECK(output.Get("Channels/192.0.2.16/tot_channels/ch00"));
  s.engine.Reset();
  CHECK_EQ(s.module->CorrSignal()->GetEntries(), 0.0);
  CHECK_EQ(s.module->T1Leading(kFem, 0)->GetEntries(), 0.0);
  s.FeedHits(2, {Hit(0, 995), Hit(1, 1005), Hit(4, 995), Hit(5, 1005), Hit(6, 1100)});
  s.engine.Update();
  CHECK_EQ(s.module->CorrSignal()->GetBinContent(1, 1), 1.0);
  CHECK_EQ(s.module->CorrSignal()->GetBinContent(2, 1), 0.0);
}

double At(const TH1D* h, double t) { return h->GetBinContent(h->GetXaxis()->FindFixBin(t)); }
double At(const TH2D* h, double t, double tot) {
  return h->GetBinContent(h->GetXaxis()->FindFixBin(t), h->GetYaxis()->FindFixBin(tot));
}

e88::E88Config ChronologicalConfig() {
  auto config = LeadingConfig();
  config.detectors.planes[0].nSegments = 3;
  config.detectors.planes[1].nSegments = 3;
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  for (int side = 0; side < 2; ++side) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, 10 + side, 0, 2, side, "SC-last"});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 12 + side, 1, 2, side, "MRPC-last"});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 14 + side, 4, 0, side, "SC2"});
  }
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  return config;
}

void TestScChronologicalReferences() {
  LeadingSetup s(ChronologicalConfig());
  s.FeedHits(1, {Hit(0, 1035), Hit(1, 1035), Hit(10, 1015), Hit(11, 1015),
                 Hit(0, 1000), Hit(1, 1000), Hit(4, 1020), Hit(5, 1020),
                 Hit(4, 1060), Hit(5, 1060), Hit(8, 1040), Hit(6, 1240)});
  CHECK_EQ(s.module->Pairs(0), std::uint64_t{3});
  CHECK_EQ(s.module->Pairs(1), std::uint64_t{2});
  const auto* black = s.module->LeadingMinusScPair(kFem, 4, 0);
  const auto* red = s.module->T1LeadingMinusScPair(kFem, 4, 0);
  CHECK_EQ(black->GetEntries(), 4.0);
  CHECK_EQ(red->GetEntries(), 4.0);
  for (double dt : {20., 60., -15., 25.}) {
    CHECK_EQ(At(black, dt), 1.0);
    CHECK_EQ(At(red, dt), 1.0);
  }
  CHECK_EQ(At(black, 5), 0.0);
  CHECK_EQ(s.module->LeadingMinusScPair(kFem, 8, 0)->GetEntries(), 2.0);
  CHECK_EQ(At(s.module->LeadingMinusScPair(kFem, 8, 0), 5), 1.0);
  CHECK_EQ(At(s.module->LeadingMinusScPair(kFem, 8, 0), 40), 1.0);
  CHECK_EQ(s.module->MrpcMinusSc()->GetEntries(), 4.0);
  CHECK_EQ(At(s.module->T1ClusterMatrix(), 0, 0), 1.0);
  CHECK_EQ(At(s.module->T1ClusterMatrix(), 1, 0), 0.0);
  CHECK_EQ(s.module->T1TightClusterMatrix()->GetEntries(), 1.0);
  TMemFile output("sc-chronological.root", "RECREATE");
  s.registry.Write(&output);
  auto* nearest = output.Get<TH2D>("E88/AC/SUM/dt_sc_meantime");
  CHECK(nearest != nullptr);
  if (nearest) CHECK_EQ(At(nearest, 4, 5), 1.0);
  auto* t1 = output.Get<TH1D>("DAQ/analysis/t1_minus_sc_meantime");
  CHECK(t1 != nullptr);
  if (t1) {
    CHECK_EQ(t1->GetEntries(), 2.0);
    CHECK_EQ(At(t1, 225), 0.0);
  }
}

void TestScAcceptanceBoundaries() {
  LeadingSetup limits;
  unsigned frame = 1;
  for (double mrpc : {990., 989., 1049., 1050.})
    limits.FeedHits(frame++, {Hit(0, 1000), Hit(1, 1000), Hit(4, mrpc), Hit(5, mrpc), Hit(6, 1240)});
  CHECK_EQ(limits.module->Pairs(0), std::uint64_t{4});
  CHECK_EQ(limits.module->GetCounts().timeFramesWithScPair, std::uint64_t{2});
  CHECK_EQ(limits.module->T1ClusterMatrix()->GetEntries(), 2.0);
  CHECK_EQ(limits.module->T1TightClusterMatrix()->GetEntries(), 2.0);
  CHECK_EQ(limits.module->LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 2.0);

  LeadingSetup spacing;
  spacing.FeedHits(1, {Hit(0, 1000), Hit(1, 1000), Hit(0, 1029), Hit(1, 1029),
                       Hit(0, 1030), Hit(1, 1030), Hit(0, 1060), Hit(1, 1060),
                       Hit(4, 1020), Hit(5, 1020), Hit(4, 1060), Hit(5, 1060)});
  CHECK_EQ(spacing.module->Pairs(0), std::uint64_t{4});
  const auto* h = spacing.module->LeadingMinusScPair(kFem, 4, 0);
  CHECK_EQ(h->GetEntries(), 6.0);
  CHECK_EQ(At(h, -9), 0.0);
  CHECK_EQ(At(h, -10), 1.0);
  CHECK_EQ(At(h, 0), 1.0);
  CHECK_EQ(spacing.module->GetCounts().t1, std::uint64_t{0});

  LeadingSetup failed;
  failed.FeedHits(1, {Hit(0, 1000), Hit(1, 1000), Hit(0, 1015), Hit(1, 1015),
                      Hit(4, 1050), Hit(5, 1050), Hit(6, 1255)});
  CHECK_EQ(At(failed.module->LeadingMinusScPair(kFem, 4, 0), 35), 1.0);
  CHECK_EQ(At(failed.module->LeadingMinusScPair(kFem, 4, 0), 50), 0.0);
  CHECK_EQ(failed.module->T1ClusterMatrix()->GetEntries(), 1.0);
}

void TestScAcceptanceBeforeT1() {
  auto config = ChronologicalConfig();
  config.settings.Set("matrix_t1_sc", {"100", "120"});
  LeadingSetup s(config);
  s.FeedHits(1, {Hit(0, 1000), Hit(1, 1000), Hit(10, 1015), Hit(11, 1015),
                 Hit(4, 1020), Hit(5, 1020), Hit(6, 1125), Hit(6, 1130)});
  CHECK_EQ(s.module->GetCounts().t1, std::uint64_t{2});
  CHECK_EQ(s.module->LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 1.0);
  CHECK_EQ(At(s.module->LeadingMinusScPair(kFem, 4, 0), 20), 1.0);
  CHECK_EQ(s.module->T1LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 0.0);
  CHECK_EQ(s.module->T1ClusterMatrix()->GetEntries(), 0.0);

  LeadingSetup tie(ChronologicalConfig());
  tie.FeedHits(1, {Hit(14, 1000), Hit(15, 1000), Hit(10, 1000), Hit(11, 1000),
                   Hit(2, 1000), Hit(3, 1000), Hit(0, 1000), Hit(1, 1000),
                   Hit(4, 1020), Hit(5, 1020), Hit(6, 1240)});
  CHECK_EQ(tie.module->Pairs(0), std::uint64_t{3});
  CHECK_EQ(tie.module->Pairs(4), std::uint64_t{1});
  CHECK_EQ(tie.module->LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 1.0);
  CHECK_EQ(tie.module->LeadingMinusScPair(kFem, 4, 1)->GetEntries(), 0.0);
  CHECK_EQ(At(tie.module->T1ClusterMatrix(), 0, 0), 1.0);
  CHECK_EQ(At(tie.module->T1ClusterMatrix(), 1, 0), 0.0);
}

void TestAcceptedScMatrixTof() {
  LeadingSetup s(ChronologicalConfig());
  s.FeedHits(1, {Hit(0, 1000), Hit(1, 1000), Hit(10, 1100), Hit(11, 1100),
                 Hit(4, 1020), Hit(5, 1020), Hit(12, 1120), Hit(13, 1120),
                 Hit(6, 1250), Hit(6, 1260)});
  const auto* h = s.module->T1ClusterMatrix();
  CHECK_EQ(h->GetEntries(), 4.0);
  CHECK_EQ(At(h, 0, 0), 2.0);
  CHECK_EQ(At(h, 1, 1), 2.0);
  CHECK_EQ(At(h, 0, 1), 0.0);
  CHECK_EQ(At(h, 1, 0), 0.0);
}

void TestScAcceptanceFrames() {
  const auto tail = std::vector<std::uint64_t>{Hit(0, 524278), Hit(1, 524278), Hit(8, 524280), Hit(6, 524283)};
  LeadingSetup next;
  next.FeedHits(10, tail);
  CHECK_EQ(next.module->GetCounts().timeFramesWithScPair, std::uint64_t{0});
  next.FeedHits(11, {Hit(4, 20), Hit(5, 20), Hit(0, 5), Hit(1, 5), Hit(0, 20), Hit(1, 20)});
  CHECK_EQ(next.module->GetCounts().timeFramesWithScPair, std::uint64_t{2});
  CHECK_EQ(next.module->LeadingMinusScPair(kFem, 8, 0)->GetEntries(), 1.0);
  CHECK_EQ(At(next.module->LeadingMinusScPair(kFem, 8, 0), 2), 1.0);
  CHECK_EQ(next.module->LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 1.0);
  CHECK_EQ(At(next.module->LeadingMinusScPair(kFem, 4, 0), 0), 1.0);
  CHECK_EQ(At(next.module->LeadingMinusScPair(kFem, 4, 0), 15), 0.0);

  LeadingSetup previous;
  previous.FeedHits(10, {Hit(4, 524283), Hit(5, 524283)});
  previous.FeedHits(11, {Hit(0, 5), Hit(1, 5), Hit(8, 10)});
  CHECK_EQ(previous.module->GetCounts().timeFramesWithScPair, std::uint64_t{1});
  CHECK_EQ(At(previous.module->LeadingMinusScPair(kFem, 8, 0), 5), 1.0);

  LeadingSetup gap;
  gap.FeedHits(10, tail);
  gap.FeedHits(12, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(gap.module->GetCounts().timeFramesWithScPair, std::uint64_t{0});
  CHECK_EQ(gap.module->LeadingMinusScPair(kFem, 8, 0)->GetEntries(), 0.0);
  gap.FeedHits(20, tail);
  gap.engine.Reset();
  gap.FeedHits(21, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(gap.module->GetCounts().timeFramesWithScPair, std::uint64_t{0});

  LeadingSetup records;
  records.Feed(10, {Frame(kFem, ::SubTimeFrame::TDC64H, 10, tail),
                    Frame(kReceiver, ::SubTimeFrame::TDC64L_V2, 10, TriggerRecord(1, 5, 100, 10, 65535))});
  CHECK_EQ(records.module->GetCounts().t1, std::uint64_t{1});
  CHECK_EQ(records.module->GetCounts().b2ttTrigger, std::uint64_t{1});
  CHECK_EQ(records.module->GetCounts().timeFramesWithScPair, std::uint64_t{0});
  records.FeedHits(11, {Hit(4, 20), Hit(5, 20)});
  records.engine.EndRun();
  CHECK_EQ(records.module->GetCounts().timeFramesWithScPair, std::uint64_t{1});
  CHECK_EQ(records.module->GetCounts().t1, std::uint64_t{1});
  CHECK_EQ(records.module->GetCounts().b2ttTrigger, std::uint64_t{1});
  CHECK_EQ(records.module->GetCounts().t1WithRecord, std::uint64_t{1});
  CHECK_EQ(records.module->GetCounts().recordsWithT1, std::uint64_t{1});

  LeadingSetup reset;
  reset.FeedHits(10, {Hit(0, 524278), Hit(1, 524278), Hit(4, 524278), Hit(5, 524278)});
  reset.engine.Reset();
  reset.FeedHits(11, {Hit(0, 5), Hit(1, 5), Hit(4, 5), Hit(5, 5)});
  CHECK_EQ(reset.module->GetCounts().timeFramesWithScPair, std::uint64_t{1});
  CHECK_EQ(reset.module->LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 1.0);
}

void TestScPendingFrameEndRun() {
  LeadingSetup s;
  s.FeedHits(10, {Hit(0, 1000), Hit(1, 1000), Hit(4, 1000), Hit(5, 1000), Hit(6, 1100)});
  s.FeedHits(11, {Hit(0, 524278), Hit(1, 524278)});
  s.engine.Update();
  CHECK_EQ(s.module->Pairs(0), std::uint64_t{2});
  CHECK_EQ(s.module->GetCounts().timeFramesWithScPair, std::uint64_t{1});
  CHECK_EQ(s.module->ScPairsPerTf()->GetEntries(), 1.0);

  auto checkSummary = [&](const char* name, double frames, double fraction) {
    TMemFile output(name, "RECREATE");
    s.registry.Write(&output);
    auto* counts = output.Get<TH1D>("E88/SC pair TF/counts");
    CHECK(counts);
    if (counts) {
      CHECK_EQ(counts->GetBinContent(1), frames);
      CHECK_EQ(counts->GetBinContent(2), 1.0);
    }
    for (const char* path : {"E88/SC pair TF/fraction_vs_time", "DAQ/analysis/pass_fraction_vs_time",
                             "DAQ/analysis/t1_tf_fraction_vs_time"}) {
      auto* h = output.Get<TH1D>(path);
      CHECK(h);
      if (h) CHECK_EQ(At(h, 0.5), fraction);
    }
    for (int bin = 1; bin <= s.module->PassVsWindow()->GetNbinsX(); ++bin)
      CHECK_EQ(s.module->PassVsWindow()->GetBinContent(bin), fraction);
  };
  checkSummary("pending-sc-before-end.root", 1.0, 1.0);

  // The unresolved tail is rejected at run end and still contributes to the denominator
  s.engine.EndRun();
  CHECK_EQ(s.module->ScPairsPerTf()->GetEntries(), 2.0);
  CHECK_EQ(s.module->GetCounts().timeFramesWithScPair, std::uint64_t{1});
  checkSummary("pending-sc-after-end.root", 2.0, 0.5);
}

void TestRawLeadingTimingWithReconstructedTot() {
  LeadingSetup s;
  auto start = [](int ch, unsigned t, unsigned rawTot = 99) {
    return ndatest::Leading(ch, rawTot * 1024, t * 1024);
  };
  auto end = [](int ch, unsigned t) { return ndatest::Trailing(ch, t * 1024); };
  s.FeedHits(1, {start(0, 1000), end(0, 1200), start(1, 1020), end(1, 1050),
                 start(4, 1060), end(4, 1072), start(4, 1075),
                 start(5, 1040), end(5, 1090), start(8, 950), end(8, 1000),
                 start(6, 1200), end(6, 1300)});
  CHECK_EQ(s.module->Pairs(0), std::uint64_t{1});
  CHECK_EQ(At(s.module->MrpcLeadingMinusScPair(kFem, 4, 0), 50), 1.0);
  CHECK_EQ(At(s.module->MrpcLeadingMinusScPair(kFem, 4, 0), 65), 1.0);
  CHECK_EQ(s.module->T1Leading(kFem, 4)->GetEntries(), 2.0);
  CHECK_EQ(At(s.module->T1Leading(kFem, 4), 140), 1.0);
  CHECK_EQ(At(s.module->T1Leading(kFem, 4), 125), 1.0);
  CHECK_EQ(s.module->GetCounts().t1, std::uint64_t{1});
  TMemFile file("reconstructed_edges.root", "RECREATE");
  s.registry.Write(&file);
  auto* channelTot = file.Get<TH1D>("Channels/192.0.2.16/tot_channels/ch04");
  CHECK(channelTot);
  if (channelTot) {
    CHECK_EQ(channelTot->GetEntries(), 1.0);
    CHECK_EQ(At(channelTot, 12), 1.0);
    CHECK_EQ(At(channelTot, 99), 0.0);
  }
  auto check = [&](const char* path, double segment, double width, double entries = 1.0) {
    auto* h = file.Get<TH2D>(path);
    CHECK(h != nullptr);
    if (h) CHECK_EQ(At(h, segment, width), entries);
  };
  // Legacy detector histograms retain the encoded width while new channel plots reconstruct it
  check("E88/SC1/tot_up", 0, 99);
  check("E88/SC1/tot_down", 0, 99);
  check("E88/MRPC/tot_up", 0, 99, 2.0);
  check("E88/AC/SUM/tot", 4, 99);
  check("E88/TRIG/tot", 0, 99);
  auto config = LeadingConfig();
  config.detectors.planes[2].detector = "REFC";
  LeadingSetup refc(config);
  refc.FeedHits(1, {start(8, 950), end(8, 1000)});
  TMemFile refFile("reconstructed_refc.root", "RECREATE");
  refc.registry.Write(&refFile);
  auto* h = refFile.Get<TH2D>("E88/REFC/layer0/tot");
  CHECK(h != nullptr);
  if (h) CHECK_EQ(At(h, 4, 99), 1.0);
}

void TestT1LeadingCombinations() {
  auto config = LeadingConfig();
  config.t1Leading = {-200, 200, -100, 100, 1};
  LeadingSetup s(config);
  s.FeedHits(100, {Hit(6, 1100), Hit(0, 1150, 10), Hit(0, 950, 0), Hit(6, 1000), Hit(0, 1010, 30),
                   ndatest::Trailing(1, 1000 * 1024), Hit(4, 1200, 0), Hit(5, 990), Hit(8, 1000)});
  const auto* sc = s.module->T1Leading(kFem, 0);
  CHECK(sc != nullptr);
  CHECK_EQ(sc->GetEntries(), 6.0);
  for (double dt : {50., -10., -150., 150., 90., -50.}) CHECK_EQ(At(sc, dt), 1.0);
  CHECK_EQ(std::string(sc->GetXaxis()->GetTitle()), std::string("T1 - leading time [ns]"));
  CHECK_EQ(s.module->T1Leading(kFem, 1)->GetEntries(), 0.0);
  CHECK_EQ(s.module->T1Leading(kFem, 4)->GetEntries(), 1.0);
  CHECK_EQ(At(s.module->T1Leading(kFem, 4), -100), 1.0);
  CHECK_EQ(s.module->T1Leading(kFem, 5)->GetEntries(), 1.0);
  CHECK(s.module->T1Leading(kFem, 6) == nullptr);
  CHECK_EQ(s.module->T1Leading(kFem, 8)->GetEntries(), 1.0);
  CHECK_EQ(s.module->Pairs(0), std::uint64_t{0});
  CHECK_EQ(s.module->Pairs(1), std::uint64_t{0});
  s.engine.Reset();
  CHECK_EQ(sc->GetEntries(), 0.0);
  s.FeedHits(101, {Hit(6, 1000), Hit(0, 800), Hit(0, 1200)});
  CHECK_EQ(sc->GetEntries(), 1.0);
  CHECK_EQ(At(sc, -200), 1.0);
  CHECK_EQ(sc->GetBinContent(sc->GetNbinsX() + 1), 0.0);
  TMemFile file("leading.root", "RECREATE");
  s.registry.Write(&file);
  auto* saved = file.Get<TH1D>("Channels/192.0.2.16/t1_minus_leading/ch00");
  CHECK(saved != nullptr);
  if (saved) CHECK_EQ(saved->GetEntries(), 1.0);
}

void TestT1LeadingBoundaries() {
  LeadingSetup s;
  const auto* h = s.module->T1Leading(kFem, 0);
  s.FeedHits(0xFFFFFF, {Hit(0, 524278, 5), Hit(6, 524283)});
  s.FeedHits(0, {Hit(0, 20, 5), Hit(6, 30)});
  CHECK_EQ(h->GetEntries(), 4.0);
  for (double dt : {5., 10., 40., -25.}) CHECK_EQ(At(h, dt), 1.0);
  s.FeedHits(1, {});
  CHECK_EQ(h->GetEntries(), 4.0);
  s.engine.Reset();
  s.FeedHits(10, {Hit(0, 524278, 5)});
  s.engine.Reset();
  s.FeedHits(11, {Hit(6, 20)});
  CHECK_EQ(h->GetEntries(), 0.0);
  s.engine.BeginRun(monitor::RunInfo{2});
  auto multi = Frame(kFem, ::SubTimeFrame::TDC64H, 100, {});
  multi.frames.push_back(Frame(kFem, ::SubTimeFrame::TDC64H, 101, {Hit(0, 524278, 5)}).frames.front());
  s.Feed(100, {multi});
  s.FeedHits(102, {Hit(6, 20)});
  CHECK_EQ(h->GetEntries(), 1.0);
  CHECK_EQ(At(h, 30), 1.0);
  s.engine.Reset();
  s.Feed(200, {Frame(kFem, ::SubTimeFrame::TDC64H, 200, {Hit(0, 524278, 5)})}, ::TimeFrame::TF_INCOMPLETE);
  s.FeedHits(201, {Hit(6, 20)});
  CHECK_EQ(h->GetEntries(), 0.0);
  s.engine.Reset();
  s.FeedHits(300, {Hit(0, 524278, 5)});
  const std::uint64_t malformed = 0;
  CHECK(!s.engine.Process(reinterpret_cast<const std::uint8_t*>(&malformed), sizeof(malformed)));
  s.FeedHits(301, {Hit(6, 20)});
  CHECK_EQ(h->GetEntries(), 0.0);
  LeadingSetup sampled(LeadingConfig(), 2);
  sampled.FeedHits(400, {Hit(0, 524278, 5)});
  sampled.FeedHits(401, {});
  sampled.FeedHits(402, {Hit(6, 20)});
  CHECK_EQ(sampled.module->T1Leading(kFem, 0)->GetEntries(), 0.0);
}

void TestT1LeadingBoardsAndPlanes() {
  auto config = LeadingConfig();
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 0, 4, 0, 0, "SC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 1, 4, 0, 1, "SC2-D"});
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  s.Feed(10, {Frame(kReceiver, ::SubTimeFrame::TDC64H, 10, {Hit(0, 524268, 5)}),
               Frame(kFem, ::SubTimeFrame::TDC64H, 10, {Hit(0, 524278, 5)})});
  s.Feed(11, {Frame(kFem, ::SubTimeFrame::TDC64H, 11, {Hit(6, 20)}),
               Frame(kReceiver, ::SubTimeFrame::TDC64H, 11, {})});
  CHECK_EQ(At(s.module->T1Leading(kFem, 0), 30), 1.0);
  CHECK_EQ(At(s.module->T1Leading(kReceiver, 0), 40), 1.0);
  CHECK_EQ(s.module->T1Leading(kReceiver, 1)->GetEntries(), 0.0);
  s.engine.Reset();
  s.Feed(20, {Frame(kReceiver, ::SubTimeFrame::TDC64H, 20, {Hit(0, 524278, 5)})});
  s.Feed(21, {Frame(kFem, ::SubTimeFrame::TDC64H, 21, {Hit(6, 20)}),
               Frame(kReceiver, ::SubTimeFrame::TDC64H, 21, {})});
  CHECK_EQ(s.module->T1Leading(kReceiver, 0)->GetEntries(), 0.0);
}

void TestT1LeadingAgainstAllPairs() {
  LeadingSetup s;
  std::vector<double> triggers;
  std::vector<double> hits;
  std::mt19937 random(105);
  for (std::uint32_t frame = 0; frame < 12; ++frame) {
    std::vector<std::uint64_t> words;
    for (int i = 0; i < 30; ++i) {
      const double t = (i % 2 ? 523300 : 0) + 30 + (i / 2) * 55 + random() % 10;
      const double tot = i % 3 == 0 ? 0 : (i % 3 == 1 ? 15 : 25);
      words.push_back(Hit(0, t, tot));
      hits.push_back(frame * 524288.0 + t);
      const double t1 = (i % 2 ? 523300 : 0) + random() % 900;
      words.push_back(Hit(6, t1));
      triggers.push_back(frame * 524288.0 + t1);
    }
    s.FeedHits(frame, words);
  }
  TH1D expected("expected", "", 2000, -1000, 1000);
  for (double t1 : triggers) for (double hit : hits) {
    const double dt = t1 - hit;
    if (dt >= -1000 && dt < 1000) expected.Fill(dt);
  }
  const auto* actual = s.module->T1Leading(kFem, 0);
  CHECK_EQ(actual->GetEntries(), expected.GetEntries());
  for (int bin = 0; bin <= expected.GetNbinsX() + 1; ++bin)
    CHECK_EQ(actual->GetBinContent(bin), expected.GetBinContent(bin));
}

void TestMrpcScLeading() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"-100", "150"});
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  config.detectors.planes.push_back(e88::Plane{"MRPC", 1, 0, 1, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 0, 4, 0, 0, "SC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 1, 4, 0, 1, "SC2-D"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 4, 5, 0, 0, "MRPC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 5, 5, 0, 1, "MRPC2-D"});
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  s.Feed(10, {Frame(kFem, ::SubTimeFrame::TDC64H, 10,
                    {Hit(0, 1090), Hit(1, 1110), Hit(0, 990), Hit(1, 1010), Hit(2, 995), Hit(3, 1005),
                     Hit(4, 1150, 30), Hit(4, 1050, 10), Hit(4, 900, 0), Hit(5, 1030), Hit(5, 1130), ndatest::Trailing(5, 1060 * 1024)}),
              Frame(kReceiver, ::SubTimeFrame::TDC64H, 10,
                    {Hit(0, 1120), Hit(1, 1140), Hit(0, 1020), Hit(1, 1040), Hit(4, 1080, 40)})});
  const auto* sc1 = s.module->MrpcLeadingMinusScPair(kFem, 4, 0);
  const auto* sc2 = s.module->MrpcLeadingMinusScPair(kFem, 4, 1);
  CHECK(sc1 && sc2);
  CHECK_EQ(sc1->GetEntries(), 4.0);
  CHECK_EQ(At(sc1, 50), 2.0);
  CHECK_EQ(At(sc1, -50), 1.0);
  CHECK_EQ(At(sc1, -100), 1.0);
  CHECK_EQ(sc1->GetBinContent(sc1->GetNbinsX() + 1), 0.0);
  CHECK_EQ(sc2->GetEntries(), 4.0);
  CHECK_EQ(At(sc2, 20), 2.0);
  CHECK_EQ(At(sc2, -80), 1.0);
  CHECK_EQ(At(sc2, 120), 1.0);
  CHECK_EQ(s.module->MrpcLeadingMinusScPair(kReceiver, 4, 0)->GetEntries(), 2.0);
  CHECK_EQ(s.module->MrpcLeadingMinusScPair(kReceiver, 4, 1)->GetEntries(), 2.0);
  CHECK_EQ(s.module->MrpcLeadingMinusScPair(kFem, 5, 0)->GetEntries(), 4.0);
  CHECK(s.module->MrpcLeadingMinusScPair(kFem, 0, 0) == nullptr);
  CHECK(s.module->MrpcLeadingMinusScPair(kFem, 4, 2) == nullptr);
  CHECK_EQ(s.module->Pairs(1), std::uint64_t{2});
  CHECK_EQ(s.module->GetCounts().t1, std::uint64_t{0});
  CHECK_EQ(sc1->GetXaxis()->GetXmin(), -100.0);
  CHECK_EQ(sc1->GetXaxis()->GetXmax(), 150.0);
  CHECK_EQ(std::string(sc2->GetXaxis()->GetTitle()), std::string("MRPC leading time - SC2 pair mean time [ns]"));
  TMemFile file("mrpc_sc.root", "RECREATE");
  s.registry.Write(&file);
  CHECK(file.Get<TH1D>("Channels/192.0.2.16/leading_minus_sc1_pair/ch04") != nullptr);
  auto* channelTot = file.Get<TH1D>("Channels/192.0.2.16/tot_channels/ch04");
  CHECK(channelTot != nullptr);
  if (channelTot) {
    CHECK_EQ(channelTot->GetEntries(), 2.0);
    CHECK_EQ(At(channelTot, 10), 1.0);
    CHECK_EQ(At(channelTot, 30), 1.0);
  }
  auto* saved = file.Get<TH1D>("Channels/192.0.2.16/leading_minus_sc2_pair/ch04");
  CHECK(saved != nullptr);
  if (saved) CHECK_EQ(At(saved, 120), 1.0);
  s.engine.Reset();
  CHECK_EQ(sc1->GetEntries(), 0.0);
  CHECK_EQ(sc2->GetEntries(), 0.0);
}

void TestMrpcScT1Overlay() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"-300", "400"});
  config.settings.Set("matrix_t1_sc", {"100", "120"});
  config.settings.Set("matrix_t1_mrpc", {"50", "80"});
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 0, 4, 0, 0, "SC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 1, 4, 0, 1, "SC2-D"});
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  s.Feed(1, {Frame(kFem, ::SubTimeFrame::TDC64H, 1,
                  {Hit(0, 990), Hit(1, 1010), Hit(2, 1020), Hit(3, 1040),
                   Hit(4, 1050, 0), Hit(5, 1030, 0), Hit(4, 1250, 0), Hit(6, 1100), Hit(6, 1110), Hit(6, 1300), Hit(6, 1310)}),
             Frame(kReceiver, ::SubTimeFrame::TDC64H, 1, {Hit(0, 1000), Hit(1, 1020)})});
  const auto* all = s.module->LeadingMinusScPair(kFem, 4, 0);
  const auto* selected = s.module->T1LeadingMinusScPair(kFem, 4, 0);
  const auto* selected2 = s.module->T1LeadingMinusScPair(kFem, 4, 1);
  CHECK(selected && selected2);
  if (!selected || !selected2) return;
  CHECK_EQ(all->GetEntries(), 4.0);
  CHECK_EQ(selected->GetEntries(), 1.0);
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 4)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 4)->GetEntries(), 0.0);
  CHECK_EQ(At(selected, 50), 1.0);
  CHECK_EQ(At(selected, 250), 0.0);
  CHECK_EQ(selected2->GetEntries(), 0.0);
  CHECK_EQ(At(selected2, 40), 0.0);
  CHECK_EQ(selected->GetLineColor(), kRed);
  CHECK_EQ(all->GetLineColor(), kBlack);
  CHECK_EQ(all->GetMinimum(), 0.0);
  CHECK_EQ(selected->GetNbinsX(), all->GetNbinsX());
  CHECK_EQ(selected->GetXaxis()->GetXmin(), all->GetXaxis()->GetXmin());
  CHECK_EQ(selected->GetXaxis()->GetXmax(), all->GetXaxis()->GetXmax());
  CHECK(s.module->T1LeadingMinusScPair(kFem, 0, 0) == nullptr);
  CHECK(s.module->T1LeadingMinusScPair(kFem, 8, 0) == nullptr);
  CHECK(s.module->T1LeadingMinusScPair(kFem, 4, 2) == nullptr);
  // Upper limits are excluded and a trigger from the previous frame is not reused.
  s.FeedHits(2, {Hit(0, 990), Hit(1, 1010), Hit(4, 1050), Hit(5, 1030), Hit(6, 1120)});
  s.FeedHits(3, {Hit(0, 990), Hit(1, 1010), Hit(4, 1020), Hit(5, 1020), Hit(6, 1100)});
  s.FeedHits(4, {Hit(0, 990), Hit(1, 1010), Hit(4, 1050), Hit(5, 1030)});
  CHECK_EQ(selected->GetEntries(), 1.0);
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 4)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 4)->GetEntries(), 0.0);
  CHECK_EQ(all->GetEntries(), 7.0);
  auto checkCanvas = [&](double entries) {
    TMemFile file("tof_overlay.root", "RECREATE");
    s.registry.Write(&file);
    const std::string folder = "Channels/192.0.2.16/leading_minus_sc1_pair/";
    auto* saved = file.Get<TH1D>((folder + "ch04_t1").c_str());
    CHECK(saved != nullptr);
    if (saved) CHECK_EQ(saved->GetEntries(), entries);
    auto* individual = file.Get<TCanvas>((folder + "ch04_overlay").c_str());
    auto* summary = file.Get<TCanvas>((folder + "MRPC0_U").c_str());
    CHECK(individual && summary);
    if (!individual || !summary) return;
    for (auto* pad : {static_cast<TVirtualPad*>(individual), summary->GetPad(1)}) {
      CHECK(pad != nullptr);
      if (!pad) continue;
      auto* red = dynamic_cast<TH1D*>(pad->GetPrimitive("ch04_t1"));
      CHECK(red != nullptr);
      CHECK(pad->GetPrimitive("ch04") != nullptr);
      if (red) {
        CHECK_EQ(red->GetEntries(), entries);
        CHECK_EQ(red->GetLineColor(), kRed);
        for (auto* link = pad->GetListOfPrimitives()->FirstLink(); link; link = link->Next())
          if (link->GetObject() == red) CHECK(std::string(link->GetOption()).find("SAME") != std::string::npos);
      }
    }
  };
  checkCanvas(1);
  s.engine.Reset();
  CHECK_EQ(selected->GetEntries(), 0.0);
  CHECK_EQ(selected2->GetEntries(), 0.0);
  checkCanvas(0);
  LeadingSetup defaults;
  defaults.FeedHits(1, {Hit(0, 990), Hit(1, 1010), Hit(4, 1050), Hit(5, 1030), Hit(6, 1300)});
  CHECK_EQ(defaults.module->T1LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 1.0);
}

void TestSelectedLeadingAndTot() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"0", "120"});
  config.settings.Set("matrix_t1_sc", {"100", "180"});
  config.settings.Set("matrix_t1_mrpc", {"50", "130"});
  HierarchyServer server;
  LeadingSetup s(config, 1, &server);
  s.FeedHits(1, {Hit(0, 990, 10), Hit(1, 1010, 12), Hit(0, 1020, 18),
                 Hit(2, 1030, 14), Hit(3, 1050, 16), Hit(4, 1050, 8), Hit(4, 1070, 9),
                 Hit(4, 1090, 0), Hit(4, 1150, 10), Hit(5, 1030, 11),
                 Hit(6, 1100), Hit(6, 1110), Hit(6, 1140)});
  const auto* mrpcTime = s.module->T1SelectedLeading(kFem, 4);
  const auto* mrpcTot = s.module->T1SelectedTot(kFem, 4);
  CHECK(mrpcTime && mrpcTot);
  if (!mrpcTime || !mrpcTot) return;
  CHECK_EQ(mrpcTime->GetEntries(), 5.0);
  for (double dt : {50., 60., 90., 70.}) CHECK_EQ(At(mrpcTime, dt), dt == 50 ? 2.0 : 1.0);
  CHECK_EQ(mrpcTot->GetEntries(), 2.0);
  CHECK_EQ(At(mrpcTot, 8), 1.0);
  CHECK_EQ(At(mrpcTot, 9), 1.0);
  CHECK_EQ(At(mrpcTot, 10), 0.0);
  CHECK_EQ(s.module->T1LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 6.0);
  for (int ch : {0, 1}) {
    CHECK_EQ(s.module->T1SelectedLeading(kFem, ch)->GetEntries(), 3.0);
    CHECK_EQ(s.module->T1SelectedTot(kFem, ch)->GetEntries(), 1.0);
  }
  CHECK_EQ(At(s.module->T1SelectedTot(kFem, 0), 10), 1.0);
  CHECK_EQ(At(s.module->T1SelectedTot(kFem, 0), 18), 0.0);
  CHECK_EQ(At(s.module->T1SelectedLeading(kFem, 0), 80), 0.0);
  CHECK_EQ(At(s.module->T1SelectedLeading(kFem, 0), 90), 0.0);
  for (int ch : {2, 3}) {
    CHECK_EQ(s.module->T1SelectedLeading(kFem, ch)->GetEntries(), 1.0);
    CHECK_EQ(s.module->T1SelectedTot(kFem, ch)->GetEntries(), 1.0);
  }
  CHECK_EQ(At(s.module->T1SelectedLeading(kFem, 3), 90), 1.0);
  CHECK(s.module->T1SelectedLeading(kFem, 8) == nullptr);
  CHECK(s.module->T1SelectedTot(kFem, 8) == nullptr);
  CHECK(s.module->T1SelectedLeading(kFem, 6) == nullptr);
  CHECK(s.module->T1SelectedTot(kFem, 99) == nullptr);
  auto check = [&](bool reset) {
    TMemFile output("selected-channel-overlays.root", "RECREATE");
    s.registry.Write(&output);
    for (const std::string leaf : {"t1_minus_leading", "tot_channels"}) for (int ch : {0, 4}) {
      const bool mrpc = ch == 4;
      const auto* selected = leaf == "tot_channels" ? s.module->T1SelectedTot(kFem, ch) : s.module->T1SelectedLeading(kFem, ch);
      const double expected = reset ? 0 : leaf == "tot_channels" ? (mrpc ? 2 : 1) : (mrpc ? 5 : 3);
      const std::string histName = mrpc ? "ch04" : "ch00";
      const std::string group = mrpc ? "MRPC0_U" : "SC1_U";
      const std::string detector = mrpc ? "MRPC" : "SC";
      const std::string folder = "Channels/192.0.2.16/" + leaf + "/";
      auto* saved = output.Get<TH1D>((folder + histName + "_t1").c_str());
      CHECK(saved);
      if (saved) CHECK_EQ(saved->GetEntries(), expected);
      for (const std::string path : {folder + histName + "_overlay", folder + group,
                                     "DAQ/analysis/" + detector + "/" + leaf + "/" + group}) {
        auto* canvas = output.Get<TCanvas>(path.c_str());
        auto* live = dynamic_cast<TCanvas*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + path).c_str()));
        CHECK(canvas && live);
        if (!canvas || !live) continue;
        const bool individual = path == folder + histName + "_overlay";
        auto* pad = individual ? static_cast<TVirtualPad*>(canvas) : canvas->GetPad(1);
        auto* livePad = individual ? static_cast<TVirtualPad*>(live) : live->GetPad(1);
        CHECK(pad && livePad);
        if (!pad || !livePad) continue;
        CHECK(livePad->GetPrimitive((histName + "_t1").c_str()) == selected);
        for (auto* plotted : {pad, livePad}) {
          auto* black = dynamic_cast<TH1D*>(plotted->GetPrimitive(histName.c_str()));
          auto* overlay = dynamic_cast<TH1D*>(plotted->GetPrimitive((histName + "_t1").c_str()));
          CHECK(black && overlay);
          if (!black || !overlay) continue;
          CHECK(!std::string(black->GetXaxis()->GetTitle()).empty());
          CHECK(!std::string(black->GetYaxis()->GetTitle()).empty());
          CHECK_EQ(std::string(overlay->GetXaxis()->GetTitle()), std::string(black->GetXaxis()->GetTitle()));
          CHECK_EQ(std::string(overlay->GetYaxis()->GetTitle()), std::string(black->GetYaxis()->GetTitle()));
        }
        auto* red = dynamic_cast<TH1D*>(pad->GetPrimitive((histName + "_t1").c_str()));
        CHECK(red);
        CHECK(pad->GetPrimitive(histName.c_str()));
        if (red) {
          CHECK_EQ(red->GetEntries(), expected);
          CHECK_EQ(red->GetLineColor(), kRed);
          for (auto* link = pad->GetListOfPrimitives()->FirstLink(); link; link = link->Next())
            if (link->GetObject() == red) CHECK(std::string(link->GetOption()).find("SAME") != std::string::npos);
        }
      }
    }
  };
  check(false);
  s.engine.Reset();
  CHECK_EQ(mrpcTime->GetEntries(), 0.0);
  CHECK_EQ(mrpcTot->GetEntries(), 0.0);
  check(true);
}

void TestSelectedPhysicalMultiplicity() {
  LeadingSetup s;
  s.FeedHits(1, {Hit(0, 990, 0), Hit(0, 990, 10), Hit(1, 1010, 12),
                 Hit(4, 1050, 0), Hit(4, 1050, 8), Hit(5, 1030, 10), Hit(6, 1100), Hit(6, 1100)});
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 4)->GetEntries(), 4.0);
  CHECK_EQ(At(s.module->T1SelectedLeading(kFem, 4), 50), 4.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 4)->GetEntries(), 1.0);
  CHECK_EQ(At(s.module->T1SelectedTot(kFem, 4), 8), 1.0);
  CHECK_EQ(s.module->T1LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 0)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 0)->GetEntries(), 0.0);
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 1)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 1)->GetEntries(), 1.0);
}

void TestSelectedTofRange() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"40", "60"});
  config.settings.Set("matrix_t1_sc", {"100", "120"});
  config.settings.Set("matrix_t1_mrpc", {"0", "200"});
  config.detectors.planes[1].nSegments = 2;
  config.channels.channels.push_back(e88::MappedChannel{kFem, 10, 1, 1, 0, "MRPC-anchor-U"});
  config.channels.channels.push_back(e88::MappedChannel{kFem, 11, 1, 1, 1, "MRPC-anchor-D"});
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  unsigned frame = 1;
  for (double time : {1040., 1060., 1039., 1059.})
    s.FeedHits(frame++, {Hit(0, 990), Hit(1, 1010), Hit(10, 1030), Hit(11, 1030), Hit(4, time, 8), Hit(6, 1100)});
  CHECK_EQ(s.module->T1Leading(kFem, 4)->GetEntries(), 4.0);
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 4)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 4)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1LeadingMinusScPair(kFem, 4, 0)->GetEntries(), 2.0);
  CHECK_EQ(At(s.module->T1SelectedLeading(kFem, 4), 60), 1.0);
  CHECK_EQ(At(s.module->T1SelectedLeading(kFem, 4), 41), 1.0);
  config.t1Leading = {-10, 10, -10, 10, 1};
  LeadingSetup narrow(config);
  narrow.FeedHits(1, {Hit(0, 990), Hit(1, 1010), Hit(10, 1030), Hit(11, 1030), Hit(4, 1040, 80), Hit(6, 1100)});
  CHECK_EQ(narrow.module->T1SelectedLeading(kFem, 4)->GetEntries(), 0.0);
  const auto* tot = narrow.module->T1SelectedTot(kFem, 4);
  CHECK_EQ(tot->GetEntries(), 1.0);
  CHECK_EQ(tot->GetBinContent(tot->GetNbinsX() + 1), 1.0);
}

void TestSelectedDeferredFrame() {
  const std::vector<std::uint64_t> old = {Hit(0, 990, 10), Hit(1, 1010, 12),
      Hit(4, 1050, 8), Hit(5, 1030, 9), Hit(6, 1100), Hit(2, 524278, 0), Hit(3, 524278, 0)};
  LeadingSetup deferred;
  deferred.FeedHits(10, old);
  CHECK_EQ(deferred.module->T1SelectedTot(kFem, 0)->GetEntries(), 0.0);
  CHECK_EQ(deferred.module->T1SelectedLeading(kFem, 4)->GetEntries(), 0.0);
  deferred.FeedHits(11, {Hit(0, 2990, 30), Hit(1, 3010, 32), Hit(4, 3050, 40), Hit(5, 3030, 41), Hit(6, 3100)});
  CHECK_EQ(deferred.module->T1SelectedTot(kFem, 0)->GetEntries(), 2.0);
  CHECK_EQ(At(deferred.module->T1SelectedTot(kFem, 0), 10), 1.0);
  CHECK_EQ(At(deferred.module->T1SelectedTot(kFem, 0), 30), 1.0);
  CHECK_EQ(deferred.module->T1SelectedTot(kFem, 4)->GetEntries(), 2.0);
  CHECK_EQ(At(deferred.module->T1SelectedTot(kFem, 4), 8), 1.0);
  CHECK_EQ(At(deferred.module->T1SelectedTot(kFem, 4), 40), 1.0);
  CHECK_EQ(At(deferred.module->T1SelectedLeading(kFem, 4), 50), 2.0);
  CHECK_EQ(deferred.module->T1SelectedLeading(kFem, 2)->GetEntries(), 0.0);
  LeadingSetup final;
  final.FeedHits(10, old);
  final.engine.EndRun();
  CHECK_EQ(final.module->T1SelectedTot(kFem, 0)->GetEntries(), 1.0);
  CHECK_EQ(At(final.module->T1SelectedTot(kFem, 0), 10), 1.0);
  CHECK_EQ(final.module->T1SelectedLeading(kFem, 4)->GetEntries(), 1.0);
}

void TestMrpcScLeadingFrames() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"-1000", "1000"});
  LeadingSetup s(config);
  const auto* h = s.module->MrpcLeadingMinusScPair(kFem, 4, 0);
  s.FeedHits(10, {Hit(0, 524278, 5), Hit(1, 524278)});
  s.FeedHits(11, {Hit(4, 20)});
  CHECK_EQ(h->GetEntries(), 0.0);
  s.FeedHits(12, {Hit(4, 524278)});
  s.FeedHits(13, {Hit(0, 20), Hit(1, 20)});
  CHECK_EQ(h->GetEntries(), 0.0);
  auto multi = Frame(kFem, ::SubTimeFrame::TDC64H, 20,
                     {Hit(0, 524278, 5), Hit(1, 524278), Hit(4, 524278, 0), Hit(5, 524278, 0)});
  multi.frames.push_back(Frame(kFem, ::SubTimeFrame::TDC64H, 21, {Hit(4, 620, 600)}).frames.front());
  s.Feed(20, {multi});
  CHECK_EQ(h->GetEntries(), 2.0);
  CHECK_EQ(At(h, 630), 1.0);
  CHECK_EQ(s.module->MrpcLeadingMinusScPair(kFem, 4, 1)->GetEntries(), 0.0);
  s.FeedHits(22, {Hit(0, 1000), Hit(1, 1100), Hit(4, 1050)});
  CHECK_EQ(h->GetEntries(), 2.0);
  s.engine.Reset();
  s.FeedHits(23, {Hit(4, 10)});
  CHECK_EQ(h->GetEntries(), 0.0);
}

void TestMrpcScCanvases() {
  auto config = LeadingConfig();
  config.t1Leading = {-100, 100, -100, 100, 2};
  config.detectors.planes[1].nSegments = 24;
  config.channels.channels.erase(config.channels.channels.begin() + 4, config.channels.channels.begin() + 6);
  const std::uint32_t boards[] = {0xc0000220, 0xc0000221};
  const char* labels[] = {"192.0.2.32", "192.0.2.33"};
  const int up[] = {5, 7, 13, 15, 21, 23, 29, 31};
  auto boardFor = [](int plate, int strip) { return plate == 2 || (plate == 1 && strip >= 4) ? 1 : 0; };
  std::vector<std::uint64_t> hits[2];
  for (int plate = 2; plate >= 0; --plate) {
    for (int strip = 7; strip >= 0; --strip) for (int side = 1; side >= 0; --side) {
      const int board = boardFor(plate, strip);
      const int ch = up[strip] + (plate == 1 ? 32 : 0) - side * 4;
      config.channels.channels.push_back(e88::MappedChannel{boards[board], ch, 1, plate * 8 + strip, side,
                                           "RPC" + std::to_string(plate) + (side == 0 ? "-U" : "-D") + std::to_string(strip)});
      hits[board].push_back(Hit(ch, 1040 + plate * 10 + strip));
    }
  }
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  HierarchyServer server;
  LeadingSetup s(config, 1, &server);
  auto feed = [&](unsigned frame) {
    s.Feed(frame, {Frame(kFem, ::SubTimeFrame::TDC64H, frame, {Hit(0, 990), Hit(1, 1010), Hit(6, 1100)}),
                   Frame(boards[0], ::SubTimeFrame::TDC64H, frame, hits[0]),
                   Frame(boards[1], ::SubTimeFrame::TDC64H, frame, hits[1])});
    s.engine.Update();
  };
  auto check = [&](int entries) {
    TMemFile file("canvases.root", "RECREATE");
    s.registry.Write(&file);
    int channelCount = 0, analysisCount = 0;
    const std::vector<std::string> leaves = {"leading_minus_sc1_pair", "leading_minus_sc2_pair",
        "t1_minus_leading", "tot_channels"};
    for (const auto& leaf : leaves) {
      const bool sc = leaf.find("leading_minus_sc") == 0;
      const std::string analysis = "DAQ/analysis/MRPC/" + (sc ? std::string("leading_minus_sc_pair/") : std::string{}) + leaf + "/";
      for (int plate = 0; plate < 3; ++plate) for (int side = 0; side < 2; ++side) {
        const std::string name = "MRPC" + std::to_string(plate) + (side == 0 ? "_U" : "_D");
        const double expected = leaf.find("sc2") == std::string::npos ? double(entries) : 0.0;
        auto checkPad = [&](TVirtualPad* pad, int strip) {
          CHECK(pad != nullptr);
          if (!pad) return;
          const int ch = up[strip] + (plate == 1 ? 32 : 0) - side * 4;
          const std::string histName = "ch" + std::string(ch < 10 ? "0" : "") + std::to_string(ch);
          auto* hist = dynamic_cast<TH1D*>(pad->GetPrimitive(histName.c_str()));
          CHECK(hist != nullptr);
          const double t = 40 + plate * 10 + strip;
          if (hist) {
            CHECK_EQ(hist->GetEntries(), expected);
            CHECK_EQ(At(hist, leaf == "tot_channels" ? 20 : leaf == "t1_minus_leading" ? 100 - t : t), expected);
          }
          {
            auto* red = dynamic_cast<TH1D*>(pad->GetPrimitive((histName + "_t1").c_str()));
            CHECK(red != nullptr);
            if (red) {
              CHECK_EQ(red->GetEntries(), expected);
              CHECK_EQ(At(red, leaf == "tot_channels" ? 20 : leaf == "t1_minus_leading" ? 100 - t : t), expected);
              CHECK_EQ(red->GetLineColor(), kRed);
            }
          }
        };
        for (int board = 0; board < 2; ++board) {
          bool present = false;
          for (int strip = 0; strip < 8; ++strip) present |= boardFor(plate, strip) == board;
          if (!present) continue;
          const std::string folder = "Channels/" + std::string(labels[board]) + "/" + leaf + "/";
          auto* canvas = file.Get<TCanvas>((folder + name).c_str());
          CHECK(canvas != nullptr);
          if (!canvas) continue;
          ++channelCount;
          CHECK(canvas->GetPad(9) == nullptr);
          for (int strip = 0; strip < 8; ++strip) {
            if (boardFor(plate, strip) == board) checkPad(canvas->GetPad(strip + 1), strip);
            else CHECK(canvas->GetPad(strip + 1)->GetListOfPrimitives()->GetSize() == 0);
          }
        }
        auto* canvas = file.Get<TCanvas>((analysis + name).c_str());
        auto* live = dynamic_cast<TCanvas*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + analysis + name).c_str()));
        CHECK(canvas != nullptr);
        CHECK(live != nullptr);
        if (!canvas || !live) continue;
        ++analysisCount;
        CHECK(canvas->GetPad(9) == nullptr);
        for (int strip = 0; strip < 8; ++strip) {
          checkPad(canvas->GetPad(strip + 1), strip);
          auto* pad = live->GetPad(strip + 1);
          checkPad(pad, strip);
          if (!pad) continue;
          const int ch = up[strip] + (plate == 1 ? 32 : 0) - side * 4;
          const std::string histName = "ch" + std::string(ch < 10 ? "0" : "") + std::to_string(ch);
          const std::string folder = "/Channels/" + std::string(labels[boardFor(plate, strip)]) + "/" + leaf + "/";
          auto* source = server.GetSniffer()->FindTObjectInHierarchy((folder + histName).c_str());
          CHECK(source != nullptr);
          CHECK(pad->GetPrimitive(histName.c_str()) == source);
          {
            auto* red = server.GetSniffer()->FindTObjectInHierarchy((folder + histName + "_t1").c_str());
            CHECK(red != nullptr);
            CHECK(pad->GetPrimitive((histName + "_t1").c_str()) == red);
          }
        }
      }
      const auto hierarchy = server.Request("/" + analysis + "h.json");
      std::set<std::string> names;
      for (const auto& name : HierarchyNames(hierarchy)) {
        auto* item = server.GetSniffer()->FindTObjectInHierarchy(("/" + analysis + name).c_str());
        CHECK(dynamic_cast<TCanvas*>(item) != nullptr);
        CHECK(names.insert(name).second);
      }
      const std::set<std::string> expectedNames = {"MRPC0_U", "MRPC0_D", "MRPC1_U", "MRPC1_D", "MRPC2_U", "MRPC2_D"};
      CHECK(names == expectedNames);
    }
    CHECK_EQ(channelCount, 32);
    CHECK_EQ(analysisCount, 24);
  };
  feed(30);
  check(1);
  feed(31);
  check(2);
  s.engine.Reset();
  check(0);
}


void TestChannelSummaryHierarchyOrder() {
  auto config = LeadingConfig();
  config.detectors.planes[1].nSegments = 17;
  config.detectors.planes.push_back(e88::Plane{"REFC", 0, 0, 1, 2, "LT"});
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  for (int side = 0; side < 2; ++side) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, 10 + side, 1, 8, side, "MRPC1"});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 12 + side, 1, 16, side, "MRPC2"});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 14 + side, 4, 0, side, "REFC"});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 16 + side, 5, 0, side, "SC2"});
  }
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& channel = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(channel.femId, channel.channel)] = static_cast<int>(i);
  }
  HierarchyServer server;
  monitor::HistRegistry registry(&server);
  monitor::Engine engine(registry, {});
  engine.Add(std::make_unique<e88::E88Module>(std::move(config)));
  engine.Book();
  engine.BeginRun({1});
  auto check = [&]() {
    for (const std::string leaf : {"leading_minus_sc1_pair", "leading_minus_sc2_pair", "t1_minus_leading", "tot_channels"}) {
      const std::string folder = "/Channels/192.0.2.16/" + leaf + "/";
      const auto hierarchy = server.Request(folder + "h.json");
      const auto children = HierarchyNames(hierarchy);
      std::set<std::string> expected = {"MRPC0_U", "MRPC0_D", "MRPC1_U", "MRPC1_D", "MRPC2_U", "MRPC2_D",
                                        "AC_SUM_seg00_07", "REFC_layer0_U", "REFC_layer0_D"};
      if (leaf == "t1_minus_leading" || leaf == "tot_channels") {
        expected.insert({"SC1_U", "SC1_D", "SC2_U", "SC2_D"});
      }
      if (leaf == "tot_channels") expected.insert("TRIG");
      std::set<std::string> summaries, channels;
      bool seenChannel = false, seenSummary = false;
      int canvases = 0;
      for (const auto& name : children) {
        auto* item = server.GetSniffer()->FindTObjectInHierarchy((folder + name).c_str());
        CHECK(item != nullptr);
        const bool canvas = dynamic_cast<TCanvas*>(item) != nullptr;
        if (canvas) {
          ++canvases;
          const char* sameFolder = server.GetSniffer()->GetItemField((folder + name).c_str(), "_nda_canvas_same_folder");
          CHECK(sameFolder != nullptr);
          if (sameFolder) CHECK_EQ(std::string(sameFolder), std::string("true"));
        }
        if (name.rfind("ch", 0) == 0) {
          if (leaf == "tot_channels") CHECK(!seenSummary);
          seenChannel = true;
          CHECK(channels.insert(name).second);
        } else {
          if (leaf != "tot_channels") CHECK(!seenChannel);
          seenSummary = true;
          CHECK(canvas);
          CHECK(expected.count(name) == 1);
          CHECK(summaries.insert(name).second);
        }
      }
      const std::regex metadataPattern(R"json("_nda_canvas_same_folder"\s*:\s*"true")json");
      int serializedCanvases = 0;
      for (std::sregex_iterator it(hierarchy.begin(), hierarchy.end(), metadataPattern), end; it != end; ++it)
        ++serializedCanvases;
      CHECK_EQ(serializedCanvases, canvases);
      CHECK(summaries == expected);
      CHECK(channels.count("ch04") == 1);
      if (leaf == "leading_minus_sc1_pair" || leaf == "leading_minus_sc2_pair") {
        CHECK(channels.count("ch04_t1") == 1);
        CHECK(channels.count("ch04_overlay") == 1);
      }
    }
  };
  check();
  engine.Reset();
  check();
}

void TestChannelSummarySegments() {
  auto config = LeadingConfig();
  config.detectors.planes[0].nSegments = 17;
  config.channels.channels.push_back(e88::MappedChannel{kFem, 9, 0, 8, 0, "SC-8-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 10, 0, 16, 0, "SC-16-U"});
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  s.Feed(1, {Frame(kFem, ::SubTimeFrame::TDC64H, 1, {ndatest::Leading(9, 0, 900 * 1024), ndatest::Trailing(9, 12900 * 1024), Hit(8, 800, 10), Hit(6, 1000)}),
             Frame(kReceiver, ::SubTimeFrame::TDC64H, 1, {Hit(10, 900, 15)})});
  TMemFile file("segment_summaries.root", "RECREATE");
  s.registry.Write(&file);
  auto* tot = file.Get<TH1D>("Channels/192.0.2.16/tot_channels/ch09");
  CHECK(tot != nullptr);
  if (tot) {
    CHECK_EQ(tot->GetEntries(), 1.0);
    CHECK_EQ(tot->GetBinContent(tot->GetNbinsX() + 1), 1.0);
  }
  for (const auto& leaf : {"tot_channels", "t1_minus_leading"}) {
    const std::string path = "Channels/192.0.2.16/" + std::string(leaf) + "/";
    auto* canvas = file.Get<TCanvas>((path + "SC1_U_seg08_15").c_str());
    CHECK(canvas != nullptr);
    if (canvas) {
      CHECK(canvas->GetPad(1)->GetPrimitive("ch09") != nullptr);
      CHECK(canvas->GetPad(2)->GetPrimitive("ch09") == nullptr);
    }
    CHECK(file.Get<TCanvas>((path + "SC1_U_seg16_16").c_str()) == nullptr);
    const std::string other = "Channels/192.0.2.10/" + std::string(leaf) + "/SC1_U_seg16_16";
    auto* last = file.Get<TCanvas>(other.c_str());
    CHECK(last != nullptr);
    if (last) CHECK(last->GetPad(1)->GetPrimitive("ch10") != nullptr);
  }
  auto* ac = file.Get<TCanvas>("Channels/192.0.2.16/tot_channels/AC_SUM_seg00_07");
  CHECK(ac != nullptr);
  if (ac) {
    auto* hist = dynamic_cast<TH1D*>(ac->GetPad(5)->GetPrimitive("ch08"));
    CHECK(hist != nullptr);
    if (hist) CHECK_EQ(At(hist, 10), 1.0);
  }
}

void TestScAnalysisCanvases() {
  auto config = LeadingConfig();
  config.detectors.planes[0].nSegments = 9;
  config.channels.channels[2].femId = kReceiver;
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 9, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kFem, 9, 0, 8, 0, "SC1-last-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 10, 0, 8, 1, "SC1-last-D"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 11, 4, 0, 0, "SC2-first-U"});
  config.channels.channels.push_back(e88::MappedChannel{kFem, 12, 4, 0, 1, "SC2-first-D"});
  config.channels.channels.push_back(e88::MappedChannel{kFem, 13, 4, 8, 0, "SC2-last-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 14, 4, 8, 1, "SC2-last-D"});
  config.channels.byAddress.clear();
  std::vector<std::uint64_t> hits[2];
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& channel = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(channel.femId, channel.channel)] = static_cast<int>(i);
    const auto& plane = config.detectors.planes[channel.plane];
    if (plane.detector != "SC") continue;
    const double time = 900 + 20 * plane.module + 5 * channel.side + channel.segment;
    const double tot = 10 + 10 * plane.module + 5 * channel.side;
    hits[channel.femId == kFem ? 0 : 1].push_back(Hit(channel.channel, time, tot));
  }
  hits[0].push_back(Hit(6, 1000));
  HierarchyServer server;
  LeadingSetup s(config, 1, &server);
  auto feed = [&](unsigned frame) {
    s.Feed(frame, {Frame(kFem, ::SubTimeFrame::TDC64H, frame, hits[0]),
                   Frame(kReceiver, ::SubTimeFrame::TDC64H, frame, hits[1])});
    s.engine.Update();
  };
  auto check = [&](double entries) {
    TMemFile output("sc-analysis-canvases.root", "RECREATE");
    s.registry.Write(&output);
    for (const char* leaf : {"leading_minus_sc_pair", "leading_minus_sc1_pair", "leading_minus_sc2_pair"})
      CHECK(output.Get((std::string("DAQ/analysis/SC/") + leaf).c_str()) == nullptr);
    int count = 0;
    for (const std::string leaf : {"t1_minus_leading", "tot_channels"}) {
      const std::string folder = "DAQ/analysis/SC/" + leaf + "/";
      std::set<std::string> expectedNames;
      for (int module = 0; module < 2; ++module) for (int side = 0; side < 2; ++side) for (int block = 0; block < 2; ++block) {
        const std::string name = "SC" + std::to_string(module + 1) + (side == 0 ? "_U" : "_D") +
                                 (block == 0 ? "_seg00_07" : "_seg08_08");
        expectedNames.insert(name);
        auto* canvas = output.Get<TCanvas>((folder + name).c_str());
        auto* live = dynamic_cast<TCanvas*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + folder + name).c_str()));
        CHECK(canvas != nullptr);
        CHECK(live != nullptr);
        if (!canvas || !live) continue;
        ++count;
        CHECK(canvas->GetPad(9) == nullptr);
        for (int slot = 0; slot < 8; ++slot) {
          const e88::MappedChannel* mapped = nullptr;
          for (const auto& channel : config.channels.channels) {
            const auto& plane = config.detectors.planes[channel.plane];
            if (plane.detector == "SC" && plane.module == module && channel.side == side && channel.segment == block * 8 + slot)
              mapped = &channel;
          }
          auto* pad = canvas->GetPad(slot + 1);
          auto* livePad = live->GetPad(slot + 1);
          CHECK(pad && livePad);
          if (!pad || !livePad) continue;
          if (!mapped) {
            CHECK_EQ(pad->GetListOfPrimitives()->GetSize(), 0);
            CHECK_EQ(livePad->GetListOfPrimitives()->GetSize(), 0);
            continue;
          }
          const std::string histName = "ch" + std::string(mapped->channel < 10 ? "0" : "") + std::to_string(mapped->channel);
          const std::string sourceFolder = "Channels/" + std::string(mapped->femId == kFem ? "192.0.2.16" : "192.0.2.10") + "/" + leaf + "/";
          auto* source = dynamic_cast<TH1D*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + sourceFolder + histName).c_str()));
          CHECK(source != nullptr);
          CHECK(livePad->GetPrimitive(histName.c_str()) == source);
          auto* saved = dynamic_cast<TH1D*>(pad->GetPrimitive(histName.c_str()));
          CHECK(saved != nullptr);
          const double value = leaf == "tot_channels" ? 10 + 10 * module + 5 * side : 100 - 20 * module - 5 * side - mapped->segment;
          for (const auto* hist : {source, saved}) if (hist) {
            CHECK_EQ(hist->GetEntries(), entries);
            CHECK_EQ(At(hist, value), entries);
          }
          CHECK(output.Get<TH1D>((sourceFolder + histName).c_str()) != nullptr);
          auto* red = dynamic_cast<TH1D*>(pad->GetPrimitive((histName + "_t1").c_str()));
          CHECK(red);
          if (red) CHECK_EQ(red->GetEntries(), 0.0);
        }
      }
      const auto names = HierarchyNames(server.Request("/" + folder + "h.json"));
      CHECK_EQ(names.size(), std::size_t{8});
      CHECK(std::set<std::string>(names.begin(), names.end()) == expectedNames);
    }
    CHECK_EQ(count, 16);
  };
  feed(10);
  check(1);
  feed(11);
  check(2);
  s.engine.Reset();
  check(0);
}

void TestRefcChannelPlots() {
  auto config = LeadingConfig();
  config.t1Leading = {-100, 100, -100, 100, 1};
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  config.detectors.planes.push_back(e88::Plane{"REFC", 0, 0, 3, 2, "LT"});
  config.detectors.planes.push_back(e88::Plane{"REFC", 0, 1, 3, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 0, 4, 0, 0, "SC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 1, 4, 0, 1, "SC2-D"});
  const std::uint32_t fem = 0xc0a80a23;
  const int channels[2][2][3] = {{{1,3,10},{6,8,13}},{{2,4,11},{5,9,12}}};
  std::vector<std::uint64_t> hits;
  for (int layer = 0; layer < 2; ++layer) for (int side = 0; side < 2; ++side) for (int seg = 0; seg < 3; ++seg) {
    const int ch = channels[layer][side][seg];
    config.channels.channels.push_back(e88::MappedChannel{fem, ch, 5 + layer, seg, side, "REFC-" + std::to_string(ch)});
    hits.push_back(Hit(ch, 1050, 10));
  }
  hits.push_back(Hit(1, 1060, 0));
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  HierarchyServer server;
  LeadingSetup s(config, 1, &server);
  s.Feed(1, {Frame(kFem, ::SubTimeFrame::TDC64H, 1,
                   {Hit(0, 990), Hit(1, 1010), Hit(0, 1090), Hit(1, 1110), Hit(4, 1030), Hit(5, 1030),
                    Hit(4, 1130), Hit(5, 1130), Hit(6, 1120)}),
             Frame(kReceiver, ::SubTimeFrame::TDC64H, 1, {Hit(0, 1020), Hit(1, 1040)}),
             Frame(fem, ::SubTimeFrame::TDC64H, 1, hits)});
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 1, 0)->GetEntries(), 4.0);
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 1, 1)->GetEntries(), 2.0);
  CHECK_EQ(At(s.module->LeadingMinusScPair(fem, 1, 0), 50), 1.0);
  CHECK_EQ(At(s.module->LeadingMinusScPair(fem, 1, 0), -50), 1.0);
  CHECK_EQ(s.module->T1Leading(fem, 1)->GetEntries(), 2.0);
  CHECK_EQ(s.module->MrpcMinusSc()->GetEntries(), 6.0);
  CHECK_EQ(s.module->Pairs(5), std::uint64_t{0});
  CHECK_EQ(std::string(s.module->LeadingMinusScPair(fem, 1, 0)->GetXaxis()->GetTitle()),
           std::string("REFC leading time - SC1 pair mean time [ns]"));
  auto check = [&](bool reset) {
    TMemFile file("refc_canvases.root", "RECREATE");
    s.registry.Write(&file);
    int analysisCount = 0;
    for (const auto& leaf : {"t1_minus_leading", "leading_minus_sc1_pair", "leading_minus_sc2_pair",
                            "tot_channels"}) {
      const std::string prefix = "Channels/192.168.10.35/" + std::string(leaf) + "/";
      const bool sc = std::string(leaf).find("leading_minus_sc") == 0;
      const std::string analysis = "DAQ/analysis/REFC/" + (sc ? std::string("leading_minus_sc_pair/") : std::string{}) + leaf + "/";
      for (int layer = 0; layer < 2; ++layer) for (int side = 0; side < 2; ++side) {
        const std::string name = "REFC_layer" + std::to_string(layer) + (side ? "_D" : "_U");
        auto* canvas = file.Get<TCanvas>((prefix + name).c_str());
        CHECK(canvas != nullptr);
        if (!canvas) continue;
        for (int seg = 0; seg < 3; ++seg) {
          const int ch = channels[layer][side][seg];
          const std::string histName = "ch" + std::string(ch < 10 ? "0" : "") + std::to_string(ch);
          auto* hist = dynamic_cast<TH1*>(canvas->GetPad(seg + 1)->GetPrimitive(histName.c_str()));
          CHECK(hist != nullptr);
          if (hist) CHECK(reset ? hist->GetEntries() == 0 : hist->GetEntries() > 0);
          CHECK(file.Get<TH1>((prefix + histName).c_str()) != nullptr);
        }
        CHECK(canvas->GetPad(4)->GetListOfPrimitives()->GetSize() == 0);
        auto* overview = file.Get<TCanvas>((analysis + name).c_str());
        auto* live = dynamic_cast<TCanvas*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + analysis + name).c_str()));
        CHECK(overview && live);
        if (!overview || !live) continue;
        ++analysisCount;
        for (int seg = 0; seg < 3; ++seg) {
          const int ch = channels[layer][side][seg];
          const std::string histName = "ch" + std::string(ch < 10 ? "0" : "") + std::to_string(ch);
          auto* source = dynamic_cast<TH1D*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + prefix + histName).c_str()));
          auto* saved = dynamic_cast<TH1D*>(overview->GetPad(seg + 1)->GetPrimitive(histName.c_str()));
          CHECK(source && saved);
          CHECK(live->GetPad(seg + 1)->GetPrimitive(histName.c_str()) == source);
          const bool tot = std::string(leaf) == "tot_channels";
          const double expected = reset ? 0 : (std::string(leaf) == "leading_minus_sc1_pair" ? 2 : 1) * (ch == 1 && !tot ? 2 : 1);
          for (const auto* hist : {source, saved}) if (hist) CHECK_EQ(hist->GetEntries(), expected);
          if (sc) {
            const int scModule = std::string(leaf) == "leading_minus_sc1_pair" ? 0 : 1;
            const auto* selected = s.module->T1LeadingMinusScPair(fem, ch, scModule);
            CHECK(selected);
            if (selected) CHECK_EQ(selected->GetEntries(), expected);
            CHECK(live->GetPad(seg + 1)->GetPrimitive((histName + "_t1").c_str()) == selected);
            for (auto* summary : {canvas, overview}) {
              auto* red = dynamic_cast<TH1D*>(summary->GetPad(seg + 1)->GetPrimitive((histName + "_t1").c_str()));
              CHECK(red);
              if (red) {
                CHECK_EQ(red->GetEntries(), expected);
                CHECK_EQ(red->GetLineColor(), kRed);
              }
            }
            CHECK(file.Get<TH1D>((prefix + histName + "_t1").c_str()));
            CHECK(file.Get<TCanvas>((prefix + histName + "_overlay").c_str()));
          } else {
            CHECK(overview->GetPad(seg + 1)->GetPrimitive((histName + "_t1").c_str()) == nullptr);
            CHECK(file.Get((prefix + histName + "_t1").c_str()) == nullptr);
            CHECK(file.Get((prefix + histName + "_overlay").c_str()) == nullptr);
          }
          CHECK(s.module->T1SelectedLeading(fem, ch) == nullptr);
          CHECK(s.module->T1SelectedTot(fem, ch) == nullptr);
        }
        for (int slot = 4; slot <= 8; ++slot) {
          CHECK_EQ(overview->GetPad(slot)->GetListOfPrimitives()->GetSize(), 0);
          CHECK_EQ(live->GetPad(slot)->GetListOfPrimitives()->GetSize(), 0);
        }
      }
    }
    CHECK_EQ(analysisCount, 16);
    auto* tot = file.Get<TH1D>("Channels/192.168.10.35/tot_channels/ch01");
    CHECK(tot != nullptr);
    if (tot) CHECK_EQ(tot->GetEntries(), reset ? 0.0 : 1.0);
  };
  check(false);
  s.engine.Reset();
  check(true);
}

void TestRefcScT1Overlay() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"-100", "160"});
  config.settings.Set("matrix_t1_sc", {"100", "120"});
  config.settings.Set("matrix_t1_mrpc", {"0", "1"});
  config.detectors.planes[2] = e88::Plane{"REFC", 0, 0, 1, 2, "LT"};
  config.channels.channels[7].segment = 0;
  config.channels.channels.push_back(e88::MappedChannel{kFem, 9, 2, 0, 1, "REFC-D"});
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kFem, 10, 4, 0, 0, "SC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kFem, 11, 4, 0, 1, "SC2-D"});
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& channel = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(channel.femId, channel.channel)] = static_cast<int>(i);
  }
  HierarchyServer server;
  LeadingSetup s(config, 1, &server);
  unsigned frame = 1;
  auto feed = [&](std::vector<double> refc, std::vector<double> triggers) {
    std::vector<std::uint64_t> hits = {Hit(0, 980, 10), Hit(1, 1020, 12), Hit(10, 1020, 10), Hit(11, 1060, 12),
                                       Hit(4, 1035, 10), Hit(5, 1035, 10)};
    for (double time : refc) hits.push_back(Hit(8, time, 0));
    for (double time : triggers) hits.push_back(Hit(6, time, 0));
    s.FeedHits(frame++, std::move(hits));
  };
  const TH1D* selected[2] = {s.module->T1LeadingMinusScPair(kFem, 8, 0), s.module->T1LeadingMinusScPair(kFem, 8, 1)};
  CHECK(selected[0] && selected[1]);
  if (!selected[0] || !selected[1]) return;
  feed({1050, 1060}, {1100, 1110, 1140, 1159});
  for (int sc = 0; sc < 2; ++sc) {
    CHECK_EQ(selected[sc]->GetEntries(), 2.0);
    CHECK_EQ(s.module->LeadingMinusScPair(kFem, 8, sc)->GetEntries(), 2.0);
    CHECK_EQ(s.module->T1LeadingMinusScPair(kFem, 9, sc)->GetEntries(), 0.0);
    CHECK_EQ(s.module->T1LeadingMinusScPair(kFem, 4, sc)->GetEntries(), 0.0);
  }
  CHECK_EQ(At(selected[0], 50), 1.0);
  CHECK_EQ(At(selected[0], 60), 1.0);
  CHECK_EQ(At(selected[1], 10), 1.0);
  CHECK_EQ(At(selected[1], 20), 1.0);
  for (double trigger : {1120., 1160., 1099., 1139.}) feed({1050}, {trigger});
  CHECK_EQ(selected[0]->GetEntries(), 2.0);
  CHECK_EQ(selected[1]->GetEntries(), 2.0);
  feed({1050}, {1100});
  CHECK_EQ(selected[0]->GetEntries(), 3.0);
  CHECK_EQ(selected[1]->GetEntries(), 2.0);
  feed({1050}, {1140});
  CHECK_EQ(selected[0]->GetEntries(), 3.0);
  CHECK_EQ(selected[1]->GetEntries(), 3.0);
  feed({1050}, {});
  feed({1050}, {5000});
  for (int sc = 0; sc < 2; ++sc) {
    CHECK_EQ(selected[sc]->GetEntries(), 3.0);
    CHECK_EQ(s.module->LeadingMinusScPair(kFem, 8, sc)->GetEntries(), 10.0);
  }
  for (double time : {900., 899., 1159., 1160.}) feed({time}, {1100});
  for (double time : {940., 939., 1199., 1200.}) feed({time}, {1140});
  for (int sc = 0; sc < 2; ++sc) {
    CHECK_EQ(selected[sc]->GetEntries(), 5.0);
    CHECK_EQ(At(selected[sc], -100), 1.0);
    CHECK_EQ(At(selected[sc], 159), 1.0);
  }
  for (int ch : {0, 1, 4, 5, 10, 11}) {
    CHECK_EQ(s.module->T1SelectedLeading(kFem, ch)->GetEntries(), 0.0);
    CHECK_EQ(s.module->T1SelectedTot(kFem, ch)->GetEntries(), 0.0);
  }
  CHECK(s.module->T1SelectedLeading(kFem, 8) == nullptr);
  CHECK(s.module->T1SelectedTot(kFem, 8) == nullptr);
  auto check = [&](double entries) {
    TMemFile output("refc-t1-overlay.root", "RECREATE");
    s.registry.Write(&output);
    for (int sc = 0; sc < 2; ++sc) {
      const std::string leaf = "leading_minus_sc" + std::to_string(sc + 1) + "_pair";
      const std::string folder = "Channels/192.0.2.16/" + leaf + "/";
      auto* saved = output.Get<TH1D>((folder + "ch08_t1").c_str());
      CHECK(saved);
      if (saved) CHECK_EQ(saved->GetEntries(), entries);
      for (const std::string path : {folder + "ch08_overlay", folder + "REFC_layer0_U",
                                     "DAQ/analysis/REFC/leading_minus_sc_pair/" + leaf + "/REFC_layer0_U"}) {
        auto* canvas = output.Get<TCanvas>(path.c_str());
        auto* live = dynamic_cast<TCanvas*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + path).c_str()));
        CHECK(canvas && live);
        if (!canvas || !live) continue;
        const bool individual = path == folder + "ch08_overlay";
        auto* pad = individual ? static_cast<TVirtualPad*>(canvas) : canvas->GetPad(1);
        auto* livePad = individual ? static_cast<TVirtualPad*>(live) : live->GetPad(1);
        CHECK(pad && livePad);
        if (!pad || !livePad) continue;
        CHECK(livePad->GetPrimitive("ch08_t1") == selected[sc]);
        auto* black = dynamic_cast<TH1D*>(pad->GetPrimitive("ch08"));
        auto* red = dynamic_cast<TH1D*>(pad->GetPrimitive("ch08_t1"));
        CHECK(black && red);
        if (!black || !red) continue;
        CHECK_EQ(red->GetEntries(), entries);
        CHECK_EQ(red->GetLineColor(), kRed);
        CHECK_EQ(black->GetLineColor(), kBlack);
        CHECK_EQ(red->GetNbinsX(), black->GetNbinsX());
        CHECK_EQ(std::string(red->GetXaxis()->GetTitle()), std::string(black->GetXaxis()->GetTitle()));
        for (auto* link = pad->GetListOfPrimitives()->FirstLink(); link; link = link->Next())
          if (link->GetObject() == red) CHECK(std::string(link->GetOption()).find("SAME") != std::string::npos);
      }
    }
    for (const std::string leaf : {"t1_minus_leading", "tot_channels"}) {
      const std::string folder = "Channels/192.0.2.16/" + leaf + "/";
      CHECK(output.Get<TH1D>((folder + "ch08").c_str()));
      CHECK(output.Get((folder + "ch08_t1").c_str()) == nullptr);
      CHECK(output.Get((folder + "ch08_overlay").c_str()) == nullptr);
    }
  };
  check(5);
  s.engine.Reset();
  CHECK_EQ(selected[0]->GetEntries(), 0.0);
  CHECK_EQ(selected[1]->GetEntries(), 0.0);
  check(0);
}

void TestRefcMrpcPairOverlays() {
  auto config = LeadingConfig();
  config.settings.Set("window.SC_MRPC", {"-100", "200"});
  config.settings.Set("matrix_t1_mrpc", {"100", "120"});
  config.detectors.planes[1].nSegments = 24;
  config.detectors.planes[2] = e88::Plane{"REFC", 0, 0, 3, 2, "LT"};
  config.channels.channels.erase(config.channels.channels.begin() + 7);
  config.channels.channels[5].femId = kReceiver;
  config.detectors.planes.push_back(e88::Plane{"REFC", 0, 1, 3, 2, "LT"});
  config.detectors.planes.push_back(e88::Plane{"MRPC", 1, 0, 1, 2, "LT"});
  config.detectors.planes.push_back(e88::Plane{"MRPC", 0, 1, 1, 2, "LT"});
  const int up[] = {4, 12, 14}, down[] = {5, 13, 15};
  config.channels.channels[4].segment = 4;
  config.channels.channels[5].segment = 4;
  for (int group = 1; group < 3; ++group) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, up[group], 1, group * 8 + 4, 0, "MRPC-U"});
    config.channels.channels.push_back(e88::MappedChannel{kReceiver, down[group], 1, group * 8 + 4, 1, "MRPC-D"});
  }
  for (int group = 0; group < 3; ++group) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, 20 + group, 1, group * 8 + 3, 0, "other-strip-U"});
    config.channels.channels.push_back(e88::MappedChannel{kReceiver, 23 + group, 1, group * 8 + 3, 1, "other-strip-D"});
  }
  for (int side = 0; side < 2; ++side) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, 16 + side, 5, 0, side, "other-module"});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 18 + side, 6, 0, side, "other-layer"});
  }
  const std::uint32_t refcFem = 0xc0a80a23;
  const int channels[2][2][3] = {{{1,3,10},{6,8,13}},{{2,4,11},{5,9,12}}};
  std::vector<std::uint64_t> refcHits;
  for (int layer = 0; layer < 2; ++layer) for (int side = 0; side < 2; ++side) for (int group = 0; group < 3; ++group) {
    const int ch = channels[layer][side][group];
    config.channels.channels.push_back(e88::MappedChannel{refcFem, ch, layer == 0 ? 2 : 4, group, side,
        "REFC-0" + std::to_string(group) + "-" + std::to_string(layer) + (side == 0 ? "U" : "D")});
    refcHits.push_back(Hit(ch, 1150, 0));
  }
  refcHits.push_back(Hit(1, 1160, 0));
  refcHits.push_back(Hit(1, 1450, 0));
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& channel = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(channel.femId, channel.channel)] = static_cast<int>(i);
  }
  HierarchyServer server;
  LeadingSetup s(config, 1, &server);
  unsigned frame = 1;
  auto feed = [&](std::vector<std::uint64_t> a, std::vector<std::uint64_t> b, std::vector<std::uint64_t> refc) {
    const auto id = frame++;
    s.Feed(id, {Frame(kFem, ::SubTimeFrame::TDC64H, id, std::move(a)),
                Frame(kReceiver, ::SubTimeFrame::TDC64H, id, std::move(b)),
                Frame(refcFem, ::SubTimeFrame::TDC64H, id, std::move(refc))});
  };
  feed({Hit(4, 980, 0), Hit(12, 1080, 0), Hit(14, 1180, 0), Hit(4, 1400, 0),
        Hit(16, 1000, 0), Hit(17, 1000, 0), Hit(18, 1000, 0), Hit(19, 1000, 0),
        Hit(20, 985, 0), Hit(21, 1085, 0), Hit(22, 1185, 0),
        Hit(6, 1100, 0), Hit(6, 1110, 0), Hit(6, 1200, 0), Hit(6, 1210, 0), Hit(6, 1300, 0), Hit(6, 1310, 0)},
       {Hit(5, 1020, 0), Hit(13, 1120, 0), Hit(15, 1220, 0),
        Hit(23, 1025, 0), Hit(24, 1125, 0), Hit(25, 1225, 0)}, refcHits);
  CHECK_EQ(s.module->GetCounts().timeFramesWithScPair, std::uint64_t{0});
  CHECK_EQ(s.module->T1SelectedLeading(kFem, 4)->GetEntries(), 0.0);
  CHECK_EQ(s.module->T1SelectedTot(kFem, 4)->GetEntries(), 0.0);
  CHECK_EQ(At(s.module->LeadingMinusMrpcPair(refcFem, 1, 0), 50), 0.0);
  const std::string multiplicityFolder = "Channels/192.168.10.35/mrpc_strip_multiplicity/";
  const std::string multiplicityAnalysis = "DAQ/analysis/REFC/mrpc_strip_multiplicity/";
  auto check = [&](bool reset) {
    TMemFile output("refc-mrpc-overlays.root", "RECREATE");
    s.registry.Write(&output);
    for (int group = 0; group < 3; ++group) {
      const std::string leaf = "leading_minus_mrpc" + std::to_string(group) + "_pair";
      const std::string folder = "Channels/192.168.10.35/" + leaf + "/";
      const std::string summary = "REFC" + std::to_string(group);
      const std::string analysis = "DAQ/analysis/REFC/leading_minus_mrpc_pair/" + leaf + "/";
      std::set<std::string> expectedNames = {summary};
      for (int layer = 0; layer < 2; ++layer) for (int side = 0; side < 2; ++side) {
        const int ch = channels[layer][side][group];
        const int slot = 1 + 2 * layer + side;
        const std::string name = "ch" + std::string(ch < 10 ? "0" : "") + std::to_string(ch);
        expectedNames.insert({name, name + "_t1", name + "_strip4", name + "_overlay"});
        const auto* black = s.module->LeadingMinusMrpcPair(refcFem, ch, group);
        const auto* red = s.module->T1LeadingMinusMrpcPair(refcFem, ch, group);
        const auto* blue = s.module->Strip4LeadingMinusMrpcPair(refcFem, ch, group);
        CHECK(black && red && blue);
        if (!black || !red || !blue) continue;
        const double expected = reset ? 0 : ch == 1 ? 2 : 1;
        const double dt = 150 - 100 * group;
        CHECK_EQ(black->GetEntries(), 2 * expected);
        CHECK_EQ(red->GetEntries(), 2 * expected);
        CHECK_EQ(blue->GetEntries(), expected);
        CHECK_EQ(At(black, dt), reset ? 0.0 : 1.0);
        CHECK_EQ(At(red, dt), reset ? 0.0 : 1.0);
        CHECK_EQ(At(blue, dt), reset ? 0.0 : 1.0);
        CHECK_EQ(At(black, dt - 5), reset ? 0.0 : 1.0);
        CHECK_EQ(At(red, dt - 5), reset ? 0.0 : 1.0);
        CHECK_EQ(At(blue, dt - 5), 0.0);
        auto* multiplicity = output.Get<TH1D>((multiplicityFolder + name).c_str());
        auto* t1Multiplicity = output.Get<TH1D>((multiplicityFolder + name + "_t1").c_str());
        auto* multiplicityCanvas = output.Get<TCanvas>((multiplicityAnalysis + summary).c_str());
        auto* channelOverlay = output.Get<TCanvas>((multiplicityFolder + name + "_overlay").c_str());
        CHECK(multiplicity && t1Multiplicity && multiplicityCanvas && channelOverlay);
        if (multiplicity && t1Multiplicity && multiplicityCanvas && channelOverlay) {
          CHECK_EQ(multiplicity->GetEntries(), black->GetEntries());
          CHECK_EQ(t1Multiplicity->GetEntries(), red->GetEntries());
          CHECK_EQ(multiplicity->GetNbinsX(), 8);
          for (int strip = 0; strip < 8; ++strip) {
            CHECK_EQ(multiplicity->GetXaxis()->GetBinCenter(strip + 1), static_cast<double>(strip));
            const double matched = strip == 3 || strip == 4 ? expected : 0.0;
            CHECK_EQ(At(multiplicity, strip), matched);
            CHECK_EQ(At(t1Multiplicity, strip), matched);
          }
          for (auto* pad : {static_cast<TVirtualPad*>(channelOverlay), multiplicityCanvas->GetPad(slot)}) {
            CHECK(pad);
            if (!pad) continue;
            auto* savedAll = dynamic_cast<TH1D*>(pad->GetPrimitive(name.c_str()));
            auto* savedT1 = dynamic_cast<TH1D*>(pad->GetPrimitive((name + "_t1").c_str()));
            CHECK(savedAll && savedT1);
            if (savedAll && savedT1) {
              CHECK_EQ(savedAll->GetLineColor(), kBlack);
              CHECK_EQ(savedT1->GetLineColor(), kRed);
            }
          }
        }
        CHECK_EQ(black->GetXaxis()->GetXmin(), -100.0);
        CHECK_EQ(black->GetXaxis()->GetXmax(), 200.0);
        CHECK_EQ(black->GetNbinsX(), s.module->MrpcMinusSc()->GetNbinsX());
        CHECK(s.module->T1SelectedLeading(refcFem, ch) == nullptr);
        CHECK(s.module->T1SelectedTot(refcFem, ch) == nullptr);
        for (int other = 0; other < 3; ++other) if (other != group) {
          CHECK(s.module->LeadingMinusMrpcPair(refcFem, ch, other) == nullptr);
          CHECK(s.module->T1LeadingMinusMrpcPair(refcFem, ch, other) == nullptr);
          CHECK(s.module->Strip4LeadingMinusMrpcPair(refcFem, ch, other) == nullptr);
          const std::string wrong = "Channels/192.168.10.35/leading_minus_mrpc" + std::to_string(other) + "_pair/";
          CHECK(output.Get((wrong + name).c_str()) == nullptr);
          CHECK(output.Get((wrong + name + "_t1").c_str()) == nullptr);
          CHECK(output.Get((wrong + name + "_strip4").c_str()) == nullptr);
          CHECK(output.Get((wrong + name + "_overlay").c_str()) == nullptr);
        }
        for (const std::string path : {folder + name + "_overlay", folder + summary, analysis + summary}) {
          auto* canvas = output.Get<TCanvas>(path.c_str());
          auto* live = dynamic_cast<TCanvas*>(server.GetSniffer()->FindTObjectInHierarchy(("/" + path).c_str()));
          CHECK(canvas && live);
          if (!canvas || !live) continue;
          const bool individual = path == folder + name + "_overlay";
          if (!individual) CHECK(canvas->GetPad(5) == nullptr);
          auto* pad = individual ? static_cast<TVirtualPad*>(canvas) : canvas->GetPad(slot);
          auto* livePad = individual ? static_cast<TVirtualPad*>(live) : live->GetPad(slot);
          CHECK(pad && livePad);
          if (!pad || !livePad) continue;
          CHECK(livePad->GetPrimitive(name.c_str()) == black);
          CHECK(livePad->GetPrimitive((name + "_t1").c_str()) == red);
          CHECK(livePad->GetPrimitive((name + "_strip4").c_str()) == blue);
          auto* savedBlack = dynamic_cast<TH1D*>(pad->GetPrimitive(name.c_str()));
          auto* savedRed = dynamic_cast<TH1D*>(pad->GetPrimitive((name + "_t1").c_str()));
          auto* savedBlue = dynamic_cast<TH1D*>(pad->GetPrimitive((name + "_strip4").c_str()));
          CHECK(savedBlack && savedRed && savedBlue);
          if (savedBlack && savedRed && savedBlue) {
            CHECK_EQ(savedBlack->GetEntries(), 2 * expected);
            CHECK_EQ(savedRed->GetEntries(), 2 * expected);
            CHECK_EQ(savedBlue->GetEntries(), expected);
            CHECK_EQ(savedBlack->GetLineColor(), kBlack);
            CHECK_EQ(savedRed->GetLineColor(), kRed);
            CHECK_EQ(savedBlue->GetLineColor(), kBlue);
            CHECK_EQ(savedBlue->GetNbinsX(), savedBlack->GetNbinsX());
            CHECK_EQ(std::string(savedRed->GetXaxis()->GetTitle()), std::string(savedBlack->GetXaxis()->GetTitle()));
            CHECK_EQ(std::string(savedBlue->GetXaxis()->GetTitle()), std::string(savedBlack->GetXaxis()->GetTitle()));
          }
        }
      }
      const auto names = HierarchyNames(server.Request("/" + folder + "h.json"));
      CHECK_EQ(names.size(), std::size_t{17});
      if (!names.empty()) CHECK_EQ(names.front(), summary);
      CHECK(std::set<std::string>(names.begin(), names.end()) == expectedNames);
      const std::string canvasPath = "/" + analysis + summary;
      const char* canvasFolder = server.GetSniffer()->GetItemField(canvasPath.c_str(), "_nda_canvas_folder");
      const char* histogramFolders = server.GetSniffer()->GetItemField(canvasPath.c_str(), "_nda_canvas_histogram_folders");
      CHECK(canvasFolder && histogramFolders);
      const std::string sourceFolder = folder.substr(0, folder.size() - 1);
      if (canvasFolder) CHECK_EQ(std::string(canvasFolder), analysis.substr(0, analysis.size() - 1));
      if (histogramFolders)
        CHECK_EQ(std::string(histogramFolders), sourceFolder + "\n" + sourceFolder + "\n" + sourceFolder + "\n" + sourceFolder);
      const auto analysisNames = HierarchyNames(server.Request("/" + analysis + "h.json"));
      CHECK_EQ(analysisNames.size(), std::size_t{1});
      if (!analysisNames.empty()) CHECK_EQ(analysisNames.front(), summary);
      const auto multiplicityPath = "/" + multiplicityAnalysis + summary;
      const char* sources = server.GetSniffer()->GetItemField(multiplicityPath.c_str(),
                                                                "_nda_canvas_histogram_folders");
      const auto source = multiplicityFolder.substr(0, multiplicityFolder.size() - 1);
      CHECK(sources);
      if (sources) CHECK_EQ(std::string(sources), source + "\n" + source + "\n" + source + "\n" + source);
    }
  };
  check(false);
  s.engine.Reset();
  check(true);
  for (int group = 0; group < 3; ++group) {
    const double mean = 1000 + 100 * group;
    const int refc = channels[0][0][group];
    for (double offset : {99., 100., 119., 120., 5000.})
      feed({Hit(up[group], mean - 20, 0), Hit(6, mean + offset, 0)},
           {Hit(down[group], mean + 20, 0)}, {Hit(refc, mean + 50, 0)});
    feed({Hit(up[group], mean - 20, 0)}, {Hit(down[group], mean + 20, 0)}, {Hit(refc, mean + 50, 0)});
    for (double offset : {-100., -101., 199., 200.})
      feed({Hit(up[group], mean - 20, 0), Hit(6, mean + 100, 0)},
           {Hit(down[group], mean + 20, 0)}, {Hit(refc, mean + offset, 0)});
    const auto* black = s.module->LeadingMinusMrpcPair(refcFem, refc, group);
    const auto* red = s.module->T1LeadingMinusMrpcPair(refcFem, refc, group);
    const auto* blue = s.module->Strip4LeadingMinusMrpcPair(refcFem, refc, group);
    CHECK_EQ(black->GetEntries(), 8.0);
    CHECK_EQ(red->GetEntries(), 4.0);
    CHECK_EQ(blue->GetEntries(), 8.0);
    CHECK_EQ(At(red, 50), 2.0);
    CHECK_EQ(At(blue, 50), 6.0);
    CHECK_EQ(At(red, -100), 1.0);
    CHECK_EQ(At(red, 199), 1.0);
    const std::string name = "ch" + std::string(refc < 10 ? "0" : "") + std::to_string(refc);
    auto* multiplicity = dynamic_cast<TH1D*>(server.GetSniffer()->FindTObjectInHierarchy(
        ("/" + multiplicityFolder + name).c_str()));
    auto* t1Multiplicity = dynamic_cast<TH1D*>(server.GetSniffer()->FindTObjectInHierarchy(
        ("/" + multiplicityFolder + name + "_t1").c_str()));
    CHECK(multiplicity && t1Multiplicity);
    if (multiplicity && t1Multiplicity) {
      CHECK_EQ(At(multiplicity, 4), black->GetEntries());
      CHECK_EQ(At(t1Multiplicity, 4), red->GetEntries());
    }
  }
  s.engine.Reset();
  feed({Hit(4, 524268, 0)}, {Hit(5, 524278, 0)}, {});
  feed({Hit(6, 100, 0)}, {}, {Hit(1, 5, 0)});
  feed({}, {}, {Hit(1, 524278, 0)});
  feed({Hit(4, 5, 0), Hit(6, 105, 0)}, {Hit(5, 5, 0)}, {});
  CHECK_EQ(s.module->LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 0.0);
  CHECK_EQ(s.module->T1LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 0.0);
  CHECK_EQ(s.module->Strip4LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 0.0);
  feed({Hit(4, 980, 0), Hit(6, 1100, 0)}, {Hit(5, 1020, 0)}, {});
  feed({Hit(4, 980, 0)}, {Hit(5, 1020, 0)}, {Hit(1, 1050, 0)});
  CHECK_EQ(s.module->LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 1.0);
  CHECK_EQ(s.module->T1LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 0.0);
  CHECK_EQ(s.module->Strip4LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 1.0);
  s.engine.Reset();
  feed({Hit(4, 980, 0), Hit(4, 1040, 0)}, {Hit(5, 1020, 0), Hit(5, 1080, 0)}, {Hit(1, 1100, 0)});
  auto* multiplicity = dynamic_cast<TH1D*>(server.GetSniffer()->FindTObjectInHierarchy(
      ("/" + multiplicityFolder + "ch01").c_str()));
  auto* t1Multiplicity = dynamic_cast<TH1D*>(server.GetSniffer()->FindTObjectInHierarchy(
      ("/" + multiplicityFolder + "ch01_t1").c_str()));
  CHECK(multiplicity && t1Multiplicity);
  if (multiplicity && t1Multiplicity) {
    CHECK_EQ(multiplicity->GetEntries(), 2.0);
    CHECK_EQ(At(multiplicity, 4), 2.0);
    CHECK_EQ(At(multiplicity, 3), 0.0);
    CHECK_EQ(t1Multiplicity->GetEntries(), 0.0);
  }
  CHECK_EQ(s.module->LeadingMinusMrpcPair(refcFem, 1, 0)->GetEntries(), 2.0);
  s.engine.Reset();
  check(true);
}

void TestAcChannelPlots() {
  auto config = LeadingConfig();
  config.t1Leading = {-400, 400, -400, 400, 4};
  config.settings.Set("window.AC", {"-100", "100"});
  config.settings.Set("window.AC_SUM_QTC", {"-100", "300"});
  config.detectors.planes[2].nSegments = 16;
  config.channels.channels.erase(config.channels.channels.begin() + 7);
  config.detectors.planes.push_back(e88::Plane{"AC", 0, 1, 16, 1, "LT"});
  config.detectors.planes.push_back(e88::Plane{"AC", 1, 0, 8, 1, "LT"});
  config.detectors.planes.push_back(e88::Plane{"AC", 2, 0, 8, 1, "LT"});
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 1, 2, "LT"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 0, 7, 0, 0, "SC2-U"});
  config.channels.channels.push_back(e88::MappedChannel{kReceiver, 1, 7, 0, 1, "SC2-D"});
  const std::uint32_t fem = 0xc0a80a22;
  auto channel = [](int group, int seg) {
    if (group < 2) return (group == 0 ? 32 : 16) + (seg + 1) % 16;
    return group == 2 ? 49 + seg : seg == 7 ? 48 : 57 + seg;
  };
  std::vector<std::uint64_t> hits;
  for (int group = 0; group < 4; ++group) for (int seg = 0; seg < (group < 2 ? 16 : 8); ++seg) {
    const int ch = channel(group, seg);
    config.channels.channels.push_back(e88::MappedChannel{fem, ch, group == 0 ? 2 : group + 3, seg, 0,
                                                        "AC-" + std::to_string(ch)});
    hits.push_back(Hit(ch, group == 1 ? 1250 : 1050, 10));
  }
  hits.push_back(Hit(17, 1300, 0));
  hits.push_back((std::uint64_t{format::kThrottlingT1Start} << 58) | (std::uint64_t{33} << 51));
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  s.Feed(1, {Frame(kFem, ::SubTimeFrame::TDC64H, 1,
                   {Hit(0, 990), Hit(1, 1010), Hit(0, 1090), Hit(1, 1110), Hit(4, 1030), Hit(5, 1030),
                    Hit(4, 1130), Hit(5, 1130), Hit(6, 1300)}),
             Frame(kReceiver, ::SubTimeFrame::TDC64H, 1, {Hit(0, 1020), Hit(1, 1040)}),
             Frame(fem, ::SubTimeFrame::TDC64H, 1, hits)});
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 33, 0)->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1Leading(fem, 33)->GetEntries(), 1.0);
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 17, 0)->GetEntries(), 3.0);
  CHECK_EQ(At(s.module->LeadingMinusScPair(fem, 17, 0), 250), 1.0);
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 17, 0)->GetXaxis()->GetXmax(), 300.0);
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 34, 0)->GetXaxis()->GetXmax(), 100.0);
  CHECK_EQ(s.module->MrpcMinusSc()->GetEntries(), 6.0);
  TMemFile file("ac_canvases.root", "RECREATE");
  s.registry.Write(&file);
  const std::string groups[] = {"AC_SUM", "AC_SUM_QTC", "AC_AC1_CH", "AC_AC2_CH"};
  for (const auto& leaf : {"t1_minus_leading", "leading_minus_sc1_pair", "leading_minus_sc2_pair",
                          "tot_channels"}) {
    const std::string prefix = "Channels/192.168.10.34/" + std::string(leaf) + "/";
    for (int group = 0; group < 4; ++group) for (int block = 0; block < (group < 2 ? 2 : 1); ++block) {
      const std::string name = groups[group] + (group >= 2 ? "" : block == 0 ? "_seg00_07" : "_seg08_15");
      auto* canvas = file.Get<TCanvas>((prefix + name).c_str());
      CHECK(canvas != nullptr);
      if (!canvas) continue;
      for (int slot = 0; slot < 8; ++slot) {
        const int ch = channel(group, block * 8 + slot);
        const std::string histName = "ch" + std::to_string(ch);
        auto* hist = dynamic_cast<TH1*>(canvas->GetPad(slot + 1)->GetPrimitive(histName.c_str()));
        CHECK(hist != nullptr);
        if (hist) CHECK(hist->GetEntries() > 0 || ch == 33);
        CHECK(file.Get<TH1>((prefix + histName).c_str()) != nullptr);
      }
    }
  }
  auto* tot = file.Get<TH1D>("Channels/192.168.10.34/tot_channels/ch17");
  CHECK(tot != nullptr);
  if (tot) CHECK_EQ(tot->GetEntries(), 1.0);
  s.engine.Reset();
  CHECK_EQ(s.module->LeadingMinusScPair(fem, 17, 0)->GetEntries(), 0.0);
}

void TestT1ClusterSelection() {
  auto config = LeadingConfig();
  config.settings.Set("matrix_t1_sc", {"100", "120"});
  config.settings.Set("matrix_t1_mrpc", {"50", "80"});
  LeadingSetup s(config);
  const auto* h = s.module->T1ClusterMatrix();
  CHECK(h);
  if (!h) return;
  auto feed = [&](unsigned frame, double sc, double mrpc, bool trigger = true) {
    std::vector<std::uint64_t> hits = {Hit(0, sc, 0), Hit(1, sc, 0), Hit(4, mrpc, 0), Hit(5, mrpc, 0)};
    if (trigger) hits.push_back(Hit(6, 1000, 0));
    s.FeedHits(frame, std::move(hits));
  };
  feed(1, 900, 940);
  CHECK_EQ(At(h, 0, 0), 1.0);
  feed(2, 880, 940);
  feed(3, 900, 920);
  feed(4, 901, 940);
  feed(5, 900, 951);
  feed(6, 900, 940, false);
  s.FeedHits(7, {Hit(0, 900), Hit(4, 940), Hit(5, 940), Hit(6, 1000)});
  s.FeedHits(8, {Hit(0, 900), Hit(1, 900), Hit(4, 940), Hit(6, 1000)});
  s.FeedHits(9, {Hit(0, 870), Hit(1, 930), Hit(4, 940), Hit(5, 940), Hit(6, 1000)});
  s.FeedHits(10, {Hit(0, 900), Hit(1, 900), Hit(4, 910), Hit(5, 970), Hit(6, 1000)});
  CHECK_EQ(h->GetEntries(), 1.0);
  feed(11, 899, 939);
  CHECK_EQ(h->GetEntries(), 2.0);
  s.engine.EndRun();
  CHECK_EQ(h->GetEntries(), 2.0);
}

void TestT1ClusterMapping() {
  auto config = LeadingConfig();
  config.detectors.planes[0].nSegments = 43;
  config.detectors.planes[1].nSegments = 24;
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 43, 2, "LT"});
  auto pair = [&](int ch, int plane, int segment) {
    for (int side = 0; side < 2; ++side)
      config.channels.channels.push_back(e88::MappedChannel{kFem, ch + side, plane, segment, side,
                                                            "matrix" + std::to_string(ch + side)});
  };
  pair(10, 0, 2);
  pair(12, 0, 41);
  pair(14, 0, 42);
  pair(16, 4, 0);
  pair(18, 4, 1);
  pair(20, 4, 42);
  pair(22, 1, 1);
  pair(24, 1, 7);
  pair(26, 1, 8);
  pair(28, 1, 15);
  pair(30, 1, 16);
  pair(32, 1, 23);
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  const auto* h = s.module->T1ClusterMatrix();
  CHECK_EQ(h->GetNbinsX(), 22);
  CHECK_EQ(h->GetNbinsY(), 12);
  std::vector<std::uint64_t> hits = {Hit(6, 1300), Hit(6, 1320)};
  for (const auto& sc : std::vector<std::pair<int, double>>{{0, 1000}, {2, 1000}, {10, 1030}, {12, 1060},
                                                         {14, 1090}, {16, 1000}, {18, 1000}, {20, 1090}}) {
    hits.push_back(Hit(sc.first, sc.second - 5));
    hits.push_back(Hit(sc.first + 1, sc.second + 5));
  }
  for (int ch : {4, 22, 24, 26, 28, 30, 32}) for (double t : {1005., 1035., 1065., 1095.}) {
    hits.push_back(Hit(ch, t));
    hits.push_back(Hit(ch + 1, t));
  }
  for (int ch : {0, 1, 4, 5}) hits.push_back(Hit(ch, 1020));
  s.FeedHits(1, hits);
  CHECK_EQ(h->GetEntries(), 48.0);
  CHECK_EQ(s.module->ScMrpcClusterMatrix()->GetEntries(), 24.0);
  for (int x : {0, 1, 20, 21})
    for (int y : {0, 3, 4, 7, 8, 11}) {
      CHECK_EQ(At(h, x, y), 2.0);
      CHECK_EQ(At(s.module->ScMrpcClusterMatrix(), x, y), 1.0);
    }
  CHECK_EQ(At(h, 2, 0), 0.0);
  CHECK_EQ(h->GetXaxis()->GetXmax(), 21.5);
  s.FeedHits(2, {Hit(6, 1100)});
  CHECK_EQ(h->GetEntries(), 48.0);
  s.engine.Update();
  TMemFile output("t1-cluster.root", "RECREATE");
  s.registry.Write(&output);
  auto* saved = output.Get<TH2D>("DAQ/analysis/t1_sc_mrpc_cluster");
  CHECK(saved);
  if (saved) CHECK_EQ(saved->GetEntries(), 48.0);
  CHECK(output.Get("DAQ/analysis/t1_sc_mrpc_cluster_canvas") == nullptr);
  s.engine.Reset();
  CHECK_EQ(h->GetEntries(), 0.0);
  s.FeedHits(3, hits);
  CHECK_EQ(h->GetEntries(), 48.0);
  s.engine.BeginRun({2});
  CHECK_EQ(h->GetEntries(), 0.0);
}

void TestT1ClusterFrames() {
  LeadingSetup s;
  const auto* h = s.module->T1ClusterMatrix();
  const std::vector<std::uint64_t> tail = {Hit(0, 524278, 0), Hit(1, 524278, 0),
                                           Hit(4, 524278, 0), Hit(5, 524278, 0)};
  s.FeedHits(10, tail);
  s.FeedHits(11, {Hit(6, 10)});
  CHECK_EQ(h->GetEntries(), 1.0);
  s.FeedHits(12, {});
  CHECK_EQ(h->GetEntries(), 1.0);
  s.FeedHits(20, tail);
  s.FeedHits(22, {Hit(6, 10)});
  CHECK_EQ(h->GetEntries(), 1.0);
  s.FeedHits(23, tail);
  s.engine.Reset();
  s.FeedHits(24, {Hit(6, 10)});
  CHECK_EQ(h->GetEntries(), 0.0);

  auto config = LeadingConfig();
  config.settings.Set("matrix_t1_sc", {"-100", "100"});
  config.settings.Set("matrix_t1_mrpc", {"-100", "100"});
  LeadingSetup delayed(config);
  const auto* dh = delayed.module->T1ClusterMatrix();
  auto withTrigger = tail;
  withTrigger.push_back(Hit(6, 524278, 0));
  delayed.FeedHits(10, withTrigger);
  CHECK_EQ(dh->GetEntries(), 0.0);
  delayed.FeedHits(11, {Hit(0, 20), Hit(1, 20), Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(dh->GetEntries(), 1.0);
  delayed.FeedHits(12, {});
  CHECK_EQ(dh->GetEntries(), 1.0);
  delayed.FeedHits(13, withTrigger);
  delayed.engine.EndRun();
  CHECK_EQ(dh->GetEntries(), 2.0);
  delayed.engine.EndRun();
  CHECK_EQ(dh->GetEntries(), 2.0);

  LeadingSetup future(config);
  future.FeedHits(10, {Hit(6, 524278, 0)});
  future.FeedHits(11, {Hit(0, 20), Hit(1, 20), Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(future.module->T1ClusterMatrix()->GetEntries(), 1.0);

  LeadingSetup sampled(LeadingConfig(), 2);
  sampled.FeedHits(10, tail);
  sampled.FeedHits(11, {});
  sampled.FeedHits(12, {Hit(6, 10)});
  CHECK_EQ(sampled.module->T1ClusterMatrix()->GetEntries(), 0.0);

  LeadingSetup wrapped;
  wrapped.FeedHits(0xFFFFFF, tail);
  wrapped.FeedHits(0, {Hit(6, 10)});
  CHECK_EQ(wrapped.module->T1ClusterMatrix()->GetEntries(), 1.0);

  config = LeadingConfig();
  config.channels.channels[6].femId = kReceiver;
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup boards(config);
  const auto* bh = boards.module->T1ClusterMatrix();
  auto detector = [&](unsigned frame, unsigned triggerFrame, std::uint16_t flags = 0) {
    boards.Feed(frame, {Frame(kFem, ::SubTimeFrame::TDC64H, frame, tail),
                         Frame(kReceiver, ::SubTimeFrame::TDC64H, triggerFrame, {})}, flags);
  };
  auto trigger = [&](unsigned frame) {
    boards.Feed(frame, {Frame(kFem, ::SubTimeFrame::TDC64H, frame, {}),
                         Frame(kReceiver, ::SubTimeFrame::TDC64H, frame, {Hit(6, 10)})});
  };
  detector(10, 10);
  trigger(11);
  CHECK_EQ(bh->GetEntries(), 1.0);
  detector(20, 19);
  trigger(21);
  detector(30, 30, ::TimeFrame::TF_INCOMPLETE);
  trigger(31);
  detector(40, 40);
  const std::uint64_t malformed = 0;
  CHECK(!boards.engine.Process(reinterpret_cast<const std::uint8_t*>(&malformed), sizeof(malformed)));
  trigger(41);
  CHECK_EQ(bh->GetEntries(), 1.0);
}

void TestT1ClusterSettings() {
  CHECK(e88::Settings::KnownKey("matrix_t1_sc"));
  CHECK(e88::Settings::KnownKey("matrix_t1_mrpc"));
  for (const auto& values : std::vector<std::vector<std::string>>{
           {"0"}, {"0", "1", "2"}, {"100", "0"}, {"1", "1"}, {"nan", "100"},
           {"0", "inf"}, {"word", "100"}, {"0", "524288"}}) {
    for (const char* key : {"matrix_t1_sc", "matrix_t1_mrpc"}) {
      auto config = LeadingConfig();
      config.settings.Set(key, values);
      bool rejected = false;
      try { e88::E88Module invalid(config); }
      catch (const std::invalid_argument&) { rejected = true; }
      CHECK(rejected);
    }
  }
}

void TestScMrpcClusterSelection() {
  auto config = LeadingConfig();
  config.settings.Set("matrix_t1_sc", {"1000", "1100"});
  config.settings.Set("matrix_t1_mrpc", {"1000", "1100"});
  config.channels.channels[6].name = "other_trigger";
  LeadingSetup s(config);
  const auto* h = s.module->ScMrpcClusterMatrix();
  CHECK_EQ(h->GetNbinsX(), 22);
  CHECK_EQ(h->GetNbinsY(), 12);
  auto feed = [&](unsigned frame, double mrpc) {
    s.FeedHits(frame, {Hit(0, 1000, 0), Hit(1, 1000, 0), Hit(4, mrpc, 0), Hit(5, mrpc, 0)});
  };
  feed(1, 990);
  CHECK_EQ(h->GetEntries(), 1.0);
  feed(2, 1049);
  CHECK_EQ(h->GetEntries(), 2.0);
  feed(3, 1050);
  feed(4, 949);
  s.FeedHits(5, {Hit(0, 1000), Hit(4, 1000), Hit(5, 1000)});
  s.FeedHits(6, {Hit(0, 1000), Hit(1, 1000), Hit(4, 1000)});
  s.FeedHits(7, {Hit(0, 970), Hit(1, 1030), Hit(4, 1000), Hit(5, 1000)});
  s.FeedHits(8, {Hit(0, 1000), Hit(1, 1000), Hit(4, 970), Hit(5, 1030)});
  CHECK_EQ(h->GetEntries(), 2.0);
  CHECK_EQ(s.module->T1ClusterMatrix()->GetEntries(), 0.0);
  s.engine.EndRun();
  CHECK_EQ(h->GetEntries(), 2.0);
}

void TestScMrpcClusterWindows() {
  LeadingSetup s;
  const auto* h = s.module->ScMrpcClusterMatrix();
  std::vector<std::uint64_t> hits = {Hit(0, 950), Hit(1, 950)};
  for (double time : {1200., 1199., 1100., 1099., 1000.}) {
    for (int ch : {0, 1, 2, 3, 4, 5}) hits.push_back(Hit(ch, time, 0));
  }
  s.FeedHits(1, hits);
  CHECK_EQ(At(h, 0, 0), 2.0);
  s.engine.Update();
  TMemFile output("sc-mrpc-cluster.root", "RECREATE");
  s.registry.Write(&output);
  auto* saved = output.Get<TH2D>("DAQ/analysis/sc_mrpc_cluster_100ns");
  CHECK(saved);
  if (saved) CHECK_EQ(saved->GetEntries(), 2.0);
  CHECK(output.Get("DAQ/analysis/sc_mrpc_cluster_100ns_canvas") == nullptr);
  s.engine.Reset();
  CHECK_EQ(h->GetEntries(), 0.0);
  s.FeedHits(2, hits);
  CHECK_EQ(h->GetEntries(), 2.0);
  s.engine.BeginRun({2});
  CHECK_EQ(h->GetEntries(), 0.0);

  auto config = LeadingConfig();
  config.detectors.planes[0].nSegments = 3;
  config.detectors.planes[1].nSegments = 3;
  for (int side = 0; side < 2; ++side) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, 10 + side, 0, 2, side, "SC2" + std::to_string(side)});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 12 + side, 1, 2, side, "MRPC2" + std::to_string(side)});
  }
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup diagonal(config);
  diagonal.FeedHits(1, {Hit(0, 1000), Hit(1, 1000), Hit(10, 1080), Hit(11, 1080),
                         Hit(4, 1020), Hit(5, 1020), Hit(12, 1120), Hit(13, 1120)});
  const auto* d = diagonal.module->ScMrpcClusterMatrix();
  CHECK_EQ(d->GetEntries(), 2.0);
  CHECK_EQ(At(d, 0, 0), 1.0);
  CHECK_EQ(At(d, 1, 1), 1.0);
  CHECK_EQ(At(d, 0, 1), 0.0);
  CHECK_EQ(At(d, 1, 0), 0.0);
}

void TestScMrpcClusterFrames() {
  auto config = LeadingConfig();
  config.channels.channels[6].femId = kReceiver;
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  const auto* h = s.module->ScMrpcClusterMatrix();
  const std::vector<std::uint64_t> scTail = {Hit(0, 524268, 0), Hit(1, 524268, 0)};
  const std::vector<std::uint64_t> mrpcTail = {Hit(4, 524283, 0), Hit(5, 524283, 0)};
  s.FeedHits(10, scTail);
  s.FeedHits(11, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(h->GetEntries(), 1.0);
  s.FeedHits(12, {});
  CHECK_EQ(h->GetEntries(), 1.0);
  s.FeedHits(20, mrpcTail);
  s.FeedHits(21, {Hit(0, 5), Hit(1, 5)});
  CHECK_EQ(h->GetEntries(), 2.0);
  s.FeedHits(30, {Hit(0, 524228, 0), Hit(1, 524228, 0), Hit(4, 524238, 0), Hit(5, 524238, 0)});
  CHECK_EQ(h->GetEntries(), 3.0);
  s.FeedHits(31, {Hit(0, 10), Hit(1, 10), Hit(4, 20), Hit(5, 20),
                   Hit(0, 40), Hit(1, 40), Hit(4, 45), Hit(5, 45)});
  CHECK_EQ(h->GetEntries(), 4.0);
  s.FeedHits(40, scTail);
  s.FeedHits(42, {Hit(4, 20), Hit(5, 20)});
  s.Feed(50, {Frame(kFem, ::SubTimeFrame::TDC64H, 50, scTail)}, ::TimeFrame::TF_INCOMPLETE);
  s.FeedHits(51, {Hit(4, 20), Hit(5, 20)});
  s.FeedHits(60, scTail);
  const std::uint64_t malformed = 0;
  CHECK(!s.engine.Process(reinterpret_cast<const std::uint8_t*>(&malformed), sizeof(malformed)));
  s.FeedHits(61, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(h->GetEntries(), 4.0);
  s.FeedHits(70, scTail);
  s.engine.Reset();
  s.FeedHits(71, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(h->GetEntries(), 0.0);
  auto both = scTail;
  both.insert(both.end(), mrpcTail.begin(), mrpcTail.end());
  s.FeedHits(80, both);
  CHECK_EQ(h->GetEntries(), 0.0);
  s.engine.EndRun();
  CHECK_EQ(h->GetEntries(), 1.0);
  s.engine.EndRun();
  CHECK_EQ(h->GetEntries(), 1.0);
  LeadingSetup sampled(config, 2);
  sampled.FeedHits(10, scTail);
  sampled.FeedHits(11, {});
  sampled.FeedHits(12, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(sampled.module->ScMrpcClusterMatrix()->GetEntries(), 0.0);
  LeadingSetup wrapped(config);
  wrapped.FeedHits(0xFFFFFF, scTail);
  wrapped.FeedHits(0, {Hit(4, 20), Hit(5, 20)});
  CHECK_EQ(wrapped.module->ScMrpcClusterMatrix()->GetEntries(), 1.0);
}

void TestT1TightSelection() {
  LeadingSetup s;
  const auto* h = s.module->T1TightClusterMatrix();
  CHECK(h);
  if (!h) return;
  auto feed = [&](unsigned frame, double sc, double mrpc, bool trigger = true) {
    std::vector<std::uint64_t> hits = {Hit(0, sc - 5, 0), Hit(1, sc + 5, 0),
                                       Hit(4, mrpc, 0), Hit(5, mrpc, 0)};
    if (trigger) hits.push_back(Hit(6, 1000, 0));
    s.FeedHits(frame, std::move(hits));
  };
  feed(1, 760, 750);
  CHECK_EQ(h->GetEntries(), 1.0);
  feed(2, 780, 780);
  CHECK_EQ(h->GetEntries(), 2.0);
  feed(3, 740, 740);
  feed(4, 781, 781);
  feed(5, 760, 810);
  feed(6, 760, 749);
  feed(7, 760, 760, false);
  CHECK_EQ(h->GetEntries(), 2.0);
  feed(8, 741, 790);
  CHECK_EQ(h->GetEntries(), 3.0);
  s.FeedHits(9, {Hit(0, 760), Hit(4, 760), Hit(5, 760), Hit(6, 1000)});
  s.FeedHits(10, {Hit(0, 730), Hit(1, 790), Hit(4, 760), Hit(5, 760), Hit(6, 1000)});
  CHECK_EQ(h->GetEntries(), 3.0);
  s.FeedHits(11, {Hit(0, 760), Hit(1, 760), Hit(2, 700), Hit(3, 700),
                   Hit(4, 700), Hit(5, 700), Hit(6, 1000)});
  s.FeedHits(12, {Hit(0, 760), Hit(1, 760), Hit(4, 950), Hit(5, 950),
                   Hit(6, 1000), Hit(6, 1200)});
  CHECK_EQ(h->GetEntries(), 3.0);
  s.engine.EndRun();
  CHECK_EQ(h->GetEntries(), 3.0);
}

void TestT1TightPairMean() {
  auto config = LeadingConfig();
  config.settings.Set("matrix_t1_sc", {"0", "1"});
  config.settings.Set("matrix_t1_mrpc", {"0", "1"});
  LeadingSetup s(config);
  const auto* h = s.module->T1TightClusterMatrix();
  auto feed = [&](unsigned frame, double up, double down) {
    s.FeedHits(frame, {Hit(0, 760, 0), Hit(1, 760, 0), Hit(4, up, 0), Hit(5, down, 0), Hit(6, 1000, 0)});
  };
  feed(1, 748, 780);
  feed(2, 780, 748);
  CHECK_EQ(h->GetEntries(), 2.0);
  feed(3, 800, 830);
  feed(4, 830, 800);
  feed(5, 751, 825);
  s.FeedHits(6, {Hit(0, 760), Hit(1, 760), Hit(4, 770), Hit(6, 1000)});
  CHECK_EQ(h->GetEntries(), 2.0);
  feed(7, 750, 799);
  feed(8, 829, 780);
  CHECK_EQ(h->GetEntries(), 4.0);
  feed(9, 725, 775);
  feed(10, 775, 725);
  CHECK_EQ(h->GetEntries(), 6.0);
  feed(11, 724, 774);
  feed(12, 785, 835);
  feed(13, 835, 785);
  CHECK_EQ(h->GetEntries(), 6.0);
  feed(14, 784, 834);
  CHECK_EQ(h->GetEntries(), 7.0);
  CHECK_EQ(s.module->T1ClusterMatrix()->GetEntries(), 0.0);
}

void TestT1TightMappingAndReset() {
  auto config = LeadingConfig();
  config.detectors.planes[1].nSegments = 24;
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 43, 2, "LT"});
  for (int side = 0; side < 2; ++side) {
    config.channels.channels.push_back(e88::MappedChannel{kFem, 10 + side, 4, 42, side, "SC2last" + std::to_string(side)});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 12 + side, 1, 23, side, "MRPClast" + std::to_string(side)});
    config.channels.channels.push_back(e88::MappedChannel{kFem, 14 + side, 1, 1, side, "MRPCsecond" + std::to_string(side)});
  }
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  const auto* h = s.module->T1TightClusterMatrix();
  CHECK_EQ(h->GetNbinsX(), 22);
  CHECK_EQ(h->GetNbinsY(), 12);
  const std::vector<std::uint64_t> hits = {Hit(0, 755), Hit(1, 765), Hit(2, 760), Hit(3, 760),
      Hit(10, 785), Hit(11, 795), Hit(4, 770), Hit(5, 780), Hit(4, 790), Hit(5, 800),
      Hit(12, 780), Hit(13, 790), Hit(14, 770), Hit(15, 780), Hit(6, 1010), Hit(6, 1015)};
  s.FeedHits(1, hits);
  CHECK_EQ(h->GetEntries(), 8.0);
  for (int x : {0, 21}) for (int y : {0, 11}) CHECK_EQ(At(h, x, y), 2.0);
  CHECK_EQ(h->GetXaxis()->GetXmax(), 21.5);
  s.engine.Update();
  TMemFile output("tight-matrix.root", "RECREATE");
  s.registry.Write(&output);
  auto* saved = output.Get<TH2D>("DAQ/analysis/t1_sc_mrpc_cluster_tight");
  CHECK(saved);
  if (saved) CHECK_EQ(saved->GetEntries(), 8.0);
  CHECK(output.Get("DAQ/analysis/t1_sc_mrpc_cluster_tight_canvas") == nullptr);
  s.engine.Reset();
  CHECK_EQ(h->GetEntries(), 0.0);
  s.FeedHits(2, hits);
  CHECK_EQ(h->GetEntries(), 8.0);
  s.engine.BeginRun({2});
  CHECK_EQ(h->GetEntries(), 0.0);
}

void TestMergedScClusterSelection() {
  auto config = LeadingConfig();
  config.detectors.planes.push_back(e88::Plane{"SC", 1, 0, 2, 2, "LT"});
  for (int segment = 0; segment < 2; ++segment)
    for (int side = 0; side < 2; ++side) {
      const int ch = 10 + segment * 2 + side;
      config.channels.channels.push_back(e88::MappedChannel{kFem, ch, 4, segment, side,
                                                            "SC2" + std::to_string(ch)});
    }
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  const auto* t1 = s.module->T1ClusterMatrix();
  const auto* tight = s.module->T1TightClusterMatrix();
  const auto* coincidence = s.module->ScMrpcClusterMatrix();
  auto check = [&](double regular, double selected) {
    for (const auto* h : {t1, tight, coincidence}) {
      CHECK_EQ(h->GetNbinsX(), 22);
      CHECK_EQ(h->GetNbinsY(), 12);
      const double expected = h == tight ? selected : regular;
      CHECK_EQ(h->GetEntries(), expected);
      CHECK_EQ(At(h, 0, 0), expected);
    }
  };
  std::vector<std::uint64_t> hits = {Hit(4, 770), Hit(5, 770), Hit(6, 1000)};
  for (int ch : {0, 1, 2, 3, 10, 11, 12, 13}) hits.push_back(Hit(ch, 760));
  s.FeedHits(1, hits);
  check(1, 1);
  s.FeedHits(2, {Hit(10, 760), Hit(11, 760), Hit(4, 770), Hit(5, 770), Hit(6, 1000)});
  check(2, 2);
  s.FeedHits(3, {Hit(0, 760), Hit(11, 760), Hit(4, 770), Hit(5, 770), Hit(6, 1000)});
  check(2, 2);
  s.FeedHits(4, {Hit(0, 720), Hit(1, 720), Hit(10, 800), Hit(11, 800),
                   Hit(4, 760), Hit(5, 760), Hit(6, 1000)});
  check(3, 2);
  s.FeedHits(5, {Hit(0, 720), Hit(1, 720), Hit(10, 760), Hit(11, 760),
                   Hit(4, 770), Hit(5, 770), Hit(6, 1000)});
  check(4, 3);

  LeadingSetup across(config);
  across.FeedHits(10, {Hit(0, 524248), Hit(1, 524248), Hit(4, 524258), Hit(5, 524258)});
  across.FeedHits(11, {Hit(10, 10), Hit(11, 10), Hit(4, 20), Hit(5, 20),
                        Hit(10, 110), Hit(11, 110), Hit(4, 120), Hit(5, 120)});
  CHECK_EQ(across.module->ScMrpcClusterMatrix()->GetEntries(), 2.0);
  CHECK_EQ(At(across.module->ScMrpcClusterMatrix(), 0, 0), 2.0);
}

void TestMatrixBoundaryResetAndOutput() {
  auto config = LeadingConfig();
  config.matrixAcceptance.set(15 * 12 + 11);
  config.matrixAcceptance.set(16 * 12 + 11);
  const auto expected = e88::BoundarySegments(config.matrixAcceptance);
  CHECK_EQ(expected.size(), std::size_t{6});
  LeadingSetup s(config);
  auto check = [&](const TH2D* hist) {
    CHECK(hist);
    if (!hist) return;
    std::size_t found = 0;
    TIter next(hist->GetListOfFunctions());
    while (auto* object = next()) {
      auto* line = dynamic_cast<TLine*>(object);
      if (!line) continue;
      CHECK(found < expected.size());
      if (found < expected.size()) {
        const auto& segment = expected[found];
        CHECK_EQ(line->GetX1(), segment[0]);
        CHECK_EQ(line->GetY1(), segment[1]);
        CHECK_EQ(line->GetX2(), segment[2]);
        CHECK_EQ(line->GetY2(), segment[3]);
      }
      CHECK_EQ(line->GetLineColor(), kOrange + 7);
      CHECK_EQ(line->GetLineWidth(), 2);
      ++found;
    }
    CHECK_EQ(found, expected.size());
  };
  const std::string channels = "Channels/192.0.2.16/";
  auto checkNoTot2D = [&](TMemFile& output) {
    for (const char* leaf : {"tot_vs_t1_minus_leading", "tot_vs_leading_minus_sc1_pair", "tot_vs_leading_minus_sc2_pair"})
      CHECK(output.Get((channels + leaf).c_str()) == nullptr);
  };
  {
    TMemFile output("matrix-boundary-empty.root", "RECREATE");
    s.registry.Write(&output);
    checkNoTot2D(output);
  }
  for (int cycle = 0; cycle < 3; ++cycle) {
    for (const auto* hist : {s.module->T1ClusterMatrix(), s.module->T1TightClusterMatrix(), s.module->ScMrpcClusterMatrix()}) {
      check(hist);
      CHECK_EQ(hist->GetEntries(), 0.0);
    }
    s.FeedHits(cycle + 1, {Hit(0, 760), Hit(1, 760), Hit(4, 770), Hit(5, 770), Hit(6, 1000)});
    s.engine.EndRun();
    TMemFile output("matrix-boundary.root", "RECREATE");
    s.registry.Write(&output);
    checkNoTot2D(output);
    for (const char* path : {"t1_minus_leading/ch04", "leading_minus_sc1_pair/ch04", "leading_minus_sc1_pair/ch04_t1",
                             "tot_channels/ch04"}) {
      auto* hist = output.Get<TH1D>((channels + path).c_str());
      CHECK(hist);
      if (hist) {
        CHECK_EQ(hist->GetDimension(), 1);
        CHECK_EQ(hist->GetEntries(), 1.0);
      }
    }
    CHECK(output.Get<TH1D>((channels + "leading_minus_sc2_pair/ch04").c_str()));
    CHECK(output.Get<TH1D>((channels + "leading_minus_sc2_pair/ch04_t1").c_str()));
    CHECK(output.Get<TH2D>("E88/MRPC/tot_up"));
    for (const char* name : {"t1_sc_mrpc_cluster", "t1_sc_mrpc_cluster_tight", "sc_mrpc_cluster_100ns"}) {
      const std::string path = std::string("DAQ/analysis/") + name;
      auto* hist = output.Get<TH2D>(path.c_str());
      check(hist);
      if (hist) CHECK_EQ(hist->GetEntries(), 1.0);
      CHECK(output.Get((path + "_canvas").c_str()) == nullptr);
    }
    if (cycle == 0) s.engine.Reset();
    else s.engine.BeginRun({2});
  }
}

void TestT1TightFrames() {
  auto config = LeadingConfig();
  config.channels.channels[6].femId = kReceiver;
  config.channels.byAddress.clear();
  for (std::size_t i = 0; i < config.channels.channels.size(); ++i) {
    const auto& c = config.channels.channels[i];
    config.channels.byAddress[e88::ChannelMap::Address(c.femId, c.channel)] = static_cast<int>(i);
  }
  LeadingSetup s(config);
  const auto* h = s.module->T1TightClusterMatrix();
  const std::vector<std::uint64_t> tail = {Hit(0, 524048, 0), Hit(1, 524048, 0),
                                           Hit(4, 524058, 0), Hit(5, 524068, 0)};
  auto detector = [&](unsigned frame, unsigned triggerFrame, std::uint16_t flags = 0) {
    s.Feed(frame, {Frame(kFem, ::SubTimeFrame::TDC64H, frame, tail),
                   Frame(kReceiver, ::SubTimeFrame::TDC64H, triggerFrame, {})}, flags);
  };
  auto trigger = [&](unsigned frame) {
    s.Feed(frame, {Frame(kFem, ::SubTimeFrame::TDC64H, frame, {}),
                   Frame(kReceiver, ::SubTimeFrame::TDC64H, frame, {Hit(6, 0), Hit(6, 10), Hit(6, 20)})});
  };
  detector(10, 10);
  trigger(11);
  CHECK_EQ(h->GetEntries(), 2.0);
  trigger(12);
  CHECK_EQ(h->GetEntries(), 2.0);
  detector(20, 19);
  trigger(21);
  detector(30, 30, ::TimeFrame::TF_INCOMPLETE);
  trigger(31);
  detector(40, 40);
  trigger(42);
  detector(50, 50);
  const std::uint64_t malformed = 0;
  CHECK(!s.engine.Process(reinterpret_cast<const std::uint8_t*>(&malformed), sizeof(malformed)));
  trigger(51);
  CHECK_EQ(h->GetEntries(), 2.0);
  detector(60, 60);
  s.engine.Reset();
  trigger(61);
  CHECK_EQ(h->GetEntries(), 0.0);

  LeadingSetup wrapped;
  wrapped.FeedHits(0xFFFFFF, tail);
  wrapped.FeedHits(0, {Hit(6, 10)});
  CHECK_EQ(wrapped.module->T1TightClusterMatrix()->GetEntries(), 1.0);
  wrapped.FeedHits(1, {Hit(0, 524038, 0), Hit(1, 524038, 0), Hit(4, 524048, 0),
                       Hit(5, 524048, 0), Hit(6, 524278, 0)});
  CHECK_EQ(wrapped.module->T1TightClusterMatrix()->GetEntries(), 2.0);
  wrapped.engine.EndRun();
  CHECK_EQ(wrapped.module->T1TightClusterMatrix()->GetEntries(), 2.0);
  LeadingSetup sampled(LeadingConfig(), 2);
  sampled.FeedHits(10, tail);
  sampled.FeedHits(11, {});
  sampled.FeedHits(12, {Hit(6, 10)});
  CHECK_EQ(sampled.module->T1TightClusterMatrix()->GetEntries(), 0.0);
  LeadingSetup meanBoundary;
  meanBoundary.FeedHits(10, {Hit(0, 524029), Hit(1, 524029), Hit(4, 523994), Hit(5, 524044)});
  meanBoundary.FeedHits(11, {Hit(6, 0)});
  CHECK_EQ(meanBoundary.module->T1TightClusterMatrix()->GetEntries(), 1.0);
  config = LeadingConfig();
  config.channels.channels[6].name = "other_trigger";
  LeadingSetup missing(config);
  missing.FeedHits(1, {Hit(0, 760), Hit(1, 760), Hit(4, 770), Hit(5, 770), Hit(6, 1000)});
  CHECK_EQ(missing.module->T1TightClusterMatrix()->GetEntries(), 0.0);
}

void TestT1LeadingOptions() {
  e88::ParamOptions options;
  e88::T1LeadingOptions parsed;
  std::string error;
  options.t1ScRange = "-100:400";
  options.t1MrpcRange = "-200:600";
  options.t1BinNs = "0.5";
  CHECK(e88::ParseT1LeadingOptions(options, parsed, error));
  CHECK_EQ(parsed.scMaxNs, 400.0);
  CHECK_EQ(parsed.mrpcMinNs, -200.0);
  CHECK_EQ(parsed.binNs, 0.5);
  for (const char* text : {"0", "-1", "nan", "inf", "0.3", "1tail", "0.00001"}) {
    options.t1BinNs = text;
    CHECK(!e88::ParseT1LeadingOptions(options, parsed, error));
  }
  options.t1BinNs = "1";
  for (const char* text : {"400:-100", "1:1", "nan:100", "-100:inf", "-100:524288", "-100:100:200", "-100"}) {
    options.t1ScRange = text;
    CHECK(!e88::ParseT1LeadingOptions(options, parsed, error));
  }
  auto config = LeadingConfig();
  config.channels.channels[6].name = "other_trigger";
  LeadingSetup missing(config);
  missing.FeedHits(1, {Hit(6, 1000), Hit(0, 900)});
  missing.engine.Update();
  CHECK_EQ(missing.module->T1Leading(kFem, 0)->GetEntries(), 0.0);
  CHECK_EQ(missing.module->T1ClusterMatrix()->GetEntries(), 0.0);
  bool warned = false;
  for (const auto& warning : missing.engine.Warnings()) warned |= warning.text.find("channel named T1") != std::string::npos;
  CHECK(warned);
}

}  // namespace

int main() {
  gROOT->SetBatch(true);
  char dir[] = "/tmp/nda-e88-XXXXXX";
  if (!mkdtemp(dir)) return 1;
  gDir = dir;
  TestParams();
  TestMatrixBoundaryConfig();
  TestSha256();
  TestRecordDecoding();
  TestModule();
  TestScMrpc();
  TestNoise();
  TestAnalysisWithChannelPlots();
  TestT1LeadingCombinations();
  TestScChronologicalReferences();
  TestScAcceptanceBoundaries();
  TestScAcceptanceBeforeT1();
  TestAcceptedScMatrixTof();
  TestScAcceptanceFrames();
  TestScPendingFrameEndRun();
  TestRawLeadingTimingWithReconstructedTot();
  TestT1LeadingBoundaries();
  TestT1LeadingBoardsAndPlanes();
  TestT1LeadingAgainstAllPairs();
  TestT1LeadingOptions();
  TestRefcChannelPlots();
  TestRefcScT1Overlay();
  TestRefcMrpcPairOverlays();
  TestAcChannelPlots();
  TestMrpcScLeading();
  TestMrpcScT1Overlay();
  TestSelectedLeadingAndTot();
  TestSelectedPhysicalMultiplicity();
  TestSelectedTofRange();
  TestSelectedDeferredFrame();
  TestMrpcScLeadingFrames();
  TestMrpcScCanvases();
  TestChannelSummaryHierarchyOrder();
  TestChannelSummarySegments();
  TestScAnalysisCanvases();
  TestT1ClusterSelection();
  TestT1ClusterMapping();
  TestT1ClusterFrames();
  TestT1ClusterSettings();
  TestScMrpcClusterSelection();
  TestScMrpcClusterWindows();
  TestScMrpcClusterFrames();
  TestT1TightSelection();
  TestT1TightPairMean();
  TestT1TightMappingAndReset();
  TestMergedScClusterSelection();
  TestMatrixBoundaryResetAndOutput();
  TestT1TightFrames();
  std::system(("rm -rf " + gDir).c_str());
  if (gFailures) {
    std::cerr << gFailures << " check(s) failed\n";
    return 1;
  }
  std::cout << "test_e88: all checks passed\n";
  return 0;
}
