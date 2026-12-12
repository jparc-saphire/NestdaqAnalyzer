#include "e88/E88Module.hh"

#include <TCanvas.h>
#include <TH1D.h>
#include <TH2D.h>
#include <TLine.h>
#include <TList.h>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include "e88/B2ttRecord.hh"
#include "format/TdcWord.hh"
#include "format/PulseWidth.hh"
#include "modules/FemTable.hh"
#include "monitor/HistRegistry.hh"

namespace nda::e88 {

namespace {

constexpr double kFrameNs = format::kHeartbeatFrameSeconds * 1e9;
constexpr double kScMrpcHalfWidthNs = 50;
constexpr double kScMrpcGroupWidthNs = 100;
constexpr double kTightT1ScMinNs = 220;
constexpr double kTightT1ScMaxNs = 260;
constexpr double kTightT1MrpcMinNs = -10;
constexpr double kTightT1MrpcMaxNs = 700;
constexpr double kScSelectionTofMinNs = -10;
constexpr double kScSelectionTofMaxNs = 50;
constexpr double kScSelectionDeadNs = 30;
constexpr double kTightMrpcScMinNs = kScSelectionTofMinNs;
constexpr double kTightMrpcScMaxNs = kScSelectionTofMaxNs;
constexpr int kMrpcStripsPerGroup = 8;
constexpr int kRefcMrpcStrip = 4;

enum CounterBin {
  kBinT1 = 1,
  kBinB2ttTrigger,
  kBinB2ttError,
  kBinB2ttOther,
  kBinUndecodable,
  kBinWithoutTime,
  kBinT1WithRecord,
  kBinRecordsWithT1,
  kBinRepeated,
  kBinSkipped,
  kBinUnmapped,
  kNumCounterBins = kBinUnmapped
};

// Frame distance in the range [-2^23, 2^23).
long SignedFrameDiff(std::uint32_t frame, std::uint32_t reference) {
  long d = static_cast<long>(format::FrameDistance(reference, frame));
  if (d >= (1L << 23)) d -= (1L << 24);
  return d;
}

std::string List(const std::vector<std::string>& items, std::size_t max = 12) {
  std::ostringstream os;
  for (std::size_t i = 0; i < items.size() && i < max; ++i) os << (i ? " " : "") << items[i];
  if (items.size() > max) os << " ... (" << items.size() << ")";
  return os.str();
}

// Name of a side in histogram names and titles. The detector definition gives side 0 = U (up) and side 1 = D (down)
// for every two-ended plane.
std::string SideName(int nSides, int side) { return nSides == 1 ? "" : side == 0 ? "up" : "down"; }

std::string ChannelName(int channel) {
  return "ch" + std::string(channel < 10 ? "0" : "") + std::to_string(channel);
}

using ChannelHistograms = std::vector<std::pair<std::size_t, TH1*>>;

void BookChannelCanvases(monitor::HistRegistry& registry, const E88Config& config,
                         const std::string& leaf, const ChannelHistograms& channels,
                         const ChannelHistograms& overlays = {}, const std::string& analysisDetector = {}) {
  TVirtualPad::TContext context;
  const bool analysis = !analysisDetector.empty();
  std::map<std::tuple<std::uint32_t, int, int, int>, std::array<TH1*, 8>> groups;
  std::map<TH1*, std::string> sourceFolders;
  std::map<TH1*, TH1*> overlayByHistogram;
  for (const auto& [index, overlay] : overlays)
    for (const auto& [channelIndex, hist] : channels)
      if (index == channelIndex) overlayByHistogram[hist] = overlay;
  for (const auto& [index, hist] : channels) {
    const auto& channel = config.channels.channels[index];
    const auto& plane = config.detectors.planes[channel.plane];
    if (analysis && (plane.detector != analysisDetector || (analysisDetector != "REFC" && plane.layer != 0) ||
                     (analysisDetector == "MRPC" && plane.module != 0) ||
                     (analysisDetector == "SC" && (plane.module < 0 || plane.module > 1)))) continue;
    const auto fem = analysis ? std::uint32_t{0} : channel.femId;
    groups[{fem, channel.plane, channel.segment / 8, channel.side}][channel.segment % 8] = hist;
    if (analysis) sourceFolders[hist] = "Channels/" + modules::FemLabel(channel.femId) + "/" + leaf;
  }
  for (const auto& [key, histograms] : groups) {
    const auto [fem, planeIndex, block, side] = key;
    const auto& plane = config.detectors.planes[planeIndex];
    const bool mrpc = plane.detector == "MRPC" && plane.module == 0 && plane.layer == 0;
    std::string name = mrpc ? "MRPC" + std::to_string(block) : E88Module::DisplayFolder(plane);
    std::replace(name.begin(), name.end(), '/', '_');
    if (plane.nSides == 2) name += side == 0 ? "_U" : "_D";
    else if (plane.nSides > 2) name += "_side" + std::to_string(side);
    if (!mrpc && plane.nSegments > 8) {
      std::ostringstream range;
      range << "_seg" << std::setfill('0') << std::setw(2) << block * 8 << "_"
            << std::setw(2) << std::min(block * 8 + 7, plane.nSegments - 1);
      name += range.str();
    }
    const bool scReference = leaf == "leading_minus_sc1_pair" || leaf == "leading_minus_sc2_pair";
    const std::string folder = analysis ?
        "DAQ/analysis/" + analysisDetector + "/" + (scReference ? "leading_minus_sc_pair/" : "") + leaf :
        "Channels/" + modules::FemLabel(fem) + "/" + leaf;
    const bool overviewFirst = !analysis && (scReference || leaf == "t1_minus_leading");
    auto* canvas = registry.BookCanvas(folder, name, name, overviewFirst);
    std::vector<std::string> padSources(8);
    canvas->Divide(4, 2);
    for (int slot = 0; slot < 8; ++slot) {
      auto* hist = histograms[slot];
      if (!hist) continue;
      auto* pad = canvas->cd(slot + 1);
      if (analysis) padSources[slot] = sourceFolders.at(hist);
      hist->SetStats(false);
      pad->SetLeftMargin(0.16);
      pad->SetBottomMargin(0.14);
      hist->GetYaxis()->SetTitleOffset(2.0);
      hist->GetYaxis()->CenterTitle();
      if (hist->GetDimension() == 2) pad->SetRightMargin(0.16);
      hist->Draw(hist->GetDimension() == 2 ? "COLZ" : "HIST");
      const auto overlay = overlayByHistogram.find(hist);
      if (overlay != overlayByHistogram.end()) overlay->second->Draw("HIST SAME");
    }
    if (analysis) registry.SetCanvasHistogramFolders(canvas, padSources);
  }
}

void BookRefcMrpcCanvases(monitor::HistRegistry& registry, const E88Config& config,
                          int mrpcGroup, const std::string& leaf, const ChannelHistograms& channels,
                          const ChannelHistograms& overlays, const std::string& analysisFolder = {}) {
  TVirtualPad::TContext context;
  const bool analysis = !analysisFolder.empty();
  std::map<std::uint32_t, std::array<TH1*, 4>> groups;
  std::multimap<TH1*, TH1*> overlaysByHistogram;
  std::map<TH1*, std::string> sourceFolders;
  for (const auto& [index, hist] : channels) {
    const auto& channel = config.channels.channels[index];
    const auto& plane = config.detectors.planes[channel.plane];
    groups[analysis ? std::uint32_t{0} : channel.femId][2 * plane.layer + channel.side] = hist;
    sourceFolders[hist] = "Channels/" + modules::FemLabel(channel.femId) + "/" + leaf;
    for (const auto& [overlayIndex, overlay] : overlays)
      if (index == overlayIndex) overlaysByHistogram.emplace(hist, overlay);
  }
  for (const auto& [fem, histograms] : groups) {
    const std::string folder = analysis ? analysisFolder : "Channels/" + modules::FemLabel(fem) + "/" + leaf;
    const std::string name = "REFC" + std::to_string(mrpcGroup);
    auto* canvas = registry.BookCanvas(folder, name, name, !analysis);
    canvas->Divide(2, 2);
    std::vector<std::string> sources(4);
    for (int slot = 0; slot < 4; ++slot) {
      auto* hist = histograms[slot];
      if (!hist) continue;
      auto* pad = canvas->cd(slot + 1);
      sources[slot] = sourceFolders.at(hist);
      hist->SetStats(false);
      pad->SetLeftMargin(0.16);
      pad->SetBottomMargin(0.14);
      hist->GetYaxis()->SetTitleOffset(2.0);
      hist->GetYaxis()->CenterTitle();
      hist->Draw("HIST");
      const auto [first, last] = overlaysByHistogram.equal_range(hist);
      for (auto overlay = first; overlay != last; ++overlay)
        overlay->second->Draw("HIST SAME");
    }
    if (analysis) registry.SetCanvasHistogramFolders(canvas, sources);
  }
}

}  // namespace

bool T1LeadingOptions::Validate(std::string& error) const {
  for (const auto& range : {std::make_pair(scMinNs, scMaxNs), std::make_pair(mrpcMinNs, mrpcMaxNs)}) {
    const double bins = (range.second - range.first) / binNs;
    if (!std::isfinite(range.first) || !std::isfinite(range.second) || !std::isfinite(binNs) || binNs <= 0 ||
        range.first >= range.second || std::fabs(range.first) >= kFrameNs || std::fabs(range.second) >= kFrameNs ||
        !std::isfinite(bins) || bins < 1 || bins > 20000 || std::fabs(bins - std::round(bins)) > 1e-8) {
      error = "T1 leading ranges must be finite and increasing with absolute limits below 524288 ns; "
              "bin width must be positive and divide each range into 1 to 20000 bins";
      return false;
    }
  }
  return true;
}

std::string T1LeadingOptions::Text() const {
  std::ostringstream os;
  os << std::setprecision(17)
     << "quantity T1 - leading time in ns\n"
     << "selection all combinations with min inclusive and max exclusive\n"
     << "timing_edge 0x0B for detectors and T1\n"
     << "sc_range_ns " << scMinNs << " " << scMaxNs << "\n"
     << "refc_range_uses mrpc_range_ns\n"
     << "ac_range_uses mrpc_range_ns\n"
     << "mrpc_range_ns " << mrpcMinNs << " " << mrpcMaxNs << "\n"
     << "bin_ns " << binNs << "\n"
     << "cross_tf contiguous aligned heartbeat coverage only\n";
  return os.str();
}

std::string E88Module::DisplayFolder(const Plane& p) {
  // Names of the E88 detector definition (module and layer as in the cable assignment table).
  if (p.detector == "SC" && p.layer == 0) return "SC" + std::to_string(p.module + 1);  // SC1 upper, SC2 lower
  if (p.detector == "MRPC" && p.module == 0 && p.layer == 0) return "MRPC";
  if (p.detector == "AC" && p.module == 0 && p.layer == 0) return "AC/SUM";
  if (p.detector == "AC" && p.module == 0 && p.layer == 1) return "AC/SUM_QTC";
  if (p.detector == "AC" && p.module > 0 && p.layer == 0) return "AC/AC" + std::to_string(p.module) + "_CH";
  if (p.detector == "REFC" && p.module == 0) return "REFC/layer" + std::to_string(p.layer);
  if (p.detector == "TRIG" && p.module == 0 && p.layer == 0) return "TRIG";
  return p.Label();
}

std::pair<double, double> E88Module::TimeWindow(const Settings& settings, const Plane& plane) {
  std::string folder = DisplayFolder(plane);
  std::replace(folder.begin(), folder.end(), '/', '_');
  const std::string key = settings.Has("window." + folder) ? "window." + folder : "window." + plane.detector;
  return {settings.Number(key, 0, -200), settings.Number(key, 1, 200)};
}

void E88Config::ApplySettings() {
  tdcLsbNs = settings.Number("tdc_lsb_ns", 0, tdcLsbNs);
  b2ttDataType = static_cast<int>(settings.Integer("b2tt_data_type", 0, b2ttDataType));
  scPairWindowNs = settings.Number("sc_pair_window", 0, scPairWindowNs);
  mrpcPairWindowNs = settings.Number("mrpc_pair_window", 0, mrpcPairWindowNs);
  t1SearchNs[0] = settings.Number("t1_search", 0, t1SearchNs[0]);
  t1SearchNs[1] = settings.Number("t1_search", 1, t1SearchNs[1]);
  b2ttSearchNs[0] = settings.Number("b2tt_search", 0, b2ttSearchNs[0]);
  b2ttSearchNs[1] = settings.Number("b2tt_search", 1, b2ttSearchNs[1]);
}

E88Module::E88Module(E88Config config) : fConfig(std::move(config)) {
  std::string error;
  if (!fConfig.t1Leading.Validate(error)) throw std::invalid_argument(error);
  auto matrixWindow = [&](const char* key, double* range) {
    const auto* values = fConfig.settings.Get(key);
    if (values && values->size() != 2) throw std::invalid_argument(std::string(key) + " requires two limits in ns");
    for (int i = 0; i < 2; ++i)
      range[i] = values ? fConfig.settings.Number(key, i, std::numeric_limits<double>::quiet_NaN()) : fConfig.t1SearchNs[i];
    if (!std::isfinite(range[0]) || !std::isfinite(range[1]) || range[0] >= range[1] ||
        std::fabs(range[0]) >= kFrameNs || std::fabs(range[1]) >= kFrameNs)
      throw std::invalid_argument(std::string(key) + " requires finite increasing limits with absolute values below 524288 ns");
  };
  matrixWindow("matrix_t1_sc", fMatrixScWindow);
  matrixWindow("matrix_t1_mrpc", fMatrixMrpcWindow);
  const auto& planes = fConfig.detectors.planes;
  fPlanes.resize(planes.size());
  fPlaneOffset.assign(planes.size(), 0);
  for (std::size_t i = 0; i < planes.size(); ++i) {
    if (planes[i].nSides == 2 && planes[i].detector == "SC") {
      fPlaneOffset[i] = fNumScCounters;
      fNumScCounters += planes[i].nSegments;
    } else if (planes[i].nSides == 2 && planes[i].detector == "MRPC") {
      fPlaneOffset[i] = fNumMrpcCounters;
      fNumMrpcCounters += planes[i].nSegments;
    }
    auto& s = fPlanes[i];
    s.sideCount = planes[i].nSides;
    s.hits.resize(static_cast<std::size_t>(planes[i].nSegments * planes[i].nSides));
    if (planes[i].nSides == 2 && planes[i].detector == "SC") s.pairWindow = fConfig.scPairWindowNs;
    if (planes[i].nSides == 2 && planes[i].detector == "MRPC") s.pairWindow = fConfig.mrpcPairWindowNs;
  }
  fScCounterKeys.resize(fNumScCounters);
  fScCounterModules.assign(fNumScCounters, -1);
  for (std::size_t i = 0; i < planes.size(); ++i) {
    const auto& plane = planes[i];
    if (plane.detector != "SC" || plane.nSides != 2) continue;
    for (int seg = 0; seg < plane.nSegments; ++seg) {
      fScCounterKeys[fPlaneOffset[i] + seg] = {plane.module, plane.layer, seg};
      if (plane.layer == 0 && plane.module >= 0 && plane.module < 2)
        fScCounterModules[fPlaneOffset[i] + seg] = plane.module;
    }
  }
  fMatrixScClusters.assign(fNumScCounters, -1);
  fMatrixMrpcClusters.assign(fNumMrpcCounters, -1);
  fRefcMrpcCounterSegments.assign(fNumMrpcCounters, -1);
  for (std::size_t i = 0; i < planes.size(); ++i) {
    const auto& p = planes[i];
    if (p.nSides != 2 || p.layer != 0) continue;
    if (p.detector == "SC" && p.module >= 0 && p.module < 2) {
      for (int seg = 0; seg < std::min(p.nSegments, 43); ++seg)
        fMatrixScClusters[fPlaneOffset[i] + seg] = seg / 2;
    } else if (p.detector == "MRPC" && p.module == 0) {
      for (int seg = 0; seg < std::min(p.nSegments, 24); ++seg) {
        fMatrixMrpcClusters[fPlaneOffset[i] + seg] = seg / 2;
        fRefcMrpcCounterSegments[fPlaneOffset[i] + seg] = seg;
      }
    }
  }
  for (std::size_t i = 0; i < fConfig.channels.channels.size(); ++i) {
    const auto& channel = fConfig.channels.channels[i];
    if (channel.name == "SC-OR") fScOr = static_cast<int>(i);
    if (channel.name == "MRPC-OR") fMrpcOr = static_cast<int>(i);
    if (channel.name == "T1") fT1 = static_cast<int>(i);
    const auto& detector = planes[channel.plane].detector;
    const auto& plane = planes[channel.plane];
    if (plane.nSides == 2 && (detector == "SC" || detector == "MRPC"))
      fScSelectionFems.push_back(channel.femId);
    if (plane.nSides == 2 && plane.layer == 0 &&
        ((detector == "SC" && plane.module >= 0 && plane.module < 2 && channel.segment < 43) ||
         (detector == "MRPC" && plane.module == 0 && channel.segment < 24)))
      fMatrixFems.push_back(channel.femId);
    if (detector == "SC" || detector == "MRPC" || detector == "REFC" || detector == "AC") {
      LeadingChannel state;
      state.mapIndex = i;
      fLeadingChannels.push_back(std::move(state));
      fLeadingFrames.emplace(channel.femId, LeadingFrames{});
    }
  }
  std::sort(fLeadingChannels.begin(), fLeadingChannels.end(), [this](const LeadingChannel& a, const LeadingChannel& b) {
    const auto& left = fConfig.channels.channels[a.mapIndex];
    const auto& right = fConfig.channels.channels[b.mapIndex];
    if (left.femId != right.femId) return left.femId < right.femId;
    return left.channel < right.channel;
  });
  for (const auto& state : fLeadingChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const auto& plane = planes[channel.plane];
    if (plane.detector == "REFC" && plane.module == 0 && plane.nSides == 2 &&
        plane.layer >= 0 && plane.layer < 2 && channel.segment >= 0 && channel.segment < 3)
      fRefcMrpcChannels.push_back({state.mapIndex, channel.segment});
    if (planes[channel.plane].detector == "MRPC" || planes[channel.plane].detector == "REFC" ||
        planes[channel.plane].detector == "AC") {
      DetectorScChannel detector;
      detector.mapIndex = state.mapIndex;
      fDetectorScChannels.push_back(detector);
    }
  }
  if (fT1 >= 0) fLeadingFrames.emplace(fConfig.channels.channels[fT1].femId, LeadingFrames{});
  std::sort(fScSelectionFems.begin(), fScSelectionFems.end());
  fScSelectionFems.erase(std::unique(fScSelectionFems.begin(), fScSelectionFems.end()), fScSelectionFems.end());
  fCoincidenceFems = fMatrixFems;
  std::sort(fCoincidenceFems.begin(), fCoincidenceFems.end());
  fCoincidenceFems.erase(std::unique(fCoincidenceFems.begin(), fCoincidenceFems.end()), fCoincidenceFems.end());
  if (fT1 >= 0) fMatrixFems.push_back(fConfig.channels.channels[fT1].femId);
  std::sort(fMatrixFems.begin(), fMatrixFems.end());
  fMatrixFems.erase(std::unique(fMatrixFems.begin(), fMatrixFems.end()), fMatrixFems.end());
  fChannelHits.assign(fConfig.channels.channels.size(), 0);
}

void E88Module::Book(monitor::HistRegistry& r) {
  fRegistry = &r;
  ChannelHistograms t1Histograms, totHistograms, selectedT1Histograms, selectedTotHistograms;
  fChannelTot.assign(fConfig.channels.channels.size(), nullptr);
  fSelectedLeading.assign(fConfig.channels.channels.size(), nullptr);
  fSelectedTot.assign(fConfig.channels.channels.size(), nullptr);
  auto bookTimingOverlay = [&](const std::string& folder, TH1D* hist, const char* suffix, Color_t color) {
    auto* overlay = r.Book1D(folder, std::string(hist->GetName()) + suffix, hist->GetTitle(), hist->GetNbinsX(),
                             hist->GetXaxis()->GetXmin(), hist->GetXaxis()->GetXmax());
    overlay->GetXaxis()->SetTitle(hist->GetXaxis()->GetTitle());
    overlay->GetYaxis()->SetTitle(hist->GetYaxis()->GetTitle());
    overlay->SetStats(false);
    overlay->SetLineColor(color);
    overlay->SetLineWidth(2);
    return overlay;
  };
  auto bookSelected = [&](const std::string& folder, TH1D* hist, TH1D* strip4 = nullptr) {
    const std::string name = hist->GetName();
    auto* selected = bookTimingOverlay(folder, hist, "_t1", kRed);
    hist->SetStats(false);
    hist->SetLineColor(kBlack);
    hist->SetMinimum(0);
    TVirtualPad::TContext context;
    auto* canvas = r.BookCanvas(folder, name + "_overlay", hist->GetTitle());
    canvas->cd();
    canvas->SetLeftMargin(0.16);
    canvas->SetBottomMargin(0.14);
    hist->Draw("HIST");
    selected->Draw("HIST SAME");
    if (strip4) strip4->Draw("HIST SAME");
    return selected;
  };
  std::map<std::pair<std::uint32_t, int>, std::size_t> ordered;
  for (std::size_t i = 0; i < fConfig.channels.channels.size(); ++i) {
    const auto& channel = fConfig.channels.channels[i];
    ordered[{channel.femId, channel.channel}] = i;
  }
  for (const auto& entry : ordered) {
    const auto index = entry.second;
    const auto& channel = fConfig.channels.channels[index];
    const std::string name = ChannelName(channel.channel);
    const std::string folder = "Channels/" + modules::FemLabel(channel.femId) + "/tot_channels";
    auto* hist = r.Book1D(folder, name, name + " " + channel.name + ";ToT [ns];pulses", 240, -10, 50);
    hist->SetStats(false);
    fChannelTot[index] = hist;
    totHistograms.emplace_back(index, hist);
    const auto& detector = fConfig.detectors.planes[channel.plane].detector;
    if (detector == "SC" || detector == "MRPC") {
      fSelectedTot[index] = bookSelected(folder, hist);
      selectedTotHistograms.emplace_back(index, fSelectedTot[index]);
    }
  }

  for (auto& state : fLeadingChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const auto& plane = fConfig.detectors.planes[channel.plane];
    const auto& options = fConfig.t1Leading;
    const bool sc = plane.detector == "SC";
    const double lo = sc ? options.scMinNs : options.mrpcMinNs;
    const double hi = sc ? options.scMaxNs : options.mrpcMaxNs;
    const std::string name = ChannelName(channel.channel);
    const std::string folder = "Channels/" + modules::FemLabel(channel.femId);
    const std::string title = name + " " + channel.name + ";"
                              "T1 - leading time [ns];combinations";
    const int bins = static_cast<int>(std::lround((hi - lo) / options.binNs));
    state.hist = r.Book1D(folder + "/t1_minus_leading", name, title, bins, lo, hi);
    t1Histograms.emplace_back(state.mapIndex, state.hist);
    if (sc || plane.detector == "MRPC") {
      fSelectedLeading[state.mapIndex] = bookSelected(folder + "/t1_minus_leading", state.hist);
      selectedT1Histograms.emplace_back(state.mapIndex, fSelectedLeading[state.mapIndex]);
    }
  }
  BookChannelCanvases(r, fConfig, "t1_minus_leading", t1Histograms, selectedT1Histograms);
  BookChannelCanvases(r, fConfig, "tot_channels", totHistograms, selectedTotHistograms);
  BookChannelCanvases(r, fConfig, "t1_minus_leading", t1Histograms, selectedT1Histograms, "MRPC");
  BookChannelCanvases(r, fConfig, "tot_channels", totHistograms, selectedTotHistograms, "MRPC");
  BookChannelCanvases(r, fConfig, "t1_minus_leading", t1Histograms, selectedT1Histograms, "SC");
  BookChannelCanvases(r, fConfig, "tot_channels", totHistograms, selectedTotHistograms, "SC");
  BookChannelCanvases(r, fConfig, "t1_minus_leading", t1Histograms, selectedT1Histograms, "REFC");
  BookChannelCanvases(r, fConfig, "tot_channels", totHistograms, selectedTotHistograms, "REFC");
  const auto& planes = fConfig.detectors.planes;
  for (std::size_t i = 0; i < planes.size(); ++i) {
    const auto& p = planes[i];
    auto& s = fPlanes[i];
    const std::string name = DisplayFolder(p);
    const std::string folder = "E88/" + name;
    const std::string L = name;
    const bool twoSided = p.nSides == 2;
    s.hitPattern = r.Book2D(folder, "hit_pattern", L + " leading edges;segment;", p.nSegments, 0, p.nSegments, p.nSides,
                            0, p.nSides);
    if (twoSided) {
      // Down at the bottom, up at the top, as the counters stand.
      s.hitPattern->GetYaxis()->SetBinLabel(1, "down");
      s.hitPattern->GetYaxis()->SetBinLabel(2, "up");
    }
    const auto [lo, hi] = TimeWindow(fConfig.settings, p);
    const int bins = std::max(50, std::min(2000, static_cast<int>(std::lround(hi - lo))));
    // One histogram per side (up and down for two-ended planes), binned by segment and labelled with the channel
    // names: only channels of the channel map are shown, hits as they are before any coincidence.
    s.sideHits.clear();
    s.tot.clear();
    s.dtOrigin.clear();
    for (int side = 0; side < p.nSides; ++side) {
      const std::string sideName = SideName(p.nSides, side);
      const std::string suffix = twoSided ? "_" + sideName : "";
      const std::string what = twoSided ? " " + sideName : "";
      TH1D* h = r.Book1D(folder, "hits" + suffix, L + what + " leading edges, no coincidence;;hits", p.nSegments, 0,
                         p.nSegments);
      TH2D* t = r.Book2D(folder, "tot" + suffix, L + what + " ToT;;ToT [ns]", p.nSegments, 0, p.nSegments, 250, -10, 500);
      TH2D* d = r.Book2D(folder, "dt_sc_meantime" + suffix, L + what + " time - nearest SC mean time;;#Deltat [ns]",
                         p.nSegments, 0, p.nSegments, bins, lo, hi);
      for (TH1* x : {static_cast<TH1*>(h), static_cast<TH1*>(t), static_cast<TH1*>(d)}) {
        for (int seg = 0; seg < p.nSegments; ++seg) x->GetXaxis()->SetBinLabel(seg + 1, std::to_string(seg).c_str());
        for (const auto& c : fConfig.channels.channels) {
          if (c.plane == static_cast<int>(i) && c.side == side) x->GetXaxis()->SetBinLabel(c.segment + 1, c.name.c_str());
        }
      }
      s.sideHits.push_back(h);
      s.tot.push_back(t);
      s.dtOrigin.push_back(d);
    }
    if (s.pairWindow > 0) {
      s.pairs = r.Book1D(folder, "pairs", L + " two-ended coincidences;segment;pairs", p.nSegments, 0, p.nSegments);
      s.pairDt = r.Book2D(folder, "pair_dt", L + " t(up) - t(down);segment;#Deltat [ns]", p.nSegments, 0,
                          p.nSegments, 200, -s.pairWindow, s.pairWindow);
    }
    if (p.detector == "AC" && p.nSegments == 9 && p.nSides == 1) {
      s.grid = r.Book2D(folder, "grid", L + " leading edges;column;row", 3, 0, 3, 3, 0, 3);
    }
  }
  const std::string t = "E88/Trigger";
  fCounters = r.Book1D(t, "counts", "Trigger and B2TT counts;;count", kNumCounterBins, 0.5,
                       static_cast<double>(kNumCounterBins) + 0.5);
  const char* labels[kNumCounterBins] = {"T1",
                                         "B2TT trigger",
                                         "B2TT error",
                                         "B2TT status/run",
                                         "B2TT undecodable",
                                         "B2TT no E88 time",
                                         "T1 with record",
                                         "record with T1",
                                         "event id repeated",
                                         "event id skipped",
                                         "unmapped hits"};
  for (int i = 0; i < kNumCounterBins; ++i) fCounters->GetXaxis()->SetBinLabel(i + 1, labels[i]);
  fT1VsTime = r.Book1D(t, "t1_vs_time", "T1;run time [s];T1 / s", 600, 0, 600);
  r.MarkInstant(fT1VsTime);
  fT1VsTime->SetCanExtend(TH1::kXaxis);
  fB2ttVsTime = r.Book1D(t, "b2tt_vs_time", "B2TT trigger records;run time [s];records / s", 600, 0, 600);
  r.MarkInstant(fB2ttVsTime);
  fB2ttVsTime->SetCanExtend(TH1::kXaxis);
  const double* ts = fConfig.t1SearchNs;
  fT1MinusSc = r.Book1D("DAQ/analysis", "t1_minus_sc_meantime", "T1 - SC mean time;#Deltat [ns];candidates",
                        std::max(50, std::min(4000, static_cast<int>(std::lround(4 * (ts[1] - ts[0]))))), ts[0], ts[1]);
  const double* bs = fConfig.b2ttSearchNs;
  fB2ttMinusT1 = r.Book1D("DAQ/analysis", "b2tt_minus_t1", "B2TT record time - T1;#Deltat [ns];pairs",
                          std::max(50, std::min(4000, static_cast<int>(std::lround(bs[1] - bs[0])))), bs[0], bs[1]);
  fEventIdStep = r.Book1D(t, "event_id_step", "Event id step between B2TT records (same spill);step;records", 13,
                          -2.5, 10.5);

  // Selection of the SC and MRPC coincidence filter: an SC pair and an MRPC pair (each the mean time of the up and down of a
  // counter, the counters of a detector ORed) whose mean times differ by a value in the window e88sw_mrpc.
  const std::string sm = "DAQ/analysis";  // with the other checks of whether the selections can work
  {
    const double lo = fConfig.settings.Number("window.SC_MRPC", 0, -200), hi = fConfig.settings.Number("window.SC_MRPC", 1, 200);
    fMrpcMinusSc = r.Book1D(sm, "mrpc_minus_sc_pair", "MRPC pair - SC pair mean time;#Deltat [ns];pairs",
                            std::max(50, std::min(2000, static_cast<int>(std::lround(hi - lo)))), lo, hi);
    fScMrpcTf = r.Book1D(sm, "counts", "Time frames with an SC pair and an MRPC pair;;time frames", 3, 0.5, 3.5);
    fScMrpcTf->GetXaxis()->SetBinLabel(1, "time frames");
    fScMrpcTf->GetXaxis()->SetBinLabel(2, "SC pair and MRPC pair");
    fScMrpcTf->GetXaxis()->SetBinLabel(3, "coincidence (e88sw_mrpc)");
    fHaveScMrpcWindow = fConfig.settings.Has("e88sw_mrpc");
    if (fHaveScMrpcWindow) {
      fScMrpcWindow[0] = fConfig.settings.Number("e88sw_mrpc", 0, -50);
      fScMrpcWindow[1] = fConfig.settings.Number("e88sw_mrpc", 1, 50);
    }
  }

  for (auto& state : fDetectorScChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const std::string folder = "Channels/" + modules::FemLabel(channel.femId);
    const std::string name = ChannelName(channel.channel);
    const auto& plane = fConfig.detectors.planes[channel.plane];
    const auto range = plane.detector == "AC" ? TimeWindow(fConfig.settings, plane) :
        std::make_pair(fMrpcMinusSc->GetXaxis()->GetXmin(), fMrpcMinusSc->GetXaxis()->GetXmax());
    const double lo = range.first, hi = range.second;
    const int bins = plane.detector == "AC" ?
        std::max(50, std::min(2000, static_cast<int>(std::lround(hi - lo)))) : fMrpcMinusSc->GetNbinsX();
    for (int sc = 0; sc < 2; ++sc) {
      const std::string reference = "SC" + std::to_string(sc + 1) + " pair mean time";
      const std::string quantity = fConfig.detectors.planes[channel.plane].detector + " leading time - " + reference;
      const std::string path = "leading_minus_sc" + std::to_string(sc + 1) + "_pair";
      state.time[sc] = r.Book1D(folder + "/" + path, name, name + " " + channel.name + " " + quantity + ";" +
                               quantity + " [ns];combinations", bins, lo, hi);
      state.time[sc]->SetStats(false);
      if (plane.detector == "MRPC" || plane.detector == "REFC") {
        state.time[sc]->SetLineColor(kBlack);
        state.time[sc]->SetMinimum(0);
        state.t1Time[sc] = r.Book1D(folder + "/" + path, name + "_t1",
                                   name + " " + channel.name + " T1 matched;" + quantity + " [ns];combinations",
                                   bins, lo, hi);
        state.t1Time[sc]->SetStats(false);
        state.t1Time[sc]->SetLineColor(kRed);
        state.t1Time[sc]->SetLineWidth(2);
        TVirtualPad::TContext context;
        auto* canvas = r.BookCanvas(folder + "/" + path, name + "_overlay", state.time[sc]->GetTitle());
        canvas->cd();
        canvas->SetLeftMargin(0.16);
        canvas->SetBottomMargin(0.14);
        state.time[sc]->Draw("HIST");
        state.t1Time[sc]->Draw("HIST SAME");
      }
    }
  }

  for (int sc = 0; sc < 2; ++sc) {
    ChannelHistograms times, overlays;
    for (const auto& state : fDetectorScChannels) {
      times.emplace_back(state.mapIndex, state.time[sc]);
      if (state.t1Time[sc]) overlays.emplace_back(state.mapIndex, state.t1Time[sc]);
    }
    const std::string leaf = "leading_minus_sc" + std::to_string(sc + 1) + "_pair";
    BookChannelCanvases(r, fConfig, leaf, times, overlays);
    BookChannelCanvases(r, fConfig, leaf, times, overlays, "MRPC");
    BookChannelCanvases(r, fConfig, leaf, times, overlays, "REFC");
  }

  const std::string multiplicityLeaf = "mrpc_strip_multiplicity";
  std::array<ChannelHistograms, 3> refcMrpcHistograms, refcMrpcOverlays;
  std::array<ChannelHistograms, 3> refcMrpcMultiplicity, refcMrpcMultiplicityOverlays;
  for (auto& state : fRefcMrpcChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const std::string name = ChannelName(channel.channel);
    const std::string leaf = "leading_minus_mrpc" + std::to_string(state.group) + "_pair";
    const std::string folder = "Channels/" + modules::FemLabel(channel.femId) + "/" + leaf;
    const std::string quantity = "REFC leading time - MRPC" + std::to_string(state.group) + " pair mean time";
    state.time = r.Book1D(folder, name, name + " " + channel.name + ";" + quantity + " [ns];combinations",
                          fMrpcMinusSc->GetNbinsX(), fMrpcMinusSc->GetXaxis()->GetXmin(),
                          fMrpcMinusSc->GetXaxis()->GetXmax());
    state.strip4Time = bookTimingOverlay(folder, state.time, "_strip4", kBlue);
    state.strip4Time->SetLineStyle(2);
    state.t1Time = bookSelected(folder, state.time, state.strip4Time);
    refcMrpcHistograms[state.group].emplace_back(state.mapIndex, state.time);
    refcMrpcOverlays[state.group].emplace_back(state.mapIndex, state.t1Time);
    refcMrpcOverlays[state.group].emplace_back(state.mapIndex, state.strip4Time);
    const std::string multiplicityFolder = "Channels/" + modules::FemLabel(channel.femId) + "/" + multiplicityLeaf;
    state.stripMultiplicity = r.Book1D(multiplicityFolder, name,
        name + " " + channel.name + ";MRPC strip ID;combinations",
        kMrpcStripsPerGroup, -0.5, kMrpcStripsPerGroup - 0.5);
    state.t1StripMultiplicity = bookSelected(multiplicityFolder, state.stripMultiplicity);
    for (int strip = 0; strip < kMrpcStripsPerGroup; ++strip) {
      const auto label = std::to_string(strip);
      state.stripMultiplicity->GetXaxis()->SetBinLabel(strip + 1, label.c_str());
      state.t1StripMultiplicity->GetXaxis()->SetBinLabel(strip + 1, label.c_str());
    }
    refcMrpcMultiplicity[state.group].emplace_back(state.mapIndex, state.stripMultiplicity);
    refcMrpcMultiplicityOverlays[state.group].emplace_back(state.mapIndex, state.t1StripMultiplicity);
  }
  for (int group = 0; group < 3; ++group) {
    const std::string leaf = "leading_minus_mrpc" + std::to_string(group) + "_pair";
    BookRefcMrpcCanvases(r, fConfig, group, leaf, refcMrpcHistograms[group], refcMrpcOverlays[group]);
    BookRefcMrpcCanvases(r, fConfig, group, leaf, refcMrpcHistograms[group], refcMrpcOverlays[group],
                        "DAQ/analysis/REFC/leading_minus_mrpc_pair/" + leaf);
    BookRefcMrpcCanvases(r, fConfig, group, multiplicityLeaf, refcMrpcMultiplicity[group],
                        refcMrpcMultiplicityOverlays[group], "DAQ/analysis/REFC/" + multiplicityLeaf);
  }

  // Selection of the SC coincidence filter: a time frame with an up/down pair in any SC segment.
  const std::string f = "E88/SC pair TF";
  fScPairTf = r.Book1D(f, "counts", "Time frames with an SC up/down pair;;time frames", 2, 0.5, 2.5);
  fScPairTf->GetXaxis()->SetBinLabel(1, "time frames");
  fScPairTf->GetXaxis()->SetBinLabel(2, "with SC pair");
  fScPairTfFraction = r.Book1D(f, "fraction_vs_time", "Fraction of time frames with an SC up/down pair;run time [s];fraction",
                               600, 0, 600);
  r.MarkInstant(fScPairTfFraction);
  fScPairTfFraction->SetCanExtend(TH1::kXaxis);

  // Whether the noise lets the selections work. Settings analysis_signal and analysis_sideband (ns, relative to the SC pair time).
  const std::string a = "DAQ/analysis";
  fSignalNs[0] = fConfig.settings.Number("analysis_signal", 0, fSignalNs[0]);
  fSignalNs[1] = fConfig.settings.Number("analysis_signal", 1, fSignalNs[1]);
  fSidebandNs[0] = fConfig.settings.Number("analysis_sideband", 0, fSidebandNs[0]);
  fSidebandNs[1] = fConfig.settings.Number("analysis_sideband", 1, fSidebandNs[1]);
  fScPairsPerTf = r.Book1D(a, "sc_pairs_per_tf", "SC up/down pairs per time frame;log_{10}(pairs + 1);time frames", 60, 0, 4);
  fMrpcPairsPerTf = r.Book1D(a, "mrpc_pairs_per_tf", "MRPC up/down pairs per time frame;log_{10}(pairs + 1);time frames", 60, 0, 4);
  fPassVsWindow = r.Book1D(a, "pass_fraction_vs_window",
                           "Time frames with an SC pair and an MRPC pair within the window;|t(MRPC pair) - t(SC pair)| window [ns];fraction", kNumPassWindows, 0,
                           kNumPassWindows);
  for (int i = 0; i < kNumPassWindows; ++i) fPassVsWindow->GetXaxis()->SetBinLabel(i + 1, ("#pm" + std::to_string(static_cast<int>(kPassWindowsNs[i])) + " ns").c_str());
  fPassVsWindow->SetMinimum(0);
  fPassVsWindow->SetMaximum(1.05);
  fPassVsTime = r.Book1D(a, "pass_fraction_vs_time", "Fraction of time frames kept by the SC and MRPC coincidence;run time [s];fraction", 600, 0, 600);
  r.MarkInstant(fPassVsTime);
  fPassVsTime->SetCanExtend(TH1::kXaxis);
  fScOrVsTime = r.Book1D(a, "sc_or_vs_time", "SC-OR leading edges;run time [s];edges / s", 600, 0, 600);
  r.MarkInstant(fScOrVsTime);
  fScOrVsTime->SetCanExtend(TH1::kXaxis);
  fMrpcOrVsTime = r.Book1D(a, "mrpc_or_vs_time", "MRPC-OR leading edges;run time [s];edges / s", 600, 0, 600);
  r.MarkInstant(fMrpcOrVsTime);
  fMrpcOrVsTime->SetCanExtend(TH1::kXaxis);
  fT1TfFraction = r.Book1D(a, "t1_tf_fraction_vs_time", "Fraction of time frames with a T1;run time [s];fraction", 600, 0, 600);
  r.MarkInstant(fT1TfFraction);
  fT1TfFraction->SetCanExtend(TH1::kXaxis);
  fExcessVsTime = r.Book1D(a, "excess_vs_time", "Pairs in the signal window above the sidebands;run time [s];pairs / s", 600, 0, 600);
  r.MarkInstant(fExcessVsTime);
  fExcessVsTime->SetCanExtend(TH1::kXaxis);
  fSignificanceVsTime = r.Book1D(a, "significance_vs_time", "Significance of the excess so far;run time [s];#sigma", 600, 0, 600);
  r.MarkInstant(fSignificanceVsTime);
  fSignificanceVsTime->SetCanExtend(TH1::kXaxis);
  fExcessSummary = r.Book1D(a, "excess_summary", "MRPC pair - SC pair: signal window and sidebands;;pairs", 3, 0.5, 3.5);
  fExcessSummary->GetXaxis()->SetBinLabel(1, "signal window");
  fExcessSummary->GetXaxis()->SetBinLabel(2, "sidebands (scaled)");
  fExcessSummary->GetXaxis()->SetBinLabel(3, "excess");

  // SC counter against MRPC strip for the pairs of the signal window (and the scaled sidebands): the pattern to compare with the
  // acceptance of the matrix trigger. The SC axis runs over the segments of the SC planes one after the other (SC1 first), the MRPC
  // axis over the segments of the MRPC planes (plate * 8 + strip).
  if (fNumScCounters > 0 && fNumMrpcCounters > 0) {
    const std::string sig = "t(MRPC pair) - t(SC pair) in [" + std::to_string(static_cast<int>(fSignalNs[0])) + ", " +
                            std::to_string(static_cast<int>(fSignalNs[1])) + "] ns";
    const std::string axes = ";SC counter (SC1, then SC2);MRPC strip (plate * 8 + strip)";
    auto book = [&](const char* name, const std::string& title) {
      return r.Book2D(a, name, (title + axes).c_str(), fNumScCounters, 0, fNumScCounters, fNumMrpcCounters, 0, fNumMrpcCounters);
    };
    fCorrSignal = book("sc_mrpc_correlation", "SC and MRPC pairs, " + sig);
    fCorrSideband = book("sc_mrpc_correlation_sideband", "SC and MRPC pairs in the sidebands, scaled to the signal window");
    fCorrExcess = book("sc_mrpc_correlation_excess", "SC and MRPC pairs: signal window minus scaled sidebands");
    fNoisyFactor = fConfig.settings.Number("analysis_noisy_factor", 0, fNoisyFactor);
    fCorrSignalQuiet = book("sc_mrpc_correlation_quiet", "SC and MRPC pairs, signal window, without noisy MRPC strips");
    fCorrExcessQuiet = book("sc_mrpc_correlation_excess_quiet", "SC and MRPC pairs: signal window minus scaled sidebands, without noisy MRPC strips");
    fT1ClusterMatrix = r.Book2D(a, "t1_sc_mrpc_cluster", ";SC cluster;MRPC cluster;T1 counts",
                                22, -0.5, 21.5, 12, -0.5, 11.5);
    fT1ClusterMatrix->SetStats(false);
    fT1ClusterMatrix->SetOption("COLZ");
    fScMrpcClusterMatrix = r.Book2D(a, "sc_mrpc_cluster_100ns", ";SC cluster;MRPC cluster;Coincidence windows",
                                    22, -0.5, 21.5, 12, -0.5, 11.5);
    fScMrpcClusterMatrix->SetStats(false);
    fScMrpcClusterMatrix->SetOption("COLZ");
    fT1TightClusterMatrix = r.Book2D(a, "t1_sc_mrpc_cluster_tight", ";SC cluster;MRPC cluster;T1 counts",
                                     22, -0.5, 21.5, 12, -0.5, 11.5);
    fT1TightClusterMatrix->SetStats(false);
    fT1TightClusterMatrix->SetOption("COLZ");
  }

  // Records of the B2TT receiver.
  const std::string b = "DAQ/B2TT";
  fB2ttTypes = r.Book1D(b, "record_types", "B2TT records by type;;records", 5, 0.5, 5.5);
  const char* types[] = {"trigger", "status", "run marker", "error", "undecodable"};
  for (int i = 0; i < 5; ++i) fB2ttTypes->GetXaxis()->SetBinLabel(i + 1, types[i]);
  fB2ttTriggerType = r.Book1D(b, "trigger_type", "Trigger type (trigger and error records);trigger type;records", 16, -0.5, 15.5);
  fB2ttEventKind = r.Book1D(b, "event_kind", "Event kind (trigger and error records);event kind;records", 16, -0.5, 15.5);
  fB2ttFlags = r.Book1D(b, "flags", "Flags of trigger and error records;;records", 8, 0.5, 8.5);
  const char* flags[] = {"records", "source internal", "has id", "has time", "time stamp valid", "E88 time valid (v2)",
                         "synchronized (v2)", "standalone (v2)"};
  for (int i = 0; i < 8; ++i) fB2ttFlags->GetXaxis()->SetBinLabel(i + 1, flags[i]);
  fB2ttSequenceStep = r.Book1D(b, "sequence_step", "Local sequence step between records (1: none lost);step;records", 13,
                               -2.5, 10.5);
  fB2ttSpillVsTime = r.Book1D(b, "spill_id_vs_time", "Spill id of the last trigger record;run time [s];spill id", 600, 0, 600);
  r.MarkInstant(fB2ttSpillVsTime);
  fB2ttSpillVsTime->SetCanExtend(TH1::kXaxis);
  fB2ttPerSpill = r.Book1D(b, "triggers_per_spill", "Trigger records per spill (spills seen completely);records;spills",
                           200, 0, 2000);
  fB2ttResyncVsTime = r.Book1D(b, "resync_count_vs_time", "Resynchronisation count (v2);run time [s];resync count", 600, 0,
                               600);
  r.MarkInstant(fB2ttResyncVsTime);
  fB2ttResyncVsTime->SetCanExtend(TH1::kXaxis);
  fB2ttErrorVsTime = r.Book1D(b, "errors_vs_time", "B2TT error records;run time [s];records / s", 600, 0, 600);
  r.MarkInstant(fB2ttErrorVsTime);
  fB2ttErrorVsTime->SetCanExtend(TH1::kXaxis);
  fB2ttInterval = r.Book1D(b, "trigger_interval", "Interval between trigger records (E88 time);log_{10}(#Deltat [ns]);records",
                           200, 0, 10);
  fB2ttFrameOffset = r.Book1D(b, "frame_offset",
                              "Heartbeat frame of the record - frame of the time frame (v2);#Deltaframe;records", 21, -10.5,
                              10.5);
  DrawMatrixBoundary();
}

void E88Module::DrawMatrixBoundary() {
  constexpr unsigned boundaryId = 0x4e444142;
  const auto segments = BoundarySegments(fConfig.matrixAcceptance);
  for (auto* hist : {fT1ClusterMatrix, fT1TightClusterMatrix, fScMrpcClusterMatrix}) {
    if (!hist) continue;
    auto* functions = hist->GetListOfFunctions();
    std::vector<TObject*> previous;
    TIter next(functions);
    while (auto* object = next())
      if (object->GetUniqueID() == boundaryId && dynamic_cast<TLine*>(object)) previous.push_back(object);
    for (auto* object : previous) {
      functions->Remove(object);
      delete object;
    }
    for (const auto& segment : segments) {
      auto* line = new TLine(segment[0], segment[1], segment[2], segment[3]);
      line->SetUniqueID(boundaryId);
      line->SetLineColor(kOrange + 7);
      line->SetLineWidth(2);
      functions->Add(line);
    }
  }
  if (!segments.empty() && fRegistry) fRegistry->RefreshCanvases();
}

void E88Module::BeginRun(const monitor::RunInfo&) {
  DrawMatrixBoundary();
  ClearT1Leading();
  ClearT1ClusterMatrix();
  ClearT1TightClusterMatrix();
  ClearScMrpcClusterMatrix();
  fPendingScAnalysis.reset();
  fScSelectionMrpcTail.clear();
  fLastAcceptedSc.reset();
  fScSelectionCanCarry = false;
  fScAnalysisFrames = 0;
  fCounts = Counts{};
  std::fill(fChannelHits.begin(), fChannelHits.end(), 0);
  fFemFrames.clear();
  fUnmapped.clear();
  fDead.clear();
  for (auto& s : fPlanes) s.pairsTotal = 0;
  fPendingT1.clear();
  fPendingRecords.clear();
  fT1Finalized = fRecordsFinalized = 0;
  fHaveEvent = false;
  fHaveFirstFrame = false;
  fFrameSpan = 0;
  fTimeFrames = 0;
  fTfPerSecond.clear();
  fScPairTfPerSecond.clear();
  fPassPerSecond.clear();
  fScOrPerSecond.clear();
  fMrpcOrPerSecond.clear();
  fT1TfPerSecond.clear();
  fSignalPerSecond.clear();
  fSidebandPerSecond.clear();
  std::fill(std::begin(fPassWindow), std::end(fPassWindow), 0);
  fSignalPairs = fSidebandPairs = 0;
  fHaveSequence = fHaveResync = fHaveRecordTime = fSpillComplete = false;
  fSpillTriggers = 0;
}

void E88Module::Process(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) {
  ++fTimeFrames;
  const std::uint32_t tfFrame = tf.header->timeFrameId & format::kFrameNumberMask;
  if (!fHaveFirstFrame) {
    fHaveFirstFrame = true;
    fPrevFrame = tfFrame;
  } else {
    fFrameSpan += format::FrameDistance(fPrevFrame, tfFrame);
    fPrevFrame = tfFrame;
  }
  fTfStartNs = static_cast<double>(fFrameSpan) * kFrameNs;
  if (!ctx.contiguous) {
    // Time frames were skipped (for example by a sampling input): sequences cannot be followed across the gap.
    fHaveEvent = false;
    fHaveSequence = false;
    fHaveRecordTime = false;
    fSpillComplete = false;
    FinalizePending(1e300);
  }
  for (auto& s : fPlanes) {
    for (auto& v : s.hits) v.clear();
  }
  fOrigins.clear();
  fOriginHits.clear();
  fMrpcPairs.clear();
  fOriginCounters.clear();
  fMrpcCounters.clear();
  fT1Times.clear();
  fRecordTimes.clear();
  for (auto& frames : fLeadingFrames) frames.second = LeadingFrames{};

  CollectFrame(tf, ctx);
  FillT1Leading(tf, ctx);

  // Two-ended coincidences; SC pairs give the time origins.
  const auto& planes = fConfig.detectors.planes;
  std::vector<char> used;
  std::vector<TightMrpcPair> tightMrpc;
  for (std::size_t pi = 0; pi < fPlanes.size(); ++pi) {
    auto& s = fPlanes[pi];
    if (s.pairWindow <= 0) continue;
    const bool isSc = planes[pi].detector == "SC";
    for (int seg = 0; seg < planes[pi].nSegments; ++seg) {
      auto& a = s.hits[seg * 2];
      auto& b = s.hits[seg * 2 + 1];
      if (a.empty() || b.empty()) continue;
      auto byTime = [](const Hit& x, const Hit& y) { return x.t < y.t; };
      std::sort(a.begin(), a.end(), byTime);
      std::sort(b.begin(), b.end(), byTime);
      used.assign(b.size(), 0);
      for (const auto& ha : a) {
        auto it = std::lower_bound(b.begin(), b.end(), ha.t - s.pairWindow,
                                   [](const Hit& h, double v) { return h.t < v; });
        int best = -1;
        double bestDt = 0;
        for (; it != b.end() && it->t <= ha.t + s.pairWindow; ++it) {
          const int j = static_cast<int>(it - b.begin());
          const double dt = ha.t - it->t;
          if (!used[j] && (best < 0 || std::fabs(dt) < std::fabs(bestDt))) {
            best = j;
            bestDt = dt;
          }
        }
        if (best < 0) continue;
        used[best] = 1;
        ++s.pairsTotal;
        s.pairs->Fill(seg);
        s.pairDt->Fill(seg, bestDt);
        if (isSc) {
          const double mean = 0.5 * (ha.t + b[best].t);
          fOrigins.push_back(mean);
          fOriginHits.push_back({ha, b[best]});
          fOriginCounters.push_back(fPlaneOffset[pi] + seg);
        } else if (planes[pi].detector == "MRPC") {
          fMrpcPairs.push_back(0.5 * (ha.t + b[best].t));
          fMrpcCounters.push_back(fPlaneOffset[pi] + seg);
          const int cluster = fMatrixMrpcClusters[fPlaneOffset[pi] + seg];
          if (cluster >= 0 && fT1 >= 0)
            tightMrpc.push_back({fTfStartNs + std::min(ha.t, b[best].t),
                                 fTfStartNs + std::max(ha.t, b[best].t), cluster});
        }
      }
    }
  }
  // Sort the pair times together with their counters.
  auto sortTogether = [this](std::vector<double>& times, std::vector<int>& counters, bool sc = false) {
    std::vector<std::size_t> order(times.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
      if (times[x] != times[y]) return times[x] < times[y];
      return sc ? fScCounterKeys[counters[x]] < fScCounterKeys[counters[y]] : counters[x] < counters[y];
    });
    std::vector<double> t(times.size());
    std::vector<int> c(times.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
      t[i] = times[order[i]];
      c[i] = counters[order[i]];
    }
    times.swap(t);
    counters.swap(c);
    if (sc) {
      std::vector<std::array<Hit, 2>> hits(order.size());
      for (std::size_t i = 0; i < order.size(); ++i) hits[i] = fOriginHits[order[i]];
      fOriginHits.swap(hits);
    }
  };
  sortTogether(fOrigins, fOriginCounters, true);
  sortTogether(fMrpcPairs, fMrpcCounters);
  std::sort(fT1Times.begin(), fT1Times.end());
  // T1 and B2TT records, matched across time frames in run time.
  for (double t1 : fT1Times) AddT1(fTfStartNs + t1);
  for (double tr : fRecordTimes) AddRecord(fTfStartNs + tr);
  FinalizePending(fTfStartNs - (fConfig.b2ttSearchNs[1] - fConfig.b2ttSearchNs[0]) - 2 * kFrameNs);

