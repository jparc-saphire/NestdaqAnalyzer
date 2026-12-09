#include "monitor/HistRegistry.hh"

#include <TCanvas.h>
#include <TDirectory.h>
#include <TFolder.h>
#include <TH1D.h>
#include <TH2D.h>
#include <THttpServer.h>
#include <THttpCallArg.h>
#include <TROOT.h>
#include <TList.h>
#include <TRootSniffer.h>

#include <sstream>
#include "monitor/ControlServer.hh"
#include "monitor/Warning.hh"

namespace nda::monitor {

const char* CheckName(Check c) {
  switch (c) {
    case Check::kDaq:
      return "DAQ";
    case Check::kChannels:
      return "Channels";
    case Check::kDetectors:
      return "Detectors";
    case Check::kTrigger:
      return "Trigger";
    case Check::kAnalyzer:
      return "Analyzer";
  }
  return "?";
}

const char* SeverityName(Severity s) {
  switch (s) {
    case Severity::kOk:
      return "OK";
    case Severity::kWarning:
      return "WARN";
    case Severity::kError:
      return "ERROR";
  }
  return "?";
}

HistRegistry::HistRegistry(THttpServer* server) : fServer(server) {
  if (auto* control = dynamic_cast<ControlServer*>(server)) {
    control->SetRequestPreparation([this](const THttpCallArg& arg) { PrepareRequest(arg); });
    fLazyCanvases = true;
  }
}

HistRegistry::~HistRegistry() {
  if (auto* control = dynamic_cast<ControlServer*>(fServer)) control->SetRequestPreparation({});
  if (fServer) {
    for (auto& e : fCanvases) fServer->Unregister(e.canvas.get());
    for (auto& e : fEntries) fServer->Unregister(e.hist.get());
  }
  fCanvases.clear();
}

void HistRegistry::Register(const std::string& folder, TH1* hist) {
  hist->SetDirectory(nullptr);
  if (fServer) fServer->Register(("/" + folder).c_str(), hist);
  fEntries.push_back(Entry{folder, std::unique_ptr<TH1>(hist)});
}

TH1D* HistRegistry::Book1D(const std::string& folder, const std::string& name, const std::string& title, int nx,
                           double xlo, double xhi) {
  auto* h = new TH1D(name.c_str(), title.c_str(), nx, xlo, xhi);
  Register(folder, h);
  return h;
}

TH2D* HistRegistry::Book2D(const std::string& folder, const std::string& name, const std::string& title, int nx,
                           double xlo, double xhi, int ny, double ylo, double yhi) {
  auto* h = new TH2D(name.c_str(), title.c_str(), nx, xlo, xhi, ny, ylo, yhi);
  Register(folder, h);
  return h;
}

TCanvas* HistRegistry::BookCanvas(const std::string& folder, const std::string& name, const std::string& title,
                                  bool beforeHistograms) {
  TVirtualPad::TContext context;
  static unsigned serial = 0;
  const std::string internalName = "nda_canvas_" + std::to_string(++serial);
  auto canvas = std::make_unique<TCanvas>(internalName.c_str(), title.c_str(), 1600, 800);
  // The registry owns the canvas and allows equal names in different folders
  gROOT->GetListOfCanvases()->Remove(canvas.get());
  canvas->SetName(name.c_str());
  auto* result = canvas.get();
  if (fServer) {
    fServer->Register(("/" + folder).c_str(), result);
    if (beforeHistograms) {
      auto* parent = dynamic_cast<TFolder*>(fServer->GetSniffer()->FindTObjectInHierarchy(("/" + folder).c_str()));
      auto* items = parent ? dynamic_cast<TList*>(parent->GetListOfFolders()) : nullptr;
      if (items) {
        TIter next(items);
        while (auto* object = next()) {
          if (!dynamic_cast<TH1*>(object)) continue;
          items->Remove(result);
          items->AddBefore(object, result);
          break;
        }
      }
    }
    fServer->SetItemField(("/" + folder + "/" + name).c_str(), "_nda_canvas_same_folder", "true");
  }
  fCanvases.push_back(CanvasEntry{folder, std::move(canvas)});
  return result;
}

void HistRegistry::SetCanvasHistogramFolders(TCanvas* canvas, const std::vector<std::string>& folders) {
  if (!fServer) return;
  for (const auto& entry : fCanvases) {
    if (entry.canvas.get() != canvas) continue;
    const std::string path = "/" + entry.folder + "/" + canvas->GetName();
    std::ostringstream sources;
    for (std::size_t i = 0; i < folders.size(); ++i) {
      if (i) sources << '\n';
      sources << folders[i];
    }
    fServer->SetItemField(path.c_str(), "_nda_canvas_folder", entry.folder.c_str());
    fServer->SetItemField(path.c_str(), "_nda_canvas_histogram_folders", sources.str().c_str());
    return;
  }
}

void HistRegistry::InvalidateCanvases() { ++fCanvasGeneration; }

void HistRegistry::RefreshCanvases() {
  InvalidateCanvases();
  if (fServer && !fLazyCanvases) UpdateCanvases();
}

void HistRegistry::UpdateCanvas(const CanvasEntry& entry) const {
  TVirtualPad::TContext context;
  TIter next(entry.canvas->GetListOfPrimitives());
  while (auto* object = next()) {
    if (auto* pad = dynamic_cast<TVirtualPad*>(object)) pad->Modified();
  }
  entry.canvas->Modified();
  entry.canvas->Update();
  entry.paintedGeneration = fCanvasGeneration;
}

void HistRegistry::UpdateCanvases() const {
  for (const auto& entry : fCanvases) UpdateCanvas(entry);
}

void HistRegistry::PreparePath(std::string path) const {
  while (!path.empty() && path.front() == '/') path.erase(0, 1);
  while (!path.empty() && path.back() == '/') path.pop_back();
  if (path.empty()) return;
  for (const auto& entry : fCanvases) {
    if (entry.paintedGeneration == fCanvasGeneration) continue;
    const std::string name = entry.folder + "/" + entry.canvas->GetName();
    if (path == name || path.compare(0, name.size() + 1, name + "/") == 0 ||
        name.compare(0, path.size() + 1, path + "/") == 0)
      UpdateCanvas(entry);
  }
}

void HistRegistry::PrepareRequest(const THttpCallArg& arg) const {
  std::string file = arg.GetFileName();
  if (file.size() > 3 && file.compare(file.size() - 3, 3, ".gz") == 0) file.resize(file.size() - 3);
  if (file == "h.json" || file == "h.xml" || file == "get.xml") return;
  if (file == "multi.json" || file == "multi.bin") {
    if (arg.GetPostDataLength() <= 0) return;
    std::istringstream requests(std::string(static_cast<const char*>(arg.GetPostData()), arg.GetPostDataLength()));
    std::string request;
    while (std::getline(requests, request)) {
      request = request.substr(0, request.find('?'));
      const auto slash = request.rfind('/');
      const auto itemFile = slash == std::string::npos ? request : request.substr(slash + 1);
      if (itemFile == "h.json" || itemFile == "h.xml" || itemFile == "get.xml") continue;
      PreparePath(std::string(arg.GetPathName()) + "/" +
                  (slash == std::string::npos ? std::string{} : request.substr(0, slash)));
    }
  } else {
    PreparePath(arg.GetPathName());
  }
}

void HistRegistry::Publish(const std::string& folder, TObject* object) {
  if (fServer) fServer->Register(("/" + folder).c_str(), object);
}

void HistRegistry::Unpublish(TObject* object) {
  if (fServer) fServer->Unregister(object);
}

void HistRegistry::MarkInstant(TH1* hist) {
  if (!fServer) return;
  for (const auto& e : fEntries) {
    if (e.hist.get() == hist) {
      fServer->SetItemField(("/" + e.folder + "/" + hist->GetName()).c_str(), "_nda_instant", "true");
      return;
    }
  }
}

void HistRegistry::ResetAll() {
  for (auto& e : fEntries) e.hist->Reset();
  RefreshCanvases();
}

void HistRegistry::Write(TDirectory* dir) const {
  UpdateCanvases();
  auto write = [dir](const std::string& folder, TObject* object) {
    TDirectory* d = dir;
    std::size_t start = 0;
    while (start < folder.size()) {
      auto end = folder.find('/', start);
      if (end == std::string::npos) end = folder.size();
      const std::string part = folder.substr(start, end - start);
      if (!part.empty()) {
        TDirectory* sub = d->GetDirectory(part.c_str());
        d = sub ? sub : d->mkdir(part.c_str());
      }
      start = end + 1;
    }
    d->WriteTObject(object, object->GetName(), "Overwrite");
  };
  for (const auto& e : fEntries) write(e.folder, e.hist.get());
  for (const auto& e : fCanvases) write(e.folder, e.canvas.get());
}

}  // namespace nda::monitor
