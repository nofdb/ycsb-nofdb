#include "db/merged_backends/direct/rocksdb_db.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>

#include "kv_latency_trace/request_trace.h"
#include <rocksdb/cache.h>
#include <rocksdb/table.h>

#include "rocksdb_env_monitor/instrumented_env.h"

namespace {

constexpr const char *kDefaultRocksDbPath = "/mnt/nvme1/rocksdb_data";
constexpr uint64_t kDefaultRocksDbBlockCacheSizeMb = 1;

bool HasProperty(const utils::Properties &props, const std::string &key) {
  return props.properties().find(key) != props.properties().end();
}

std::string ToLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return value;
}

bool ParseBoolValue(const std::string &key, std::string value) {
  value = ToLower(value);
  if (value == "1" || value == "true" || value == "yes" || value == "on") {
    return true;
  }
  if (value == "0" || value == "false" || value == "no" || value == "off") {
    return false;
  }
  throw std::invalid_argument("Invalid boolean RocksDB option " + key + "=" + value);
}

bool GetBool(const utils::Properties &props, const std::string &key,
             bool default_value) {
  if (!HasProperty(props, key)) {
    return default_value;
  }
  return ParseBoolValue(key, props.GetProperty(key));
}

int GetInt(const utils::Properties &props, const std::string &key,
           int default_value) {
  if (!HasProperty(props, key)) {
    return default_value;
  }
  return std::stoi(props.GetProperty(key));
}

uint64_t GetUint64(const utils::Properties &props, const std::string &key,
                   uint64_t default_value) {
  if (!HasProperty(props, key)) {
    return default_value;
  }
  return std::stoull(props.GetProperty(key));
}

double GetDouble(const utils::Properties &props, const std::string &key,
                 double default_value) {
  if (!HasProperty(props, key)) {
    return default_value;
  }
  return std::stod(props.GetProperty(key));
}

template <typename T>
void ApplyOptionalUint64(const utils::Properties &props, const std::string &key,
                         T *target) {
  if (HasProperty(props, key)) {
    *target = static_cast<T>(GetUint64(props, key, *target));
  }
}

template <typename T>
void ApplyOptionalInt(const utils::Properties &props, const std::string &key,
                      T *target) {
  if (HasProperty(props, key)) {
    *target = static_cast<T>(GetInt(props, key, *target));
  }
}

rocksdb::CompressionType ParseCompression(const std::string &raw_value) {
  const std::string value = ToLower(raw_value);
  if (value == "none" || value == "no" || value == "knocompression") {
    return rocksdb::kNoCompression;
  }
  if (value == "snappy" || value == "ksnappycompression") {
    return rocksdb::kSnappyCompression;
  }
  if (value == "zlib" || value == "kzlibcompression") {
    return rocksdb::kZlibCompression;
  }
  if (value == "bz2" || value == "bzip2" || value == "kbzip2compression") {
    return rocksdb::kBZip2Compression;
  }
  if (value == "lz4" || value == "klz4compression") {
    return rocksdb::kLZ4Compression;
  }
  if (value == "lz4hc" || value == "klz4hccompression") {
    return rocksdb::kLZ4HCCompression;
  }
  if (value == "zstd" || value == "kzstd" || value == "kzstdcompression") {
    return rocksdb::kZSTD;
  }
  throw std::invalid_argument("Invalid rocksdb_compression=" + raw_value);
}

rocksdb::CompactionStyle ParseCompactionStyle(const std::string &raw_value) {
  const std::string value = ToLower(raw_value);
  if (value == "level" || value == "leveldb") {
    return rocksdb::kCompactionStyleLevel;
  }
  if (value == "universal") {
    return rocksdb::kCompactionStyleUniversal;
  }
  if (value == "fifo") {
    return rocksdb::kCompactionStyleFIFO;
  }
  throw std::invalid_argument("Invalid rocksdb_compaction_style=" + raw_value);
}