  ScAnalysisFrame frame;
  frame.header = *tf.header;
  frame.contiguous = ctx.contiguous;
  frame.start = fTfStartNs;
  frame.coverage = fLeadingFrames;
  if (!fScSelectionFems.empty()) {
    const auto& reference = fLeadingFrames.at(fScSelectionFems.front());
    frame.first = reference.first;
    frame.last = reference.last;
    frame.aligned = !format::IsIncomplete(*tf.header) && !format::IsTimeout(*tf.header) &&
                    reference.seen && reference.valid;
    for (auto fem : fScSelectionFems) {
      const auto& span = fLeadingFrames.at(fem);
      frame.aligned = frame.aligned && span.seen && span.valid &&
                      span.first == frame.first && span.last == frame.last;
    }
  }
  for (auto& plane : fPlanes) {
    frame.hits.emplace_back(plane.hits.size());
    plane.hits.swap(frame.hits.back());
  }
  frame.sc = std::move(fOrigins);
  frame.scCounters = std::move(fOriginCounters);
  frame.scHits = std::move(fOriginHits);
  frame.mrpc = std::move(fMrpcPairs);
  frame.mrpcCounters = std::move(fMrpcCounters);
  frame.t1 = std::move(fT1Times);
  frame.tightMrpc = std::move(tightMrpc);
  QueueScAnalysis(std::move(frame));
}

