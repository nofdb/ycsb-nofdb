#include "rocksdb_client_brpc.h"
#include "test.pb.h"

#include <cctype>
#include <ctime>
#include <cstdlib>
#include <sstream>
#include <time.h>
#include <unistd.h>

using brpc::Channel;
using test::PerfReply;
using test::PerfRequest;
using test::TraceSpan;

namespace {
uint64_t NowNs() {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
  }
  return 0;
}

bool EnvEnabled(const char *name) {
  const char *value = std::getenv(name);
  if (value == nullptr) {
    return false;
  }
  std::string text(value);
  return text == "1" || text == "true" || text == "TRUE" || text == "yes" ||
         text == "YES" || text == "on" || text == "ON";
}
}  // namespace

RocksDBClientBrpc::RocksDBClientBrpc(
    const std::string &server_address, const std::string &rdma_device,
    bool use_rdma, int replication_factor, bool latency_breakdown,
    const std::string &breakdown_dir, uint64_t sample_start_op,
    uint64_t sample_limit, int rdma_pool_initial_mb,
    int rdma_pool_increase_mb, int rdma_pool_max_regions,
    int rdma_prepared_qp_cnt, const std::string &replication_mode)
    : replication_factor_(replication_factor),
      attach_replica_addresses_(replication_mode == "rpc_replicated"),
      route_by_key_(replication_mode == "storage_replicated"),
      latency_breakdown_(latency_breakdown ||
                         EnvEnabled("NOFDB_EVAL_BRPC_ROCKSDB_LATENCY_BREAKDOWN")),
      sample_start_op_(sample_start_op),
      sample_limit_(sample_limit) {
  gflags::SetCommandLineOption("rdma_device", rdma_device.c_str());
  if (use_rdma) {
    const std::string initial_mb = std::to_string(rdma_pool_initial_mb);
    const std::string increase_mb = std::to_string(rdma_pool_increase_mb);
    const std::string max_regions = std::to_string(rdma_pool_max_regions);
    const std::string prepared_qp_cnt = std::to_string(rdma_prepared_qp_cnt);
    gflags::SetCommandLineOption("rdma_memory_pool_initial_size_mb",
                                 initial_mb.c_str());
    gflags::SetCommandLineOption("rdma_memory_pool_increase_size_mb",
                                 increase_mb.c_str());
    gflags::SetCommandLineOption("rdma_memory_pool_max_regions",
                                 max_regions.c_str());
    gflags::SetCommandLineOption("rdma_prepared_qp_cnt",
                                 prepared_qp_cnt.c_str());
  }

  #ifdef DEBUG
  std::cout << "RocksDB Client running in DEBUG mode......" << std::endl;
  #endif

  server_addresses_ = ParseServerAddresses(server_address);
  if (server_addresses_.empty()) {
    std::cerr << "No bRPC+RocksDB server address configured" << std::endl;
    exit(-1);
  }
  if (replication_factor_ <= 0 ||
      replication_factor_ > static_cast<int>(server_addresses_.size())) {
    replication_factor_ = static_cast<int>(server_addresses_.size());
  }
  if (replication_mode != "rpc_replicated" &&
      replication_mode != "storage_replicated" &&
      replication_mode != "single") {
    std::cerr << "Invalid bRPC RocksDB replication mode: "
              << replication_mode << std::endl;
    exit(-1);
  }

  brpc::ChannelOptions options;
  options.use_rdma = use_rdma;
  options.protocol = "baidu_std";
  options.connection_type = "single";
  options.timeout_ms = 2000;
  options.max_retry = 0;

  for (const std::string &address : server_addresses_) {
    std::unique_ptr<brpc::Channel> channel(new brpc::Channel());
    if (channel->Init(address.c_str(), &options) != 0) {
      std::cerr << "Fail to initialize channel: " << address << std::endl;
      exit(-1);
    }
    channels_.push_back(std::move(channel));
  }

  if (latency_breakdown_) {
    std::string dir = breakdown_dir;
    const char *env_dir = std::getenv("NOFDB_BRPC_ROCKSDB_BREAKDOWN_DIR");
    if (dir.empty() && env_dir != nullptr) {
      dir = env_dir;
    }
    if (!dir.empty()) {
      std::ostringstream path;
      path << dir << "/brpc_rocksdb_client_" << getpid() << ".tsv";
      breakdown_file_.open(path.str(), std::ios::out | std::ios::app);
      if (breakdown_file_.tellp() == 0) {
        breakdown_file_ << "source\trole\tevent\top_id\ttrace_id\tstart_ns\t"
                        << "end_ns\tduration_ns\tclock_domain\tnode_id\t"
                        << "status\textra\n";
      }
    }
  }

  cpu_monitor_ = std::thread(&RocksDBClientBrpc::MonitorCPUUsage, this,
                             std::ref(cpu_utilizations_));
}

