#include <TCanvas.h>
#include <TH1D.h>
#include <THttpCallArg.h>
#include <TMemFile.h>
#include <TROOT.h>
#include <TRootSniffer.h>

#include "Builder.hh"
#include "monitor/ControlServer.hh"
#include "monitor/Engine.hh"
#include "monitor/HistRegistry.hh"

using namespace nda;

namespace {

class TestServer : public monitor::ControlServer {
 public:
  TestServer() : ControlServer("", false) {}
  std::string Request(const char* path, const char* query = "", const char* post = "") {
    auto arg = std::make_shared<THttpCallArg>();
    arg->SetPathAndFileName(path);
    arg->SetQuery(query);
    arg->SetPostData(std::string(post));
    auto* previous = GetSniffer()->SetCurrentCallArg(arg.get());
    ProcessRequest(arg);
    GetSniffer()->SetCurrentCallArg(previous);
    CHECK(!arg->Is404());
    return std::string(static_cast<const char*>(arg->GetContent()), arg->GetContentLength());
  }
};

class PaintCounter : public TObject {
 public:
  int paints = 0;
  void Paint(Option_t*) override { ++paints; }
};

class FinalizingModule : public monitor::Module {
 public:
  std::string Name() const override { return "Finalizing"; }
  void Book(monitor::HistRegistry& registry) override {
    summary = registry.Book1D("Finalizing", "completed", "completed", 1, 0.5, 1.5);
  }
  void Process(const format::TimeFrameView&, const monitor::FrameContext&) override {}
  void EndRun() override { finalized = true; }
  void Update() override { summary->SetBinContent(1, finalized ? 1.0 : 0.0); }
  void Report(monitor::WarningList& out) const override {
    if (finalized) {
      out.push_back({monitor::Check::kAnalyzer, monitor::Severity::kWarning, Name(), "finalized"});
    }
  }

  TH1D* summary = nullptr;
  bool finalized = false;
};

void TestBrowserModules() {
  TestServer server;
  CHECK(server.Request("/nda/browser-reset.mjs").find("createTofMonitor") != std::string::npos);
  CHECK(server.Request("/nda/tof-monitor.mjs").find("createTofMonitor") != std::string::npos);
  CHECK(server.Request("/nda/tof-statistics.mjs").find("fitGaussianPeak") != std::string::npos);
  CHECK_EQ(server.Request("/Control/Fit/cmd.json"), std::string("false"));
}

void TestEndRunUpdate() {
  monitor::HistRegistry registry;
  monitor::Engine engine(registry, {});
  auto module = std::make_unique<FinalizingModule>();
  auto* finalizing = module.get();
  engine.Add(std::move(module));
  engine.Book();
  engine.BeginRun({1});
  engine.Update();
  CHECK_EQ(finalizing->summary->GetBinContent(1), 0.0);
  CHECK(engine.Warnings().empty());
  engine.EndRun();
  CHECK(finalizing->finalized);
  CHECK_EQ(finalizing->summary->GetBinContent(1), 1.0);
  CHECK_EQ(engine.Warnings().size(), 1u);
  CHECK(engine.WarningText().find("finalized") != std::string::npos);
}

void TestLazyCanvases() {
  TestServer server;
  PaintCounter a, b;
  monitor::HistRegistry registry(&server);
  monitor::Engine engine(registry, {});
  engine.Book();
  auto* ha = registry.Book1D("A", "hits", "hits", 10, 0, 10);
  auto* hb = registry.Book1D("B", "hits", "hits", 10, 0, 10);
  auto* ca = registry.BookCanvas("A", "overview", "overview");
  ca->Divide(1, 1);
  ca->cd(1);
  ha->Draw("HIST");
  gPad->GetListOfPrimitives()->Add(&a);
  auto* cb = registry.BookCanvas("B", "overview", "overview");
  cb->Divide(1, 1);
  cb->cd(1);
  hb->Draw("HIST");
  gPad->GetListOfPrimitives()->Add(&b);
  engine.BeginRun({1});
  ha->Fill(2);
  hb->Fill(3);
  engine.Update();
  CHECK_EQ(a.paints, 0);
  CHECK_EQ(b.paints, 0);
  server.Request("/h.json");
  server.Request("/A/hits/root.json");
  CHECK_EQ(a.paints, 0);
  server.Request("/A/overview/root.json");
  CHECK(a.paints > 0);
  CHECK_EQ(b.paints, 0);
  const int first = a.paints;
  server.Request("/A/overview/root.json");
  CHECK_EQ(a.paints, first);
  ha->Fill(2);
  registry.InvalidateCanvases();
  server.Request("/A/overview/root.json");
  CHECK(a.paints > first);
  CHECK_EQ(b.paints, 0);
  server.Request("/multi.json", "number=2", "A/overview/root.json\nB/overview/root.json\n");
  CHECK(b.paints > 0);
  const int beforeBatch = a.paints;
  registry.InvalidateCanvases();
  server.Request("/A/overview/multi.json", "number=1", "h.json\n");
  CHECK_EQ(a.paints, beforeBatch);
  server.Request("/A/overview/multi.json", "number=1", "root.json\n");
  CHECK(a.paints > beforeBatch);
  const int beforeReset = a.paints;
  engine.Reset();
  CHECK_EQ(a.paints, beforeReset);
  CHECK_EQ(ha->GetEntries(), 0.0);
  server.Request("/A/overview/root.json");
  CHECK(a.paints > beforeReset);
  const int beforeWrite = b.paints;
  ha->Fill(4);
  hb->Fill(5);
  TMemFile output("lazy-canvases.root", "RECREATE");
  registry.Write(&output);
  CHECK(b.paints > beforeWrite);
  auto* saved = output.Get<TCanvas>("B/overview");
  CHECK(saved);
  if (saved) {
    auto* hist = dynamic_cast<TH1*>(saved->GetPad(1)->GetListOfPrimitives()->FindObject("hits"));
    CHECK(hist);
    if (hist) CHECK_EQ(hist->GetEntries(), 1.0);
  }
  ca->GetPad(1)->GetListOfPrimitives()->Remove(&a);
  cb->GetPad(1)->GetListOfPrimitives()->Remove(&b);
}


}

int main() {
  gROOT->SetBatch(true);
  TestBrowserModules();
  TestEndRunUpdate();
  TestLazyCanvases();
  if (gFailures) return 1;
  std::cout << "test_monitor: all checks passed\n";
  return 0;
}