void E88Module::QueueScAnalysis(ScAnalysisFrame frame) {
  const bool linked = frame.aligned && frame.contiguous && fScSelectionCanCarry &&
                      frame.first == fScSelectionLastFrame + 1;
  if (fPendingScAnalysis) {
    std::vector<double> future;
    if (linked)
      for (double t : frame.mrpc) future.push_back(frame.start + t);
    auto pending = std::move(*fPendingScAnalysis);
    fPendingScAnalysis.reset();
    FinishScAnalysis(std::move(pending), future);
  }
  if (!linked) {
    fScSelectionMrpcTail.clear();
    fLastAcceptedSc.reset();
  }
  fScSelectionLastFrame = frame.last;
  fScSelectionCanCarry = frame.aligned;
  bool unresolved = false;
  if (frame.aligned) {
    std::vector<double> mrpc = fScSelectionMrpcTail;
    for (double t : frame.mrpc) mrpc.push_back(frame.start + t);
    std::sort(mrpc.begin(), mrpc.end());
    const double boundary = static_cast<double>(frame.last + 1) * kFrameNs;
    for (double t : frame.sc) {
      const double sc = frame.start + t;
      if (sc + kScSelectionTofMaxNs <= boundary) continue;
      auto candidate = std::lower_bound(mrpc.begin(), mrpc.end(), sc + kScSelectionTofMinNs);
      if (candidate == mrpc.end() || *candidate >= sc + kScSelectionTofMaxNs) {
        unresolved = true;
        break;
      }
    }
  }
  if (unresolved) fPendingScAnalysis = std::move(frame);
  else FinishScAnalysis(std::move(frame));
}