rocksdb::Options BuildOptions(const utils::Properties &props) {
  rocksdb::Options options;

  if (GetBool(props, "rocksdb_optimize_level_style_compaction", false)) {
    options.OptimizeLevelStyleCompaction();
  }

  options.create_if_missing = GetBool(props, "rocksdb_create_if_missing", true);

  const int parallelism = GetInt(props, "rocksdb_parallelism", 4);
  if (parallelism > 0) {
    options.IncreaseParallelism(parallelism);
  }

  options.max_background_flushes =
      GetInt(props, "rocksdb_max_background_flushes", 1);
  options.max_background_compactions =
      GetInt(props, "rocksdb_max_background_compactions", 3);
  ApplyOptionalInt(props, "rocksdb_max_background_jobs",
                   &options.max_background_jobs);
  options.max_open_files = GetInt(props, "rocksdb_max_open_files", 1024);

  const bool use_direct_io = GetBool(
      props, "rocksdb_use_direct_io_for_flush_and_compaction",
      GetBool(props, "use_direct_io_for_flush_and_compaction", true));
  options.use_direct_io_for_flush_and_compaction = use_direct_io;
  options.use_direct_reads =
      GetBool(props, "rocksdb_use_direct_reads",
              GetBool(props, "use_direct_reads", false));
  options.use_fsync =
      GetBool(props, "rocksdb_use_fsync", GetBool(props, "use_fsync", false));

  const uint64_t block_cache_size_mb = GetUint64(
      props, "rocksdb_block_cache_size_mb", kDefaultRocksDbBlockCacheSizeMb);
  rocksdb::BlockBasedTableOptions table_options;
  if (block_cache_size_mb == 0) {
    table_options.no_block_cache = true;
    table_options.block_cache.reset();
  } else {
    table_options.block_cache = rocksdb::NewLRUCache(
        static_cast<size_t>(block_cache_size_mb * 1024ULL * 1024ULL));
  }
  options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table_options));

  ApplyOptionalUint64(props, "rocksdb_bytes_per_sync",
                      &options.bytes_per_sync);
  ApplyOptionalUint64(props, "rocksdb_wal_bytes_per_sync",
                      &options.wal_bytes_per_sync);
  ApplyOptionalUint64(props, "rocksdb_write_buffer_size",
                      &options.write_buffer_size);
  ApplyOptionalInt(props, "rocksdb_max_write_buffer_number",
                   &options.max_write_buffer_number);
  ApplyOptionalInt(props, "rocksdb_min_write_buffer_number_to_merge",
                   &options.min_write_buffer_number_to_merge);
  ApplyOptionalInt(props, "rocksdb_level0_file_num_compaction_trigger",
                   &options.level0_file_num_compaction_trigger);
  ApplyOptionalInt(props, "rocksdb_level0_slowdown_writes_trigger",
                   &options.level0_slowdown_writes_trigger);
  ApplyOptionalInt(props, "rocksdb_level0_stop_writes_trigger",
                   &options.level0_stop_writes_trigger);
  ApplyOptionalInt(props, "rocksdb_num_levels", &options.num_levels);
  ApplyOptionalUint64(props, "rocksdb_target_file_size_base",
                      &options.target_file_size_base);
  if (HasProperty(props, "rocksdb_target_file_size_multiplier")) {
    options.target_file_size_multiplier =
        GetInt(props, "rocksdb_target_file_size_multiplier",
               options.target_file_size_multiplier);
  }
  ApplyOptionalUint64(props, "rocksdb_max_bytes_for_level_base",
                      &options.max_bytes_for_level_base);
  if (HasProperty(props, "rocksdb_max_bytes_for_level_multiplier")) {
    options.max_bytes_for_level_multiplier =
        GetDouble(props, "rocksdb_max_bytes_for_level_multiplier",
                  options.max_bytes_for_level_multiplier);
  }
  if (HasProperty(props, "rocksdb_level_compaction_dynamic_level_bytes")) {
    options.level_compaction_dynamic_level_bytes =
        GetBool(props, "rocksdb_level_compaction_dynamic_level_bytes",
                options.level_compaction_dynamic_level_bytes);
  }
  if (HasProperty(props, "rocksdb_compression")) {
    options.compression = ParseCompression(props.GetProperty("rocksdb_compression"));
  }
  if (HasProperty(props, "rocksdb_compaction_style")) {
    options.compaction_style =
        ParseCompactionStyle(props.GetProperty("rocksdb_compaction_style"));
  }

  return options;
}

rocksdb::WriteOptions BuildWriteOptions(const utils::Properties &props) {
  rocksdb::WriteOptions options;
  options.sync =
      GetBool(props, "rocksdb_sync", GetBool(props, "sync", false));
  options.disableWAL =
      GetBool(props, "rocksdb_disable_wal", GetBool(props, "disable_wal", false));
  return options;
}

std::string ResolveDbPath(const utils::Properties &props) {
  return props.GetProperty(
      "rocksdb_path", props.GetProperty("db_path", kDefaultRocksDbPath));
}

std::string ResolveTracePhase(const utils::Properties& props) {
  const std::string explicit_phase = props.GetProperty("eval09_trace_phase");
  if (!explicit_phase.empty()) {
    return explicit_phase;
  }
  return GetBool(props, "skip_load", false) ? "run" : "load";
}

