#pragma once

#include <array>
#include <bitset>
#include <string>
#include <vector>

namespace nda::e88 {

inline constexpr int kMatrixScClusters = 22;
inline constexpr int kMatrixMrpcClusters = 12;

struct HulMatrix2D {
  std::array<std::bitset<64>, 28> rows;
};

// The mask index is SC cluster times MRPC cluster count plus MRPC cluster
using ClusterMatrixMask = std::bitset<kMatrixScClusters * kMatrixMrpcClusters>;

bool ReadHulMatrix2D(const std::string& path, HulMatrix2D& out, std::string& error);
bool ProjectMatrix(const HulMatrix2D& matrix, const std::array<int, kMatrixScClusters>& schMap,
                   const std::array<int, kMatrixMrpcClusters>& tofMap, ClusterMatrixMask& mask,
                   std::string& error);
std::vector<std::array<double, 4>> BoundarySegments(const ClusterMatrixMask& mask);

}  // namespace nda::e88
