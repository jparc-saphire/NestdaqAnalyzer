// E88 monitor: detector view through the channel map (SC, MRPC, AC), two-ended coincidences,
// times relative to the SC mean time, the E88 trigger (T1) and the B2TT records of the receiver board.
// SC reference analyses share chronological acceptance using MRPC pairs and dead time
// The B2TT records are also monitored on their
// own (record types, flags, sequence, spills, resynchronisations) in the DAQ/B2TT folder.
//
// Detector coincidences are formed within one time frame
// Per channel T1 leading distributions also join adjacent complete heartbeat ranges
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "e88/Params.hh"
#include "e88/MatrixBoundary.hh"
#include "monitor/Module.hh"

class TH1D;
class TH2D;

namespace nda::e88 {

struct T1LeadingOptions {
  double scMinNs = -1000;
  double scMaxNs = 1000;
  double mrpcMinNs = -1000;
  double mrpcMaxNs = 1000;
  double binNs = 1;
  bool Validate(std::string& error) const;
  std::string Text() const;
};

struct E88Config {
  DetectorDef detectors;
  ChannelMap channels;
  Settings settings;
  ClusterMatrixMask matrixAcceptance;
  T1LeadingOptions t1Leading;
  double tdcLsbNs = 1.0 / 1024;            // settings: tdc_lsb_ns (high-resolution TDC)
  int b2ttDataType = -1;                   // settings: b2tt_data_type (-1: no B2TT records)
  double scPairWindowNs = 50;              // settings: sc_pair_window
  double mrpcPairWindowNs = 50;            // settings: mrpc_pair_window
  double t1SearchNs[2] = {0, 400};         // settings: t1_search (T1 - SC mean time)
  double b2ttSearchNs[2] = {-100, 2000};   // settings: b2tt_search (record time - T1)
  double deadAfterSeconds = 2;             // warn about channels without hits after this much data
  double triggerMismatchFraction = 0.01;   // warn when T1 and B2TT counts differ by more than this

  // Fills the numeric fields from `settings`.
  void ApplySettings();
};

class E88Module : public monitor::Module {
 public:
  struct Counts {
    std::uint64_t t1 = 0;
    std::uint64_t b2ttTrigger = 0;
    std::uint64_t b2ttError = 0;
    std::uint64_t b2ttOther = 0;        // status and run marker records
    std::uint64_t b2ttUndecodable = 0;
    std::uint64_t b2ttWithoutTime = 0;  // trigger records without a valid E88 time
    std::uint64_t t1WithRecord = 0;     // T1 with a record in the B2TT search window
    std::uint64_t recordsWithT1 = 0;    // trigger records with a T1 in the window
    std::uint64_t repeatedEventIds = 0;
    std::uint64_t skippedEventIds = 0;  // occurrences of a jump of more than one
    std::uint64_t spills = 0;
    std::uint64_t unmappedHits = 0;
    std::uint64_t timeFramesWithScPair = 0;  // time frames with at least one accepted SC pair
    std::uint64_t b2ttRunMarker = 0;
    std::uint64_t b2ttMissing = 0;          // records missing from the local sequence (contiguous data only)
    std::uint64_t b2ttResyncChanges = 0;    // changes of the resynchronisation count
  };

  explicit E88Module(E88Config config);
  std::string Name() const override { return "E88"; }
  void Book(monitor::HistRegistry& registry) override;
  void BeginRun(const monitor::RunInfo& run) override;
  void Process(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) override;
  void Update() override;
  void EndRun() override;
  void Report(monitor::WarningList& out) const override;
  std::string JsonSummary() const override;