std::unique_ptr<kv_latency_trace::RequestTraceRecorder> BuildTraceRecorder(
    const utils::Properties& props, const std::string& default_method) {
  const bool enabled = GetBool(props, "eval09_trace_enabled", false);
  const std::string samples_output = props.GetProperty(
      "eval09_trace_samples_output",
      props.GetProperty("eval09_trace_output", ""));
  const std::string summary_output =
      props.GetProperty("eval09_trace_summary_output");
  const bool effective_enabled =
      enabled || !samples_output.empty() || !summary_output.empty();
  if (!effective_enabled) {
    return nullptr;
  }
  const std::string method =
      props.GetProperty("eval09_trace_method", default_method);
  return kv_latency_trace::MakeRecorderFromRawValues(
      effective_enabled, method, ResolveTracePhase(props), samples_output,
      summary_output, GetUint64(props, "eval09_trace_sample_start_op", 10000),
      GetUint64(props, "eval09_trace_sample_limit", 10000),
      GetUint64(props, "eval09_trace_sample_stride", 1));
}

void FailWithStatus(const std::string &operation, const rocksdb::Status &status) {
  std::cerr << operation << " failed: " << status.ToString() << std::endl;
  std::exit(EXIT_FAILURE);
}

}  // namespace

namespace ycsbc {

RocksDB::RocksDB(const utils::Properties &props)
    : write_options_(BuildWriteOptions(props)),
      db_path_(ResolveDbPath(props)),
      load_monitor_output_(props.GetProperty("rocksdb_env_load_monitor_output")),
      run_monitor_output_(props.GetProperty("rocksdb_env_run_monitor_output")),
      prefill_flush_wal_on_close_(
          GetBool(props, "rocksdb_prefill_flush_wal_on_close", false)),
      prefill_flush_on_close_(
          GetBool(props, "rocksdb_prefill_flush_on_close", false)),
      prefill_compact_on_close_(
          GetBool(props, "rocksdb_prefill_compact_on_close", false)),
      reset_monitor_after_load_(
          GetBool(props, "rocksdb_env_reset_monitor_after_load", true)) {
  std::filesystem::create_directories(db_path_);
  trace_recorder_ = BuildTraceRecorder(props, props.GetProperty("dbname", "rocksdb"));
  rocksdb::Options options = BuildOptions(props);
  const bool enable_env_instrumentation =
      GetBool(props, "rocksdb_env_latency_monitor", false) ||
      (trace_recorder_ && trace_recorder_->enabled());
  if (enable_env_instrumentation) {
    env_monitor_ = std::make_shared<rocksdb_env_monitor::EnvLatencyMonitor>();
    instrumented_env_ = rocksdb_env_monitor::NewInstrumentedEnv(
        rocksdb::Env::Default(), env_monitor_);
    if (instrumented_env_) {
      options.env = instrumented_env_.get();
    }
  }
  rocksdb::Status status = rocksdb::DB::Open(options, db_path_, &db_);
  if (!status.ok()) {
    FailWithStatus("Open RocksDB at " + db_path_, status);
  }
  std::cout << "RocksDB opened: " << db_path_ << std::endl;
  std::cout << "RocksDB prefill flush WAL on close: "
            << (prefill_flush_wal_on_close_ ? "true" : "false") << std::endl;
  std::cout << "RocksDB prefill flush on close: "
            << (prefill_flush_on_close_ ? "true" : "false") << std::endl;
  std::cout << "RocksDB prefill compact on close: "
            << (prefill_compact_on_close_ ? "true" : "false") << std::endl;
  std::cout << "RocksDB Env latency monitor: "
            << (env_monitor_ ? "true" : "false") << std::endl;
  std::cout << "RocksDB Eval09 request trace: "
            << (trace_recorder_ && trace_recorder_->enabled() ? "true" : "false")
            << std::endl;
}

int RocksDB::Read(const std::string &table, const std::string &key,
                  const std::vector<std::string> *fields,
                  std::vector<KVPair> &result) {
  (void)table;
  (void)fields;
  std::string value;
  auto trace_scope = trace_recorder_
                         ? trace_recorder_->MakeScope(
                               kv_latency_trace::OperationType::kRead, 0)
                         : kv_latency_trace::RequestTraceScope();
  rocksdb::Status status = db_->Get(read_options_, key, &value);
  if (status.ok()) {
    result.emplace_back(key, value);
    trace_scope.Finish(true);
    return DB::kOK;
  }
  if (status.IsNotFound()) {
    trace_scope.Finish(true);
    return DB::kOK;
  }
  trace_scope.Finish(false);
  FailWithStatus("Read key " + key, status);
  return DB::kErrorNoData;
}

int RocksDB::Scan(const std::string &table, const std::string &key, int len,
                  const std::vector<std::string> *fields,
                  std::vector<std::vector<KVPair>> &result) {
  (void)table;
  (void)fields;
  result.clear();
  std::unique_ptr<rocksdb::Iterator> it(db_->NewIterator(read_options_));
  it->Seek(key);
  for (int i = 0; i < len && it->Valid(); ++i, it->Next()) {
    result.push_back({KVPair(it->key().ToString(), it->value().ToString())});
  }
  if (!it->status().ok()) {
    FailWithStatus("Scan from key " + key, it->status());
  }
  return DB::kOK;
}

int RocksDB::Update(const std::string &table, const std::string &key,
                    std::vector<KVPair> &values) {
  return Insert(table, key, values);
}

int RocksDB::Insert(const std::string &table, const std::string &key,
                    std::vector<KVPair> &values) {
  (void)table;
  auto trace_scope = trace_recorder_
                         ? trace_recorder_->MakeScope(
                               kv_latency_trace::OperationType::kInsert, 0)
                         : kv_latency_trace::RequestTraceScope();
  rocksdb::Status status;
  for (KVPair &p : values) {
    status = db_->Put(write_options_, key, p.second);
    if (!status.ok()) {
      trace_scope.Finish(false);
      FailWithStatus("Insert key " + key, status);
    }
  }
  trace_scope.Finish(true);
  return DB::kOK;
}

int RocksDB::Delete(const std::string &table, const std::string &key) {
  (void)table;
  rocksdb::Status status = db_->Delete(write_options_, key);
  if (status.ok() || status.IsNotFound()) {
    return DB::kOK;
  }
  FailWithStatus("Delete key " + key, status);
  return DB::kErrorNoData;
}

int RocksDB::Special(const std::string &command) {
  if (command == "PAUSE") {
    const std::string current_phase =
        trace_recorder_ ? trace_recorder_->phase() : "load";
    ExportMonitorOrWarn(current_phase == "run" ? run_monitor_output_
                                                : load_monitor_output_,
                        current_phase);
    ExportTraceOrWarn(current_phase);
    if (trace_recorder_) {
      trace_recorder_->ResetForPhase("run");
    }
    if (reset_monitor_after_load_ && current_phase != "run") {
      ResetMonitorOrWarn("before_run");
    }
    return DB::kOK;
  }
  if (command == "STOP") {
    ExportMonitorOrWarn(run_monitor_output_, "run");
    ExportTraceOrWarn(trace_recorder_ ? trace_recorder_->phase() : "run");
    stopped_ = true;
    return DB::kOK;
  }
  return DB::kOK;
}

void RocksDB::ExportTraceOrWarn(const std::string &label) {
  if (!trace_recorder_) {
    return;
  }
  trace_recorder_->Export(label);
}

void RocksDB::ExportMonitorOrWarn(const std::string &output_path,
                                  const std::string &label) {
  if (!env_monitor_ || output_path.empty()) {
    return;
  }
  std::string error;
  if (!rocksdb_env_monitor::WriteEnvMonitorJson(env_monitor_->Snapshot(),
                                                output_path, &error)) {
    std::cerr << "WARN: RocksDB Env monitor export failed at " << label
              << ": " << error << std::endl;
  }
}

void RocksDB::ResetMonitorOrWarn(const std::string &label) {
  if (!env_monitor_) {
    return;
  }
  (void)label;
  env_monitor_->Reset();
}

void RocksDB::FinalizePrefillIfRequested() {
  if (db_ == nullptr) {
    return;
  }
  if (prefill_flush_wal_on_close_) {
    rocksdb::Status status = db_->FlushWAL(true);
    if (!status.ok()) {
      std::cerr << "WARN: RocksDB prefill FlushWAL failed: "
                << status.ToString() << std::endl;
    } else {
      std::cout << "RocksDB prefill FlushWAL: OK" << std::endl;
    }
  }
  if (prefill_flush_on_close_) {
    rocksdb::FlushOptions flush_options;
    flush_options.wait = true;
    rocksdb::Status status = db_->Flush(flush_options);
    if (!status.ok()) {
      std::cerr << "WARN: RocksDB prefill Flush failed: "
                << status.ToString() << std::endl;
    } else {
      std::cout << "RocksDB prefill Flush: OK" << std::endl;
    }
  }
  if (prefill_compact_on_close_) {
    rocksdb::CompactRangeOptions compact_options;
    rocksdb::Status status = db_->CompactRange(compact_options, nullptr, nullptr);
    if (!status.ok()) {
      std::cerr << "WARN: RocksDB prefill CompactRange failed: "
                << status.ToString() << std::endl;
    } else {
      std::cout << "RocksDB prefill CompactRange: OK" << std::endl;
    }
  }
}

RocksDB::~RocksDB() {
  FinalizePrefillIfRequested();
  if (!stopped_) {
    ExportMonitorOrWarn(run_monitor_output_, "destructor");
    ExportTraceOrWarn(trace_recorder_ ? trace_recorder_->phase() : "destructor");
  }
  delete db_;
}

}  // namespace ycsbc
