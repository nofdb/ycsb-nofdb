#include <gflags/gflags.h>
#include <brpc/server.h>
#include <brpc/rdma/rdma_helper.h>

#include <thread>
#include <chrono>
#include <atomic>
#include <numeric>
#include <mutex>

#include <rocksdb/db.h>
#include <rocksdb/slice.h>
#include <rocksdb/options.h>

#include "test.pb.h"
#include "cpu_utilization.h"

DEFINE_string(server_address, "", "Server listen address");
DEFINE_bool(is_single, false, "");
DEFINE_string(db_path, "", "db path of rocksdb");
DEFINE_bool(use_rdma, true, "Use RDMA or not");
DEFINE_uint32(server_num, 1, "Number of brpc server");
g_port_list = ["8001", "8002", "8003", "8004", "8005", "8006", "8007", "8008", "8009", "8010"];

using test::PerfRequest;
using test::PerfReply;

static std::atomic<bool> g_shutdown_server_flag{false};
static bool g_enable_stats;
Stats g_server_stats;
static uint64_t g_kv_size;

/** Status Flags */
// shutdown server
std::atomic<bool> g_stop_flag{false};
// first request of load/run will trigger this flag
std::atomic<bool> g_start_timing_flag{false};
// end of load/run
std::atomic<bool> g_pause_flag{false};
// is going to shutdown server
std::atomic<bool> g_to_stop_flag{false};


int parse_brpc_point(const std::string &addr, butil::EndPoint &point){
  if (butil::str2endpoint(addr.c_str(), &point) < 0) {
    std::cerr << "Invalid listen address:" << addr;
    return -1;
  } 
  return 0;
}

void ShutdownServer(brpc::Server* server)
{
  while (!g_shutdown_server_flag) {
    std::this_thread::sleep_for(std::chrono::seconds(3)); // blocked
  }
  server->Stop(0);
  server->Join();
}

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
  PerfTestImpl(rocksdb::DB* db) 
  : db_(db)
  {}

  ~PerfTestImpl() 
  {}

  // when a request comes, do some pre-processes
  void Test(google::protobuf::RpcController* cntl_base,
            const PerfRequest* request,
            PerfReply* reply,
            google::protobuf::Closure* done)
  {
    brpc::ClosureGuard done_guard(done);

    if (request->type() == test::PAUSE)
    {
      // trigger recorder once
      g_pause_flag.store(true, std::memory_order_release);
      reply->set_ok(true);
    }
    else if (request->type() == test::STOP)
    {
      // trigger recorder once, and then shut down server
      g_pause_flag.store(true, std::memory_order_release);
      g_to_stop_flag.store(true, std::memory_order_release);
      reply->set_ok(true);
    }
    else
    {
      // start timer
      // 初始化/统计，会将 timer 设置为 false
      if (!g_start_timing_flag.load(std::memory_order_acquire)) {
        g_start_timing_flag.store(true, std::memory_order_release);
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
        g_server_stats.latencies.push_back(latency_ns);
        g_server_stats.total_latencies += latency_ns;
        g_server_stats.total_requests++;
        // 当 Put 时，reply_value_size 为 0
        // 当 Get 时，value_size 为 0
        g_server_stats.total_bytes += (key_size + value_size + reply_value_size);
      }
    }
  }

private:
  // do kv-requests
  void HandleRequest(const PerfRequest* request, PerfReply* reply)
  {
    rocksdb::Status s;
    int iterations = 0;
    int record_cnt = 0;
    std::string value;
    rocksdb::Iterator* iter;
    rocksdb::WriteOptions wop;
    // wop.sync = true;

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

        break;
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
        
        break;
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

        break;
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
      
        break;
      default: 
        std::cerr << "Unsupported Operation" << std::endl;
        break;
    }
    return ;
  }
  rocksdb::DB* db_;
};

}

