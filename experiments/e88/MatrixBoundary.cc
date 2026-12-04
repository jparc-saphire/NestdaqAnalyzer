#include "e88/MatrixBoundary.hh"

#include <charconv>
#include <fstream>
#include <sstream>

namespace nda::e88 {

namespace {

std::string SchLabel(int sch) {
  return std::string("SCH") + static_cast<char>('0' + sch / 10) + static_cast<char>('0' + sch % 10);
}

}  // namespace

bool ReadHulMatrix2D(const std::string& path, HulMatrix2D& out, std::string& error) {
  out = HulMatrix2D{};
  error.clear();
  std::ifstream input(path);
  if (!input) {
    error = path + ": cannot open matrix file";
    return false;
  }
  HulMatrix2D parsed;
  std::bitset<28> headers;
  int count = 0;
  unsigned lineNumber = 0;
  auto fail = [&](const std::string& message) {
    error = path + ":" + std::to_string(lineNumber) + ": " + message;
    return false;
  };
  std::string line;
  while (std::getline(input, line)) {
    ++lineNumber;
    const auto first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos) continue;
    if (line[first] == '#') {
      std::istringstream fields(line.substr(first + 1));
      std::string key;
      if (!(fields >> key) || key != "TOF") continue;
      std::string segment, number, extra;
      if (!(fields >> segment >> number) || segment != "segment" || (fields >> extra))
        return fail("expected TOF segment N header");
      int tof = -1;
      const auto result = std::from_chars(number.data(), number.data() + number.size(), tof);
      if (result.ec != std::errc{} || result.ptr != number.data() + number.size() || tof < 0 || tof >= 28)
        return fail("TOF segment index must be between 0 and 27");
      if (count >= 28 * 64 || count % 64 != 0 || tof != count / 64)
        return fail("TOF header does not match the next matrix row");
      if (headers.test(tof)) return fail("duplicate TOF header");
      headers.set(tof);
      continue;
    }
    line.resize(line.find('#') == std::string::npos ? line.size() : line.find('#'));
    std::istringstream fields(line);
    std::string label, value, extra;
    if (!(fields >> label >> value) || (fields >> extra))
      return fail("expected exactly SCHnn and 0 or 1");
    if (count >= 28 * 64) return fail("more than 28 rows of 64 SCH entries");
    const int sch = count % 64;
    const int tof = count / 64;
    if (label != SchLabel(sch)) return fail("expected " + SchLabel(sch) + " in TOF row " + std::to_string(tof));
    if (value != "0" && value != "1") return fail("matrix value must be 0 or 1");
    parsed.rows[tof].set(sch, value == "1");
    ++count;
  }
  if (input.bad()) return fail("cannot read matrix file");
  if (count != 28 * 64) return fail("expected 28 rows of 64 SCH entries, found " + std::to_string(count) + " entries");
  out = parsed;
  return true;
}

bool ProjectMatrix(const HulMatrix2D& matrix, const std::array<int, kMatrixScClusters>& schMap,
                   const std::array<int, kMatrixMrpcClusters>& tofMap, ClusterMatrixMask& mask,
                   std::string& error) {
  mask.reset();
  error.clear();
  std::array<int, 64> xForSch;
  std::array<int, 28> yForTof;
  xForSch.fill(-1);
  yForTof.fill(-1);
  for (int x = 0; x < kMatrixScClusters; ++x) {
    const int sch = schMap[x];
    if (sch < 0 || sch >= 64) {
      error = "SCH mapping for SC cluster " + std::to_string(x) + " must be between 0 and 63";
      return false;
    }
    if (xForSch[sch] >= 0) {
      error = "duplicate SCH mapping " + std::to_string(sch);
      return false;
    }
    xForSch[sch] = x;
  }
  for (int y = 0; y < kMatrixMrpcClusters; ++y) {
    const int tof = tofMap[y];
    if (tof < 0 || tof >= 28) {
      error = "TOF mapping for MRPC cluster " + std::to_string(y) + " must be between 0 and 27";
      return false;
    }
    if (yForTof[tof] >= 0) {
      error = "duplicate TOF mapping " + std::to_string(tof);
      return false;
    }
    yForTof[tof] = y;
  }
  ClusterMatrixMask projected;
  for (int tof = 0; tof < 28; ++tof)
    for (int sch = 0; sch < 64; ++sch) {
      if (!matrix.rows[tof].test(sch)) continue;
      const int x = xForSch[sch];
      const int y = yForTof[tof];
      if (x < 0 || y < 0) {
        error = "enabled matrix cell TOF " + std::to_string(tof) + " " + SchLabel(sch) + " is not mapped to a cluster";
        return false;
      }
      projected.set(x * kMatrixMrpcClusters + y);
    }
  mask = projected;
  return true;
}

std::vector<std::array<double, 4>> BoundarySegments(const ClusterMatrixMask& mask) {
  std::vector<std::array<double, 4>> edges;
  auto allowed = [&](int x, int y) {
    return x >= 0 && x < kMatrixScClusters && y >= 0 && y < kMatrixMrpcClusters &&
           mask.test(x * kMatrixMrpcClusters + y);
  };
  for (int x = 0; x < kMatrixScClusters; ++x)
    for (int y = 0; y < kMatrixMrpcClusters; ++y) {
      if (!allowed(x, y)) continue;
      if (!allowed(x - 1, y)) edges.push_back({x - 0.5, y - 0.5, x - 0.5, y + 0.5});
      if (!allowed(x + 1, y)) edges.push_back({x + 0.5, y - 0.5, x + 0.5, y + 0.5});
      if (!allowed(x, y - 1)) edges.push_back({x - 0.5, y - 0.5, x + 0.5, y - 0.5});
      if (!allowed(x, y + 1)) edges.push_back({x - 0.5, y + 0.5, x + 0.5, y + 0.5});
    }
  return edges;
}

}  // namespace nda::e88