void E88Module::FinishScAnalysis(ScAnalysisFrame frame, const std::vector<double>& futureMrpc) {
  std::vector<double> mrpc = fScSelectionMrpcTail;
  for (double t : frame.mrpc) mrpc.push_back(frame.start + t);
  mrpc.insert(mrpc.end(), futureMrpc.begin(), futureMrpc.end());
  std::sort(mrpc.begin(), mrpc.end());
  fOrigins.clear();
  fOriginHits.clear();
  fOriginCounters.clear();
  for (std::size_t i = 0; i < frame.sc.size(); ++i) {
    const double sc = frame.start + frame.sc[i];
    if (fLastAcceptedSc && sc - *fLastAcceptedSc < kScSelectionDeadNs) continue;
    const auto candidate = std::lower_bound(mrpc.begin(), mrpc.end(), sc + kScSelectionTofMinNs);
    if (candidate == mrpc.end() || *candidate >= sc + kScSelectionTofMaxNs) continue;
    fOrigins.push_back(frame.sc[i]);
    fOriginCounters.push_back(frame.scCounters[i]);
    fOriginHits.push_back(frame.scHits[i]);
    fLastAcceptedSc = sc;
  }
  fScSelectionMrpcTail.clear();
  if (frame.aligned) {
    const double cutoff = static_cast<double>(frame.last + 1) * kFrameNs + kScSelectionTofMinNs;
    for (double t : frame.mrpc)
      if (frame.start + t >= cutoff) fScSelectionMrpcTail.push_back(frame.start + t);
  }
  for (std::size_t i = 0; i < fPlanes.size(); ++i) fPlanes[i].hits = std::move(frame.hits[i]);
  fMrpcPairs = std::move(frame.mrpc);
  fMrpcCounters = std::move(frame.mrpcCounters);
  fT1Times = std::move(frame.t1);
  fLeadingFrames = std::move(frame.coverage);
  fTfStartNs = frame.start;
  format::TimeFrameView tf;
  tf.header = &frame.header;
  monitor::FrameContext ctx;
  ctx.contiguous = frame.contiguous;
  AnalyseScFrame(tf, ctx, frame.tightMrpc);
  if (!frame.aligned) fLastAcceptedSc.reset();
}

