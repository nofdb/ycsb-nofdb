#ifndef ROCKSDB_CLIENT_BPRC_H
#define ROCKSDB_CLIENT_BPRC_H

#include <gflags/gflags.h>
#include <brpc/rdma/rdma_helper.h>
#include <brpc/channel.h>

#include "test.pb.h"
#include "cpu_utilization.h"

#include <iostream>
#include <thread>
#include <vector>
#include <chrono>
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>

using test::PerfRequest;
using test::PerfReply;
using test::TraceSpan;

class RocksDBClientBrpc
{
public:
  RocksDBClientBrpc(const std::string &server_address,
                    const std::string &rdma_device, bool use_rdma,
                    int replication_factor = 1,
                    bool latency_breakdown = false,
                    const std::string &breakdown_dir = "",
                    uint64_t sample_start_op = 1,
                    uint64_t sample_limit = 0,
                    int rdma_pool_initial_mb = 1024,
                    int rdma_pool_increase_mb = 1024,
                    int rdma_pool_max_regions = 4,
                    int rdma_prepared_qp_cnt = 1024,
                    const std::string &replication_mode = "rpc_replicated");

  ~RocksDBClientBrpc()
  {
    stop_monitor_.store(true);
    if (this->cpu_monitor_.joinable()) {
      this->cpu_monitor_.join();
    }
    if (breakdown_file_.is_open()) {
      breakdown_file_.close();
    }
  }
    
  int Get(const std::string &key, std::string &value);
  int Scan(const std::string &key, const int record_cnt);
  int Put(const std::string &key, const std::string &value);
  int Delete(const std::string &key);

  // Function of sending special commands to server. target_index default is -1, send all nodes
  int Special(const std::string &command);

private:
  int RunUnary(const std::string &operation, PerfRequest *request, PerfReply *reply);
  brpc::Channel* PrimaryChannel();
  brpc::Channel* ChannelForKey(const std::string &key);
  size_t RouteIndexForKey(const std::string &key) const;
  uint64_t HashKey(const std::string &key) const;
  std::vector<std::string> ParseServerAddresses(const std::string &server_address);
  bool ShouldTrace(uint64_t op_id) const;
  uint64_t NextOpId();
  std::string MakeTraceId(uint64_t op_id) const;
  TraceSpan MakeSpan(const std::string &source, const std::string &role,
                     const std::string &event, uint64_t op_id,
                     const std::string &trace_id, uint64_t start_ns,
                     uint64_t end_ns, const std::string &status,
                     const std::string &extra = "") const;
  void AttachReplicaAddresses(PerfRequest *request) const;
  void WriteBreakdownRows(const std::vector<TraceSpan> &spans);
  void WriteBreakdownRowLocked(const TraceSpan &span);
  void MonitorCPUUsage(std::vector<double> &cpu_utilizations);
  void PrintCpuUtilization(std::vector<double> &cpu_utilizations);

  std::thread cpu_monitor_;
  uint64_t last_total_time_ = 0;
  uint64_t last_process_time_ = 0;

  std::vector<std::string> server_addresses_;
  std::vector<std::unique_ptr<brpc::Channel>> channels_;
  int replication_factor_;
  bool attach_replica_addresses_;
  bool route_by_key_;
  bool latency_breakdown_;
  uint64_t sample_start_op_;
  uint64_t sample_limit_;
  std::atomic<uint64_t> next_op_id_{0};
  std::mutex breakdown_mutex_;
  std::ofstream breakdown_file_;
  std::string node_id_{"client"};

  std::atomic<bool> stop_monitor_{false};
  std::atomic<bool> pause_monitor_{false};

  std::vector<double> cpu_utilizations_;
};

#endif
