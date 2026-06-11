#include "core/ycsb_diagnostics.h"

#ifdef NOFDB_ENABLE_DIAGNOSTICS

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include "core/histogram.h"

namespace ycsbc {
namespace {

std::mutex g_mu;
bool g_enabled = false;
bool g_hist_enabled = false;
std::string g_export_path;
std::string g_level;
std::map<std::string, std::string> g_metadata;
std::map<std::string, Histogram> g_histograms;
std::map<std::string, std::string> g_extra_json;
std::string g_extra_csv;

std::string CsvPathFor(const std::string& path) {
  std::filesystem::path p(path);
  if (p.extension() == ".json") {
    p.replace_extension(".csv");
  } else {
    p += ".csv";
  }
  return p.string();
}

std::string JsonEscape(const std::string& in) {
  std::ostringstream out;
  for (char c : in) {
    switch (c) {
      case '\\':
        out << "\\\\";
        break;
      case '"':
        out << "\\\"";
        break;
      case '\n':
        out << "\\n";
        break;
      case '\r':
        out << "\\r";
        break;
      case '\t':
        out << "\\t";
        break;
      default:
        out << c;
        break;
    }
  }
  return out.str();
}

void WriteHistogramJson(std::ostream& out, const std::string& name,
                        const Histogram& hist, bool comma) {
  out << "    \"" << JsonEscape(name) << "\": {"
      << "\"count\": " << static_cast<uint64_t>(hist.Count())
      << ", \"avg_us\": " << hist.AverageValue()
      << ", \"stddev_us\": " << hist.StandardDeviationValue()
      << ", \"min_us\": " << hist.Min()
      << ", \"p50_us\": " << hist.PercentileValue(50)
      << ", \"p90_us\": " << hist.PercentileValue(90)
      << ", \"p99_us\": " << hist.PercentileValue(99)
      << ", \"p999_us\": " << hist.PercentileValue(99.9)
      << ", \"max_us\": " << hist.Max() << "}";
  if (comma) {
    out << ",";
  }
  out << "\n";
}

void WriteCsvRow(std::ostream& out, const std::string& source,
                 const std::string& name, const Histogram& hist) {
  out << source << ',' << name << ','
      << static_cast<uint64_t>(hist.Count()) << ','
      << hist.AverageValue() << ','
      << hist.StandardDeviationValue() << ','
      << hist.Min() << ','
      << hist.PercentileValue(50) << ','
      << hist.PercentileValue(90) << ','
      << hist.PercentileValue(99) << ','
      << hist.PercentileValue(99.9) << ','
      << hist.Max() << "\n";
}

}  // namespace

void YCSBDiagnostics::Configure(const std::string& export_path,
                                const std::string& level) {
  std::lock_guard<std::mutex> lk(g_mu);
  g_export_path = export_path;
  g_level = level.empty() ? "off" : level;
  g_enabled = !g_export_path.empty() && g_level != "off";
  g_hist_enabled = g_enabled && g_level == "hist";
  g_metadata.clear();
  g_histograms.clear();
  g_extra_json.clear();
  g_extra_csv.clear();
}

bool YCSBDiagnostics::Enabled() {
  std::lock_guard<std::mutex> lk(g_mu);
  return g_enabled;
}

const std::string& YCSBDiagnostics::ExportPath() { return g_export_path; }

void YCSBDiagnostics::SetMetadata(const std::string& key,
                                  const std::string& value) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_enabled || !g_hist_enabled) {
    return;
  }
  g_metadata[key] = value;
}

void YCSBDiagnostics::SetExtraJsonObject(const std::string& key,
                                         const std::string& json_object) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_enabled || json_object.empty()) {
    return;
  }
  g_extra_json[key] = json_object;
}

void YCSBDiagnostics::SetExtraCsv(const std::string& csv_text) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_enabled || csv_text.empty()) {
    return;
  }
  g_extra_csv = csv_text;
}

