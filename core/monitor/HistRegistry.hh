// Owns the histograms of all modules, publishes them on an optional THttpServer,
// and writes them to a ROOT file with one directory per folder.
#pragma once

#include <memory>
#include <cstdint>
#include <string>
#include <vector>

class TCanvas;
class TDirectory;
class TH1;
class TH1D;
class TH2D;
class THttpServer;
class THttpCallArg;
class TObject;

namespace nda::monitor {

class HistRegistry {
 public:
  explicit HistRegistry(THttpServer* server = nullptr);
  ~HistRegistry();
  HistRegistry(const HistRegistry&) = delete;
  HistRegistry& operator=(const HistRegistry&) = delete;

  // `folder` is a slash-separated path such as "DAQ" or "Channels/192.0.2.16".
  TH1D* Book1D(const std::string& folder, const std::string& name, const std::string& title, int nx, double xlo,
               double xhi);
  TH2D* Book2D(const std::string& folder, const std::string& name, const std::string& title, int nx, double xlo,
               double xhi, int ny, double ylo, double yhi);
  // Optionally place a canvas before individual histograms in the HTTP folder
  TCanvas* BookCanvas(const std::string& folder, const std::string& name, const std::string& title,
                      bool beforeHistograms = false);
  // Source histogram folders indexed by canvas pad number starting at one
  void SetCanvasHistogramFolders(TCanvas* canvas, const std::vector<std::string>& folders);
  // Mark canvas contents as changed without painting unopened canvases
  void InvalidateCanvases();
  void RefreshCanvases();
  void UpdateCanvases() const;
  // Registers an object owned by the caller (for example a TNamed with the warnings) for display only.
  void Publish(const std::string& folder, TObject* object);
  void Unpublish(TObject* object);

  // Marks a histogram that shows a current value (a rate, a status) instead of accumulated counts. The page's
  // browser-side reset never changes it.
  void MarkInstant(TH1* hist);

  void ResetAll();
  void Write(TDirectory* dir) const;
  THttpServer* Server() const { return fServer; }

 private:
  struct Entry {
    std::string folder;
    std::unique_ptr<TH1> hist;
  };
  struct CanvasEntry {
    std::string folder;
    std::unique_ptr<TCanvas> canvas;
    mutable std::uint64_t paintedGeneration = 0;
  };
  void UpdateCanvas(const CanvasEntry& entry) const;
  void PrepareRequest(const THttpCallArg& arg) const;
  void PreparePath(std::string path) const;
  void Register(const std::string& folder, TH1* hist);

  THttpServer* fServer = nullptr;
  std::vector<Entry> fEntries;
  std::vector<CanvasEntry> fCanvases;
  std::uint64_t fCanvasGeneration = 1;
  bool fLazyCanvases = false;
};

}  // namespace nda::monitor
