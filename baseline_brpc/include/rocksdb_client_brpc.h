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
#include <iomanip>
#include <numeric>

using test::PerfRequest;
using test::PerfReply;

class RocksDBClientBrpc
{
public:
  RocksDBClientBrpc(const std::string &server_address, const std::string &rdma_device, bool use_rdma)
  {
    gflags::SetCommandLineOption("rdma_device", rdma_device.c_str());

    #ifdef DEBUG
    std::cout << "RocksDB Client running in DEBUG mode......" << std::endl;
    #endif
    brpc::ChannelOptions options;
    options.use_rdma = use_rdma;
    options.protocol = "baidu_std";
    options.connection_type = "single";
    options.timeout_ms = 2000;
    options.max_retry = 0;
    channel_ = new brpc::Channel();
    if (channel_->Init(server_address.c_str(), &options) != 0) {
      std::cerr << "Fail to initialize channel" << std::endl;
      exit(-1);
    }
    this->cpu_monitor_ = std::thread(&RocksDBClientBrpc::MonitorCPUUsage, this, std::ref(this->cpu_utilizations_));
  }

  ~RocksDBClientBrpc()
  {
    stop_monitor_.store(true);
    if (this->cpu_monitor_.joinable()) {
      this->cpu_monitor_.join();
    }
    delete channel_;
  }
    
  int Get(const std::string &key, std::string &value);
  int Scan(const std::string &key, const int record_cnt);
  int Put(const std::string &key, const std::string &value);
  int Delete(const std::string &key);

  // Function of sending special commands to server. target_index default is -1, send all nodes
  int Special(const std::string &command);

private:
  void MonitorCPUUsage(std::vector<double> &cpu_utilizations);
  void PrintCpuUtilization(std::vector<double> &cpu_utilizations);

  std::thread cpu_monitor_;
  uint64_t last_total_time_ = 0;
  uint64_t last_process_time_ = 0;

  brpc::Channel* channel_;

  std::atomic<bool> stop_monitor_{false};
  std::atomic<bool> pause_monitor_{false};

  std::vector<double> cpu_utilizations_;
};

#endif