brpc::Channel *RocksDBClientBrpc::PrimaryChannel() {
  return channels_.front().get();
}

brpc::Channel *RocksDBClientBrpc::ChannelForKey(const std::string &key) {
  if (!route_by_key_ || channels_.size() <= 1) {
    return PrimaryChannel();
  }
  return channels_[RouteIndexForKey(key)].get();
}

size_t RocksDBClientBrpc::RouteIndexForKey(const std::string &key) const {
  if (channels_.empty()) {
    return 0;
  }
  return static_cast<size_t>(HashKey(key) % channels_.size());
}

uint64_t RocksDBClientBrpc::HashKey(const std::string &key) const {
  uint64_t hash = 1469598103934665603ULL;
  for (unsigned char ch : key) {
    hash ^= static_cast<uint64_t>(ch);
    hash *= 1099511628211ULL;
  }
  return hash;
}

std::vector<std::string> RocksDBClientBrpc::ParseServerAddresses(
    const std::string &server_address) {
  std::vector<std::string> result;
  std::stringstream ss(server_address);
  std::string item;
  while (std::getline(ss, item, ',')) {
    item.erase(std::remove_if(item.begin(), item.end(), ::isspace), item.end());
    if (!item.empty()) {
      result.push_back(item);
    }
  }
  return result;
}

uint64_t RocksDBClientBrpc::NextOpId() {
  return next_op_id_.fetch_add(1, std::memory_order_relaxed) + 1;
}

bool RocksDBClientBrpc::ShouldTrace(uint64_t op_id) const {
  if (!latency_breakdown_ || !breakdown_file_.is_open()) {
    return false;
  }
  if (op_id < sample_start_op_) {
    return false;
  }
  return sample_limit_ == 0 || op_id < sample_start_op_ + sample_limit_;
}

std::string RocksDBClientBrpc::MakeTraceId(uint64_t op_id) const {
  std::ostringstream out;
  out << "brpc-rocksdb-" << op_id;
  return out.str();
}

TraceSpan RocksDBClientBrpc::MakeSpan(
    const std::string &source, const std::string &role,
    const std::string &event, uint64_t op_id, const std::string &trace_id,
    uint64_t start_ns, uint64_t end_ns, const std::string &status,
    const std::string &extra) const {
  TraceSpan span;
  span.set_source(source);
  span.set_role(role);
  span.set_event(event);
  span.set_op_id(static_cast<int64_t>(op_id));
  span.set_trace_id(trace_id);
  span.set_start_ns(static_cast<int64_t>(start_ns));
  span.set_end_ns(static_cast<int64_t>(end_ns));
  span.set_duration_ns(static_cast<int64_t>(end_ns >= start_ns ? end_ns - start_ns : 0));
  span.set_clock_domain("ptp_realtime:brpc_rocksdb_client");
  span.set_node_id(node_id_);
  span.set_status(status);
  span.set_extra(extra);
  return span;
}

void RocksDBClientBrpc::AttachReplicaAddresses(PerfRequest *request) const {
  for (int index = 0; index < replication_factor_ &&
                      index < static_cast<int>(server_addresses_.size());
       ++index) {
    request->add_replica_addresses(server_addresses_[index]);
  }
}

void RocksDBClientBrpc::WriteBreakdownRows(const std::vector<TraceSpan> &spans) {
  if (!latency_breakdown_ || !breakdown_file_.is_open()) {
    return;
  }
  std::lock_guard<std::mutex> lock(breakdown_mutex_);
  for (const TraceSpan &span : spans) {
    WriteBreakdownRowLocked(span);
  }
  breakdown_file_.flush();
}

void RocksDBClientBrpc::WriteBreakdownRowLocked(const TraceSpan &span) {
  breakdown_file_ << span.source() << '\t' << span.role() << '\t'
                  << span.event() << '\t' << span.op_id() << '\t'
                  << span.trace_id() << '\t' << span.start_ns() << '\t'
                  << span.end_ns() << '\t' << span.duration_ns() << '\t'
                  << span.clock_domain() << '\t' << span.node_id() << '\t'
                  << span.status() << '\t' << span.extra() << '\n';
}