void E88Module::AnalyseScFrame(const format::TimeFrameView& tf, const monitor::FrameContext& ctx,
                              std::vector<TightMrpcPair>& tightMrpc) {
  ++fScAnalysisFrames;
  std::array<std::vector<std::size_t>, 2> scOrigins;
  for (std::size_t i = 0; i < fOrigins.size(); ++i) {
    const int module = fScCounterModules[fOriginCounters[i]];
    if (module >= 0) scOrigins[module].push_back(i);
  }
  FillT1ClusterMatrix(tf, ctx);
  FillT1TightClusterMatrix(tf, ctx, tightMrpc);
  FillScMrpcClusterMatrix(tf, ctx);
  FillDetectorScLeading(scOrigins);
  FillRefcMrpcLeading();

  // MRPC pairs against SC pairs: the distribution of the mean-time difference and the coincidences of the filter.
  fScMrpcTf->Fill(1);
  if (!fOrigins.empty() && !fMrpcPairs.empty()) {
    fScMrpcTf->Fill(2);
    const double wlo = fMrpcMinusSc->GetXaxis()->GetXmin(), whi = fMrpcMinusSc->GetXaxis()->GetXmax();
    bool coincidence = false;
    for (double m : fMrpcPairs) {
      for (auto it = std::lower_bound(fOrigins.begin(), fOrigins.end(), m - whi); it != fOrigins.end() && *it <= m - wlo; ++it)
        fMrpcMinusSc->Fill(m - *it);
      if (fHaveScMrpcWindow && !coincidence) {
        const auto c = std::lower_bound(fOrigins.begin(), fOrigins.end(), m - fScMrpcWindow[1]);
        coincidence = c != fOrigins.end() && *c <= m - fScMrpcWindow[0];
      }
    }
    if (coincidence) fScMrpcTf->Fill(3);
  }

  // Count frames with an accepted SC reference
  const bool scPair = !fOrigins.empty();
  const auto second = static_cast<std::size_t>(fTfStartNs * 1e-9);
  if (fTfPerSecond.size() <= second) {
    fTfPerSecond.resize(second + 1, 0);
    fScPairTfPerSecond.resize(second + 1, 0);
  }
  ++fTfPerSecond[second];
  if (scPair) {
    ++fCounts.timeFramesWithScPair;
    ++fScPairTfPerSecond[second];
  }
  AnalyseNoise(second);

  // Every hit relative to the nearest SC mean time.
  if (!fOrigins.empty()) {
    for (std::size_t pi = 0; pi < fPlanes.size(); ++pi) {
      auto& s = fPlanes[pi];
      for (std::size_t k = 0; k < s.hits.size(); ++k) {
        for (const auto& h : s.hits[k]) {
          auto it = std::lower_bound(fOrigins.begin(), fOrigins.end(), h.t);
          double dt = 1e300;
          if (it != fOrigins.end()) dt = h.t - *it;
          if (it != fOrigins.begin() && std::fabs(h.t - *(it - 1)) < std::fabs(dt)) dt = h.t - *(it - 1);
          s.dtOrigin[k % s.sideCount]->Fill(static_cast<double>(k / s.sideCount), dt);
        }
      }
    }
  }

  // T1 relative to the SC mean times before it.
  for (double t1 : fT1Times) {
    auto it = std::lower_bound(fOrigins.begin(), fOrigins.end(), t1 - fConfig.t1SearchNs[1]);
    for (; it != fOrigins.end() && *it <= t1 - fConfig.t1SearchNs[0]; ++it) fT1MinusSc->Fill(t1 - *it);
  }
}

void E88Module::ClearT1ClusterMatrix() {
  fMatrixScPairs.clear();
  fMatrixMrpcPairs.clear();
  fMatrixT1.clear();
  fMatrixCanCarry = false;
}

void E88Module::FinalizeT1ClusterMatrix(double before) {
  const auto end = std::lower_bound(fMatrixT1.begin(), fMatrixT1.end(), before);
  for (auto trigger = fMatrixT1.begin(); trigger != end; ++trigger) {
    std::bitset<22 * 12> filled;
    auto sc = std::upper_bound(fMatrixScPairs.begin(), fMatrixScPairs.end(), *trigger - fMatrixScWindow[1],
                               [](double t, const ClusterPair& p) { return t < p.time; });
    for (; sc != fMatrixScPairs.end() && sc->time <= *trigger - fMatrixScWindow[0]; ++sc) {
      auto mrpc = std::lower_bound(fMatrixMrpcPairs.begin(), fMatrixMrpcPairs.end(), sc->time + kScSelectionTofMinNs,
                                   [](const ClusterPair& p, double t) { return p.time < t; });
      for (; mrpc != fMatrixMrpcPairs.end() && mrpc->time < sc->time + kScSelectionTofMaxNs; ++mrpc) {
        const double dt = *trigger - mrpc->time;
        if (dt < fMatrixMrpcWindow[0] || dt >= fMatrixMrpcWindow[1]) continue;
        const auto cell = static_cast<std::size_t>(sc->cluster * 12 + mrpc->cluster);
        if (filled.test(cell)) continue;
        filled.set(cell);
        fT1ClusterMatrix->Fill(sc->cluster, mrpc->cluster);
      }
    }
  }
  fMatrixT1.erase(fMatrixT1.begin(), end);
}

void E88Module::FillT1ClusterMatrix(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) {
  if (!fT1ClusterMatrix || fT1 < 0) return;
  const auto& triggerFrames = fLeadingFrames.at(fConfig.channels.channels[fT1].femId);
  bool aligned = !format::IsIncomplete(*tf.header) && !format::IsTimeout(*tf.header) &&
                 triggerFrames.seen && triggerFrames.valid;
  for (auto fem : fMatrixFems) {
    const auto& frames = fLeadingFrames.at(fem);
    aligned = aligned && frames.seen && frames.valid &&
              frames.first == triggerFrames.first && frames.last == triggerFrames.last;
  }
  if (!aligned || !ctx.contiguous || !fMatrixCanCarry || triggerFrames.first != fMatrixLastFrame + 1) {
    FinalizeT1ClusterMatrix(std::numeric_limits<double>::infinity());
    ClearT1ClusterMatrix();
  }
  // Reuse the existing two ended pairs without decoding or pairing the hits again
  auto append = [&](const std::vector<double>& times, const std::vector<int>& counters,
                     const std::vector<int>& clusters, std::vector<ClusterPair>& pairs) {
    const auto previous = pairs.size();
    for (std::size_t i = 0; i < times.size(); ++i) {
      const int cluster = clusters[counters[i]];
      if (cluster >= 0) pairs.push_back({fTfStartNs + times[i], cluster});
    }
    std::inplace_merge(pairs.begin(), pairs.begin() + previous, pairs.end(),
                       [](const ClusterPair& a, const ClusterPair& b) { return a.time < b.time; });
  };
  append(fOrigins, fOriginCounters, fMatrixScClusters, fMatrixScPairs);
  append(fMrpcPairs, fMrpcCounters, fMatrixMrpcClusters, fMatrixMrpcPairs);
  const auto previousTriggers = fMatrixT1.size();
  for (double t : fT1Times) fMatrixT1.push_back(fTfStartNs + t);
  std::inplace_merge(fMatrixT1.begin(), fMatrixT1.begin() + previousTriggers, fMatrixT1.end());
  const double boundary = static_cast<double>(triggerFrames.last + 1) * kFrameNs;
  const double before = aligned ? boundary + std::min(fMatrixScWindow[0], fMatrixMrpcWindow[0]) :
                                 std::numeric_limits<double>::infinity();
  FinalizeT1ClusterMatrix(before);
  if (!aligned) {
    ClearT1ClusterMatrix();
    return;
  }
  // Keep only pairs that a pending trigger or the next frame can still use
  const double earliest = fMatrixT1.empty() ? boundary : std::min(boundary, fMatrixT1.front());
  auto trim = [&](std::vector<ClusterPair>& pairs, double limit) {
    pairs.erase(pairs.begin(), std::lower_bound(pairs.begin(), pairs.end(), limit,
                                               [](const ClusterPair& p, double t) { return p.time < t; }));
  };
  trim(fMatrixScPairs, earliest - fMatrixScWindow[1]);
  trim(fMatrixMrpcPairs, earliest - fMatrixMrpcWindow[1]);
  fMatrixCanCarry = true;
  fMatrixLastFrame = triggerFrames.last;
}

void E88Module::ClearT1TightClusterMatrix() {
  fTightScPairs.clear();
  fTightMrpcPairs.clear();
  fTightCanCarry = false;
}

void E88Module::FillT1TightClusterMatrix(const format::TimeFrameView& tf, const monitor::FrameContext& ctx,
                                       std::vector<TightMrpcPair>& currentMrpc) {
  if (!fT1TightClusterMatrix || fT1 < 0) return;
  const auto& triggerFrames = fLeadingFrames.at(fConfig.channels.channels[fT1].femId);
  bool aligned = !format::IsIncomplete(*tf.header) && !format::IsTimeout(*tf.header) &&
                 triggerFrames.seen && triggerFrames.valid;
  for (auto fem : fMatrixFems) {
    const auto& frames = fLeadingFrames.at(fem);
    aligned = aligned && frames.seen && frames.valid &&
              frames.first == triggerFrames.first && frames.last == triggerFrames.last;
  }
  if (!aligned || !ctx.contiguous || !fTightCanCarry || triggerFrames.first != fTightLastFrame + 1)
    ClearT1TightClusterMatrix();
  const auto previousSc = fTightScPairs.size();
  for (std::size_t i = 0; i < fOrigins.size(); ++i) {
    const int cluster = fMatrixScClusters[fOriginCounters[i]];
    if (cluster >= 0) fTightScPairs.push_back({fTfStartNs + fOrigins[i], cluster});
  }
  std::inplace_merge(fTightScPairs.begin(), fTightScPairs.begin() + previousSc, fTightScPairs.end(),
                     [](const ClusterPair& a, const ClusterPair& b) { return a.time < b.time; });
  auto byMean = [](const TightMrpcPair& a, const TightMrpcPair& b) { return a.MeanTime() < b.MeanTime(); };
  std::sort(currentMrpc.begin(), currentMrpc.end(), byMean);
  const auto previousMrpc = fTightMrpcPairs.size();
  fTightMrpcPairs.insert(fTightMrpcPairs.end(), currentMrpc.begin(), currentMrpc.end());
  std::inplace_merge(fTightMrpcPairs.begin(), fTightMrpcPairs.begin() + previousMrpc, fTightMrpcPairs.end(), byMean);
  for (double relativeT1 : fT1Times) {
    const double t1 = fTfStartNs + relativeT1;
    std::bitset<22 * 12> filled;
    auto sc = std::upper_bound(fTightScPairs.begin(), fTightScPairs.end(), t1 - kTightT1ScMaxNs,
                               [](double t, const ClusterPair& pair) { return t < pair.time; });
    for (; sc != fTightScPairs.end() && sc->time <= t1 - kTightT1ScMinNs; ++sc) {
      auto mrpc = std::lower_bound(fTightMrpcPairs.begin(), fTightMrpcPairs.end(), sc->time + kTightMrpcScMinNs,
                                   [](const TightMrpcPair& pair, double t) { return pair.MeanTime() < t; });
      for (; mrpc != fTightMrpcPairs.end() && mrpc->MeanTime() < sc->time + kTightMrpcScMaxNs; ++mrpc) {
        bool accepted = true;
        for (double leading : {mrpc->early, mrpc->late}) {
          const double dtT1 = t1 - leading;
          accepted = accepted && dtT1 >= kTightT1MrpcMinNs && dtT1 < kTightT1MrpcMaxNs;
        }
        if (!accepted) continue;
        const auto cell = static_cast<std::size_t>(sc->cluster * 12 + mrpc->cluster);
        if (filled.test(cell)) continue;
        filled.set(cell);
        fT1TightClusterMatrix->Fill(sc->cluster, mrpc->cluster);
      }
    }
  }
  if (!aligned) {
    ClearT1TightClusterMatrix();
    return;
  }
  // The SC and MRPC relative cuts place both leading times before the trigger
  const double boundary = static_cast<double>(triggerFrames.last + 1) * kFrameNs;
  fTightScPairs.erase(fTightScPairs.begin(),
      std::lower_bound(fTightScPairs.begin(), fTightScPairs.end(), boundary - kTightT1ScMaxNs,
                       [](const ClusterPair& pair, double t) { return pair.time < t; }));
  const double earliestMrpc = boundary - kTightT1ScMaxNs + kTightMrpcScMinNs;
  fTightMrpcPairs.erase(fTightMrpcPairs.begin(),
      std::lower_bound(fTightMrpcPairs.begin(), fTightMrpcPairs.end(), earliestMrpc,
                       [](const TightMrpcPair& pair, double t) { return pair.MeanTime() < t; }));
  fTightCanCarry = true;
  fTightLastFrame = triggerFrames.last;
}

void E88Module::ClearScMrpcClusterMatrix() {
  fCoincidenceScPairs.clear();
  fCoincidenceMrpcPairs.clear();
  fCoincidenceSeen.reset();
  fCoincidenceWindowActive = false;
  fCoincidenceCanCarry = false;
}