  const Counts& GetCounts() const { return fCounts; }
  std::uint64_t Pairs(int plane) const { return fPlanes[plane].pairsTotal; }
  std::uint64_t TimeFrames() const { return fTimeFrames; }
  const TH1D* SideHits(int plane, int side) const { return fPlanes[plane].sideHits[side]; }
  const TH1D* MrpcMinusSc() const { return fMrpcMinusSc; }
  const TH1D* ScMrpcTf() const { return fScMrpcTf; }
  // DAQ/analysis (valid after Update()).
  const TH1D* PassVsWindow() const { return fPassVsWindow; }
  const TH1D* ExcessSummary() const { return fExcessSummary; }
  const TH1D* ScPairsPerTf() const { return fScPairsPerTf; }
  const TH2D* CorrSignal() const { return fCorrSignal; }
  const TH2D* CorrSideband() const { return fCorrSideband; }
  const TH2D* CorrExcess() const { return fCorrExcess; }
  const TH2D* CorrSignalQuiet() const { return fCorrSignalQuiet; }
  const TH2D* CorrExcessQuiet() const { return fCorrExcessQuiet; }
  const TH2D* T1ClusterMatrix() const { return fT1ClusterMatrix; }
  const TH2D* T1TightClusterMatrix() const { return fT1TightClusterMatrix; }
  const TH2D* ScMrpcClusterMatrix() const { return fScMrpcClusterMatrix; }
  const TH1D* T1Leading(std::uint32_t fem, int channel) const;
  const TH1D* T1SelectedLeading(std::uint32_t fem, int channel) const;
  const TH1D* T1SelectedTot(std::uint32_t fem, int channel) const;
  // SC module zero selects SC1 and module one selects SC2
  const TH1D* LeadingMinusScPair(std::uint32_t fem, int channel, int scModule) const;
  const TH1D* T1LeadingMinusScPair(std::uint32_t fem, int channel, int scModule) const;
  const TH1D* LeadingMinusMrpcPair(std::uint32_t fem, int channel, int mrpcGroup) const;
  const TH1D* T1LeadingMinusMrpcPair(std::uint32_t fem, int channel, int mrpcGroup) const;
  const TH1D* Strip4LeadingMinusMrpcPair(std::uint32_t fem, int channel, int mrpcGroup) const;
  const TH1D* MrpcLeadingMinusScPair(std::uint32_t fem, int channel, int scModule) const {
    return LeadingMinusScPair(fem, channel, scModule);
  }
  // Histogram folder of a plane below E88/ (for example SC1, AC/SUM_QTC); see DisplayFolder in E88Module.cc.
  static std::string DisplayFolder(const Plane& plane);
  // Range [ns] of the time relative to the nearest SC mean time that the plane's histograms show (dt_sc_meantime).
  // Setting window.<folder> with the display folder written with '_' for '/' (for example window.AC_SUM_QTC), else
  // window.<detector>, else [-200, 200]. A hit outside the range is only counted in the overflow bins.
  static std::pair<double, double> TimeWindow(const Settings& settings, const Plane& plane);

 private:
  struct Hit {
    double t = 0;
    double tot = 0;
    std::size_t id = 0;
    std::size_t mapIndex = 0;
  };
  struct PlaneState {
    int sideCount = 1;
    double pairWindow = 0;  // 0: no two-ended pairing
    std::vector<std::vector<Hit>> hits;  // per (segment * nSides + side), cleared every time frame
    std::uint64_t pairsTotal = 0;
    TH2D* hitPattern = nullptr;  // segment x (down, up) for two-ended planes
    // Per side (index = side number of the channel map: 0 up, 1 down), binned by segment and labelled with
    // the channel names.
    std::vector<TH1D*> sideHits;  // leading edges before any coincidence
    std::vector<TH2D*> tot;
    std::vector<TH2D*> dtOrigin;
    TH1D* pairs = nullptr;
    TH2D* pairDt = nullptr;
    TH2D* grid = nullptr;  // AC 3x3 view
  };
  // T1 or B2TT record waiting for its partner (times in ns from the start of the run).
  struct Pending {
    double t = 0;
    bool matched = false;
  };

