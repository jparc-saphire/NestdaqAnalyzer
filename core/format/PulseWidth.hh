// Reconstruct pulse widths from leading and subsequent trailing edges.
#pragma once

#include <algorithm>
#include <array>
#include <vector>

#include "format/WordStream.hh"

namespace nda::format {

struct LeadingPulse {
  std::uint32_t channel = 0;
  std::uint32_t start = 0;
  std::uint32_t width = 0;
  std::size_t startWordIndex = 0;
};

inline std::vector<LeadingPulse> ReconstructPulseWidths(const HeartbeatFrameView& hbf,
                                                         TdcKind kind, const WordStream& stream) {
  std::vector<LeadingPulse> pulses;
  if (kind == TdcKind::kUnknown) return pulses;
  struct Edge {
    TdcHit hit;
    std::size_t wordIndex;
  };
  std::vector<Edge> edges;
  std::size_t wordIndex = 0;
  std::array<bool, 256> throttled{};
  stream.ForEach(hbf, [&](std::uint64_t word, WordRole role, std::size_t) {
    const auto index = wordIndex++;
    if (role != WordRole::kWord) return;
    const auto head = HeadOf(word);
    if (head == kLeading || head == kTrailing) {
      edges.push_back({DecodeTdc(word, kind), index});
    } else if (head == kThrottlingT1Start || head == kThrottlingT1End ||
               head == kThrottlingT2Start || head == kThrottlingT2End) {
      throttled[DecodeTdc(word, kind).channel] = true;
    }
  });
  std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
    return a.hit.channel < b.hit.channel || (a.hit.channel == b.hit.channel && a.hit.tdc < b.hit.tdc);
  });
  bool pending = false;
  std::uint32_t channel = 256;
  for (const auto& entry : edges) {
    const auto& edge = entry.hit;
    if (edge.channel != channel) {
      pending = false;
      channel = edge.channel;
    }
    if (edge.leading) {
      pulses.push_back({channel, edge.tdc, 0, entry.wordIndex});
      pending = true;
    } else if (pending) {
      auto& pulse = pulses.back();
      if (!throttled[channel] && edge.tdc > pulse.start) pulse.width = edge.tdc - pulse.start;
      pending = false;
    }
  }
  return pulses;
}

}  // namespace nda::format