void YCSBDiagnostics::Record(const std::string& name, double value_us) {
  if (!g_enabled || !g_hist_enabled) {
    return;
  }
  std::lock_guard<std::mutex> lk(g_mu);
  auto it = g_histograms.find(name);
  if (it == g_histograms.end()) {
    Histogram hist;
    hist.Clear();
    it = g_histograms.emplace(name, hist).first;
  }
  it->second.Add(value_us);
}

void YCSBDiagnostics::Export() {
  std::map<std::string, std::string> metadata;
  std::map<std::string, Histogram> histograms;
  std::map<std::string, std::string> extra_json;
  std::string extra_csv;
  std::string export_path;
  std::string level;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_enabled) {
      return;
    }
    metadata = g_metadata;
    histograms = g_histograms;
    extra_json = g_extra_json;
    extra_csv = g_extra_csv;
    export_path = g_export_path;
    level = g_level;
  }

  std::filesystem::path json_path(export_path);
  if (json_path.has_parent_path()) {
    std::filesystem::create_directories(json_path.parent_path());
  }
  std::filesystem::path csv_path(CsvPathFor(export_path));
  if (csv_path.has_parent_path()) {
    std::filesystem::create_directories(csv_path.parent_path());
  }

  std::ofstream json(json_path);
  if (!json) {
    throw std::runtime_error("cannot open diagnostic JSON: " + export_path);
  }
  json << std::fixed << std::setprecision(3);
  json << "{\n";
  json << "  \"level\": \"" << JsonEscape(level) << "\",\n";
  json << "  \"metadata\": {\n";
  for (auto it = metadata.begin(); it != metadata.end(); ++it) {
    json << "    \"" << JsonEscape(it->first) << "\": \""
         << JsonEscape(it->second) << "\"";
    if (std::next(it) != metadata.end()) {
      json << ",";
    }
    json << "\n";
  }
  json << "  },\n";
  json << "  \"histograms\": {\n";
  for (auto it = histograms.begin(); it != histograms.end(); ++it) {
    WriteHistogramJson(json, it->first, it->second,
                       std::next(it) != histograms.end());
  }
  json << "  }";
  for (auto& item : extra_json) {
    json << ",\n  \"" << JsonEscape(item.first) << "\": " << item.second;
  }
  json << "\n}\n";

  std::ofstream csv(csv_path);
  if (!csv) {
    throw std::runtime_error("cannot open diagnostic CSV: " + csv_path.string());
  }
  csv << "source,name,count,avg_us,stddev_us,min_us,p50_us,p90_us,p99_us,p999_us,max_us\n";
  csv << std::fixed << std::setprecision(3);
  for (auto& item : histograms) {
    WriteCsvRow(csv, "ycsb", item.first, item.second);
  }
  if (!extra_csv.empty()) {
    csv << extra_csv;
  }
}

}  // namespace ycsbc

#else

namespace ycsbc {

void YCSBDiagnostics::Configure(const std::string& export_path,
                                const std::string& level) {
  (void)export_path;
  (void)level;
}

bool YCSBDiagnostics::Enabled() { return false; }

const std::string& YCSBDiagnostics::ExportPath() {
  static const std::string empty;
  return empty;
}

void YCSBDiagnostics::SetMetadata(const std::string& key,
                                  const std::string& value) {
  (void)key;
  (void)value;
}

void YCSBDiagnostics::SetExtraJsonObject(const std::string& key,
                                         const std::string& json_object) {
  (void)key;
  (void)json_object;
}

void YCSBDiagnostics::SetExtraCsv(const std::string& csv_text) {
  (void)csv_text;
}

void YCSBDiagnostics::Record(const std::string& name, double value_us) {
  (void)name;
  (void)value_us;
}

void YCSBDiagnostics::Export() {}

}  // namespace ycsbc

#endif  // NOFDB_ENABLE_DIAGNOSTICS