  struct LeadingChannel {
    std::size_t mapIndex = 0;
    TH1D* hist = nullptr;
    std::vector<Hit> pendingHits;
    std::vector<double> pendingT1;
    std::vector<Hit> currentHits;
    std::int64_t lastFrame = 0;
    bool canCarry = false;
  };
  struct LeadingFrames {
    std::int64_t first = 0;
    std::int64_t last = 0;
    bool seen = false;
    bool valid = true;
  };
  struct DetectorScChannel {
    std::size_t mapIndex = 0;
    std::array<TH1D*, 2> time{};
    std::array<TH1D*, 2> t1Time{};
  };
  struct RefcMrpcChannel {
    std::size_t mapIndex = 0;
    int group = 0;
    TH1D* time = nullptr;
    TH1D* t1Time = nullptr;
    TH1D* strip4Time = nullptr;
    TH1D* stripMultiplicity = nullptr;
    TH1D* t1StripMultiplicity = nullptr;
  };
  struct ClusterPair {
    double time = 0;
    int cluster = 0;
  };
  struct TightMrpcPair {
    double early = 0;
    double late = 0;
    int cluster = 0;
    double MeanTime() const { return 0.5 * (early + late); }
  };
  struct ScAnalysisFrame {
    ::TimeFrame::Header header{};
    bool contiguous = true;
    bool aligned = false;
    std::int64_t first = 0;
    std::int64_t last = 0;
    double start = 0;
    std::vector<std::vector<std::vector<Hit>>> hits;
    std::vector<double> sc, mrpc, t1;
    std::vector<int> scCounters, mrpcCounters;
    std::vector<std::array<Hit, 2>> scHits;
    std::vector<TightMrpcPair> tightMrpc;
    std::unordered_map<std::uint32_t, LeadingFrames> coverage;
  };

  void CollectFrame(const format::TimeFrameView& tf, const monitor::FrameContext& ctx);
  void QueueScAnalysis(ScAnalysisFrame frame);
  void FinishScAnalysis(ScAnalysisFrame frame, const std::vector<double>& futureMrpc = {});
  void AnalyseScFrame(const format::TimeFrameView& tf, const monitor::FrameContext& ctx,
                      std::vector<TightMrpcPair>& tightMrpc);
  void FillT1ClusterMatrix(const format::TimeFrameView& tf, const monitor::FrameContext& ctx);
  void FinalizeT1ClusterMatrix(double before);
  void ClearT1ClusterMatrix();
  void FillT1TightClusterMatrix(const format::TimeFrameView& tf, const monitor::FrameContext& ctx,
                                std::vector<TightMrpcPair>& currentMrpc);
  void ClearT1TightClusterMatrix();
  void DrawMatrixBoundary();
  void FillScMrpcClusterMatrix(const format::TimeFrameView& tf, const monitor::FrameContext& ctx);
  void FinalizeScMrpcClusterMatrix(double through);
  void ClearScMrpcClusterMatrix();
  void FillT1Leading(const format::TimeFrameView& tf, const monitor::FrameContext& ctx);
  void ClearT1Leading();
  void FillDetectorScLeading(const std::array<std::vector<std::size_t>, 2>& origins);
  void FillRefcMrpcLeading();
  void HandleRecord(const std::uint64_t* words, std::size_t n, std::uint32_t tfFrame, double runSeconds);
  void AddT1(double t);
  void AddRecord(double t);
  void FinalizePending(double before);
  void AnalyseNoise(std::size_t second);

