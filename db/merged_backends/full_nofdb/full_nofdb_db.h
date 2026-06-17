#ifndef YCSB_C_FULL_NOFDB_DB_H_
#define YCSB_C_FULL_NOFDB_DB_H_

#ifdef YCSB_NOFDB_BACKEND

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/db.h"
#include "core/properties.h"
#include "nofdb_connection.h"
#include "nofdb_high_performance_client.h"

namespace ycsbc {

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

 private:
  enum class Transport {
    kTcpBaiduStd,
    kNativeRdma,
  };

  struct ParsedEndpoint {
    std::string host;
    uint16_t port = 0;
    std::string printable;
  };

  Transport ParseTransport(const utils::Properties& props) const;
  void ParseEndpoints(const utils::Properties& props);
  void ConnectOnce();
  nofdb_rpc::NoFDBHighPerformanceClientOptions BuildRdmaOptions(
      const utils::Properties& props) const;

  int TcpPut(const std::string& key, const std::string& value);
  int TcpGet(const std::string& key, std::string* value);
  int TcpDelete(const std::string& key);

  int RdmaPut(const std::string& key, const std::string& value);
  int RdmaGet(const std::string& key, std::string* value);
  int RdmaDelete(const std::string& key);
  int WaitRdmaTicket(nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket,
                     std::string* value);

  utils::Properties props_;
  Transport transport_ = Transport::kTcpBaiduStd;
  std::vector<ParsedEndpoint> endpoints_;
  std::vector<std::string> endpoint_strings_;

  std::unique_ptr<NoFDBConnection> tcp_;
  std::unique_ptr<nofdb_rpc::NoFDBHighPerformanceClient> rdma_;
  nofdb_rpc::NoFDBHighPerformanceClientOptions rdma_options_;

  std::once_flag connect_once_;
  bool connect_ok_ = false;
  std::string connect_error_;
};

}  // namespace ycsbc

#endif  // YCSB_NOFDB_BACKEND

#endif  // YCSB_C_FULL_NOFDB_DB_H_
