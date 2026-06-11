#ifndef YCSB_C_DIAGNOSTICS_H_
#define YCSB_C_DIAGNOSTICS_H_

#include <string>

namespace ycsbc {

class YCSBDiagnostics {
 public:
  static void Configure(const std::string& export_path,
                        const std::string& level);
  static bool Enabled();
  static const std::string& ExportPath();
  static void SetMetadata(const std::string& key, const std::string& value);
  static void SetExtraJsonObject(const std::string& key,
                                 const std::string& json_object);
  static void SetExtraCsv(const std::string& csv_text);
  static void Record(const std::string& name, double value_us);
  static void Export();
};

}  // namespace ycsbc

#endif  // YCSB_C_DIAGNOSTICS_H_
