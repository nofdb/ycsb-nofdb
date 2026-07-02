#ifndef YCSB_C_FULL_NOFDB_DB_H_
#define YCSB_C_FULL_NOFDB_DB_H_

#ifdef YCSB_NOFDB_BACKEND

#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/db.h"
#include "core/properties.h"
#include "nofdb_connection.h"
#include "nofdb_high_performance_client.h"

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