  E88Config fConfig;
  std::vector<PlaneState> fPlanes;
  std::vector<TH1D*> fChannelTot;
  std::vector<TH1D*> fSelectedLeading, fSelectedTot;
  std::vector<LeadingChannel> fLeadingChannels;
  std::vector<DetectorScChannel> fDetectorScChannels;
  std::vector<RefcMrpcChannel> fRefcMrpcChannels;
  std::unordered_map<std::uint32_t, LeadingFrames> fLeadingFrames;
  std::vector<double> fLeadingT1;
  int fT1 = -1;  // index of the channel named "T1" in the channel map
  int fScOr = -1, fMrpcOr = -1;  // channels named "SC-OR" and "MRPC-OR" (HUL-Trigger OR signals), -1 when not mapped
  std::vector<std::uint64_t> fChannelHits;  // per mapped channel
  std::unordered_map<std::uint32_t, std::uint64_t> fFemFrames;
  std::map<std::uint64_t, std::uint64_t> fUnmapped;  // address -> hits
  std::vector<std::string> fDead;
  std::vector<double> fOrigins;      // SC mean times of the current time frame (ns from the time frame start)
  std::vector<double> fMrpcPairs;    // MRPC pair mean times of the current time frame, same reference
  // Counter of each pair of fOrigins and fMrpcPairs (same order): SC axis index (the segments of the SC planes one after the other)
  // and MRPC axis index (the segments of the MRPC planes one after the other).
  std::vector<int> fOriginCounters, fMrpcCounters;
  std::vector<std::array<Hit, 2>> fOriginHits;
  std::vector<std::tuple<int, int, int>> fScCounterKeys;
  std::vector<int> fScCounterModules;
  std::vector<int> fRefcMrpcCounterSegments;
  std::vector<std::uint32_t> fScSelectionFems;
  std::optional<ScAnalysisFrame> fPendingScAnalysis;
  std::vector<double> fScSelectionMrpcTail;
  std::optional<double> fLastAcceptedSc;
  std::int64_t fScSelectionLastFrame = 0;
  bool fScSelectionCanCarry = false;
  std::uint64_t fScAnalysisFrames = 0;
  std::vector<int> fPlaneOffset;  // per plane: first index on its detector's axis
  int fNumScCounters = 0, fNumMrpcCounters = 0;
  TH2D* fT1ClusterMatrix = nullptr;
  monitor::HistRegistry* fRegistry = nullptr;
  TH2D* fT1TightClusterMatrix = nullptr;
  std::vector<ClusterPair> fTightScPairs;
  std::vector<TightMrpcPair> fTightMrpcPairs;
  std::int64_t fTightLastFrame = 0;
  bool fTightCanCarry = false;
  double fMatrixScWindow[2] = {0, 400};
  double fMatrixMrpcWindow[2] = {0, 400};
  std::vector<int> fMatrixScClusters, fMatrixMrpcClusters;
  std::vector<std::uint32_t> fMatrixFems;
  std::vector<ClusterPair> fMatrixScPairs, fMatrixMrpcPairs;
  std::vector<double> fMatrixT1;
  std::int64_t fMatrixLastFrame = 0;
  bool fMatrixCanCarry = false;
  TH2D* fScMrpcClusterMatrix = nullptr;
  std::vector<std::uint32_t> fCoincidenceFems;
  std::vector<ClusterPair> fCoincidenceScPairs, fCoincidenceMrpcPairs;
  std::bitset<22 * 12> fCoincidenceSeen;
  double fCoincidenceWindowEnd = 0;
  std::int64_t fCoincidenceLastFrame = 0;
  bool fCoincidenceWindowActive = false;
  bool fCoincidenceCanCarry = false;
  std::vector<double> fT1Times;      // same reference
  std::vector<double> fRecordTimes;  // same reference
  std::deque<Pending> fPendingT1;
  std::deque<Pending> fPendingRecords;
  std::uint64_t fT1Finalized = 0;
  std::uint64_t fRecordsFinalized = 0;
  double fTfStartNs = 0;
  Counts fCounts;
  bool fHaveEvent = false;
  std::uint16_t fLastSpill = 0;
  std::uint32_t fLastEvent = 0;
  bool fHaveFirstFrame = false;
  std::uint32_t fPrevFrame = 0;
  std::uint64_t fFrameSpan = 0;
  std::uint64_t fTimeFrames = 0;

  TH1D* fCounters = nullptr;
  TH1D* fT1VsTime = nullptr;
  TH1D* fB2ttVsTime = nullptr;
  TH1D* fT1MinusSc = nullptr;
  // SC and MRPC pairs (the selection of the SC and MRPC coincidence filter): MRPC pair - SC pair mean time and counts.
  TH1D* fMrpcMinusSc = nullptr;
  TH1D* fScMrpcTf = nullptr;  // bins: time frames, with an SC pair and an MRPC pair, with a coincidence
  double fScMrpcWindow[2] = {-50, 50};
  bool fHaveScMrpcWindow = false;
  TH1D* fB2ttMinusT1 = nullptr;
  TH1D* fEventIdStep = nullptr;

