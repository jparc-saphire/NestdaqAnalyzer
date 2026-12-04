// Generic per-channel monitor (no channel map needed): hit pattern, rate, ToT and time within the
// heartbeat frame for every (module, channel), with warnings for hot channels and channels that went silent.
// With the high-resolution firmware without ToT (leading words with a ToT field of 0 and separate trailing words) the ToT is
// made here: a leading word and the next trailing word of the same channel in the same heartbeat frame form a pair, and
// trailing - leading is the ToT. The two words may be in consecutive heartbeat frames (the time of the second word is then
// counted from the start of the first frame) and in consecutive time frames, but not further apart; a pair must be closer than
// `pairWindowNs`. A trailing word that comes before the leading word of its pulse (a signal of the opposite polarity without the
// polarity inversion of the mezzanine) is counted and shown in the signed time difference.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "format/TdcWord.hh"
#include "modules/FemTable.hh"
#include "monitor/Module.hh"

class TH1D;
class TH2D;

namespace nda::monitor {
class HistRegistry;
}

namespace nda::modules {

class ChannelModule : public monitor::Module {
 public:
  struct Options {
    int maxFems = 32;
    double totMaxNsHigh = 500;   // ToT axis for high-resolution TDCs [ns]
    double totMaxNsLow = 2000;   // ToT axis for low-resolution TDCs [ns]
    int totBins = 250;
    int timeBins = 512;          // time within the heartbeat frame
    double pairWindowNs = 500;   // words of one channel further apart than this are not a pair
    double pairDtMinNs = -500;   // signed trailing - leading time difference axis [ns]
    double pairDtMaxNs = 500;
    int pairDtBins = 400;
    double hotFactor = 10;       // hot: rate above this many times the median of active channels
    double silentMinRateHz = 1;  // silent: a channel above this rate got no hit since the last update
    double silentMinSeconds = 2; // ... provided at least this much data time passed since the last update
  };

  struct FemData {
    std::uint32_t femId = 0;
    format::TdcKind kind = format::TdcKind::kUnknown;
    int nChannels = 0;
    std::vector<std::uint64_t> leading;   // per channel
    std::vector<std::uint64_t> trailing;  // per channel
    std::vector<std::uint64_t> leadingAtLastUpdate;
    std::uint64_t leadingWithoutTot = 0;
    // Words without ToT (see above): pairs in the order leading, trailing (ToT made) and trailing, leading; words with no partner.
    std::uint64_t pairsLeadingFirst = 0;
    std::uint64_t pairsTrailingFirst = 0;
    std::uint64_t unpairedLeading = 0;
    std::uint64_t unpairedTrailing = 0;
    std::vector<std::uint8_t> pendingKind;  // per channel: 0 none, 1 leading, 2 trailing; waits for its partner
    std::vector<std::uint32_t> pendingTdc;
    std::vector<std::uint32_t> pendingFrame;  // heartbeat frame number (24 bits) of the pending word
    std::uint64_t frames = 0;
    std::uint64_t framesAtLastUpdate = 0;
    std::vector<std::uint32_t> silentChannels;  // found at the last update
    std::vector<std::uint32_t> hotChannels;
    TH1D* hitPattern = nullptr;
    TH1D* rate = nullptr;
    TH2D* tot = nullptr;
    TH2D* pairDt = nullptr;  // channel vs trailing - leading [ns], signed
    TH2D* time = nullptr;
    TH1D* kinds = nullptr;
  };

  ChannelModule(Options options);
  std::string Name() const override { return "Channels"; }
  void Book(monitor::HistRegistry& registry) override;
  void BeginRun(const monitor::RunInfo& run) override;
  void Process(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) override;
  void Update() override;
  void Report(monitor::WarningList& out) const override;

  int NumFems() const { return static_cast<int>(fData.size()); }
  const FemData& Fem(int index) const { return *fData[index]; }

 private:
  FemData& Get(std::uint32_t femId, std::uint32_t femType);
  void Pair(FemData& d, std::uint32_t channel, bool leading, std::uint32_t tdc, std::int64_t frame, double unit);
  static void Age(FemData& d, std::int64_t frame);
  static void Flush(FemData& d);

  Options fOptions;
  monitor::HistRegistry* fRegistry = nullptr;
  FemTable fFems;
  std::vector<std::unique_ptr<FemData>> fData;
};

}  // namespace nda::modules
