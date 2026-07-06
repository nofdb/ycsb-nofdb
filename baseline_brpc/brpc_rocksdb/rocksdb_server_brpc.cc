#include <gflags/gflags.h>
#include <brpc/channel.h>
#include <brpc/server.h>
#include <brpc/rdma/rdma_helper.h>
#include <infiniband/verbs.h>

#include <thread>
#include <chrono>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>
#include <memory>
#include <numeric>
#include <mutex>
#include <condition_variable>
#include <exception>
#include <iostream>
#include <ctime>
#include <time.h>
#include <utility>

#include <rocksdb/db.h>
#include <rocksdb/slice.h>
#include <rocksdb/options.h>
#include <rocksdb/cache.h>
#include <rocksdb/table.h>

#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
#include "blobfs_rocksdb/rocksdb_blobfs_env.h"
#include "replicated_bdev/trace/per_request_trace.h"
#endif

#include "test.pb.h"
#include "cpu_utilization.h"

DEFINE_string(server_address, "", "Server listen address, may be IPV4/IPV6/UDS.");
DEFINE_bool(is_single, false, "");
DEFINE_string(db_path, "", "db path of rocksdb");
DEFINE_bool(use_rdma, true, "Use RDMA or not");
DEFINE_bool(wal_enabled, true, "Keep RocksDB WAL enabled for write requests");
DEFINE_bool(sync_before_reply, false, "Sync RocksDB WAL before replying to writes");
DEFINE_bool(latency_breakdown, false, "Emit carried latency-breakdown spans");
DEFINE_string(node_id, "server", "Stable node id for latency-breakdown spans");
DEFINE_string(server_mode, "rpc_replicated",
              "Server replication mode: single, rpc_replicated, or storage_replicated");
DEFINE_string(storage_backend, "plain",
              "RocksDB backend: plain, ext4, or blobfs_rep_bdev");
DEFINE_int32(phase_barrier_timeout_ms, 30000,
             "Maximum time for PAUSE to wait for server-side phase finalization");
DEFINE_string(blobfs_spdk_json, "",
              "SPDK JSON config used when storage_backend=blobfs_rep_bdev");
DEFINE_string(blobfs_bdev, "",
              "BlobFS bdev name used when storage_backend=blobfs_rep_bdev; "
              "use a split child bdev such as ReplicatedBdev0p0");
DEFINE_uint64(blobfs_cache_size_mb, 512,
              "BlobFS cache size in MiB when storage_backend=blobfs_rep_bdev");
DEFINE_bool(blobfs_sst_read_storage_probe, true,
            "When storage_backend=blobfs_rep_bdev, keep BlobFS cache return "
            "semantics for RocksDB SST reads but force and wait for one "
            "backing blob read on each BlobFS cache hit.");
DEFINE_uint64(rocksdb_block_cache_size_mb, 1,
              "RocksDB block cache size in MiB. Set to 0 to disable the "
              "block cache explicitly.");
DEFINE_string(blobfs_monitor_bdev, "ReplicatedBdev0",
              "Replicated bdev monitor name for BlobFS storage backend");
DEFINE_bool(blobfs_env_latency_monitor, true,
            "Enable BlobFS Env latency monitor for BlobFS storage backend");
DEFINE_string(blobfs_load_monitor_output, "",
              "Optional BlobFS/replicated-bdev monitor JSON after load phase");
DEFINE_string(blobfs_run_monitor_output, "",
              "Optional BlobFS/replicated-bdev monitor JSON after run phase");
DEFINE_string(blobfs_load_trace_output, "",
              "Optional BlobFS/replicated-bdev per-bdev-request trace JSON after load phase");
DEFINE_string(blobfs_run_trace_output, "",
              "Optional BlobFS/replicated-bdev per-bdev-request trace JSON after run phase");
DEFINE_bool(blobfs_reset_monitor_after_load, true,
            "Reset BlobFS/replicated-bdev monitor after exporting load phase");
DEFINE_bool(blobfs_reset_trace_after_load, true,
            "Reset BlobFS/replicated-bdev trace after exporting load phase");

using test::PerfRequest;
using test::PerfReply;
using test::TraceSpan;

static std::atomic<bool> g_shutdown_server_flag{false};
static bool g_enable_stats;

static uint64_t g_kv_size;

static const char kBrpcRocksdbServerClockDomain[] __attribute__((used)) =
    "ptp_realtime:brpc_rocksdb_server";

uint64_t ServerRealtimeNs() {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
  }
  return 0;
}

int parse_point(const std::string &addr, butil::EndPoint &point){
  if (butil::str2endpoint(addr.c_str(), &point) < 0) {
    std::cerr << "Invalid listen address:" << addr;
    return -1;
  } 
  return 0;
}

void ShutdownServer(brpc::Server* server)
{
  while (!g_shutdown_server_flag)
  {
    // blocked
    std::this_thread::sleep_for(std::chrono::seconds(3));
  }
  server->Stop(0);
  server->Join();
}