  // Time frames with an SC up/down pair (selection of the SC coincidence filter).
  TH1D* fScPairTf = nullptr;              // bins: time frames, with an SC pair
  TH1D* fScPairTfFraction = nullptr;      // fraction per second of run time
  std::vector<std::uint64_t> fTfPerSecond, fScPairTfPerSecond;

  // How much the noise lets the selections work (DAQ/analysis): pairs per time frame, the fraction of time frames that an SC and MRPC
  // coincidence would keep, the rates of the trigger signals and the excess of the time difference (signal window against the sidebands).
  static constexpr int kNumPassWindows = 6;
  static constexpr double kPassWindowsNs[kNumPassWindows] = {5, 10, 20, 50, 100, 200};
  TH1D* fScPairsPerTf = nullptr;
  TH1D* fMrpcPairsPerTf = nullptr;
  TH1D* fPassVsWindow = nullptr;      // fraction of time frames with an SC pair and an MRPC pair within +-window
  TH1D* fPassVsTime = nullptr;        // fraction per second of run time (window e88sw_mrpc, else +-100 ns)
  TH1D* fScOrVsTime = nullptr;
  TH1D* fMrpcOrVsTime = nullptr;
  TH1D* fT1TfFraction = nullptr;      // fraction of time frames with a T1 per second
  TH1D* fExcessVsTime = nullptr;      // signal window minus scaled sidebands per second
  TH1D* fSignificanceVsTime = nullptr;  // significance of the cumulative excess
  TH1D* fExcessSummary = nullptr;     // bins: signal window, scaled sidebands, excess
  // Which SC counter is hit together with which MRPC strip (pairs whose time difference is in the signal window), the same for the
  // sidebands scaled to the signal window, and the excess: to check the acceptance pattern of the matrix trigger.
  TH2D* fCorrSignal = nullptr;
  TH2D* fCorrSideband = nullptr;
  TH2D* fCorrExcess = nullptr;
  // The same without the noisy MRPC strips: a strip is left out when its count in the signal window is more than
  // analysis_noisy_factor (default 3) times the median over the strips. The left-out strips are named in the title.
  TH2D* fCorrSignalQuiet = nullptr;
  TH2D* fCorrExcessQuiet = nullptr;
  double fNoisyFactor = 3;
  double fSignalNs[2] = {-10, 6};
  double fSidebandNs[2] = {20, 60};
  std::uint64_t fPassWindow[kNumPassWindows] = {};
  std::uint64_t fSignalPairs = 0, fSidebandPairs = 0;
  std::vector<std::uint64_t> fScOrPerSecond, fMrpcOrPerSecond;  // leading edges per second of run time
  std::vector<std::uint64_t> fPassPerSecond, fT1TfPerSecond, fSignalPerSecond, fSidebandPerSecond;

  // B2TT receiver records (DAQ/B2TT).
  TH1D* fB2ttTypes = nullptr;
  TH1D* fB2ttTriggerType = nullptr;
  TH1D* fB2ttEventKind = nullptr;
  TH1D* fB2ttFlags = nullptr;
  TH1D* fB2ttSequenceStep = nullptr;
  TH1D* fB2ttSpillVsTime = nullptr;
  TH1D* fB2ttPerSpill = nullptr;
  TH1D* fB2ttResyncVsTime = nullptr;
  TH1D* fB2ttErrorVsTime = nullptr;
  TH1D* fB2ttInterval = nullptr;
  TH1D* fB2ttFrameOffset = nullptr;
  bool fHaveSequence = false;
  std::uint32_t fLastSequence = 0;
  bool fHaveResync = false;
  std::uint8_t fLastResync = 0;
  bool fHaveRecordTime = false;
  std::uint32_t fLastRecordFrame = 0;
  std::uint16_t fLastRecordCount = 0;
  bool fSpillComplete = false;   // the current spill was seen from its start without skipped time frames
  std::uint64_t fSpillTriggers = 0;
};

}  // namespace nda::e88
