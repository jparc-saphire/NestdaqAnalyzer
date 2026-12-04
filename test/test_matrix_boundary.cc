#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>

#include "e88/MatrixBoundary.hh"

using namespace nda::e88;

namespace {

int gFailures = 0;
std::string gDir;

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __FILE__ << ':' << __LINE__ << ": failed " #condition "\n"; ++gFailures; \
} } while (false)

std::string WriteFile(const std::string& name, const std::string& text) {
  const std::string path = gDir + "/" + name;
  std::ofstream file(path);
  file << text;
  CHECK(file.good());
  return path;
}

std::string Fixture(const HulMatrix2D& matrix, bool headers = true) {
  std::ostringstream text;
  text << "# Matrix fixture\n\n";
  for (int tof = 0; tof < 28; ++tof) {
    if (headers) text << "# TOF segment " << tof << '\n';
    for (int sch = 0; sch < 64; ++sch)
      text << "SCH" << char('0' + sch / 10) << char('0' + sch % 10) << ' '
           << (matrix.rows[tof].test(sch) ? '1' : '0') << " # cell\n";
  }
  return text.str();
}

std::string Replace(std::string text, const std::string& from, const std::string& to) {
  const auto pos = text.find(from);
  CHECK(pos != std::string::npos);
  if (pos != std::string::npos) text.replace(pos, from.size(), to);
  return text;
}

void TestReader() {
  HulMatrix2D expected;
  expected.rows[0].set(0);
  expected.rows[6].set(13);
  expected.rows[27].set(63);
  std::string error;
  HulMatrix2D read;
  for (bool headers : {false, true}) {
    CHECK(ReadHulMatrix2D(WriteFile("valid.txt", Fixture(expected, headers)), read, error));
    CHECK(error.empty());
    CHECK(read.rows == expected.rows);
  }
  CHECK(ReadHulMatrix2D(WriteFile("off.txt", Fixture({})), read, error));
  for (const auto& row : read.rows) CHECK(row.none());
  auto text = Fixture(expected);
  const auto valid = text;
  const std::string first = "SCH00 1 # cell\n";
  const std::vector<std::string> invalid = {
      "", Replace(valid, first, ""), Replace(valid, first, first + first),
      Replace(valid, "SCH00 1", "SCH0 1"), Replace(valid, "SCH00 1", "SCH01 1"),
      Replace(valid, "SCH00 1", "SCH00 2"), Replace(valid, "SCH00 1", "SCH00 01"),
      Replace(valid, "SCH00 1", "SCH00 true"), Replace(valid, "SCH00 1", "SCH00 1 extra"),
      Replace(valid, "SCH00 1", "SCH00"), valid + "SCH00 0\n",
      Replace(valid, "# TOF segment 0", "# TOF segment 1"),
      Replace(valid, "# TOF segment 0", "# TOF segment 28"),
      Replace(valid, "# TOF segment 0", "# TOF segment -1"),
      Replace(valid, "# TOF segment 0", "# TOF segment 0 extra"),
      Replace(valid, "# TOF segment 0", "# TOF segment"),
      Replace(valid, "# TOF segment 0", "# TOF segment 0\n# TOF segment 0"),
      Replace(valid, "SCH01 0", "# TOF segment 0\nSCH01 0"),
      Replace(valid, "# TOF segment 27", "# TOF segment 26"),
      valid.substr(0, valid.rfind("SCH63 1"))};
  for (const auto& bad : invalid) {
    read = expected;
    const auto path = WriteFile("invalid.txt", bad);
    CHECK(!ReadHulMatrix2D(path, read, error));
    CHECK(error.find(path + ":") == 0);
    for (const auto& row : read.rows) CHECK(row.none());
  }
  CHECK(!ReadHulMatrix2D(gDir + "/missing.txt", read, error));
  CHECK(!error.empty());
}