void E88Module::FinalizeScMrpcClusterMatrix(double through) {
  const auto end = std::upper_bound(fCoincidenceScPairs.begin(), fCoincidenceScPairs.end(), through,
                                    [](double t, const ClusterPair& p) { return t < p.time; });
  auto first = fCoincidenceMrpcPairs.begin();
  for (auto sc = fCoincidenceScPairs.begin(); sc != end; ++sc) {
    while (first != fCoincidenceMrpcPairs.end() && first->time < sc->time - kScMrpcHalfWidthNs) ++first;
    if (first == fCoincidenceMrpcPairs.end() || first->time >= sc->time + kScMrpcHalfWidthNs) continue;
    if (!fCoincidenceWindowActive || sc->time >= fCoincidenceWindowEnd) {
      fCoincidenceWindowEnd = sc->time + kScMrpcGroupWidthNs;
      fCoincidenceWindowActive = true;
      fCoincidenceSeen.reset();
    }
    for (auto mrpc = first; mrpc != fCoincidenceMrpcPairs.end() && mrpc->time < sc->time + kScMrpcHalfWidthNs; ++mrpc) {
      const auto cell = static_cast<std::size_t>(sc->cluster * 12 + mrpc->cluster);
      if (fCoincidenceSeen.test(cell)) continue;
      fCoincidenceSeen.set(cell);
      fScMrpcClusterMatrix->Fill(sc->cluster, mrpc->cluster);
    }
  }
  fCoincidenceScPairs.erase(fCoincidenceScPairs.begin(), end);
}

void E88Module::FillScMrpcClusterMatrix(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) {
  if (!fScMrpcClusterMatrix || fCoincidenceFems.empty()) return;
  const auto& reference = fLeadingFrames.at(fCoincidenceFems.front());
  bool aligned = !format::IsIncomplete(*tf.header) && !format::IsTimeout(*tf.header) && reference.seen && reference.valid;
  for (auto fem : fCoincidenceFems) {
    const auto& frames = fLeadingFrames.at(fem);
    aligned = aligned && frames.seen && frames.valid && frames.first == reference.first && frames.last == reference.last;
  }
  if (!aligned || !ctx.contiguous || !fCoincidenceCanCarry || reference.first != fCoincidenceLastFrame + 1) {
    FinalizeScMrpcClusterMatrix(std::numeric_limits<double>::infinity());
    ClearScMrpcClusterMatrix();
  }
  auto append = [&](const std::vector<double>& times, const std::vector<int>& counters,
                     const std::vector<int>& clusters, std::vector<ClusterPair>& pairs) {
    const auto previous = pairs.size();
    for (std::size_t i = 0; i < times.size(); ++i) {
      const int cluster = clusters[counters[i]];
      if (cluster >= 0) pairs.push_back({fTfStartNs + times[i], cluster});
    }
    std::inplace_merge(pairs.begin(), pairs.begin() + previous, pairs.end(),
                       [](const ClusterPair& a, const ClusterPair& b) { return a.time < b.time; });
  };
  append(fOrigins, fOriginCounters, fMatrixScClusters, fCoincidenceScPairs);
  append(fMrpcPairs, fMrpcCounters, fMatrixMrpcClusters, fCoincidenceMrpcPairs);
  const double boundary = static_cast<double>(reference.last + 1) * kFrameNs;
  FinalizeScMrpcClusterMatrix(aligned ? boundary - kScMrpcHalfWidthNs : std::numeric_limits<double>::infinity());
  if (!aligned) {
    ClearScMrpcClusterMatrix();
    return;
  }
  // Retain only the tail needed by unfinished SC windows or the next frame
  const double earliest = fCoincidenceScPairs.empty() ? boundary : std::min(boundary, fCoincidenceScPairs.front().time);
  fCoincidenceMrpcPairs.erase(fCoincidenceMrpcPairs.begin(),
      std::lower_bound(fCoincidenceMrpcPairs.begin(), fCoincidenceMrpcPairs.end(), earliest - kScMrpcHalfWidthNs,
                       [](const ClusterPair& p, double t) { return p.time < t; }));
  fCoincidenceCanCarry = true;
  fCoincidenceLastFrame = reference.last;
}

void E88Module::CollectFrame(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) {
  static const format::WordStream kPlainWords;
  const format::WordStream& stream = ctx.words ? *ctx.words : kPlainWords;
  const std::uint32_t tfFrame = tf.header->timeFrameId & format::kFrameNumberMask;
  const double runSeconds = static_cast<double>(fFrameSpan) * format::kHeartbeatFrameSeconds;
  std::vector<std::uint64_t> record;
  std::size_t recordSize = 0;
  std::size_t hitId = 0;
  for (const auto& stf : tf.subFrames) {
    const std::uint32_t fem = stf.header->femId;
    const auto kind = format::KindOfFemType(stf.header->femType);
    const double unit = kind == format::TdcKind::kLowResolution ? 1.0 : fConfig.tdcLsbNs;
    for (const auto& hbf : stf.frames) {
      // The first delimiter (at the end of the frame) gives the frame number.
      bool haveFrame = false;
      std::uint32_t frame = 0;
      for (std::size_t i = hbf.nWords; i-- > 0;) {
        if (format::HeadOf(hbf.words[i]) == format::kHeartbeat1) {
          frame = format::DecodeHeartbeat1(hbf.words[i]).frameNumber;
          haveFrame = true;
          break;
        }
      }
      auto coverage = fLeadingFrames.find(fem);
      if (coverage != fLeadingFrames.end()) {
        auto& span = coverage->second;
        if (!haveFrame) {
          span.valid = false;
        } else {
          const auto absoluteFrame = static_cast<std::int64_t>(fFrameSpan) + SignedFrameDiff(frame, tfFrame);
          if (!span.seen) span.first = absoluteFrame;
          else if (absoluteFrame != span.last + 1) span.valid = false;
          span.last = absoluteFrame;
          span.seen = true;
        }
      }
      if (!haveFrame) continue;
      ++fFemFrames[fem];
      const double frameStart = static_cast<double>(SignedFrameDiff(frame, tfFrame)) * kFrameNs;
      std::vector<std::uint32_t> widths(hbf.nWords, 0);
      std::vector<format::LeadingPulse> uncached;
      const auto& pulses = ctx.pulses ? ctx.pulses->Get(hbf, kind) :
          (uncached = format::ReconstructPulseWidths(hbf, kind, stream));
      for (const auto& pulse : pulses) {
        if (pulse.width > 0) widths[pulse.startWordIndex] = pulse.width;
      }
      std::size_t wordIndex = 0;
      record.clear();
      recordSize = 0;
      stream.ForEach(hbf, [&](std::uint64_t w, format::WordRole role, std::size_t size) {
        const auto width = widths[wordIndex++];
        if (role == format::WordRole::kRecordHeader) {
          if (!record.empty()) ++fCounts.b2ttUndecodable;  // previous record was cut short
          record.clear();
          recordSize = 0;
          if (static_cast<int>(format::HeadOf(w)) != fConfig.b2ttDataType) return;
          record.push_back(w);
          recordSize = size;
        } else if (role == format::WordRole::kRecordPayload) {
          if (recordSize == 0) return;
          record.push_back(w);
        } else {
          if (format::HeadOf(w) != format::kLeading || kind == format::TdcKind::kUnknown) return;
          const auto hit = format::DecodeTdc(w, kind);
          const auto* mc = fConfig.channels.Find(fem, static_cast<int>(hit.channel));
          if (!mc) {
            ++fUnmapped[ChannelMap::Address(fem, static_cast<int>(hit.channel))];
            ++fCounts.unmappedHits;
            return;
          }
          const int index = static_cast<int>(mc - fConfig.channels.channels.data());
          ++fChannelHits[index];
          auto& s = fPlanes[mc->plane];
          const double t = frameStart + hit.tdc * unit;
          const double tot = width * unit;
          s.hits[mc->segment * s.sideCount + mc->side].push_back(Hit{t, tot, hitId++, static_cast<std::size_t>(index)});
          s.hitPattern->Fill(mc->segment, s.sideCount == 2 ? 1 - mc->side : 0);  // down (side 1) in the lower row
          s.sideHits[mc->side]->Fill(mc->segment);
          // Preserve encoded detector ToT and reconstruct widths for channel plots
          if (hit.tot > 0) s.tot[mc->side]->Fill(mc->segment, hit.tot * unit);
          if (width > 0) fChannelTot[index]->Fill(tot);
          if (s.grid) s.grid->Fill(mc->segment % 3, mc->segment / 3);
          if (index == fScOr || index == fMrpcOr) {
            const auto sec = static_cast<std::size_t>(runSeconds);
            if (fScOrPerSecond.size() <= sec) {
              fScOrPerSecond.resize(sec + 1, 0);
              fMrpcOrPerSecond.resize(sec + 1, 0);
            }
            ++(index == fScOr ? fScOrPerSecond : fMrpcOrPerSecond)[sec];
          }
          if (index == fT1) {
            fT1Times.push_back(t);
            ++fCounts.t1;
            fT1VsTime->Fill(runSeconds);
          }
        }
        if (recordSize > 0 && record.size() == recordSize) {
          HandleRecord(record.data(), record.size(), tfFrame, runSeconds);
          record.clear();
          recordSize = 0;
        }
      });
      if (!record.empty()) ++fCounts.b2ttUndecodable;
    }
  }
}

const TH1D* E88Module::T1Leading(std::uint32_t fem, int channel) const {
  for (const auto& state : fLeadingChannels) {
    const auto& mapped = fConfig.channels.channels[state.mapIndex];
    if (mapped.femId == fem && mapped.channel == channel) return state.hist;
  }
  return nullptr;
}

const TH1D* E88Module::T1SelectedLeading(std::uint32_t fem, int channel) const {
  const auto* mapped = fConfig.channels.Find(fem, channel);
  if (!mapped || fSelectedLeading.empty()) return nullptr;
  return fSelectedLeading[static_cast<std::size_t>(mapped - fConfig.channels.channels.data())];
}

const TH1D* E88Module::T1SelectedTot(std::uint32_t fem, int channel) const {
  const auto* mapped = fConfig.channels.Find(fem, channel);
  if (!mapped || fSelectedTot.empty()) return nullptr;
  return fSelectedTot[static_cast<std::size_t>(mapped - fConfig.channels.channels.data())];
}

const TH1D* E88Module::LeadingMinusScPair(std::uint32_t fem, int channel, int scModule) const {
  if (scModule < 0 || scModule >= 2) return nullptr;
  for (const auto& state : fDetectorScChannels) {
    const auto& mapped = fConfig.channels.channels[state.mapIndex];
    if (mapped.femId == fem && mapped.channel == channel) return state.time[scModule];
  }
  return nullptr;
}

const TH1D* E88Module::T1LeadingMinusScPair(std::uint32_t fem, int channel, int scModule) const {
  if (scModule < 0 || scModule >= 2) return nullptr;
  for (const auto& state : fDetectorScChannels) {
    const auto& mapped = fConfig.channels.channels[state.mapIndex];
    if (mapped.femId == fem && mapped.channel == channel) return state.t1Time[scModule];
  }
  return nullptr;
}

const TH1D* E88Module::LeadingMinusMrpcPair(std::uint32_t fem, int channel, int mrpcGroup) const {
  for (const auto& state : fRefcMrpcChannels) {
    const auto& mapped = fConfig.channels.channels[state.mapIndex];
    if (state.group == mrpcGroup && mapped.femId == fem && mapped.channel == channel) return state.time;
  }
  return nullptr;
}

const TH1D* E88Module::T1LeadingMinusMrpcPair(std::uint32_t fem, int channel, int mrpcGroup) const {
  for (const auto& state : fRefcMrpcChannels) {
    const auto& mapped = fConfig.channels.channels[state.mapIndex];
    if (state.group == mrpcGroup && mapped.femId == fem && mapped.channel == channel) return state.t1Time;
  }
  return nullptr;
}

const TH1D* E88Module::Strip4LeadingMinusMrpcPair(std::uint32_t fem, int channel, int mrpcGroup) const {
  for (const auto& state : fRefcMrpcChannels) {
    const auto& mapped = fConfig.channels.channels[state.mapIndex];
    if (state.group == mrpcGroup && mapped.femId == fem && mapped.channel == channel) return state.strip4Time;
  }
  return nullptr;
}

void E88Module::FillRefcMrpcLeading() {
  std::array<std::vector<std::size_t>, 3> origins;
  std::vector<bool> hasT1(fMrpcPairs.size(), false);
  std::vector<int> strips(fMrpcPairs.size());
  for (std::size_t i = 0; i < fMrpcPairs.size(); ++i) {
    const int segment = fRefcMrpcCounterSegments[fMrpcCounters[i]];
    if (segment < 0) continue;
    origins[segment / kMrpcStripsPerGroup].push_back(i);
    strips[i] = segment % kMrpcStripsPerGroup;
    const auto trigger = std::lower_bound(fT1Times.begin(), fT1Times.end(), fMrpcPairs[i] + fMatrixMrpcWindow[0]);
    hasT1[i] = trigger != fT1Times.end() && *trigger < fMrpcPairs[i] + fMatrixMrpcWindow[1];
  }
  for (const auto& state : fRefcMrpcChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const auto& plane = fPlanes[channel.plane];
    const auto& hits = plane.hits[channel.segment * plane.sideCount + channel.side];
    const auto& pairs = origins[state.group];
    const double lo = state.time->GetXaxis()->GetXmin(), hi = state.time->GetXaxis()->GetXmax();
    for (const auto& hit : hits) {
      auto pair = std::upper_bound(pairs.begin(), pairs.end(), hit.t - hi,
                                   [this](double t, std::size_t i) { return t < fMrpcPairs[i]; });
      for (; pair != pairs.end() && fMrpcPairs[*pair] <= hit.t - lo; ++pair) {
        const double dt = hit.t - fMrpcPairs[*pair];
        const int strip = strips[*pair];
        state.time->Fill(dt);
        state.stripMultiplicity->Fill(strip);
        if (hasT1[*pair]) {
          state.t1Time->Fill(dt);
          state.t1StripMultiplicity->Fill(strip);
        }
        if (strip == kRefcMrpcStrip) state.strip4Time->Fill(dt);
      }
    }
  }
}

