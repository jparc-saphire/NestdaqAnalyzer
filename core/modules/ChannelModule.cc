#include "modules/ChannelModule.hh"

#include <TH1D.h>
#include <TH2D.h>

#include <algorithm>
#include <sstream>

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
  kBinUnpairedTrailing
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
  const std::string label = FemLabel(femId);
  const std::string folder = "Channels/" + label;
  const int n = d->nChannels;
  const double totMax = d->kind == format::TdcKind::kLowResolution ? fOptions.totMaxNsLow : fOptions.totMaxNsHigh;
  const double frameUs = format::kHeartbeatFrameSeconds * 1e6;
  d->hitPattern = fRegistry->Book1D(folder, "hit_pattern", (label + " leading edges;channel;hits").c_str(), n, 0, n);
  d->rate = fRegistry->Book1D(folder, "rate", (label + " leading edge rate;channel;rate [Hz]").c_str(), n, 0, n);
  fRegistry->MarkInstant(d->rate);
  d->tot = fRegistry->Book2D(folder, "tot", (label + " ToT;channel;ToT [ns]").c_str(), n, 0, n, fOptions.totBins, 0,
                             totMax);
  d->pairDt = fRegistry->Book2D(folder, "pair_dt",
                                (label + " trailing - leading of the same channel (words without ToT);channel;trailing - leading [ns]").c_str(), n, 0,
                                n, fOptions.pairDtBins, fOptions.pairDtMinNs, fOptions.pairDtMaxNs);
  d->time = fRegistry->Book2D(folder, "time_in_frame",
                              (label + " leading edge time in the heartbeat frame;channel;time [#mus]").c_str(), n, 0,
                              n, fOptions.timeBins, 0, frameUs);
  d->kinds = fRegistry->Book1D(folder, "edge_kinds", (label + " TDC words;;words").c_str(), 7, 0.5, 7.5);
  d->kinds->GetXaxis()->SetBinLabel(kBinLeading, "leading");
  d->kinds->GetXaxis()->SetBinLabel(kBinTrailing, "trailing");
  d->kinds->GetXaxis()->SetBinLabel(kBinLeadingWithoutTot, "leading, ToT = 0");
  d->kinds->GetXaxis()->SetBinLabel(kBinPairLeadingFirst, "pair: leading, trailing");
  d->kinds->GetXaxis()->SetBinLabel(kBinPairTrailingFirst, "pair: trailing, leading");
  d->kinds->GetXaxis()->SetBinLabel(kBinUnpairedLeading, "leading, no trailing");
  d->kinds->GetXaxis()->SetBinLabel(kBinUnpairedTrailing, "trailing, no leading");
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

// One edge word of a channel without a ToT of its own. It closes the pending edge of the opposite kind into a pair, and replaces
// (and so leaves unpaired) a pending edge of the same kind.
void ChannelModule::Pair(FemData& d, std::uint32_t channel, bool leading, std::uint32_t tdc, double unit) {
  const std::uint8_t kind = leading ? 1 : 2;
  std::uint8_t& pending = d.pendingKind[channel];
  if (pending != 0 && pending != kind) {
    const std::int64_t lead = leading ? tdc : d.pendingTdc[channel];
    const std::int64_t trail = leading ? d.pendingTdc[channel] : tdc;
    const double dt = static_cast<double>(trail - lead) * unit;
    d.pairDt->Fill(channel, dt);
    if (pending == 1) {
      ++d.pairsLeadingFirst;
      d.kinds->Fill(kBinPairLeadingFirst);
      if (dt > 0) d.tot->Fill(channel, dt);
    } else {
      ++d.pairsTrailingFirst;
      d.kinds->Fill(kBinPairTrailingFirst);
    }
    pending = 0;
    return;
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
      stream.ForEach(hbf, [&](std::uint64_t w, format::WordRole role, std::size_t) {
        if (role != format::WordRole::kWord) return;
        const std::uint8_t head = format::HeadOf(w);
        if (head == format::kHeartbeat1) {
          ++d.frames;
          return;
        }
        if (head != format::kLeading && head != format::kTrailing) return;
        const auto hit = format::DecodeTdc(w, d.kind);
        if (static_cast<int>(hit.channel) >= d.nChannels) return;
        if (!hit.leading) {
          ++d.trailing[hit.channel];
          d.kinds->Fill(kBinTrailing);
          if (pairing) Pair(d, hit.channel, false, hit.tdc, unit);
          return;
        }
        ++d.leading[hit.channel];
        d.kinds->Fill(kBinLeading);
        d.time->Fill(hit.channel, hit.tdc * unit * 1e-3);
        if (hit.tot == 0) {
          ++d.leadingWithoutTot;
          d.kinds->Fill(kBinLeadingWithoutTot);
          if (pairing) Pair(d, hit.channel, true, hit.tdc, unit);
        } else {
          d.tot->Fill(hit.channel, hit.tot * unit);
        }
      });
      if (pairing) Flush(d);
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