std::mutex data_copy_mutex;
struct Stats
{
  // Stats variables for each server thread
  std::atomic<uint64_t> total_bytes{0};
  std::atomic<uint64_t> total_requests{0};
  std::atomic<uint64_t> total_latencies{0};
  // each latency in nanoseconds
  std::vector<uint64_t> latencies;
  std::vector<double> cpu_utilizations;

  Stats() {}
  Stats(const Stats &other)
  {
    total_bytes = other.total_bytes.load(std::memory_order_acquire);
    total_latencies = other.total_latencies.load(std::memory_order_acquire);
    total_requests = other.total_requests.load(std::memory_order_acquire);
    latencies = other.latencies;
    cpu_utilizations = other.cpu_utilizations;
  }
  Stats &operator=(const Stats &other)
  {
    if (this != &other)
    {
      total_bytes = other.total_bytes.load(std::memory_order_acquire);
      total_latencies = other.total_latencies.load(std::memory_order_acquire);
      total_requests = other.total_requests.load(std::memory_order_acquire);
      latencies = other.latencies;
      cpu_utilizations = other.cpu_utilizations;
    }
    return *this;
  }
  void clear()
  {
    total_bytes = 0;
    total_latencies = 0;
    total_requests = 0;
    cpu_utilizations.clear();
    cpu_utilizations.shrink_to_fit();
    latencies.clear();
    latencies.shrink_to_fit();
  }
};


namespace test {
class PerfTestImpl : public PerfTest {
public:
  PerfTestImpl(const std::string &server_addr, const std::string &db_path) 
  : server_address_(server_addr), db_path_(db_path)
  {
    rocksdb::Options options = BuildRocksDBOptions();
    // open rocksdb
    rocksdb::Status s = rocksdb::DB::Open(options, db_path_, &db_);
    if (!s.ok()) {
      std::cerr << "Failed to open RocksDB at " << db_path_
                << ": " << s.ToString() << std::endl;
      std::abort();
    }
    std::cout << "Rocksdb opened: " << db_path_ << std::endl;
    
    cpu_monitor_ = std::thread(&PerfTestImpl::MonitorCPUUsage, this, std::ref(this->server_stats_.cpu_utilizations));
    stats_recorder_ = std::thread(&PerfTestImpl::RecordStats, this, std::ref(this->server_stats_));
  }

  ~PerfTestImpl() 
  {
    stop_flag_.store(true, std::memory_order_release);
    phase_cv_.notify_all();
    if (cpu_monitor_.joinable()) {
      cpu_monitor_.join();
    }
    if (stats_recorder_.joinable()){
      stats_recorder_.join();
    }
    CloseStorage();
    std::cout << "\nRocksDB Server: " << this->server_address_ << " is shutting down......\n" << std::endl;
  }

