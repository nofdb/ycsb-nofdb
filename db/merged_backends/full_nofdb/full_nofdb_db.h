#ifndef YCSB_C_FULL_NOFDB_DB_H_
#define YCSB_C_FULL_NOFDB_DB_H_

#ifdef YCSB_NOFDB_BACKEND

#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/db.h"
#include "core/properties.h"
#include "nofdb_connection.h"
#include "nofdb_high_performance_client.h"

namespace nofdb {
class DBFullOwnerRecoveryCommand;
class DBFullOwnerRecoveryReply;
}  // namespace nofdb

namespace ycsbc {

struct FullNoFDBThreadContext;

class FullNoFDB : public DB {
 public:
  explicit FullNoFDB(const utils::Properties& props);
  ~FullNoFDB() override;

  void Init() override;
  void Close() override;

  int Read(const std::string& table, const std::string& key,
           const std::vector<std::string>* fields,
           std::vector<KVPair>& result) override;
  int Scan(const std::string& table, const std::string& key,
           int record_count, const std::vector<std::string>* fields,
           std::vector<std::vector<KVPair>>& result) override;
  int Update(const std::string& table, const std::string& key,
             std::vector<KVPair>& values) override;
  int Insert(const std::string& table, const std::string& key,
             std::vector<KVPair>& values) override;
  int Delete(const std::string& table, const std::string& key) override;
  int Special(const std::string& command) override;
  bool RouteKeyToHandler(const std::string& table, const std::string& key,
                         size_t* handler_id) const override;
  size_t HandlerCount() const override;

 private:
  enum class Transport {
    kNativeTcp,
    kTcpBaiduStdLegacy,
    kNativeRdma,
  };

  struct ParsedEndpoint {
    std::string host;
    uint16_t port = 0;
    std::string printable;
  };

  Transport ParseTransport(const utils::Properties& props) const;
  void ParseEndpoints(const utils::Properties& props);
  nofdb_rpc::NoFDBHighPerformanceClientOptions BuildNativeClientOptions(
      const utils::Properties& props) const;
  FullNoFDBThreadContext* GetThreadContext();
  void ResetThreadContext();
  void ConnectThreadContext(FullNoFDBThreadContext* ctx) const;
  void RefreshThreadEndpointTable(FullNoFDBThreadContext* ctx) const;
  int ReplaceEndpointFromCommand(const std::string& command);
  void InitEval11Monitor(const utils::Properties& props);
  void StopEval11Monitor();
  void Eval11MonitorLoop();
  bool Eval11CheckNode(size_t node);
  bool Eval11ResolveRecoveryNode(size_t failed_node,
                                 size_t* recovery_node) const;
  bool Eval11BuildRecoveryCommand(size_t failed_node, size_t recovery_node,
                                  nofdb::DBFullOwnerRecoveryCommand* command) const;
  bool Eval11SendRecoveryCommand(size_t failed_node, size_t recovery_node,
                                 int maintain_op_type,
                                 const std::string& request_event,
                                 const std::string& failed_event,
                                 nofdb::DBFullOwnerRecoveryReply* recovery_reply);
  bool Eval11PrepareReplacement();
  bool Eval11RecoverNode(size_t failed_node);
  void Eval11RecordEvent(const std::string& event,
                         const std::string& detail) const;

  int LegacyTcpPut(FullNoFDBThreadContext* ctx, const std::string& key,
                   const std::string& value, uint64_t trace_id,
                   NoFDBRpcTiming* timing);
  int LegacyTcpGet(FullNoFDBThreadContext* ctx, const std::string& key,
                   std::string* value, uint64_t trace_id,
                   NoFDBRpcTiming* timing);
  int LegacyTcpDelete(FullNoFDBThreadContext* ctx, const std::string& key,
                      uint64_t trace_id, NoFDBRpcTiming* timing);

