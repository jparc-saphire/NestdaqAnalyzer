// Reconstruct pulse widths from leading and subsequent trailing edges.
#pragma once

#include <algorithm>
#include <array>
#include <unordered_map>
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

// Create one cache per time frame and keep the input words unchanged until it is destroyed
class PulseWidthCache {
 public:
  explicit PulseWidthCache(const WordStream& stream) : fStream(stream) {}

  const std::vector<LeadingPulse>& Get(const HeartbeatFrameView& hbf, TdcKind kind) {
    const Key key{hbf.words, hbf.nWords, kind};
    auto found = fPulses.find(key);
    if (found != fPulses.end()) return found->second;
    return fPulses.emplace(key, ReconstructPulseWidths(hbf, kind, fStream)).first->second;
  }

 private:
  struct Key {
    const std::uint64_t* words;
    std::size_t count;
    TdcKind kind;
    bool operator==(const Key& other) const {
      return words == other.words && count == other.count && kind == other.kind;
    }
  };
  struct Hash {
    std::size_t operator()(const Key& key) const {
      return std::hash<const std::uint64_t*>{}(key.words) ^
             (std::hash<std::size_t>{}(key.count) << 1) ^ (static_cast<std::size_t>(key.kind) << 2);
    }
  };
  const WordStream& fStream;
  std::unordered_map<Key, std::vector<LeadingPulse>, Hash> fPulses;
};

}  // namespace nda::format
