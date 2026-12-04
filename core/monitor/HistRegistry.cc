#include "monitor/HistRegistry.hh"

#include <TCanvas.h>
#include <TDirectory.h>
#include <TH1D.h>
#include <TH2D.h>
#include <THttpServer.h>
#include <TROOT.h>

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

HistRegistry::HistRegistry(THttpServer* server) : fServer(server) {}

HistRegistry::~HistRegistry() {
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

TCanvas* HistRegistry::BookCanvas(const std::string& folder, const std::string& name, const std::string& title) {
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
    fServer->SetItemField(("/" + folder + "/" + name).c_str(), "_nda_canvas_same_folder", "true");
  }
  fCanvases.push_back(CanvasEntry{folder, std::move(canvas)});
  return result;
}

void HistRegistry::UpdateCanvases(bool paint) const {
  TVirtualPad::TContext context;
  for (const auto& e : fCanvases) {
    TIter next(e.canvas->GetListOfPrimitives());
    while (auto* object = next()) {
      if (auto* pad = dynamic_cast<TVirtualPad*>(object)) pad->Modified();
    }
    e.canvas->Modified();
    if (paint) e.canvas->Update();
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
  UpdateCanvases();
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