  int NativePut(FullNoFDBThreadContext* ctx, const std::string& key,
                const std::string& value, uint64_t trace_id,
                NoFDBRpcTiming* timing);
  int NativeGet(FullNoFDBThreadContext* ctx, const std::string& key,
                std::string* value, uint64_t trace_id,
                NoFDBRpcTiming* timing);
  int NativeDelete(FullNoFDBThreadContext* ctx, const std::string& key,
                   uint64_t trace_id, NoFDBRpcTiming* timing);
  int WaitNativeTicket(FullNoFDBThreadContext* ctx,
                       nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket,
                       std::string* value, NoFDBRpcTiming* timing);
  int NativeControlToEndpoint(FullNoFDBThreadContext* ctx, size_t endpoint,
                              const std::string& command,
                              std::string* response);
  int NativeControlAll(const std::string& command,
                       std::vector<std::string>* responses);
  int WriteReadCacheStats(const std::string& path,
                          const std::vector<std::string>& responses) const;
  int WriteWALBufferStats(const std::string& path,
                          const std::vector<std::string>& responses) const;
  void InitLatencyBreakdown(const utils::Properties& props);
  int HandleStatus(const char* op, int code) const;
  const char* TransportLabel() const;
  bool BeginClientLatencySample(const std::string& key, uint64_t* sample_seq,
                                uint64_t* key_hash, uint64_t* start_ns);
  void EndClientLatencySample(const char* op, bool sampled,
                              uint64_t sample_seq, uint64_t key_hash,
                              size_t key_bytes, size_t value_bytes,
                              uint64_t start_ns,
                              const NoFDBRpcTiming& timing,
                              int status_code);
  void WriteLatencyBreakdownFile();
  static uint64_t NowNs();
  static uint64_t StableKeyHash(const std::string& key);

  utils::Properties props_;
  Transport transport_ = Transport::kNativeTcp;
  std::vector<ParsedEndpoint> endpoints_;
  std::vector<std::string> endpoint_strings_;

  nofdb_rpc::NoFDBHighPerformanceClientOptions native_options_;
  mutable std::mutex endpoint_mu_;
  std::atomic<uint64_t> endpoint_generation_{0};
  uint32_t native_rpc_wait_timeout_ms_ = 0;
  bool native_rpc_fail_endpoint_on_timeout_ = true;
  bool native_rpc_auto_reconnect_failed_endpoint_ = true;
  bool eval11_monitor_enabled_ = false;
  std::vector<std::string> eval11_control_addrs_;
  uint32_t eval11_heartbeat_period_ms_ = 50;
  uint32_t eval11_heartbeat_timeout_ms_ = 50;
  uint32_t eval11_recovery_timeout_ms_ = 60000;
  uint32_t eval11_failure_threshold_ = 2;
  uint32_t eval11_fault_node_index_ = 0;
  int eval11_recovery_node_index_ = -1;
  uint32_t eval11_owner_thread_num_ = 1;
  std::string eval11_replacement_ports_;
  std::string eval11_replacement_core_ids_;
  std::string eval11_replacement_background_core_ids_;
  std::string eval11_replacement_db_path_;
  std::string eval11_replacement_node_ip_;
  std::string eval11_nof_server_addrs_;
  std::string eval11_owner_data_transport_;
  std::string eval11_replication_mode_;
  std::string eval11_storage_replica_mode_;
  std::string eval11_event_file_;
  std::thread eval11_monitor_thread_;
  std::atomic<bool> eval11_monitor_stop_{false};
  mutable std::atomic<uint32_t> eval11_event_count_{0};

  bool latency_breakdown_enabled_ = false;
  bool fail_fast_ = true;
  std::string latency_breakdown_file_;
  uint64_t latency_sample_start_op_ = 5001;
  uint64_t latency_sample_count_ = 2000;
  uint64_t latency_sample_rate_ = 1;
  std::atomic<uint64_t> latency_op_counter_{0};
  std::atomic<uint64_t> latency_samples_taken_{0};
  std::mutex latency_mu_;
  std::vector<std::string> latency_rows_;
};

}  // namespace ycsbc

#endif  // YCSB_NOFDB_BACKEND

#endif  // YCSB_C_FULL_NOFDB_DB_H_
