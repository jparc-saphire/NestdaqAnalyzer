#include <atomic>
#include <csignal>
#include <cctype>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "e88/Setup.hh"
#include "e88/T1RateScan.hh"

namespace {

std::atomic<bool> gStop{false};
void Stop(int) { gStop = true; }

void Usage() {
  std::cout << "Usage: nda-t1-rate FIRST_RUN LAST_RUN --param INDEX [options]\n"
               "  --data-dir DIR       Input directory, default current directory\n"
               "  --param INDEX        Parameter index selected separately for each run\n"
               "  --detector-def FILE  Detector definition override\n"
               "  --channel-map FILE   Channel map override\n"
               "  --settings FILE      Settings override\n"
               "  --record-type TYPE   Additional record type, decimal or hexadecimal\n"
               "  --e88-allow-unassigned  Skip unassigned channel map rows\n"
               "\nCounts the mapped T1 leading edges in the original run files.\n"
               "Time is the sum of valid T1 heartbeat intervals, including intervals\n"
               "with no trigger. Missing intervals are excluded from this exposure.\n"
               "Other FEM payloads are skipped. No histograms or result files are written.\n";
}

bool RunNumber(const std::string& text, unsigned& run) {
  if (text.empty() || text.size() > 6) return false;
  for (unsigned char c : text) if (!std::isdigit(c)) return false;
  run = static_cast<unsigned>(std::stoul(text));
  return true;
}

std::string Label(unsigned run) {
  std::ostringstream os;
  os << std::setfill('0') << std::setw(6) << run;
  return os.str();
}

std::string Number(double value, int precision) {
  std::ostringstream os;
  os << std::fixed << std::setprecision(precision) << value;
  return os.str();
}

void Row(std::ostream& table, unsigned run, const std::string& count, const std::string& seconds,
         const std::string& rate, const std::string& complete, const std::string& data = "N/A") {
  table << std::left << std::setw(8) << Label(run) << std::right << std::setw(18) << count
        << std::setw(16) << seconds << std::setw(16) << rate << "  " << std::left << std::setw(11)
        << complete << data << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  nda::e88::ParamOptions parameters;
  std::filesystem::path dataDir = ".";
  std::vector<std::string> positional;
  std::vector<std::uint8_t> recordTypes;
  auto value = [&](int& i, std::string& out) {
    if (++i >= argc) return false;
    out = argv[i];
    return true;
  };
  for (int i = 1; i < argc; ++i) {
    const std::string key = argv[i];
    if (key == "--help" || key == "-h") { Usage(); return 0; }
    std::string text;
    bool ok = true;
    if (key == "--data-dir") {
      ok = value(i, text);
      dataDir = text;
    } else if (key == "--param") ok = value(i, parameters.index);
    else if (key == "--detector-def") ok = value(i, parameters.detectorDef);
    else if (key == "--channel-map") ok = value(i, parameters.channelMap);
    else if (key == "--settings") ok = value(i, parameters.settings);
    else if (key == "--e88-allow-unassigned") parameters.allowUnassigned = true;
    else if (key == "--record-type") {
      ok = value(i, text);
      try {
        std::size_t used = 0;
        const auto type = std::stoul(text, &used, 0);
        if (used != text.size() || type > 63) ok = false;
        else recordTypes.push_back(static_cast<std::uint8_t>(type));
      } catch (...) { ok = false; }
    } else if (key.empty() || key.front() != '-') positional.push_back(key);
    else ok = false;
    if (!ok) {
      std::cerr << "Invalid or incomplete option: " << key << '\n';
      return 2;
    }
  }
  unsigned first = 0, last = 0;
  if (positional.size() != 2 || !RunNumber(positional[0], first) || !RunNumber(positional[1], last) || first > last) {
    Usage();
    std::cerr << "Specify increasing run numbers between 0 and 999999\n";
    return 2;
  }
  if (parameters.index.empty() && (parameters.detectorDef.empty() || parameters.channelMap.empty())) {
    std::cerr << "A parameter index or both detector definition and channel map are required\n";
    return 2;
  }
  std::signal(SIGINT, Stop);
  std::signal(SIGTERM, Stop);
  std::ostringstream table;
  table << std::left << std::setw(8) << "Run" << std::right << std::setw(18) << "T1 count"
        << std::setw(16) << "Analyzed s" << std::setw(16) << "Rate Hz" << "  " << std::left << std::setw(11)
        << "File done" << "Data check" << '\n';
  bool failed = false;
  for (unsigned run = first; run <= last && !gStop; ++run) {
    const auto path = dataDir / ("run" + Label(run) + ".dat");
    std::error_code filesystemError;
    if (!std::filesystem::is_regular_file(path, filesystemError)) {
      Row(table, run, "N/A", "N/A", "N/A", "MISSING");
      std::cerr << "Run " << Label(run) << ": cannot read " << path.string() << '\n';
      failed = true;
      continue;
    }
    nda::e88::E88Config config;
    nda::e88::LoadReport report;
    std::string error;
    if (!nda::e88::LoadConfig(parameters, run, config, report, error)) {
      Row(table, run, "N/A", "N/A", "N/A", "ERROR");
      std::cerr << "Run " << Label(run) << ": " << error << '\n';
      failed = true;
      continue;
    }
    nda::e88::T1RateInput input;
    input.recordTypes = recordTypes;
    if (config.b2ttDataType >= 0) input.recordTypes.push_back(static_cast<std::uint8_t>(config.b2ttDataType));
    int matches = 0;
    for (const auto& channel : config.channels.channels) {
      if (channel.name != "T1") continue;
      input.femId = channel.femId;
      input.channel = channel.channel;
      ++matches;
    }
    if (matches != 1) {
      Row(table, run, "N/A", "N/A", "N/A", "ERROR");
      std::cerr << "Run " << Label(run) << ": channel map must contain exactly one T1 channel\n";
      failed = true;
      continue;
    }
    std::cerr << "Scanning run " << Label(run) << '\n';
    nda::e88::T1RateResult result;
    if (!nda::e88::ScanT1Rate(path.string(), input, result, error, &gStop) ||
        ((result.hasHeader || result.hasTrailer) && result.runNumber != run)) {
      Row(table, run, "N/A", "N/A", "N/A", "ERROR");
      if (error.empty()) error = "FileSink run number differs from the requested run";
      std::cerr << "Run " << Label(run) << ": " << error << '\n';
      failed = true;
      continue;
    }
    const bool badTiming = result.invalidHeartbeatFrames || result.recordOverruns || result.duplicateFrames;
    const bool partial = result.changed || result.truncated || result.stopped;
    const bool checkData = result.missingT1Frames || result.gapFrames || result.flaggedFrames ||
                           result.incompleteFrames || badTiming;
    const std::string complete = partial ? "NO" : result.hasHeader && result.hasTrailer ? "YES" : "UNKNOWN";
    const double seconds = result.ExposureSeconds();
    Row(table, run, std::to_string(result.t1), Number(seconds, 6),
        seconds > 0 && !badTiming ? Number(static_cast<double>(result.t1) / seconds, 3) : "N/A",
        complete, checkData ? "CHECK" : "OK");
    if (partial || checkData || result.outOfOrderFrames || !result.hasTrailer) {
      std::cerr << "Run " << Label(run) << ": missing_T1=" << result.missingT1Frames
                << " incomplete_TF=" << result.incompleteFrames
                << " HB_gaps=" << result.gapFrames << " duplicate_HB=" << result.duplicateFrames
                << " reordered_HB=" << result.outOfOrderFrames << " invalid_HB=" << result.invalidHeartbeatFrames
                << " flagged_HB=" << result.flaggedFrames << " record_overruns=" << result.recordOverruns
                << " trailer=" << result.hasTrailer << " changed=" << result.changed
                << " truncated=" << result.truncated << " stopped=" << result.stopped << '\n';
    }
  }
  std::cerr << "Analyzed s = valid T1 heartbeat intervals x 0.000524288 s; missing intervals are excluded.\n"
               "File done = complete unchanged file. Data check CHECK = inspect the diagnostics above.\n";
  std::cout << table.str() << std::flush;
  return gStop ? 130 : failed ? 1 : 0;
}
