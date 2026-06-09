#include "rocksdb_client_brpc.h"
#include "test.pb.h"

using brpc::Channel;
using test::PerfRequest;
using test::PerfReply;

/** 
 * RocksDBClientBrpc 成员函数实现 
 */

int RocksDBClientBrpc::Get(const std::string &key, std::string &value)
{
  this->pause_monitor_ = false;

  PerfRequest request;
  PerfReply reply;
  request.set_key(key);
  request.set_type(test::GET);

  brpc::Controller cntl;
  test::PerfTest_Stub stub(this->channel_);
  stub.Test(&cntl, &request, &reply, NULL);

  if (cntl.Failed()) {
    std::cerr << "brpc failed" << std::endl;
    return 1;
  } else {
    value = reply.value();
  }

  // DEBUG: print Get
  #ifdef DEBUG
  std::cout << "===== CLIENT Get =====" << std::endl
              << "request: " << std::endl
              << "    key     = " << request.key() << std::endl
              << "    type    = " << request.type() << std::endl
              << "reply: " << std::endl
              << "    value   = " << reply.value() << std::endl;
  #endif

  return reply.ok() ? 0 : 1;
}

int RocksDBClientBrpc::Scan(const std::string &key, const int record_cnt)
{
  this->pause_monitor_ = false;

  PerfRequest request;
  PerfReply reply;

  request.set_key(key);
  request.set_type(test::SCAN);
  request.set_record_cnt(record_cnt);

  brpc::Controller cntl;
  test::PerfTest_Stub stub(this->channel_);
  stub.Test(&cntl, &request, &reply, NULL);

  if (cntl.Failed()) {
    std::cerr << "brpc failed" << std::endl;
    return 1;
  } else {
    // do nothing
  }

  // DEBUG: print Scan
  #ifdef DEBUG
  std::cout << "===== CLIENT Scan =====" << std::endl
              << "request: " << std::endl
              << "    key     = " << request.key() << std::endl
              << "    type    = " << request.type() << std::endl
              << "    cnt     = " << request.record_cnt() << std::endl
              << "reply: " << std::endl
              << "    ok      = " << reply.ok() << std::endl
              << "    scanned = " << reply.scanned_values_size() << std::endl;
  #endif

  return reply.ok() ? 0 : 1;
}

int RocksDBClientBrpc::Put(const std::string &key, const std::string &value)
{
  this->pause_monitor_ = false;

  PerfRequest request;
  PerfReply reply;

  request.set_key(key);
  request.set_value(value);
  request.set_type(test::PUT);

  brpc::Controller cntl;
  test::PerfTest_Stub stub(this->channel_);
  stub.Test(&cntl, &request, &reply, NULL);

  if (cntl.Failed()) {
    std::cerr << "brpc failed" << std::endl;
    return 1;
  } else {
    // do nothing
  }

  // DEBUG: print Put
  #ifdef DEBUG
  std::cout << "===== CLIENT Put =====" << std::endl
              << "request: " << std::endl
              << "    key     = " << request.key() << std::endl
              << "    value   = " << request.value() << std::endl
              << "    type    = " << request.type() << std::endl
              << "reply: " << std::endl
              << "    ok      = " << reply.ok() << std::endl;
  #endif

  return reply.ok() ? 0 : 1;
}

int RocksDBClientBrpc::Delete(const std::string &key)
{
  this->pause_monitor_ = false;

  PerfRequest request;
  PerfReply reply;

  request.set_key(key);
  request.set_type(test::DELETE);

  brpc::Controller cntl;
  test::PerfTest_Stub stub(this->channel_);
  stub.Test(&cntl, &request, &reply, NULL);

  if (cntl.Failed()) {
    std::cerr << "brpc failed" << std::endl;
    return 1;
  } else {
    // do nothing
  }

  // DEBUG: print Delete
  #ifdef DEBUG
  std::cout << "===== CLIENT Delete =====" << std::endl
              << "request: " << std::endl
              << "    key     = " << request.key() << std::endl
              << "    type    = " << request.type() << std::endl
              << "reply: " << std::endl
              << "    ok      = " << reply.ok() << std::endl;
  #endif

  return reply.ok() ? 0 : 1;
}

// Function of sending special commands to server
int RocksDBClientBrpc::Special(const std::string &command)
{
  this->pause_monitor_ = false;
  
  PerfRequest request;
  PerfReply reply;

  if (command == "PAUSE")
    request.set_type(test::PAUSE);
  else if (command == "STOP")
    request.set_type(test::STOP);
  
  brpc::Controller cntl;
  test::PerfTest_Stub stub(this->channel_);
  stub.Test(&cntl, &request, &reply, NULL);

  if (cntl.Failed()) {
    std::cerr << "brpc failed, type: Special " << command << std::endl;
    return 1;
  } else {
    // do nothing
  }

  if (command == "PAUSE")
    this->pause_monitor_.store(true);
  else if (command == "STOP")
    this->stop_monitor_.store(true);

  return reply.ok() ? 0 : 1;
}

void RocksDBClientBrpc::MonitorCPUUsage(std::vector<double> &cpu_utilizations)
{
  while (!this->stop_monitor_) 
  {
    // not processing requests or in pause stage,
    // no need to calculate cpu utilization
    if (this->pause_monitor_)
    {
      PrintCpuUtilization(cpu_utilizations);
      std::this_thread::sleep_for(std::chrono::seconds(5));
      continue;
    }

    double utilization = calculate_cpu_utilization(last_total_time_, last_process_time_);
    cpu_utilizations.push_back(utilization);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  PrintCpuUtilization(cpu_utilizations);
}

void RocksDBClientBrpc::PrintCpuUtilization(std::vector<double> &cpu_utilizations)
{
  if (!cpu_utilizations.size())
    return;

  // print avg cpu utilization
  double avg_cpu_utilization = 0.0;
  if (cpu_utilizations.size() > 2) {
    avg_cpu_utilization = std::accumulate(
                              cpu_utilizations.begin() + 1,
                              cpu_utilizations.end() - 1, 0.0)
                              / (cpu_utilizations.size() - 2);
  } else {
    avg_cpu_utilization = std::accumulate(
                              cpu_utilizations.begin(),
                              cpu_utilizations.end(), 0.0)
                              / cpu_utilizations.size();
  }
  printf("\nAvg CPU utilization (percent): %.2lf\n", avg_cpu_utilization);
  printf("\n");

  cpu_utilizations.clear();
  cpu_utilizations.shrink_to_fit();
}
