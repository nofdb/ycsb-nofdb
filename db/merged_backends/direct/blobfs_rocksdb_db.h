#ifndef YCSB_C_BLOBFS_ROCKSDB_DB_H_
#define YCSB_C_BLOBFS_ROCKSDB_DB_H_

#include "blobfs_rocksdb/rocksdb_blobfs_env.h"
#include "core/db.h"
#include "core/properties.h"
#include "kv_latency_trace/request_trace.h"

#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <memory>
#include <string>
#include <vector>

namespace ycsbc {

class BlobfsRocksDB : public DB {
 public:
  explicit BlobfsRocksDB(const utils::Properties& props);

  int Read(const std::string& table, const std::string& key,
           const std::vector<std::string>* fields,
           std::vector<KVPair>& result) override;

  int Scan(const std::string& table, const std::string& key, int len,
           const std::vector<std::string>* fields,
           std::vector<std::vector<KVPair>>& result) override;

  int Update(const std::string& table, const std::string& key,
             std::vector<KVPair>& values) override;

  int Insert(const std::string& table, const std::string& key,
             std::vector<KVPair>& values) override;

  int Delete(const std::string& table, const std::string& key) override;

  int Special(const std::string& command) override;

  ~BlobfsRocksDB() override;

 private:
  void FinalizePrefillIfRequested();
  void ExportMonitorOrWarn(const std::string& output_path,
                           const std::string& label);
  void ResetMonitorOrWarn(const std::string& label);
  void ExportTraceOrWarn(const std::string& label);

  std::unique_ptr<blobfs_rocksdb::BlobfsEnvHandle> blobfs_env_;
  std::unique_ptr<kv_latency_trace::RequestTraceRecorder> trace_recorder_;
  rocksdb::DB* db_ = nullptr;
  rocksdb::ReadOptions read_options_;
  rocksdb::WriteOptions write_options_;
  std::string db_path_;
  std::string load_monitor_output_;
  std::string run_monitor_output_;
  bool prefill_flush_wal_on_close_ = false;
  bool prefill_flush_on_close_ = false;
  bool prefill_compact_on_close_ = false;
  bool reset_monitor_after_load_ = true;
  bool stopped_ = false;
};

}  // namespace ycsbc

#endif  // YCSB_C_BLOBFS_ROCKSDB_DB_H_