void E88Module::FillDetectorScLeading(const std::array<std::vector<std::size_t>, 2>& origins) {
  struct SelectedHit {
    Hit hit;
    std::vector<std::pair<std::size_t, std::size_t>> triggerRanges;
  };
  std::unordered_map<std::size_t, SelectedHit> selected;
  auto select = [&](const Hit& hit, std::size_t first, std::size_t last) {
    auto& entry = selected[hit.id];
    entry.hit = hit;
    entry.triggerRanges.emplace_back(first, last);
  };
  std::vector<bool> scHasT1(fOrigins.size(), false);
  for (std::size_t i = 0; i < fOrigins.size(); ++i) {
    const auto trigger = std::lower_bound(fT1Times.begin(), fT1Times.end(), fOrigins[i] + fMatrixScWindow[0]);
    scHasT1[i] = trigger != fT1Times.end() && *trigger < fOrigins[i] + fMatrixScWindow[1];
  }
  for (auto& state : fDetectorScChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const auto& plane = fPlanes[channel.plane];
    const auto& hits = plane.hits[channel.segment * plane.sideCount + channel.side];
    for (int sc = 0; sc < 2; ++sc) {
      const double lo = state.time[sc]->GetXaxis()->GetXmin(), hi = state.time[sc]->GetXaxis()->GetXmax();
      for (const auto& hit : hits) {
        auto pair = std::upper_bound(origins[sc].begin(), origins[sc].end(), hit.t - hi,
                                     [this](double t, std::size_t i) { return t < fOrigins[i]; });
        for (; pair != origins[sc].end() && fOrigins[*pair] <= hit.t - lo; ++pair) {
          const double origin = fOrigins[*pair];
          const double dt = hit.t - origin;
          state.time[sc]->Fill(dt);
          if (!state.t1Time[sc]) continue;
          if (fConfig.detectors.planes[channel.plane].detector == "REFC") {
            if (scHasT1[*pair]) state.t1Time[sc]->Fill(dt);
            continue;
          }
          const double from = std::max(origin + fMatrixScWindow[0], hit.t + fMatrixMrpcWindow[0]);
          const double through = std::min(origin + fMatrixScWindow[1], hit.t + fMatrixMrpcWindow[1]);
          if (from >= through) continue;
          const auto first = std::lower_bound(fT1Times.begin(), fT1Times.end(), from);
          const auto last = std::lower_bound(first, fT1Times.end(), through);
          if (first == last) continue;
          state.t1Time[sc]->Fill(dt);
          const auto beginIndex = static_cast<std::size_t>(first - fT1Times.begin());
          const auto endIndex = static_cast<std::size_t>(last - fT1Times.begin());
          select(hit, beginIndex, endIndex);
          for (const auto& end : fOriginHits[*pair]) select(end, beginIndex, endIndex);
        }
      }
    }
  }
  // Merge trigger ranges by record index so equal time records retain their multiplicity
  for (auto& [id, entry] : selected) {
    const auto& hit = entry.hit;
    if (hit.tot > 0 && fSelectedTot[hit.mapIndex]) fSelectedTot[hit.mapIndex]->Fill(hit.tot);
    auto* hist = fSelectedLeading[hit.mapIndex];
    if (!hist) continue;
    const double lo = hist->GetXaxis()->GetXmin(), hi = hist->GetXaxis()->GetXmax();
    auto& ranges = entry.triggerRanges;
    std::sort(ranges.begin(), ranges.end());
    std::size_t filledThrough = 0;
    for (const auto& range : ranges) {
      for (std::size_t i = std::max(filledThrough, range.first); i < range.second; ++i) {
        const double dt = fT1Times[i] - hit.t;
        if (dt >= lo && dt < hi) hist->Fill(dt);
      }
      filledThrough = std::max(filledThrough, range.second);
    }
  }
}

void E88Module::ClearT1Leading() {
  fLeadingT1.clear();
  for (auto& state : fLeadingChannels) {
    state.pendingHits.clear();
    state.pendingT1.clear();
    state.currentHits.clear();
    state.canCarry = false;
  }
}

void E88Module::FillT1Leading(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) {
  if (fT1 < 0) return;
  fLeadingT1.clear();
  for (double t : fT1Times) fLeadingT1.push_back(fTfStartNs + t);
  std::sort(fLeadingT1.begin(), fLeadingT1.end());
  const auto& triggerFrames = fLeadingFrames.at(fConfig.channels.channels[fT1].femId);
  for (auto& state : fLeadingChannels) {
    const auto& channel = fConfig.channels.channels[state.mapIndex];
    const auto& plane = fPlanes[channel.plane];
    state.currentHits.clear();
    for (const auto& hit : plane.hits[channel.segment * plane.sideCount + channel.side])
      state.currentHits.push_back(Hit{fTfStartNs + hit.t});
    std::sort(state.currentHits.begin(), state.currentHits.end(), [](const Hit& a, const Hit& b) { return a.t < b.t; });
    const double lo = state.hist->GetXaxis()->GetXmin();
    const double hi = state.hist->GetXaxis()->GetXmax();
    auto fill = [&](const std::vector<double>& triggers, const std::vector<Hit>& hits) {
      auto first = hits.begin();
      for (double t1 : triggers) {
        while (first != hits.end() && t1 - first->t >= hi) ++first;
        for (auto hit = first; hit != hits.end(); ++hit) {
          const double dt = t1 - hit->t;
          if (dt < lo) break;
          if (dt < hi) {
            state.hist->Fill(dt);
          }
        }
      }
    };
    fill(fLeadingT1, state.currentHits);

    const auto& hitFrames = fLeadingFrames.at(channel.femId);
    const bool aligned = !format::IsIncomplete(*tf.header) && !format::IsTimeout(*tf.header) &&
                         triggerFrames.seen && triggerFrames.valid && hitFrames.seen && hitFrames.valid &&
                         triggerFrames.first == hitFrames.first && triggerFrames.last == hitFrames.last;
    if (aligned && ctx.contiguous && state.canCarry && triggerFrames.first == state.lastFrame + 1) {
      fill(fLeadingT1, state.pendingHits);
      fill(state.pendingT1, state.currentHits);
    }
    state.pendingHits.clear();
    state.pendingT1.clear();
    state.canCarry = aligned;
    if (aligned) {
      state.lastFrame = triggerFrames.last;
      // Keep copies of the final heartbeat tail and never pointers into the input buffer
      const double before = static_cast<double>(state.lastFrame + 1) * kFrameNs - std::max(std::fabs(lo), std::fabs(hi));
      state.pendingHits.assign(std::lower_bound(state.currentHits.begin(), state.currentHits.end(), before,
                                                [](const Hit& hit, double time) { return hit.t < time; }),
                               state.currentHits.end());
      state.pendingT1.assign(std::lower_bound(fLeadingT1.begin(), fLeadingT1.end(), before), fLeadingT1.end());
    }
  }
}

void E88Module::HandleRecord(const std::uint64_t* words, std::size_t n, std::uint32_t tfFrame, double runSeconds) {
  B2ttRecord r;
  if (!DecodeB2ttRecord(words, n, r)) {
    ++fCounts.b2ttUndecodable;
    fB2ttTypes->Fill(5);
    return;
  }
  fB2ttTypes->Fill(r.recordType == B2ttRecord::kTrigger     ? 1
                   : r.recordType == B2ttRecord::kStatus    ? 2
                   : r.recordType == B2ttRecord::kRunMarker ? 3
                                                            : 4);
  // Every record carries the local sequence of the receiver: a step of more than one means lost records.
  if (fHaveSequence) {
    const auto step = static_cast<std::int32_t>(r.localSequence - fLastSequence);
    fB2ttSequenceStep->Fill(step);
    if (step > 1) fCounts.b2ttMissing += static_cast<std::uint64_t>(step - 1);
  }
  fHaveSequence = true;
  fLastSequence = r.localSequence;
  if (r.recordType == B2ttRecord::kRunMarker) ++fCounts.b2ttRunMarker;
  if (r.recordType == B2ttRecord::kTrigger || r.recordType == B2ttRecord::kError) {
    fB2ttTriggerType->Fill(r.triggerType);
    fB2ttEventKind->Fill(r.eventKind);
    fB2ttFlags->Fill(1);
    if (r.sourceInternal) fB2ttFlags->Fill(2);
    if (r.hasId) fB2ttFlags->Fill(3);
    if (r.hasTime) fB2ttFlags->Fill(4);
    if (r.timestampValid) fB2ttFlags->Fill(5);
    if (r.formatVersion >= 2) {
      if (r.timeValid) fB2ttFlags->Fill(6);
      if (r.synchronized) fB2ttFlags->Fill(7);
      if (r.standalone) fB2ttFlags->Fill(8);
      if (fHaveResync && r.resyncCount != fLastResync) ++fCounts.b2ttResyncChanges;
      fHaveResync = true;
      fLastResync = r.resyncCount;
      fB2ttResyncVsTime->SetBinContent(fB2ttResyncVsTime->FindBin(runSeconds), r.resyncCount);
    }
  }
  if (r.recordType == B2ttRecord::kError) {
    ++fCounts.b2ttError;
    fB2ttErrorVsTime->Fill(runSeconds);
    return;
  }
  if (r.recordType != B2ttRecord::kTrigger) {
    ++fCounts.b2ttOther;
    return;
  }
  ++fCounts.b2ttTrigger;
  fB2ttVsTime->Fill(runSeconds);
  if (r.formatVersion >= 2 && r.timeValid) {
    fB2ttFrameOffset->Fill(static_cast<double>(SignedFrameDiff(r.frameNumber, tfFrame)));
    if (fHaveRecordTime) {
      const double dt = static_cast<double>(SignedFrameDiff(r.frameNumber, fLastRecordFrame)) * kFrameNs +
                        (static_cast<double>(r.heartbeatCount) - fLastRecordCount) * kHeartbeatCountNs;
      if (dt > 0) fB2ttInterval->Fill(std::log10(dt));
    }
    fHaveRecordTime = true;
    fLastRecordFrame = r.frameNumber;
    fLastRecordCount = r.heartbeatCount;
  }
  if (r.hasId) {
    fB2ttSpillVsTime->SetBinContent(fB2ttSpillVsTime->FindBin(runSeconds), r.spillId);
    if (!fHaveEvent || r.spillId != fLastSpill) {
      // A spill counts only when it was seen from its first record without skipped time frames.
      if (fHaveEvent && fSpillComplete) fB2ttPerSpill->Fill(static_cast<double>(fSpillTriggers));
      fSpillComplete = fHaveEvent;  // the first spill of a run (or after a gap) may have started earlier
      fSpillTriggers = 0;
      ++fCounts.spills;
    } else {
      const auto step = static_cast<std::int32_t>(r.eventId - fLastEvent);
      fEventIdStep->Fill(step);
      if (step == 0) ++fCounts.repeatedEventIds;
      if (step > 1 || step < 0) ++fCounts.skippedEventIds;
    }
    fHaveEvent = true;
    fLastSpill = r.spillId;
    fLastEvent = r.eventId;
    ++fSpillTriggers;
  }
  if (r.formatVersion >= 2 && r.timeValid) {
    fRecordTimes.push_back(static_cast<double>(SignedFrameDiff(r.frameNumber, tfFrame)) * kFrameNs +
                           r.heartbeatCount * kHeartbeatCountNs);
  } else {
    ++fCounts.b2ttWithoutTime;
  }
}

void E88Module::AddT1(double t) {
  // Records already seen with record - T1 inside the search window.
  bool matched = false;
  for (auto& rec : fPendingRecords) {
    const double dt = rec.t - t;
    if (dt >= fConfig.b2ttSearchNs[0] && dt <= fConfig.b2ttSearchNs[1]) {
      fB2ttMinusT1->Fill(dt);
      rec.matched = true;
      matched = true;
    }
  }
  fPendingT1.push_back(Pending{t, matched});
}

void E88Module::AddRecord(double t) {
  bool matched = false;
  for (auto& t1 : fPendingT1) {
    const double dt = t - t1.t;
    if (dt >= fConfig.b2ttSearchNs[0] && dt <= fConfig.b2ttSearchNs[1]) {
      fB2ttMinusT1->Fill(dt);
      t1.matched = true;
      matched = true;
    }
  }
  fPendingRecords.push_back(Pending{t, matched});
}

void E88Module::FinalizePending(double before) {
  auto flush = [before](std::deque<Pending>& q, std::uint64_t& finalized, std::uint64_t& matched) {
    while (!q.empty() && q.front().t < before) {
      ++finalized;
      if (q.front().matched) ++matched;
      q.pop_front();
    }
  };
  // Keep both queues ordered by time: entries of one time frame are added in time order per kind,
  // and time frames arrive in order.
  flush(fPendingT1, fT1Finalized, fCounts.t1WithRecord);
  flush(fPendingRecords, fRecordsFinalized, fCounts.recordsWithT1);
}

// Pairs per time frame, the fraction of time frames that the SC and MRPC coincidence keeps, and the signal window of the time
// difference against its sidebands. Uses the SC pair times fOrigins and the MRPC pair times fMrpcPairs of the time frame.
void E88Module::AnalyseNoise(std::size_t second) {
  fScPairsPerTf->Fill(std::log10(static_cast<double>(fOrigins.size()) + 1));
  fMrpcPairsPerTf->Fill(std::log10(static_cast<double>(fMrpcPairs.size()) + 1));
  if (fPassPerSecond.size() <= second) {
    fPassPerSecond.resize(second + 1, 0);
    fT1TfPerSecond.resize(second + 1, 0);
    fSignalPerSecond.resize(second + 1, 0);
    fSidebandPerSecond.resize(second + 1, 0);
  }
  if (!fT1Times.empty()) ++fT1TfPerSecond[second];
  if (fOrigins.empty() || fMrpcPairs.empty()) return;
  const double lo = fHaveScMrpcWindow ? fScMrpcWindow[0] : -100, hi = fHaveScMrpcWindow ? fScMrpcWindow[1] : 100;
  const double reach = std::max({kPassWindowsNs[kNumPassWindows - 1], fSidebandNs[1], std::fabs(lo), std::fabs(hi)});
  double nearest = 1e300;  // smallest |MRPC pair - SC pair| of the time frame, within reach
  bool kept = false;       // an SC pair and an MRPC pair with a difference inside the window of the filter
  auto first = fOrigins.begin();  // both lists are sorted: the start of the range only moves forward
  const double sideScale = (fSignalNs[1] - fSignalNs[0]) / (2 * (fSidebandNs[1] - fSidebandNs[0]));
  for (std::size_t mi = 0; mi < fMrpcPairs.size(); ++mi) {
    const double m = fMrpcPairs[mi];
    while (first != fOrigins.end() && *first < m - reach) ++first;
    for (auto o = first; o != fOrigins.end() && *o <= m + reach; ++o) {
      const double dt = m - *o;
      const int sc = fOriginCounters[static_cast<std::size_t>(o - fOrigins.begin())];
      nearest = std::min(nearest, std::fabs(dt));
      if (dt >= lo && dt <= hi) kept = true;
      if (dt >= fSignalNs[0] && dt <= fSignalNs[1]) {
        ++fSignalPairs;
        ++fSignalPerSecond[second];
        if (fCorrSignal) fCorrSignal->Fill(sc, fMrpcCounters[mi]);
      } else if (std::fabs(dt) >= fSidebandNs[0] && std::fabs(dt) <= fSidebandNs[1]) {
        ++fSidebandPairs;
        ++fSidebandPerSecond[second];
        if (fCorrSideband) fCorrSideband->Fill(sc, fMrpcCounters[mi], sideScale);
      }
    }
  }
  for (int i = 0; i < kNumPassWindows; ++i) {
    if (nearest <= kPassWindowsNs[i]) ++fPassWindow[i];
  }
  if (kept) ++fPassPerSecond[second];
}