void MonitorCPUUsage(std::vector<double> &server_cpu_utilizations) 
{
  uint64_t last_total_time = 0;
  uint64_t last_process_time = 0;
  while (!g_stop_flag.load(std::memory_order_acquire)) 
  {
    if (!g_start_timing_flag || g_pause_flag) { // not processing requests or in pause stage,
      // Do Nothing
    } else {
      double utilization = calculate_cpu_utilization(last_total_time, last_process_time);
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

  while (record_cnt < 2) // between 'load' and 'run' stage idle time
  {
    while (!g_start_timing_flag.load(std::memory_order_acquire)) // 等待开始（由 KV 请求触发）
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    timer.Reset(); // 开始计时，重置 timer
    while (!g_pause_flag.load(std::memory_order_acquire)) // 等待 Pause (由 Sepcial 请求触发)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    // eplased time of Load/Run
    double eplased_time_us = timer.GetDurationUs();
    double eplased_time_sec = timer.GetDurationSec();
    
    // debug stats output
    #ifdef DEBUG
    std::cout << "\nFlags: " << std::endl;
    std::cout << "g_stop_flag: " << g_stop_flag
                << ", g_start_timing_flag: " << g_start_timing_flag
                << ", g_pause_flag: " << g_pause_flag
                << ", g_to_stop_flag: " << g_to_stop_flag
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
    Stats server_stats(source_server_stats);
    source_server_stats.clear();
    if (g_enable_stats)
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
    
    double avg_cpu_utilization = std::accumulate(
                                    server_stats.cpu_utilizations.begin() + 1,
                                    server_stats.cpu_utilizations.end() - 1, 0.0) 
                                    / (server_stats.cpu_utilizations.size() - 2);

    // 输出
    if (record_cnt == 1) {
      printf("\n===== Transaction Statistics: ");
    } else {
      printf("\n===== Load Statistics: ");
    }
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

    // 收尾
    g_start_timing_flag.store(false, std::memory_order_release); // 重置 start
    g_pause_flag.store(false, std::memory_order_release); // 重置 Pause
    record_cnt += 1; // Load -> Run
    
    if (g_to_stop_flag.load(std::memory_order_acquire) && (record_cnt == 2)){ // 判断是否结束
      g_stop_flag.store(true, std::memory_order_release);
      g_shutdown_server_flag.store(true, std::memory_order_release);
    }
  }
}

static void bind_thread_to_core(int core_id)
{
  cpu_set_t cpu_set;
  CPU_ZERO(&cpu_set);
  // Get the core from the CPU mask by checking the bit at the thread_id position
  CPU_SET(core_id, &cpu_set);
  if (pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpu_set) != 0) {
    std::cerr << "Error binding thread to CPU core :"<< core_id << std::endl;
  } else {
    std::cout << "Thread " << pthread_self() << " is bound to core :" << core_id << std::endl;
  }
}

inline static std::vector<int> cpu_cores = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
inline static std::mutex cpu_cores_mutex;

static void my_tagged_worker_start_fn(bthread_tag_t tag) {
  std::cout << "run tagged worker start function tag=" << tag;
  int my_cpu_core;
  {
    std::lock_guard(cpu_cores_mutex);
    my_cpu_core = cpu_cores[tag];
  }
  bind_thread_to_core(core_id);
}

void RunServer(const std::string &server_ip, const std::string &db_path, bool use_rdma, uint32_t server_num) 
{
  // 启动后台线程
  std::thread cpu_monitor = std::thread(&:MonitorCPUUsage, std::ref(g_server_stats.cpu_utilizations));
  std::thread stats_recorder = std::thread(&RecordStats, std::ref(g_server_stats));
  // 启动 rocksdb
  rocksdb::DB* db;
  rocksdb::Options db_options;
  db_options.OptimizeLevelStyleCompaction();  // optimize rocksdb for Level-Styele Compaction
  db_options.IncreaseParallelism(8); // Rocksdb Internal Threads pool
  db_options.create_if_missing = true;  // create the DB if it's not already present
  db_options.use_direct_io_for_flush_and_compaction = true; // * set direct io and direct reads
  db_options.use_direct_reads = true;
  rocksdb::Status s = rocksdb::DB::Open(db_options, db_path, &db); // open rocksdb
  assert(s.ok());
  std::cout << "Rocksdb opened: " << db_path_ << std::endl;

  std::vector<std::unique_ptr<brpc::Server>> brpc_servers;
  vector<std::thread> daemons;

  bthread_set_tagged_worker_startfn(my_tagged_worker_start_fn); // Set tagged worker function

  for(int i=0; i<server_num; ++i) {
    brpc_servers.emplace_back(std::make_unique<brpc::Server>());
    std::string server_address = server_ip + ":" + g_port_list[i];
    test::PerfTestImpl perf_service(db);
    if(brpc_servers[i]->AddService(&perf_service, 
                        brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
      std::cerr<<"Fail to add service"<<std::endl;
      exit(-1);
    }
    brpc::ServerOptions server_options;
    server_options.use_rdma = use_rdma;
    server_options.bthread_tag = i;
    server_options.num_threads = 1;

    butil::EndPoint point;
    parse_point(server_address, point);
    if (brpc_servers[i]->Start(point, &server_options) != 0) {
      std::cerr << "FATAL: " << __func__ << " Fail to start rpc server " << std::endl;
      exit(-1);
    }
    std::cout << "Server listening on " << server_address << std::endl;
    daemons.emplace_back(ShutdownServer, brpc_servers[i]->ref());
  }
  
  for(int i=0; i<server_num; ++i) {
    if (daemons[i].joinable()) {
      daemons[i].join();
    }
  }
  if (cpu_monitor.joinable()) {
    cpu_monitor.join();
  }
  if (stats_recorder.joinable()){
    stats_recorder.join();
  }
  db->Close();
  delete db;
  std::cout << "\nRocksDB Server is shutting down......\n" << std::endl;
}

int main(int argc, char* argv[]) 
{
  if (argc != 7)
  {
    std::cerr << "argc: " << argc << std::endl;
    std::cerr << "Usage: " << argv[0] 
              << " --server_address=10.10.1.4:8001 "
              << " --is_single=false "
              << " --db_path=/mnt/nofdb "
              << " --use_rdma=true "
              << " --rdma_device=mlx5_1 "
              << " --server_num=3\n";
    return 0;
  }
  google::ParseCommandLineFlags(&argc, &argv, true);
  
  std::string server_address = FLAGS_server_address;
  g_enable_stats = FLAGS_is_single; // if "is_single", enable stats. else disable stats
  std::string db_path = FLAGS_db_path;
  bool use_rdma = FLAGS_use_rdma;
  
  std::cout << "Enable statistics: " << g_enable_stats << std::endl;
  RunServer(server_address, db_path, use_rdma);
  return 0;
}
