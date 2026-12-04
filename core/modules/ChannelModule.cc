#include "modules/ChannelModule.hh"

#include <cmath>

#include <TH1D.h>
#include <TH2D.h>

#include <algorithm>
#include <sstream>

#include "format/PulseWidth.hh"
#include "monitor/HistRegistry.hh"

namespace nda::modules {

namespace {
enum KindBin {
  kBinLeading = 1,
  kBinTrailing,
  kBinLeadingWithoutTot,
  kBinPairLeadingFirst,
  kBinPairTrailingFirst,
  kBinUnpairedLeading,
  kBinUnpairedTrailing,
  kBinThrottlingT1Start,
  kBinThrottlingT1End,
  kBinThrottlingT2Start,
  kBinThrottlingT2End
};

std::string ChannelList(const std::vector<std::uint32_t>& channels) {
  std::ostringstream os;
  const std::size_t shown = std::min<std::size_t>(channels.size(), 16);
  for (std::size_t i = 0; i < shown; ++i) os << (i ? " " : "") << channels[i];
  if (shown < channels.size()) os << " ...";
  return os.str();
}
}  // namespace

ChannelModule::ChannelModule(Options options) : fOptions(options), fFems(options.maxFems) {}

void ChannelModule::Book(monitor::HistRegistry& registry) { fRegistry = &registry; }

void ChannelModule::BeginRun(const monitor::RunInfo&) {
  for (auto& d : fData) {
    std::fill(d->leading.begin(), d->leading.end(), 0);
    std::fill(d->trailing.begin(), d->trailing.end(), 0);
    std::fill(d->leadingAtLastUpdate.begin(), d->leadingAtLastUpdate.end(), 0);
    d->leadingWithoutTot = d->frames = d->framesAtLastUpdate = 0;
    d->pairsLeadingFirst = d->pairsTrailingFirst = d->unpairedLeading = d->unpairedTrailing = 0;
    std::fill(d->pendingKind.begin(), d->pendingKind.end(), 0);
    d->silentChannels.clear();
    d->hotChannels.clear();
  }
}

ChannelModule::FemData& ChannelModule::Get(std::uint32_t femId, std::uint32_t femType) {
  bool isNew = false;
  const int index = fFems.Index(femId, isNew);
  if (!isNew) return *fData[index];
  auto d = std::make_unique<FemData>();
  d->femId = femId;
  d->kind = format::KindOfFemType(femType);
  d->nChannels = format::NumChannelBins(d->kind);
  d->leading.assign(d->nChannels, 0);
  d->trailing.assign(d->nChannels, 0);
  d->leadingAtLastUpdate.assign(d->nChannels, 0);
  d->pendingKind.assign(d->nChannels, 0);
  d->pendingTdc.assign(d->nChannels, 0);
  d->pendingFrame.assign(d->nChannels, 0);
  const std::string label = FemLabel(femId);
  const std::string folder = "Channels/" + label;
  const int n = d->nChannels;
  const double totMax = d->kind == format::TdcKind::kLowResolution ? fOptions.totMaxNsLow : fOptions.totMaxNsHigh;
  const double frameUs = format::kHeartbeatFrameSeconds * 1e6;
  d->hitPattern = fRegistry->Book1D(folder, "hit_pattern", (label + " leading edges;channel;hits").c_str(), n, 0, n);
  d->rate = fRegistry->Book1D(folder, "rate", (label + " leading edge rate;channel;rate [Hz]").c_str(), n, 0, n);
  fRegistry->MarkInstant(d->rate);
  d->tot = fRegistry->Book2D(folder, "tot", (label + " ToT;channel;ToT [ns]").c_str(), n, 0, n, fOptions.totBins, -10,
                             totMax);
  d->rawTot = fRegistry->Book2D(folder, "raw_tot", (label + " raw ToT field;channel;raw ToT [ns]").c_str(),
                                n, 0, n, fOptions.totBins, -10, totMax);
  d->pairDt = fRegistry->Book2D(folder, "pair_dt",
                                (label + " trailing - leading of the same channel (words without ToT);channel;trailing - leading [ns]").c_str(), n, 0,
                                n, fOptions.pairDtBins, fOptions.pairDtMinNs, fOptions.pairDtMaxNs);
  d->time = fRegistry->Book2D(folder, "time_in_frame",
                              (label + " leading edge time in the heartbeat frame;channel;time [#mus]").c_str(), n, 0,
                              n, fOptions.timeBins, 0, frameUs);
  d->kinds = fRegistry->Book1D(folder, "edge_kinds", (label + " TDC words;;words").c_str(),
                              kBinThrottlingT2End, 0.5, kBinThrottlingT2End + 0.5);
  d->kinds->GetXaxis()->SetBinLabel(kBinLeading, "leading");
  d->kinds->GetXaxis()->SetBinLabel(kBinTrailing, "trailing");
  d->kinds->GetXaxis()->SetBinLabel(kBinLeadingWithoutTot, "leading, ToT = 0");
  d->kinds->GetXaxis()->SetBinLabel(kBinPairLeadingFirst, "pair: leading, trailing");
  d->kinds->GetXaxis()->SetBinLabel(kBinPairTrailingFirst, "pair: trailing, leading");
  d->kinds->GetXaxis()->SetBinLabel(kBinUnpairedLeading, "leading, no trailing");
  d->kinds->GetXaxis()->SetBinLabel(kBinUnpairedTrailing, "trailing, no leading");
  d->kinds->GetXaxis()->SetBinLabel(kBinThrottlingT1Start, "throttling T1 start");
  d->kinds->GetXaxis()->SetBinLabel(kBinThrottlingT1End, "throttling T1 end");
  d->kinds->GetXaxis()->SetBinLabel(kBinThrottlingT2Start, "throttling T2 start");
  d->kinds->GetXaxis()->SetBinLabel(kBinThrottlingT2End, "throttling T2 end");
  fData.push_back(std::move(d));
  return *fData.back();
}

void ChannelModule::Flush(FemData& d) {
  for (int ch = 0; ch < d.nChannels; ++ch) {
    if (d.pendingKind[ch] == 0) continue;
    if (d.pendingKind[ch] == 1) {
      ++d.unpairedLeading;
      d.kinds->Fill(kBinUnpairedLeading);
    } else {
      ++d.unpairedTrailing;
      d.kinds->Fill(kBinUnpairedTrailing);
    }
    d.pendingKind[ch] = 0;
  }
}

// Called at the start of a heartbeat frame with its number (-1: not known). A word that waits for its partner is kept for the
// next frame only: from older frames, or when the frame number is not known, it is left unpaired.
void ChannelModule::Age(FemData& d, std::int64_t frame) {
  for (int ch = 0; ch < d.nChannels; ++ch) {
    if (d.pendingKind[ch] == 0) continue;
    const std::int64_t gap = frame < 0 ? 2 : static_cast<std::int64_t>((static_cast<std::uint32_t>(frame) - d.pendingFrame[ch]) & 0xFFFFFF);
    if (gap <= 1) continue;
    ++(d.pendingKind[ch] == 1 ? d.unpairedLeading : d.unpairedTrailing);
    d.kinds->Fill(d.pendingKind[ch] == 1 ? kBinUnpairedLeading : kBinUnpairedTrailing);
    d.pendingKind[ch] = 0;
  }
}

// One edge word of a channel without a ToT of its own, in heartbeat frame `frame` (-1: not known). It closes the pending word of
// the opposite kind into a pair when the two are within the window, and otherwise replaces the pending word (which is then
// left unpaired).
void ChannelModule::Pair(FemData& d, std::uint32_t channel, bool leading, std::uint32_t tdc, std::int64_t frame, double unit) {
  constexpr double kFrameTicks = 536870912.0;  // 2^29: the time fields span one heartbeat frame
  const std::uint8_t kind = leading ? 1 : 2;
  std::uint8_t& pending = d.pendingKind[channel];
  if (pending != 0 && pending != kind) {
    // Without a frame number nothing is carried over (the pending words are left unpaired at the end of the frame), so they are from this frame.
    const std::int64_t gap = frame < 0 ? 0 : static_cast<std::int64_t>((static_cast<std::uint32_t>(frame) - d.pendingFrame[channel]) & 0xFFFFFF);
    // time of this word minus time of the pending word, in ticks; the pending word is at most one frame older
    const double since = static_cast<double>(tdc) + static_cast<double>(gap) * kFrameTicks - static_cast<double>(d.pendingTdc[channel]);
    if (gap <= 1 && std::abs(since * unit) <= fOptions.pairWindowNs) {
      const double dt = (leading ? -since : since) * unit;  // trailing - leading
      d.pairDt->Fill(channel, dt);
      if (pending == 1) {
        ++d.pairsLeadingFirst;
        d.kinds->Fill(kBinPairLeadingFirst);
      } else {
        ++d.pairsTrailingFirst;
        d.kinds->Fill(kBinPairTrailingFirst);
      }
      pending = 0;
      return;
    }
  }
  if (pending == 1) {
    ++d.unpairedLeading;
    d.kinds->Fill(kBinUnpairedLeading);
  } else if (pending == 2) {
    ++d.unpairedTrailing;
    d.kinds->Fill(kBinUnpairedTrailing);
  }
  pending = kind;
  d.pendingTdc[channel] = tdc;
  d.pendingFrame[channel] = frame < 0 ? 0 : static_cast<std::uint32_t>(frame);
}

void ChannelModule::Process(const format::TimeFrameView& tf, const monitor::FrameContext& ctx) {
  static const format::WordStream kPlainWords;
  const format::WordStream& stream = ctx.words ? *ctx.words : kPlainWords;
  for (const auto& stf : tf.subFrames) {
    if (fFems.Find(stf.header->femId) < 0 && fFems.Size() >= fFems.Capacity()) continue;
    auto& d = Get(stf.header->femId, stf.header->femType);
    if (d.kind == format::TdcKind::kUnknown) continue;
    const double unit = format::TdcUnitNs(d.kind);
    const bool pairing = d.kind == format::TdcKind::kHighResolution;
    for (const auto& hbf : stf.frames) {
      std::int64_t frameNumber = -1;
      if (pairing) {
        const std::size_t n = hbf.nWords;
        if (n >= 2 && format::HeadOf(hbf.words[n - 2]) == format::kHeartbeat1 && format::HeadOf(hbf.words[n - 1]) == format::kHeartbeat2)
          frameNumber = format::DecodeHeartbeat1(hbf.words[n - 2]).frameNumber;
        Age(d, frameNumber);
      }
      stream.ForEach(hbf, [&](std::uint64_t w, format::WordRole role, std::size_t) {
        if (role != format::WordRole::kWord) return;
        const std::uint8_t head = format::HeadOf(w);
        if (head == format::kHeartbeat1) {
          ++d.frames;
          return;
        }
        switch (head) {
          case format::kThrottlingT1Start: d.kinds->Fill(kBinThrottlingT1Start); return;
          case format::kThrottlingT1End: d.kinds->Fill(kBinThrottlingT1End); return;
          case format::kThrottlingT2Start: d.kinds->Fill(kBinThrottlingT2Start); return;
          case format::kThrottlingT2End: d.kinds->Fill(kBinThrottlingT2End); return;
          default: break;
        }
        if (head != format::kLeading && head != format::kTrailing) return;
        const auto hit = format::DecodeTdc(w, d.kind);
        if (static_cast<int>(hit.channel) >= d.nChannels) return;
        if (!hit.leading) {
          ++d.trailing[hit.channel];
          d.kinds->Fill(kBinTrailing);
          if (pairing) Pair(d, hit.channel, false, hit.tdc, frameNumber, unit);
          return;
        }
        ++d.leading[hit.channel];
        d.kinds->Fill(kBinLeading);
        d.time->Fill(hit.channel, hit.tdc * unit * 1e-3);
        if (hit.tot == 0) {
          ++d.leadingWithoutTot;
          d.kinds->Fill(kBinLeadingWithoutTot);
          if (pairing) Pair(d, hit.channel, true, hit.tdc, frameNumber, unit);
        } else {
          d.rawTot->Fill(hit.channel, hit.tot * unit);
        }
      });
      if (pairing && frameNumber < 0) Flush(d);
      std::vector<format::LeadingPulse> uncached;
      const auto& pulses = ctx.pulses ? ctx.pulses->Get(hbf, d.kind) :
          (uncached = format::ReconstructPulseWidths(hbf, d.kind, stream));
      for (const auto& pulse : pulses) {
        if (pulse.width > 0) d.tot->Fill(pulse.channel, pulse.width * unit);
      }
    }
  }
}

void ChannelModule::Update() {
  for (auto& dp : fData) {
    auto& d = *dp;
    const double live = static_cast<double>(d.frames) * format::kHeartbeatFrameSeconds;
    std::vector<double> active;
    for (int ch = 0; ch < d.nChannels; ++ch) {
      d.hitPattern->SetBinContent(ch + 1, static_cast<double>(d.leading[ch]));
      const double r = live > 0 ? d.leading[ch] / live : 0;
      d.rate->SetBinContent(ch + 1, r);
      if (r > 0) active.push_back(r);
    }
    d.hotChannels.clear();
    if (active.size() >= 3) {
      std::nth_element(active.begin(), active.begin() + active.size() / 2, active.end());
      const double median = active[active.size() / 2];
      for (int ch = 0; ch < d.nChannels; ++ch) {
        if (live > 0 && d.leading[ch] / live > fOptions.hotFactor * median) d.hotChannels.push_back(ch);
      }
    }
    const double interval = static_cast<double>(d.frames - d.framesAtLastUpdate) * format::kHeartbeatFrameSeconds;
    if (interval >= fOptions.silentMinSeconds) {
      d.silentChannels.clear();
      for (int ch = 0; ch < d.nChannels; ++ch) {
        const double r = live > 0 ? d.leading[ch] / live : 0;
        if (r >= fOptions.silentMinRateHz && r * interval >= 5 && d.leading[ch] == d.leadingAtLastUpdate[ch]) {
          d.silentChannels.push_back(ch);
        }
      }
      d.leadingAtLastUpdate = d.leading;
      d.framesAtLastUpdate = d.frames;
    }
  }
}

void ChannelModule::Report(monitor::WarningList& out) const {
  for (const auto& dp : fData) {
    const auto& d = *dp;
    const std::string fem = FemLabel(d.femId);
    if (!d.hotChannels.empty()) {
      out.push_back({monitor::Check::kChannels, monitor::Severity::kWarning, Name(),
                     fem + ": hot channels " + ChannelList(d.hotChannels)});
    }
    if (!d.silentChannels.empty()) {
      out.push_back({monitor::Check::kChannels, monitor::Severity::kError, Name(),
                     fem + ": channels went silent " + ChannelList(d.silentChannels)});
    }
  }
}

}  // namespace nda::modules