void E88Module::EndRun() {
  if (fPendingScAnalysis) {
    auto pending = std::move(*fPendingScAnalysis);
    fPendingScAnalysis.reset();
    FinishScAnalysis(std::move(pending));
  }
  fScSelectionMrpcTail.clear();
  fLastAcceptedSc.reset();
  fScSelectionCanCarry = false;
  FinalizePending(1e300);
  ClearT1Leading();
  FinalizeT1ClusterMatrix(std::numeric_limits<double>::infinity());
  ClearT1ClusterMatrix();
  ClearT1TightClusterMatrix();
  FinalizeScMrpcClusterMatrix(std::numeric_limits<double>::infinity());
  ClearScMrpcClusterMatrix();
}

void E88Module::Update() {
  fCounters->SetBinContent(kBinT1, static_cast<double>(fCounts.t1));
  fCounters->SetBinContent(kBinB2ttTrigger, static_cast<double>(fCounts.b2ttTrigger));
  fCounters->SetBinContent(kBinB2ttError, static_cast<double>(fCounts.b2ttError));
  fCounters->SetBinContent(kBinB2ttOther, static_cast<double>(fCounts.b2ttOther));
  fCounters->SetBinContent(kBinUndecodable, static_cast<double>(fCounts.b2ttUndecodable));
  fCounters->SetBinContent(kBinWithoutTime, static_cast<double>(fCounts.b2ttWithoutTime));
  fCounters->SetBinContent(kBinT1WithRecord, static_cast<double>(fCounts.t1WithRecord));
  fCounters->SetBinContent(kBinRecordsWithT1, static_cast<double>(fCounts.recordsWithT1));
  fCounters->SetBinContent(kBinRepeated, static_cast<double>(fCounts.repeatedEventIds));
  fCounters->SetBinContent(kBinSkipped, static_cast<double>(fCounts.skippedEventIds));
  fCounters->SetBinContent(kBinUnmapped, static_cast<double>(fCounts.unmappedHits));
  fScPairTf->SetBinContent(1, static_cast<double>(fScAnalysisFrames));
  fScPairTf->SetBinContent(2, static_cast<double>(fCounts.timeFramesWithScPair));
  for (std::size_t s = 0; s < fTfPerSecond.size(); ++s) {
    if (fTfPerSecond[s] == 0) continue;
    const double fraction = static_cast<double>(fScPairTfPerSecond[s]) / static_cast<double>(fTfPerSecond[s]);
    fScPairTfFraction->SetBinContent(fScPairTfFraction->FindBin(static_cast<double>(s) + 0.5), fraction);
  }

  const double frames = static_cast<double>(fScAnalysisFrames);
  for (int i = 0; i < kNumPassWindows; ++i) fPassVsWindow->SetBinContent(i + 1, frames > 0 ? static_cast<double>(fPassWindow[i]) / frames : 0);
  for (std::size_t s = 0; s < fTfPerSecond.size(); ++s) {
    if (fTfPerSecond[s] == 0) continue;
    const double n = static_cast<double>(fTfPerSecond[s]);
    const int bin = fPassVsTime->FindBin(static_cast<double>(s) + 0.5);
    fPassVsTime->SetBinContent(bin, static_cast<double>(fPassPerSecond[s]) / n);
    fT1TfFraction->SetBinContent(bin, static_cast<double>(fT1TfPerSecond[s]) / n);
  }
  for (std::size_t s = 0; s < fScOrPerSecond.size(); ++s) {
    fScOrVsTime->SetBinContent(fScOrVsTime->FindBin(static_cast<double>(s) + 0.5), static_cast<double>(fScOrPerSecond[s]));
    fMrpcOrVsTime->SetBinContent(fMrpcOrVsTime->FindBin(static_cast<double>(s) + 0.5), static_cast<double>(fMrpcOrPerSecond[s]));
  }
  {
    // Signal window against the sidebands: the sidebands are scaled to the width of the signal window.
    const double scale = (fSignalNs[1] - fSignalNs[0]) / (2 * (fSidebandNs[1] - fSidebandNs[0]));
    double sig = 0, side = 0;
    for (std::size_t s = 0; s < fSignalPerSecond.size(); ++s) {
      sig += static_cast<double>(fSignalPerSecond[s]);
      side += static_cast<double>(fSidebandPerSecond[s]);
      const double excess = static_cast<double>(fSignalPerSecond[s]) - scale * static_cast<double>(fSidebandPerSecond[s]);
      const double error = std::sqrt(sig + scale * scale * side);
      const int bin = fExcessVsTime->FindBin(static_cast<double>(s) + 0.5);
      fExcessVsTime->SetBinContent(bin, excess);
      fSignificanceVsTime->SetBinContent(bin, error > 0 ? (sig - scale * side) / error : 0);
    }
    fExcessSummary->SetBinContent(1, static_cast<double>(fSignalPairs));
    fExcessSummary->SetBinContent(2, scale * static_cast<double>(fSidebandPairs));
    fExcessSummary->SetBinContent(3, static_cast<double>(fSignalPairs) - scale * static_cast<double>(fSidebandPairs));
  }
  if (fCorrExcess) {
    fCorrExcess->Reset();
    fCorrExcess->Add(fCorrSignal, fCorrSideband, 1, -1);
    // Leave out the MRPC strips that are far above the others in the signal window.
    const int ny = fCorrSignal->GetNbinsY(), nx = fCorrSignal->GetNbinsX();
    std::vector<double> total(static_cast<std::size_t>(ny), 0);
    for (int y = 1; y <= ny; ++y)
      for (int x = 1; x <= nx; ++x) total[static_cast<std::size_t>(y - 1)] += fCorrSignal->GetBinContent(x, y);
    std::vector<double> sorted = total;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted.empty() ? 0 : 0.5 * (sorted[(sorted.size() - 1) / 2] + sorted[sorted.size() / 2]);
    std::string left;
    fCorrSignalQuiet->Reset();
    fCorrExcessQuiet->Reset();
    for (int y = 1; y <= ny; ++y) {
      if (median > 0 && total[static_cast<std::size_t>(y - 1)] > fNoisyFactor * median) {
        left += (left.empty() ? "" : ",") + std::to_string(y - 1);
        continue;
      }
      for (int x = 1; x <= nx; ++x) {
        fCorrSignalQuiet->SetBinContent(x, y, fCorrSignal->GetBinContent(x, y));
        fCorrExcessQuiet->SetBinContent(x, y, fCorrExcess->GetBinContent(x, y));
      }
    }
    const std::string suffix = left.empty() ? " (no strip left out)" : " (strips left out: " + left + ")";
    fCorrSignalQuiet->SetTitle(("SC and MRPC pairs, signal window" + suffix + ";SC counter (SC1, then SC2);MRPC strip (plate * 8 + strip)").c_str());
    fCorrExcessQuiet->SetTitle(("SC and MRPC pairs: signal window minus scaled sidebands" + suffix + ";SC counter (SC1, then SC2);MRPC strip (plate * 8 + strip)").c_str());
  }

  fDead.clear();
  for (std::size_t i = 0; i < fChannelHits.size(); ++i) {
    const auto& c = fConfig.channels.channels[i];
    auto it = fFemFrames.find(c.femId);
    const double live = it == fFemFrames.end() ? 0 : it->second * format::kHeartbeatFrameSeconds;
    if (live >= fConfig.deadAfterSeconds && fChannelHits[i] == 0) fDead.push_back(c.name);
  }
}

void E88Module::Report(monitor::WarningList& out) const {
  using monitor::Check;
  using monitor::Severity;
  if (fT1 < 0 && !fLeadingChannels.empty()) {
    out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                   "T1 leading histograms are empty: select a channel map containing the channel named T1"});
  }
  for (const auto& w : fConfig.channels.warnings) out.push_back({Check::kDetectors, Severity::kWarning, Name(), "channel map: " + w});
  for (const auto& w : fConfig.settings.warnings) out.push_back({Check::kDetectors, Severity::kWarning, Name(), "settings: " + w});
  if (fTimeFrames >= 100) {
    for (auto fem : fConfig.channels.fems) {
      if (!fFemFrames.count(fem)) {
        out.push_back({Check::kDetectors, Severity::kError, Name(),
                       "module " + modules::FemLabel(fem) + " of the channel map sends no data"});
      }
    }
  }
  if (!fUnmapped.empty()) {
    std::vector<std::string> items;
    for (const auto& [address, hits] : fUnmapped) {
      items.push_back(modules::FemLabel(static_cast<std::uint32_t>(address >> 8)) + "/" +
                      std::to_string(address & 0xFF) + "(" + std::to_string(hits) + ")");
    }
    out.push_back({Check::kDetectors, Severity::kWarning, Name(),
                   std::to_string(fCounts.unmappedHits) + " hits on channels not in the channel map: " + List(items, 8)});
  }
  if (!fDead.empty()) {
    out.push_back({Check::kChannels, Severity::kWarning, Name(), "channels without hits: " + List(fDead)});
  }
  const auto& c = fCounts;
  if (c.b2ttUndecodable > 0) {
    out.push_back({Check::kTrigger, Severity::kWarning, Name(), std::to_string(c.b2ttUndecodable) + " undecodable B2TT records"});
  }
  if (c.b2ttWithoutTime > 0) {
    out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                   std::to_string(c.b2ttWithoutTime) + " B2TT trigger records without a valid E88 time"});
  }
  if (c.b2ttMissing > 0) {
    out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                   std::to_string(c.b2ttMissing) + " B2TT records missing from the local sequence"});
  }
  if (c.b2ttResyncChanges > 0) {
    out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                   "B2TT resynchronisation count changed " + std::to_string(c.b2ttResyncChanges) + " times"});
  }
  if (c.repeatedEventIds > 0 || c.skippedEventIds > 0) {
    out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                   "B2TT event id repeated " + std::to_string(c.repeatedEventIds) + " times, skipped " +
                       std::to_string(c.skippedEventIds) + " times"});
  }
  if (fT1 >= 0 && fConfig.b2ttDataType >= 0) {
    const double n = static_cast<double>(std::max(c.t1, c.b2ttTrigger));
    if (n >= 100 && std::fabs(static_cast<double>(c.t1) - static_cast<double>(c.b2ttTrigger)) > fConfig.triggerMismatchFraction * n) {
      out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                     "T1 " + std::to_string(c.t1) + " vs B2TT trigger records " + std::to_string(c.b2ttTrigger)});
    }
    if (fT1Finalized >= 100 &&
        c.t1WithRecord < (1 - fConfig.triggerMismatchFraction) * static_cast<double>(fT1Finalized)) {
      out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                     std::to_string(fT1Finalized - c.t1WithRecord) + " of " + std::to_string(fT1Finalized) +
                         " T1 without a B2TT record in the search window"});
    }
    if (fRecordsFinalized >= 100 &&
        c.recordsWithT1 < (1 - fConfig.triggerMismatchFraction) * static_cast<double>(fRecordsFinalized)) {
      out.push_back({Check::kTrigger, Severity::kWarning, Name(),
                     std::to_string(fRecordsFinalized - c.recordsWithT1) + " of " + std::to_string(fRecordsFinalized) +
                         " B2TT records without a T1 in the search window"});
    }
  }
}

std::string E88Module::JsonSummary() const {
  const auto& c = fCounts;
  std::ostringstream os;
  os << "{\"t1\": " << c.t1 << ", \"b2tt_trigger\": " << c.b2ttTrigger << ", \"b2tt_error\": " << c.b2ttError
     << ", \"b2tt_other\": " << c.b2ttOther << ", \"b2tt_undecodable\": " << c.b2ttUndecodable
     << ", \"b2tt_without_time\": " << c.b2ttWithoutTime << ", \"t1_finalized\": " << fT1Finalized
     << ", \"t1_with_record\": " << c.t1WithRecord << ", \"records_finalized\": " << fRecordsFinalized
     << ", \"records_with_t1\": " << c.recordsWithT1 << ", \"repeated_event_ids\": " << c.repeatedEventIds
     << ", \"skipped_event_ids\": " << c.skippedEventIds << ", \"spills\": " << c.spills
     << ", \"unmapped_hits\": " << c.unmappedHits << ", \"dead_channels\": " << fDead.size()
     << ", \"time_frames\": " << fTimeFrames << ", \"time_frames_with_sc_pair\": " << c.timeFramesWithScPair
     << ", \"b2tt_run_marker\": " << c.b2ttRunMarker << ", \"b2tt_missing\": " << c.b2ttMissing
     << ", \"b2tt_resync_changes\": " << c.b2ttResyncChanges
     << ", \"t1_minus_sc_mean\": " << fT1MinusSc->GetMean() << ", \"t1_minus_sc_entries\": " << fT1MinusSc->GetEntries()
     << ", \"b2tt_minus_t1_mean\": " << fB2ttMinusT1->GetMean() << ", \"b2tt_minus_t1_rms\": " << fB2ttMinusT1->GetRMS()
     << ", \"t1_leading\": {\"sc_min_ns\": " << fConfig.t1Leading.scMinNs
     << ", \"sc_max_ns\": " << fConfig.t1Leading.scMaxNs
     << ", \"mrpc_min_ns\": " << fConfig.t1Leading.mrpcMinNs
     << ", \"mrpc_max_ns\": " << fConfig.t1Leading.mrpcMaxNs
     << ", \"bin_ns\": " << fConfig.t1Leading.binNs << "}"
     << ", \"pairs\": {";
  for (std::size_t i = 0; i < fPlanes.size(); ++i) {
    os << (i ? ", " : "") << "\"" << fConfig.detectors.planes[i].Label() << "\": " << fPlanes[i].pairsTotal;
  }
  os << "}, \"hits\": {";
  for (std::size_t i = 0; i < fPlanes.size(); ++i) {
    os << (i ? ", " : "") << "\"" << fConfig.detectors.planes[i].Label() << "\": " << fPlanes[i].hitPattern->GetEntries();
  }
  os << "}}";
  return os.str();
}

}  // namespace nda::e88