int RocksDBClientBrpc::RunUnary(const std::string &operation, PerfRequest *request,
                                PerfReply *reply) {
  pause_monitor_ = false;

  uint64_t op_id = NextOpId();
  bool trace = ShouldTrace(op_id);
  std::string trace_id = trace ? MakeTraceId(op_id) : "";
  std::vector<TraceSpan> spans;
  if (attach_replica_addresses_) {
    AttachReplicaAddresses(request);
  }
  if (trace) {
    request->set_op_id(static_cast<int64_t>(op_id));
    request->set_trace_id(trace_id);
  }

  brpc::Controller cntl;
  test::PerfTest_Stub stub(ChannelForKey(request->key()));
  uint64_t start_ns = NowNs();
  if (trace) {
    spans.push_back(MakeSpan("ycsb_client", "client", "client_send", op_id,
                             trace_id, start_ns, start_ns, "OK", operation));
  }
  stub.Test(&cntl, request, reply, NULL);
  uint64_t end_ns = NowNs();

  if (trace) {
    const std::string status = (!cntl.Failed() && reply->ok()) ? "OK" : "ERROR";
    spans.push_back(MakeSpan("ycsb_client", "client", "client_return", op_id,
                             trace_id, end_ns, end_ns, status, operation));
    spans.push_back(MakeSpan("ycsb_client", "client", "client_operation", op_id,
                             trace_id, start_ns, end_ns, status, operation));
    for (const TraceSpan &span : reply->trace_spans()) {
      spans.push_back(span);
    }
    WriteBreakdownRows(spans);
  }

  if (cntl.Failed()) {
    std::cerr << "brpc failed, operation=" << operation
              << " error=" << cntl.ErrorText() << std::endl;
    return 1;
  }
  return reply->ok() ? 0 : 1;
}

int RocksDBClientBrpc::Get(const std::string &key, std::string &value) {
  PerfRequest request;
  PerfReply reply;
  request.set_key(key);
  request.set_type(test::GET);
  int rc = RunUnary("GET", &request, &reply);
  if (rc == 0) {
    value = reply.value();
  }
  return rc;
}

int RocksDBClientBrpc::Scan(const std::string &key, const int record_cnt) {
  PerfRequest request;
  PerfReply reply;
  request.set_key(key);
  request.set_type(test::SCAN);
  request.set_record_cnt(record_cnt);
  return RunUnary("SCAN", &request, &reply);
}

int RocksDBClientBrpc::Put(const std::string &key, const std::string &value) {
  PerfRequest request;
  PerfReply reply;
  request.set_key(key);
  request.set_value(value);
  request.set_type(test::PUT);
  return RunUnary("PUT", &request, &reply);
}

int RocksDBClientBrpc::Delete(const std::string &key) {
  PerfRequest request;
  PerfReply reply;
  request.set_key(key);
  request.set_type(test::DELETE);
  return RunUnary("DELETE", &request, &reply);
}

int RocksDBClientBrpc::Special(const std::string &command) {
  pause_monitor_ = false;

  PerfRequest request;

  if (command == "PAUSE") {
    request.set_type(test::PAUSE);
  } else if (command == "STOP") {
    request.set_type(test::STOP);
  } else if (command == "WARMUP_REPLICAS") {
    request.set_type(test::RECOVER);
    if (attach_replica_addresses_) {
      AttachReplicaAddresses(&request);
    }
  } else {
    std::cerr << "Unsupported special command: " << command << std::endl;
    return 1;
  }

  bool ok = true;
  for (const std::unique_ptr<brpc::Channel> &channel : channels_) {
    PerfReply reply;
    brpc::Controller cntl;
    test::PerfTest_Stub stub(channel.get());
    stub.Test(&cntl, &request, &reply, NULL);
    if (cntl.Failed() || !reply.ok()) {
      std::cerr << "brpc failed, type: Special " << command << std::endl;
      ok = false;
    }
  }

  if (ok && command == "PAUSE") {
    pause_monitor_.store(true);
  } else if (ok && command == "STOP") {
    stop_monitor_.store(true);
  }

  return ok ? 0 : 1;
}

void RocksDBClientBrpc::MonitorCPUUsage(std::vector<double> &cpu_utilizations) {
  while (!stop_monitor_) {
    if (pause_monitor_) {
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

void RocksDBClientBrpc::PrintCpuUtilization(std::vector<double> &cpu_utilizations) {
  if (!cpu_utilizations.size()) {
    return;
  }

  double avg_cpu_utilization = 0.0;
  if (cpu_utilizations.size() > 2) {
    avg_cpu_utilization =
        std::accumulate(cpu_utilizations.begin() + 1,
                        cpu_utilizations.end() - 1, 0.0) /
        (cpu_utilizations.size() - 2);
  } else {
    avg_cpu_utilization =
        std::accumulate(cpu_utilizations.begin(), cpu_utilizations.end(), 0.0) /
        cpu_utilizations.size();
  }
  printf("\nAvg CPU utilization (percent): %.2lf\n", avg_cpu_utilization);
  printf("\n");

  cpu_utilizations.clear();
  cpu_utilizations.shrink_to_fit();
}