  // when a request comes, do some pre-processes
  void Test(google::protobuf::RpcController* cntl_base,
            const PerfRequest* request,
            PerfReply* reply,
            google::protobuf::Closure* done)
  {
    brpc::ClosureGuard done_guard(done);

    if (request->type() == test::PAUSE)
    {
      reply->set_ok(this->PauseAndWaitForPhase());
    }
    else if (request->type() == test::RECOVER)
    {
      reply->set_ok(this->WarmupReplicaChannels(request));
    }
    else if (request->type() == test::STOP)
    {
      // STOP is sent after the harness has completed and exported the measured
      // phase. Keep storage teardown out of the bRPC worker thread: BlobFS over
      // replicated bdev owns RDMA resources, and releasing them while bRPC RDMA
      // workers are still active can trigger mlx5 teardown faults. The service
      // destructor closes RocksDB/BlobFS after the bRPC server has stopped.
      this->pause_flag_.store(true, std::memory_order_release);
      this->to_stop_flag_.store(true, std::memory_order_release);
      this->stop_flag_.store(true, std::memory_order_release);
      {
        std::lock_guard<std::mutex> lock(phase_mutex_);
        completed_phase_count_ = std::max<uint64_t>(completed_phase_count_, 2);
      }
      phase_cv_.notify_all();
      g_shutdown_server_flag.store(true, std::memory_order_release);
      reply->set_ok(true);
    }
    else
    {
      // start timer
      // 初始化/统计，会将 timer 设置为 false
      if (!this->start_timing_flag_.load(std::memory_order_acquire)) {
        this->start_timing_flag_.store(true, std::memory_order_release);
      }
      
      auto arrive_time = std::chrono::steady_clock::now(); // record request arrive time
      uint64_t key_size = request->key().size();
      uint64_t value_size = request->value().size();

      this->HandleRequest(request, reply);

      auto complete_time = std::chrono::steady_clock::now(); // record request complete time
      uint64_t latency_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(complete_time - arrive_time).count();
      uint64_t reply_value_size = reply->value().size();

      // record the statistics
      if (g_enable_stats)
      {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        this->server_stats_.latencies.push_back(latency_ns);
        this->server_stats_.total_latencies += latency_ns;
        this->server_stats_.total_requests++;
        // 当 Put 时，reply_value_size 为 0
        // 当 Get 时，value_size 为 0
        g_kv_size = key_size + value_size + reply_value_size;
        this->server_stats_.total_bytes += g_kv_size;
      }
    }
  }

private:
  rocksdb::Options BuildRocksDBOptions()
  {
    rocksdb::Options options;
    // optimize rocksdb for Level-Styele Compaction
    options.OptimizeLevelStyleCompaction();
    // Rocksdb Internal Threads pool
    options.IncreaseParallelism(8);
    // create the DB if it's not already present
    options.create_if_missing = true;
    // * set direct io and direct reads, same as rubbledb
    options.use_direct_io_for_flush_and_compaction = true;
    options.use_direct_reads = true;

    rocksdb::BlockBasedTableOptions table_options;
    if (FLAGS_rocksdb_block_cache_size_mb == 0) {
      table_options.no_block_cache = true;
      table_options.block_cache.reset();
    } else {
      const uint64_t cache_size_bytes =
          FLAGS_rocksdb_block_cache_size_mb * 1024ULL * 1024ULL;
      table_options.block_cache =
          rocksdb::NewLRUCache(static_cast<size_t>(cache_size_bytes));
    }
    options.table_factory.reset(
        rocksdb::NewBlockBasedTableFactory(table_options));

    if (FLAGS_storage_backend == "plain" || FLAGS_storage_backend == "ext4") {
      return options;
    }

    if (FLAGS_storage_backend != "blobfs_rep_bdev") {
      std::cerr << "Unsupported storage_backend=" << FLAGS_storage_backend
                << " in rocksdb_server_brpc" << std::endl;
      std::abort();
    }

#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
    try {
      blobfs_rocksdb::BlobfsEnvConfig config;
      config.db_directory = db_path_;
      config.spdk_json_config = FLAGS_blobfs_spdk_json;
      config.blobfs_bdev_name = FLAGS_blobfs_bdev;
      config.cache_size_mb = FLAGS_blobfs_cache_size_mb;
      config.enable_sst_read_storage_probe =
          FLAGS_blobfs_sst_read_storage_probe;
      config.monitor_bdev_name = FLAGS_blobfs_monitor_bdev;
      config.enable_env_latency_monitor = FLAGS_blobfs_env_latency_monitor;
      blobfs_env_.reset(new blobfs_rocksdb::BlobfsEnvHandle(config));
      options.env = blobfs_env_->env();
      std::string error_message;
      if (!blobfs_env_->ResetMonitor(&error_message)) {
        std::cerr << "WARN: failed to reset BlobFS/replicated-bdev monitor: "
                  << error_message << std::endl;
      }
      if (!blobfs_env_->ResetTrace(&error_message)) {
        std::cerr << "WARN: failed to reset BlobFS/replicated-bdev trace: "
                  << error_message << std::endl;
      }
      return options;
    } catch (const std::exception &ex) {
      std::cerr << "Failed to initialize BlobFS RocksDB Env: "
                << ex.what() << std::endl;
      std::abort();
    }
#else
    std::cerr << "storage_backend=blobfs_rep_bdev requested, but "
              << "rocksdb_server_brpc was built without BlobFS support"
              << std::endl;
    std::abort();
#endif
  }

  void ExportBlobfsMonitorForPhase(int record_index)
  {
#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
    if (!blobfs_env_) {
      return;
    }
    const std::string output_path =
        record_index == 0 ? FLAGS_blobfs_load_monitor_output
                          : FLAGS_blobfs_run_monitor_output;
    if (!output_path.empty()) {
      std::string error_message;
      if (!blobfs_env_->ExportMonitorJson(output_path, &error_message)) {
        std::cerr << "WARN: failed to export BlobFS/replicated-bdev monitor to "
                  << output_path << ": " << error_message << std::endl;
      }
    }
    if (record_index == 0 && FLAGS_blobfs_reset_monitor_after_load) {
      std::string error_message;
      if (!blobfs_env_->ResetMonitor(&error_message)) {
        std::cerr << "WARN: failed to reset BlobFS/replicated-bdev monitor "
                  << "after load: " << error_message << std::endl;
      }
    }
#else
    (void)record_index;
#endif
  }

  void ExportBlobfsTraceForPhase(int record_index)
  {
#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
    if (!blobfs_env_) {
      return;
    }
    const std::string output_path =
        record_index == 0 ? FLAGS_blobfs_load_trace_output
                          : FLAGS_blobfs_run_trace_output;
    if (!output_path.empty()) {
      std::string error_message;
      if (!blobfs_env_->ExportTraceJson(output_path, &error_message)) {
        std::cerr << "WARN: failed to export BlobFS/replicated-bdev trace to "
                  << output_path << ": " << error_message << std::endl;
      }
    }
    if (record_index == 0 && FLAGS_blobfs_reset_trace_after_load) {
      std::string error_message;
      if (!blobfs_env_->ResetTrace(&error_message)) {
        std::cerr << "WARN: failed to reset BlobFS/replicated-bdev trace "
                  << "after load: " << error_message << std::endl;
      }
    }
#else
    (void)record_index;
#endif
  }