void TestProjection() {
  std::array<int, kMatrixScClusters> schMap;
  std::array<int, kMatrixMrpcClusters> tofMap;
  for (int x = 0; x < kMatrixScClusters; ++x) schMap[x] = 63 - x;
  for (int y = 0; y < kMatrixMrpcClusters; ++y) tofMap[y] = 27 - y;
  HulMatrix2D matrix;
  matrix.rows[27].set(63);
  matrix.rows[16].set(42);
  ClusterMatrixMask mask;
  std::string error;
  CHECK(ProjectMatrix(matrix, schMap, tofMap, mask, error));
  CHECK(error.empty());
  CHECK(mask.count() == 2);
  CHECK(mask.test(0));
  CHECK(mask.test(21 * kMatrixMrpcClusters + 11));
  for (int bad : {-1, 64, schMap[1]}) {
    auto map = schMap;
    map[0] = bad;
    mask.set();
    CHECK(!ProjectMatrix(matrix, map, tofMap, mask, error));
    CHECK(!error.empty());
    CHECK(mask.none());
  }
  for (int bad : {-1, 28, tofMap[1]}) {
    auto map = tofMap;
    map[0] = bad;
    mask.set();
    CHECK(!ProjectMatrix(matrix, schMap, map, mask, error));
    CHECK(!error.empty());
    CHECK(mask.none());
  }
  auto outside = matrix;
  outside.rows[27].set(0);
  CHECK(!ProjectMatrix(outside, schMap, tofMap, mask, error));
  CHECK(error.find("not mapped") != std::string::npos);
  CHECK(mask.none());
  outside = matrix;
  outside.rows[0].set(63);
  CHECK(!ProjectMatrix(outside, schMap, tofMap, mask, error));
  CHECK(error.find("not mapped") != std::string::npos);
  CHECK(mask.none());
  CHECK(ProjectMatrix({}, schMap, tofMap, mask, error));
  CHECK(mask.none());
  CHECK(error.empty());
}

using Edge = std::array<double, 4>;

std::set<Edge> EdgeSet(const ClusterMatrixMask& mask) {
  const auto lines = BoundarySegments(mask);
  std::set<Edge> edges(lines.begin(), lines.end());
  CHECK(edges.size() == lines.size());
  return edges;
}

void TestBoundaries() {
  ClusterMatrixMask mask;
  CHECK(BoundarySegments(mask).empty());
  mask.set(0);
  auto edges = EdgeSet(mask);
  const std::set<Edge> single = {{-0.5, -0.5, -0.5, 0.5}, {0.5, -0.5, 0.5, 0.5},
                                {-0.5, -0.5, 0.5, -0.5}, {-0.5, 0.5, 0.5, 0.5}};
  CHECK(edges == single);
  mask.set(kMatrixMrpcClusters);
  edges = EdgeSet(mask);
  CHECK(edges.size() == 6);
  CHECK(edges.count({0.5, -0.5, 0.5, 0.5}) == 0);
  mask.reset();
  mask.set(0);
  mask.set(1);
  edges = EdgeSet(mask);
  CHECK(edges.size() == 6);
  CHECK(edges.count({-0.5, 0.5, 0.5, 0.5}) == 0);
  mask.reset();
  for (int x = 0; x < 3; ++x)
    for (int y = 0; y < 3; ++y)
      if (x != 1 || y != 1) mask.set(x * kMatrixMrpcClusters + y);
  edges = EdgeSet(mask);
  CHECK(edges.size() == 16);
  for (const Edge edge : {Edge{0.5, 0.5, 0.5, 1.5}, Edge{1.5, 0.5, 1.5, 1.5},
                          Edge{0.5, 0.5, 1.5, 0.5}, Edge{0.5, 1.5, 1.5, 1.5}})
    CHECK(edges.count(edge) == 1);
  mask.reset();
  mask.set(0);
  mask.set(21 * kMatrixMrpcClusters + 11);
  edges = EdgeSet(mask);
  CHECK(edges.size() == 8);
  CHECK(edges.count({21.5, 10.5, 21.5, 11.5}) == 1);
  CHECK(edges.count({20.5, 11.5, 21.5, 11.5}) == 1);
  mask.set();
  edges = EdgeSet(mask);
  CHECK(edges.size() == 2 * (kMatrixScClusters + kMatrixMrpcClusters));
}

}  // namespace

int main() {
  char path[] = "/tmp/nda-matrix-boundary-XXXXXX";
  const auto* directory = mkdtemp(path);
  if (!directory) {
    std::cerr << "cannot create temporary test directory\n";
    return 1;
  }
  gDir = directory;
  TestReader();
  TestProjection();
  TestBoundaries();
  std::filesystem::remove_all(gDir);
  if (gFailures) {
    std::cerr << gFailures << " checks failed\n";
    return 1;
  }
  std::cout << "matrix boundary checks passed\n";
  return 0;
}