  bool PauseAndWaitForPhase()
  {
    uint64_t target_phase = 0;
    {
      std::lock_guard<std::mutex> lock(phase_mutex_);
      target_phase = completed_phase_count_ + 1;
    }

    this->pause_flag_.store(true, std::memory_order_release);

    std::unique_lock<std::mutex> lock(phase_mutex_);
    const bool completed = phase_cv_.wait_for(
        lock, std::chrono::milliseconds(FLAGS_phase_barrier_timeout_ms), [this, target_phase]() {
          return completed_phase_count_ >= target_phase ||
                 stop_flag_.load(std::memory_order_acquire);
        });
    if (!completed) {
      std::cerr << "PAUSE phase barrier timed out on " << server_address_
                << " target_phase=" << target_phase
                << " completed_phase_count=" << completed_phase_count_
                << std::endl;
    }
    return completed;
  }

  void MonitorCPUUsage(std::vector<double> &server_cpu_utilizations) 
  {
    while (!this->stop_flag_.load(std::memory_order_acquire)) 
    {
      if (!start_timing_flag_ || pause_flag_) { // not processing requests or in pause stage,
        // Do Nothing
      } else {
        double utilization = calculate_cpu_utilization(last_total_time_, last_process_time_);
        std::lock_guard<std::mutex> lock(stats_mutex_);
        server_cpu_utilizations.push_back(utilization);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  // used for record(output) stats
  void RecordStats(Stats &source_server_stats)
  {   
    PerfTimer timer;
    int record_cnt = 0;

    while (record_cnt < 2 && !stop_flag_.load(std::memory_order_acquire)) // between 'load' and 'run' stage idle time
    {
      while (!start_timing_flag_.load(std::memory_order_acquire) &&
             !stop_flag_.load(std::memory_order_acquire)) // 等待开始（由 KV 请求触发）
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      if (stop_flag_.load(std::memory_order_acquire)) {
        break;
      }
      timer.Reset(); // 开始计时，重置 timer
      while (!pause_flag_.load(std::memory_order_acquire) &&
             !stop_flag_.load(std::memory_order_acquire)) // 等待 Pause (由 Sepcial 请求触发)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      if (stop_flag_.load(std::memory_order_acquire) &&
          !pause_flag_.load(std::memory_order_acquire)) {
        break;
      }
      // eplased time of Load/Run
      double eplased_time_us = timer.GetDurationUs();
      double eplased_time_sec = timer.GetDurationSec();
      
      // debug stats output
      #ifdef DEBUG
      std::cout << "\nFlags: " << std::endl;
      std::cout << "stop_flag_: " << stop_flag_
                  << ", start_timing_flag_: " << start_timing_flag_
                  << ", pause_flag_: " << pause_flag_
                  << ", to_stop_flag_: " << to_stop_flag_
                  << std::endl;
      std::cout << "server_stats.cpu_utilizations: " << std::endl;
      for (int i = 0; i < source_server_stats.cpu_utilizations.size(); i++)
      {
          std::cout << source_server_stats.cpu_utilizations[i] << " ";
      }
      std::cout << std::endl;
      std::cout << "server_stats.total_bytes: " << source_server_stats.total_bytes << std::endl;
      std::cout << "eplased_time_us: " << eplased_time_us << std::endl;
      std::cout << "eplased_time_sec: " << eplased_time_sec << std::endl;
      #endif

      // calculate p90, p99, p99.9
      double avg_latency_us;
      double p90;
      double p99;
      double p999;
      double throughput;
      double qps;

      // 计算
      Stats server_stats;
      {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        server_stats = source_server_stats;
        source_server_stats.clear();
      }
      if (g_enable_stats)
      {
        if (server_stats.latencies.size() > 2 && server_stats.total_requests > 2)
        {
          std::sort(server_stats.latencies.begin(), server_stats.latencies.end());
          // pop head and tail
          server_stats.latencies.erase(server_stats.latencies.begin());
          server_stats.latencies.pop_back();
          server_stats.total_requests -= 2;
          server_stats.total_bytes -= (2 * g_kv_size);
          avg_latency_us = std::accumulate(server_stats.latencies.begin(),
                                                  server_stats.latencies.end(), 0.0) /
                                                  (server_stats.total_requests * 1000.0);
          // avg_latency_us = server_stats.total_latencies / (server_stats.total_requests * 1000.0);
          p90 = server_stats.latencies[server_stats.latencies.size() * 90 / 100] / 1000.0;
          p99 = server_stats.latencies[server_stats.latencies.size() * 99 / 100] / 1000.0;
          p999 = server_stats.latencies[server_stats.latencies.size() * 999 / 1000] / 1000.0;
          // calculate avg cpu utilization, throughput, qps
          throughput = server_stats.total_bytes / (1024 * 1024 * 1.0) / eplased_time_sec;
          qps = server_stats.total_requests / 1000.0 / eplased_time_sec;
        }
        else
        {
          avg_latency_us = 0.0;
          p90 = 0.0;
          p99 = 0.0;
          p999 = 0.0;
          throughput = 0.0;
          qps = 0.0;
        }
      }
      
      double avg_cpu_utilization = 0.0;
      if (server_stats.cpu_utilizations.size() > 2) {
        avg_cpu_utilization = std::accumulate(
                                server_stats.cpu_utilizations.begin() + 1,
                                server_stats.cpu_utilizations.end() - 1, 0.0)
                                / (server_stats.cpu_utilizations.size() - 2);
      } else if (!server_stats.cpu_utilizations.empty()) {
        avg_cpu_utilization = std::accumulate(
                                server_stats.cpu_utilizations.begin(),
                                server_stats.cpu_utilizations.end(), 0.0)
                                / server_stats.cpu_utilizations.size();
      }

      // 输出
      if (record_cnt == 1) {
        printf("\n===== Transaction Statistics: ");
      } else {
        printf("\n===== Load Statistics: ");
      }
      std::cout << this->server_address_ << std::endl;
      if (g_enable_stats)
      {
        printf("Total requests: %lu\n", server_stats.total_requests.load(std::memory_order_relaxed));
        printf("Total bytes: %lu\n", server_stats.total_bytes.load(std::memory_order_relaxed));
        printf("Avg latency (us): %.2lf, P90 (us): %.2lf, P99 (us): %.2lf, P99.9 (us): %6.2lf\n", 
                    avg_latency_us, p90, p99, p999);
        printf("Eplased time (sec): %.2lf\n", eplased_time_sec);
        printf("Throughput (MB/s): %.2lf\n", throughput);
        printf("QPS (k): %.2lf\n", qps);
      }
      printf("Avg CPU utilization (percent): %.2lf\n", avg_cpu_utilization);
      ExportBlobfsMonitorForPhase(record_cnt);
      ExportBlobfsTraceForPhase(record_cnt);

      // 收尾
      start_timing_flag_.store(false, std::memory_order_release); // 重置 start
      pause_flag_.store(false, std::memory_order_release); // 重置 Pause
      record_cnt += 1; // Load -> Run
      {
        std::lock_guard<std::mutex> lock(phase_mutex_);
        completed_phase_count_ = static_cast<uint64_t>(record_cnt);
      }
      phase_cv_.notify_all();
      
      if (to_stop_flag_.load(std::memory_order_acquire) && (record_cnt == 2)){ // 判断是否结束
        stop_flag_.store(true, std::memory_order_release);
        g_shutdown_server_flag.store(true, std::memory_order_release);
      }
    }
  }

  bool TraceEnabled(const PerfRequest* request) const
  {
    return FLAGS_latency_breakdown && request->has_trace_id() && request->has_op_id();
  }

#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
  class ScopedBlobfsRequestTrace {
   public:
    ScopedBlobfsRequestTrace(bool enabled, int64_t op_id,
                             const std::string& trace_id)
        : enabled_(enabled),
          previous_(replicated_bdev::CurrentExternalRequestTraceContext()) {
      if (enabled_) {
        replicated_bdev::SetCurrentExternalRequestTraceContext(
            static_cast<std::uint64_t>(op_id), trace_id);
      }
    }

    ~ScopedBlobfsRequestTrace() {
      if (!enabled_) {
        return;
      }
      if (previous_.op_id == 0 && previous_.trace_id.empty()) {
        replicated_bdev::ClearCurrentExternalRequestTraceContext();
      } else {
        replicated_bdev::SetCurrentExternalRequestTraceContext(
            previous_.op_id, previous_.trace_id);
      }
    }

    ScopedBlobfsRequestTrace(const ScopedBlobfsRequestTrace&) = delete;
    ScopedBlobfsRequestTrace& operator=(const ScopedBlobfsRequestTrace&) =
        delete;

   private:
    bool enabled_ = false;
    replicated_bdev::ExternalRequestTraceContext previous_;
  };
#endif

  void AddSpan(PerfReply* reply, const std::string &role,
               const std::string &event, const PerfRequest* request,
               uint64_t start_ns, uint64_t end_ns,
               const std::string &status, const std::string &extra = "");

  void CopySpans(const PerfReply &from, PerfReply* to)
  {
    for (const TraceSpan &span : from.trace_spans()) {
      *to->add_trace_spans() = span;
    }
  }

  brpc::Channel* ReplicaChannel(const std::string &address)
  {
    std::lock_guard<std::mutex> lock(replica_channels_mutex_);
    auto found = replica_channels_.find(address);
    if (found != replica_channels_.end()) {
      return found->second.get();
    }
    brpc::ChannelOptions options;
    options.use_rdma = FLAGS_use_rdma;
    options.protocol = "baidu_std";
    options.connection_type = "single";
    options.timeout_ms = 2000;
    options.max_retry = 0;
    std::unique_ptr<brpc::Channel> channel(new brpc::Channel());
    if (channel->Init(address.c_str(), &options) != 0) {
      std::cerr << "Fail to initialize replica channel: " << address << std::endl;
      return nullptr;
    }
    brpc::Channel* raw = channel.get();
    replica_channels_[address] = std::move(channel);
    return raw;
  }

  bool WarmupReplica(const std::string &address, int replica_index)
  {
    brpc::Channel* channel = ReplicaChannel(address);
    if (channel == nullptr) {
      return false;
    }

    for (int attempt = 1; attempt <= 20; ++attempt) {
      PerfRequest warmup;
      PerfReply warmup_reply;
      warmup.set_type(test::RECOVER);
      warmup.set_forwarded(true);
      warmup.set_replica_index(replica_index);

      brpc::Controller cntl;
      cntl.set_timeout_ms(2000);
      test::PerfTest_Stub stub(channel);
      stub.Test(&cntl, &warmup, &warmup_reply, NULL);
      if (!cntl.Failed() && warmup_reply.ok()) {
        return true;
      }
      std::cerr << "Warmup replica failed: " << address
                << " attempt=" << attempt
                << " error=" << (cntl.Failed() ? cntl.ErrorText() : "reply_not_ok")
                << std::endl;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
  }

  bool WarmupReplicaChannels(const PerfRequest* request)
  {
    if (request->forwarded() || FLAGS_server_mode != "rpc_replicated") {
      return true;
    }

    bool ok = true;
    for (int i = 0; i < request->replica_addresses_size(); ++i) {
      const std::string address = request->replica_addresses(i);
      if (address == server_address_) {
        continue;
      }
      ok = WarmupReplica(address, i) && ok;
    }
    return ok;
  }

  bool IsWriteRequest(const PerfRequest* request) const
  {
    return request->type() == test::PUT || request->type() == test::UPDATE ||
           request->type() == test::DELETE;
  }

	  bool ApplyLocalRequest(const PerfRequest* request, PerfReply* reply,
	                         const std::string &role)
	  {
	    if (db_ == nullptr) {
	      std::cerr << "RocksDB request rejected after storage close" << std::endl;
	      reply->set_ok(false);
	      return false;
	    }
	    rocksdb::Status s;
    int iterations = 0;
    int record_cnt = 0;
    std::string value;
    rocksdb::Iterator* iter;
    rocksdb::WriteOptions wop;
    wop.disableWAL = !FLAGS_wal_enabled;
    wop.sync = FLAGS_sync_before_reply;
#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
    const bool blobfs_request_trace =
        FLAGS_storage_backend == "blobfs_rep_bdev" && TraceEnabled(request);
    ScopedBlobfsRequestTrace blobfs_trace_scope(
        blobfs_request_trace, request->op_id(), request->trace_id());
#endif

    switch (request->type())
    {
      case test::GET:
        s = db_->Get(rocksdb::ReadOptions(), request->key(), &value);
        if (!s.ok())
        {
          std::cerr << "Get error " << s.ToString() << std::endl;
        }
        reply->set_value(value);
        reply->set_ok(s.ok());

        #ifdef DEBUG_N
        std::cout << "===== SERVER =====" << std::endl
                  << "Get reply: " << std::endl
                  << "    ok      = " << reply->ok() << std::endl
                  << "    key     = " << reply->key() << std::endl
                  << "    value   = " << reply->value() << std::endl
                  << "    status  = " << reply->status() << std::endl
                  << "    id      = " << reply->id() << std::endl;
        #endif

        return s.ok();
      case test::PUT:
        s = db_->Put(wop, request->key(), request->value());
        if (!s.ok())
        {
          std::cerr << "Put error " << s.ToString() << std::endl;
        }
        reply->set_ok(s.ok());

        #ifdef DEBUG_N
        std::cout << "===== SERVER =====" << std::endl
                  << "Put reply: " << std::endl
                  << "    ok      = " << reply->ok() << std::endl
                  << "    key     = " << reply->key() << std::endl
                  << "    value   = " << reply->value() << std::endl
                  << "    status  = " << reply->status() << std::endl
                  << "    id      = " << reply->id() << std::endl;
        #endif
        
        return s.ok();
      case test::UPDATE:
        s = db_->Put(wop, request->key(), request->value());
        if (!s.ok())
        {
          std::cerr << "Update error " << s.ToString() << std::endl;
        }
        reply->set_ok(s.ok());
        return s.ok();
      case test::DELETE:
        s = db_->Delete(wop, request->key());
        if (!(s.ok() || s.IsNotFound()))
        {
          std::cerr << "Delete error" << s.ToString() << std::endl;
        }
        reply->set_ok(s.ok());

        #ifdef DEBUG_N
        std::cout << "===== SERVER =====" << std::endl
                  << "Delete reply: " << std::endl
                  << "    ok      = " << reply->ok() << std::endl
                  << "    key     = " << reply->key() << std::endl
                  << "    value   = " << reply->value() << std::endl
                  << "    status  = " << reply->status() << std::endl
                  << "    id      = " << reply->id() << std::endl;
        #endif

        return s.ok() || s.IsNotFound();
      case test::SCAN:
        record_cnt = request->record_cnt();
        iter = db_->NewIterator(rocksdb::ReadOptions());
        iter->Seek(request->key());
        for (int i = 0; iter->Valid() && i < record_cnt; iter->Next())
        {
            reply->add_scanned_values(iter->value().data());
            i++;
        }
        reply->set_ok(true);

        #ifdef DEBUG_N
        std::cout << "===== SERVER =====" << std::endl
                    << "Scan reply: " << std::endl
                    << "    ok      = " << reply->ok() << std::endl
                    << "    key     = " << reply->key() << std::endl
                    << "    value   = " << reply->value() << std::endl
                    << "    status  = " << reply->status() << std::endl
                    << "    id      = " << reply->id() << std::endl
                    << "    scanned = " << reply->scanned_values_size() << std::endl;
        #endif
      
        delete iter;
        return true;
      default: 
        std::cerr << "Unsupported Operation" << std::endl;
        reply->set_ok(false);
        return false;
    }
  }

  std::pair<bool, PerfReply> ForwardReplica(const PerfRequest &request,
                                            const std::string &address,
                                            int replica_index)
  {
    PerfReply replica_reply;
    brpc::Channel* channel = ReplicaChannel(address);
    if (channel == nullptr) {
      return std::make_pair(false, replica_reply);
    }
    PerfRequest forwarded(request);
    forwarded.set_forwarded(true);
    forwarded.set_replica_index(replica_index);
    forwarded.clear_replica_addresses();
    brpc::Controller cntl;
    test::PerfTest_Stub stub(channel);
    const std::string role =
        replica_index == 1 ? "secondary_1" : "secondary_2";
    uint64_t send_ns = ServerRealtimeNs();
    stub.Test(&cntl, &forwarded, &replica_reply, NULL);
    uint64_t reply_ns = ServerRealtimeNs();
    // Add this after stub.Test(): brpc overwrites the response object while
    // decoding, so spans added before the RPC would be lost.
    AddSpan(&replica_reply, role, "primary_secondary_send", &request,
            send_ns, send_ns, "OK", address);
    AddSpan(&replica_reply, role, "primary_secondary_reply", &request,
            reply_ns, reply_ns, cntl.Failed() ? "ERROR" : "OK", address);
    if (cntl.Failed()) {
      std::cerr << "Forward replica failed: " << address
                << " error=" << cntl.ErrorText() << std::endl;
      return std::make_pair(false, replica_reply);
    }
    return std::make_pair(replica_reply.ok(), replica_reply);
  }

  void HandlePrimaryWrite(const PerfRequest* request, PerfReply* reply)
  {
    uint64_t fanout_ns = ServerRealtimeNs();
    AddSpan(reply, "primary", "primary_fanout_start", request, fanout_ns,
            fanout_ns, "OK");

    std::vector<std::future<std::pair<bool, PerfReply>>> futures;
    for (int i = 0; i < request->replica_addresses_size(); ++i) {
      const std::string address = request->replica_addresses(i);
      if (address == server_address_) {
        continue;
      }
      futures.emplace_back(std::async(std::launch::async, [this, request, address, i]() {
        return ForwardReplica(*request, address, i);
      }));
    }

    uint64_t local_start = ServerRealtimeNs();
    bool local_ok = ApplyLocalRequest(request, reply, "primary");
    uint64_t local_end = ServerRealtimeNs();
    AddSpan(reply, "primary", "primary_kv_path", request, local_start,
            local_end, local_ok ? "OK" : "ERROR");

    bool remote_ok = true;
    for (auto &future : futures) {
      auto result = future.get();
      remote_ok = result.first && remote_ok;
      CopySpans(result.second, reply);
    }
    reply->set_ok(local_ok && remote_ok);
  }

  // do kv-requests
  void HandleRequest(const PerfRequest* request, PerfReply* reply)
  {
    const bool forwarded = request->forwarded();
    const std::string role =
        forwarded ? (request->replica_index() == 1 ? "secondary_1" : "secondary_2")
                  : "primary";

    uint64_t receive_ns = ServerRealtimeNs();
    AddSpan(reply, role,
            forwarded ? "secondary_request_received" : "primary_request_received",
            request, receive_ns, receive_ns, "OK");

    if (!forwarded && FLAGS_server_mode == "rpc_replicated" &&
        IsWriteRequest(request) && request->replica_addresses_size() > 1) {
      HandlePrimaryWrite(request, reply);
    } else {
      uint64_t local_start = ServerRealtimeNs();
      bool ok = ApplyLocalRequest(request, reply, role);
      uint64_t local_end = ServerRealtimeNs();
      AddSpan(reply, role, forwarded ? "secondary_kv_path" : "primary_kv_path",
              request, local_start, local_end, ok ? "OK" : "ERROR");
      reply->set_ok(ok);
    }

    uint64_t response_ns = ServerRealtimeNs();
    AddSpan(reply, role,
            forwarded ? "secondary_response_ready" : "primary_response_ready",
            request, response_ns, response_ns, reply->ok() ? "OK" : "ERROR");
  }

  // rocksdb related
  std::string db_path_;                   // rocksdb path
  rocksdb::DB *db_{nullptr};              // rocksdb instance
#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
  std::unique_ptr<blobfs_rocksdb::BlobfsEnvHandle> blobfs_env_;
#endif
  bool CloseStorage()
  {
    bool ok = true;
    if (db_ != nullptr) {
      rocksdb::Status close_status = db_->Close();
      if (!close_status.ok()) {
        ok = false;
        std::cerr << "WARN: RocksDB close failed on " << server_address_
                  << ": " << close_status.ToString() << std::endl;
      }
      delete db_;
      db_ = nullptr;
      std::cout << "RocksDB closed: " << db_path_ << std::endl;
    }
#ifdef BRPC_ROCKSDB_ENABLE_BLOBFS
    if (blobfs_env_ != nullptr) {
      blobfs_env_.reset();
      std::cout << "BlobFS RocksDB Env closed: " << db_path_ << std::endl;
    }
#endif
    return ok;
  }

  std::string server_address_;
  std::mutex stats_mutex_;
  std::mutex phase_mutex_;
  std::condition_variable phase_cv_;
  std::mutex replica_channels_mutex_;
  std::map<std::string, std::unique_ptr<brpc::Channel>> replica_channels_;
  uint64_t completed_phase_count_{0};

  std::thread cpu_monitor_;
  uint64_t last_total_time_ = 0;
  uint64_t last_process_time_ = 0;

  /** Status Flags */
  // shutdown server
  std::atomic<bool> stop_flag_{false};
  // first request of load/run will trigger this flag
  std::atomic<bool> start_timing_flag_{false};
  // end of load/run
  std::atomic<bool> pause_flag_{false};
  // is processing or not?
  std::atomic<bool> processing_flag_{false};
  // is going to shutdown server
  std::atomic<bool> to_stop_flag_{false};

  std::thread stats_recorder_;
  Stats server_stats_;
};

__attribute__((noinline))
void PerfTestImpl::AddSpan(PerfReply* reply, const std::string &role,
                           const std::string &event,
                           const PerfRequest* request,
                           uint64_t start_ns, uint64_t end_ns,
                           const std::string &status,
                           const std::string &extra)
{
  if (!TraceEnabled(request)) {
    return;
  }
  TraceSpan* span = reply->add_trace_spans();
  span->set_source("brpc_rocksdb");
  span->set_role(role);
  span->set_event(event);
  span->set_op_id(request->op_id());
  span->set_trace_id(request->trace_id());
  span->set_start_ns(static_cast<int64_t>(start_ns));
  span->set_end_ns(static_cast<int64_t>(end_ns));
  span->set_duration_ns(
      static_cast<int64_t>(end_ns >= start_ns ? end_ns - start_ns : 0));
  span->set_clock_domain(kBrpcRocksdbServerClockDomain);
  span->set_node_id(FLAGS_node_id);
  span->set_status(status);
  span->set_extra(extra);
}

}

void RunServer(const std::string &server_addr, const std::string &db_path, bool use_rdma) 
{
  brpc::Server server;
  test::PerfTestImpl perf_service(server_addr, db_path);
  if(server.AddService(&perf_service, 
                       brpc::SERVER_DOESNT_OWN_SERVICE) != 0)
  {
    std::cerr<<"Fail to add service"<<std::endl;
    exit(-1);
  }

  brpc::ServerOptions options;
  options.use_rdma = use_rdma;
  butil::EndPoint point;
  parse_point(server_addr, point);

  if (server.Start(point, &options) != 0) {
    std::cerr << "FATAL: " << __func__ << " Fail to start rpc server " << std::endl;
    exit(-1);
  }
  std::cout << "Server listening on " << server_addr << std::endl;

  std::thread daemon(ShutdownServer, &server);
  // server.RunUntilAskedToQuit();
  if (daemon.joinable()) {
    daemon.join();
  }
}

int main(int argc, char* argv[]) 
{
  google::ParseCommandLineFlags(&argc, &argv, true);
  
  std::string server_address = FLAGS_server_address;
  g_enable_stats = FLAGS_is_single; // if "is_single", enable stats. else disable stats
  std::string db_path = FLAGS_db_path;
  bool use_rdma = FLAGS_use_rdma;

#if BRPC_WITH_RDMA
  if (use_rdma) {
    std::cerr << "Pre-initializing bRPC RDMA before RocksDB/SPDK"
              << std::endl;
    const int fork_init_rc = ibv_fork_init();
    if (fork_init_rc != 0) {
      std::cerr << "FATAL: early ibv_fork_init failed rc=" << fork_init_rc
                << " errno=" << errno << " (" << std::strerror(errno)
                << ")" << std::endl;
      return 2;
    }
    brpc::rdma::GlobalRdmaInitializeOrDie();
    std::cerr << "bRPC RDMA pre-initialized before RocksDB/SPDK"
              << std::endl;
  }
#else
  if (use_rdma) {
    std::cerr << "RDMA requested but bRPC was built without RDMA support"
              << std::endl;
    return 2;
  }
#endif
  
  std::cout << "Enable statistics: " << g_enable_stats << std::endl;
  std::cout << "WAL enabled: " << FLAGS_wal_enabled << std::endl;
  std::cout << "Sync before reply: " << FLAGS_sync_before_reply << std::endl;
  std::cout << "Latency breakdown: " << FLAGS_latency_breakdown << std::endl;
  std::cout << "Node id: " << FLAGS_node_id << std::endl;
  if (FLAGS_server_mode != "single" &&
      FLAGS_server_mode != "rpc_replicated" &&
      FLAGS_server_mode != "storage_replicated") {
    std::cerr << "Invalid server_mode: " << FLAGS_server_mode << std::endl;
    return 2;
  }
  std::cout << "Server mode: " << FLAGS_server_mode << std::endl;
  std::cout << "Storage backend: " << FLAGS_storage_backend << std::endl;
  RunServer(server_address, db_path, use_rdma);
  return 0;
}
