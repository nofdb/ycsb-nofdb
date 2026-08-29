//
//  ycsbc.cc
//  YCSB-C
//
//  Created by Jinglei Ren on 12/19/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#include <cctype>
#include <cstring>
#include <cstdint>
#include <string>
#include <iostream>
#include <vector>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <fstream>
#include <thread>
#include <atomic>
#ifdef YCSB_USE_GLOG
#include <glog/logging.h>
#endif
#include "core/utils.h"
#include "core/timer.h"
#include "core/client.h"
#include "core/core_workload.h"
#include "core/histogram.h"
#include "db/db_factory.h"
#include "core/twitter_trace_workload.h"

using namespace std;

static std::string g_export_file;
static std::string g_histogram_export_file;
static std::string g_handler_latency_export_file;
static std::string g_qps_output_file;
static bool g_qps_timestamped = false;

void UsageMessage(const char *command);
bool StrStartWith(const char *str, const char *pre);
string ParseCommandLine(int argc, const char *argv[], utils::Properties &props);
bool ParseBoolProperty(const utils::Properties &props, const std::string &key, bool default_value);

struct HandlerLatencyStats {
  std::vector<Histogram> histograms;

  explicit HandlerLatencyStats(size_t handler_count = 0)
      : histograms(handler_count) {
    for (Histogram& hist : histograms) {
      hist.Clear();
    }
  }
};

void WriteHandlerLatencyTsv(
    const std::string& path, const std::vector<HandlerLatencyStats>& stats,
    const Histogram& overall_read_hist) {
  if (path.empty()) {
    return;
  }
  size_t handler_count = 0;
  for (const auto& entry : stats) {
    handler_count = std::max(handler_count, entry.histograms.size());
  }
  std::vector<Histogram> merged(handler_count);
  for (Histogram& hist : merged) {
    hist.Clear();
  }
  for (const auto& entry : stats) {
    for (size_t handler = 0; handler < entry.histograms.size(); ++handler) {
      merged[handler].Merge(entry.histograms[handler]);
    }
  }

  std::ofstream fout(path);
  if (!fout) {
    std::cerr << "Cannot open handler latency export file: " << path
              << std::endl;
    exit(EXIT_FAILURE);
  }
  fout << "phase\toperation\thandler_id\trequests\trequest_share\t"
          "avg_latency_us\tp99_latency_us\n";
  const double total = overall_read_hist.Count();
  fout << "run\tread\toverall\t" << static_cast<uint64_t>(total)
       << "\t1\t" << overall_read_hist.AverageValue() << "\t"
       << overall_read_hist.PercentileValue(99.0) << "\n";
  for (size_t handler = 0; handler < merged.size(); ++handler) {
    const double count = merged[handler].Count();
    const double share = total > 0.0 ? count / total : 0.0;
    fout << "run\tread\t" << handler << "\t"
         << static_cast<uint64_t>(count) << "\t" << share << "\t"
         << merged[handler].AverageValue() << "\t"
         << merged[handler].PercentileValue(99.0) << "\n";
  }
}

void WriteHistogramCsv(const std::string& phase, const std::string& operation,
                       const Histogram& hist, bool append) {
  if (g_histogram_export_file.empty()) {
    return;
  }
  std::ofstream fout(g_histogram_export_file,
                     append ? (std::ios::out | std::ios::app) : std::ios::out);
  if (!fout) {
    std::cerr << "Cannot open histogram export file: "
              << g_histogram_export_file << std::endl;
    exit(EXIT_FAILURE);
  }
  hist.WriteCsv(fout, phase, operation);
}

void RecordQPS(vector<int>& results, vector<shared_ptr<atomic<int>>>& qps_records, 
                atomic<bool>& record_stop_flag, bool is_loading) {
  // 将 qps_print 结果输出到文件中
  // 直接生成在 YCSB 目录下
  std::ios::openmode open_mode = is_loading ? std::ios::out : (std::ios::out | std::ios::app);
  std::string title = is_loading ? "Load Stage QPS: " : "Transaction Stage QPS: ";

  const std::string qps_path =
      g_qps_output_file.empty() ? "qps_output.log" : g_qps_output_file;
  std::ofstream qps_fout(qps_path, open_mode);
  if (!qps_fout)
  {
    std::cerr << "Cannot open QPS output file: " << qps_path << std::endl;
    exit(EXIT_FAILURE);
  }
  if (g_qps_timestamped) {
    qps_fout << "# phase=" << (is_loading ? "load" : "run")
             << " qps_format=v2" << std::endl;
    qps_fout << "sample_idx\tsteady_elapsed_ms\tsystem_time_ns\tinterval_ops"
             << std::endl;
  } else {
    qps_fout << title << std::endl;
  }

  uint64_t sample_idx = 0;
  const auto steady_start = chrono::steady_clock::now();
  while(false == record_stop_flag.load()){
    this_thread::sleep_for(chrono::seconds(1)); // 每 1s 统计一次
    int total_count = 0;
    for(auto qps_record: qps_records) {
      total_count += qps_record->exchange(0, std::memory_order_relaxed); // 原子地读取当前值并重置为0
    }
    results.emplace_back(total_count);
    ++sample_idx;
    if (g_qps_timestamped) {
      const auto steady_now = chrono::steady_clock::now();
      const auto system_now = chrono::system_clock::now();
      const uint64_t steady_elapsed_ms =
          static_cast<uint64_t>(chrono::duration_cast<chrono::milliseconds>(
                                    steady_now - steady_start)
                                    .count());
      const uint64_t system_time_ns =
          static_cast<uint64_t>(chrono::duration_cast<chrono::nanoseconds>(
                                    system_now.time_since_epoch())
                                    .count());
      qps_fout << sample_idx << '\t' << steady_elapsed_ms << '\t'
               << system_time_ns << '\t' << total_count << std::endl;
    } else {
      qps_fout << total_count << std::endl;
    }
  }
  // close filestream automatically
}

size_t DelegateClient(ycsbc::DB *db, ycsbc::CoreWorkload *wl, const size_t num_ops,
    bool is_loading, shared_ptr<Histogram> hist,shared_ptr<Histogram> hist_read, shared_ptr<Histogram> hist_write, 
    shared_ptr<atomic<int>> qps_record, size_t thread_id,
    shared_ptr<HandlerLatencyStats> handler_stats) {
  db->Init();
  ycsbc::Client client(*db, wl);
  size_t oks = 0;
  utils::Timer timer;
  for (size_t i = 0; i < num_ops; ++i) {
    ycsbc::Operation op;
    timer.Reset();
    bool ok = false;
    if (is_loading) {
      ok = client.DoInsert(thread_id);
    } else {
      ok = client.DoTransaction(op, thread_id);
    }
    oks += ok;
    double duration = timer.GetDurationUs();
    hist->Add(duration);
    if (hist_read && hist_write)
    {
      switch (op)
      {
        case ycsbc::READ:
          hist_read->Add(duration);
          if (handler_stats) {
            size_t handler_id = 0;
            if (db->RouteKeyToHandler(client.last_transaction_table(),
                                      client.last_transaction_key(),
                                      &handler_id) &&
                handler_id < handler_stats->histograms.size()) {
              handler_stats->histograms[handler_id].Add(duration);
            }
          }
          break;
        case ycsbc::UPDATE:
        case ycsbc::INSERT:
          hist_write->Add(duration);
          break;
      }
    }
#ifdef QPS_RECORD
  if (qps_record && ok)
    qps_record->fetch_add(1, std::memory_order_relaxed);
#endif 
    // 每 1M 打印一次（每个 client 线程）
    if (oks != 0 && oks % 1000000 == 0)
      std::cout << "oks: " << oks << std::endl;
  }
  // db->Close();
  return oks;
}

size_t DelegateClientForDuration(ycsbc::DB *db, ycsbc::CoreWorkload *wl,
    const std::chrono::steady_clock::time_point deadline,
    shared_ptr<Histogram> hist, shared_ptr<Histogram> hist_read,
    shared_ptr<Histogram> hist_write, shared_ptr<atomic<int>> qps_record,
    size_t thread_id, shared_ptr<HandlerLatencyStats> handler_stats) {
  db->Init();
  ycsbc::Client client(*db, wl);
  size_t oks = 0;
  utils::Timer timer;
  while (std::chrono::steady_clock::now() < deadline) {
    ycsbc::Operation op;
    timer.Reset();
    const bool ok = client.DoTransaction(op, thread_id);
    oks += ok;
    double duration = timer.GetDurationUs();
    hist->Add(duration);
    if (hist_read && hist_write)
    {
      switch (op)
      {
        case ycsbc::READ:
          hist_read->Add(duration);
          if (handler_stats) {
            size_t handler_id = 0;
            if (db->RouteKeyToHandler(client.last_transaction_table(),
                                      client.last_transaction_key(),
                                      &handler_id) &&
                handler_id < handler_stats->histograms.size()) {
              handler_stats->histograms[handler_id].Add(duration);
            }
          }
          break;
        case ycsbc::UPDATE:
        case ycsbc::INSERT:
          hist_write->Add(duration);
          break;
      }
    }
#ifdef QPS_RECORD
    if (qps_record && ok)
      qps_record->fetch_add(1, std::memory_order_relaxed);
#endif
    if (oks != 0 && oks % 1000000 == 0)
      std::cout << "oks: " << oks << std::endl;
  }
  return oks;
}

size_t DelegateLoadForDuration(ycsbc::DB *db, ycsbc::CoreWorkload *wl,
    const std::chrono::steady_clock::time_point deadline,
    shared_ptr<Histogram> hist, shared_ptr<atomic<int>> qps_record,
    size_t thread_id) {
  db->Init();
  ycsbc::Client client(*db, wl);
  size_t oks = 0;
  utils::Timer timer;
  while (std::chrono::steady_clock::now() < deadline) {
    timer.Reset();
    const bool ok = client.DoInsert(thread_id);
    oks += ok;
    double duration = timer.GetDurationUs();
    hist->Add(duration);
#ifdef QPS_RECORD
    if (qps_record && ok)
      qps_record->fetch_add(1, std::memory_order_relaxed);
#endif
    if (oks != 0 && oks % 1000000 == 0)
      std::cout << "oks: " << oks << std::endl;
  }
  return oks;
}

int main(const int argc, const char *argv[]) {
#ifdef TWITTER_TRACE
  YCSB_C_LOG_INFO("TWITTER_TRACE mode is enabled");
#endif
  utils::Properties props;
  string file_name = ParseCommandLine(argc, argv, props);
  g_qps_timestamped = ParseBoolProperty(props, "qps_timestamped",
                                        g_qps_timestamped);

#ifdef YCSB_USE_GLOG
  google::InitGoogleLogging(argv[0]);
#endif

  ycsbc::DB *db = ycsbc::DBFactory::CreateDB(props);
  if (!db) {
    cout << "Unknown database name " << props["dbname"] << endl;
    exit(0);
  }

  const int num_threads = stoi(props.GetProperty("threadcount", "1"));
  const size_t phase_pause_seconds =
      std::stoul(props.GetProperty("phase_pause_seconds", "10"));
  
  ycsbc::CoreWorkload *wl = nullptr;
#ifdef TWITTER_TRACE
  wl = new ycsbc::TwitterTraceWorkload((size_t)num_threads);
#else
  wl = new ycsbc::CoreWorkload();
#endif
  wl->Init(props);

#ifdef QPS_RECORD
  std::cout << "QPS record is enabled" << std::endl;
#endif
#ifdef RPC_REPLICA
  std::cout << "Using RPC to make replicas" << std::endl;
#endif
#ifdef CHECK_ALIVE
  std::cout << "Check alive is enabled" << std::endl;
#endif

  // print some infos
#ifdef TWITTER_TRACE
  std::cout << "recordcount: " << ((ycsbc::TwitterTraceWorkload*)wl)->GetRecordCount() << std::endl;
  std::cout << "operationcount: " << ((ycsbc::TwitterTraceWorkload*)wl)->GetOperationCount() << std::endl;
#else
  std::cout << "fieldcount: " << props.GetProperty(ycsbc::CoreWorkload::FIELD_COUNT_PROPERTY, ycsbc::CoreWorkload::FIELD_COUNT_DEFAULT) << std::endl;
  std::cout << "fieldlength: " << props.GetProperty(ycsbc::CoreWorkload::FIELD_LENGTH_PROPERTY, ycsbc::CoreWorkload::FIELD_LENGTH_DEFAULT) << std::endl;
  std::cout << "zero_padding: " << props.GetProperty(ycsbc::CoreWorkload::ZERO_PADDING_PROPERTY, ycsbc::CoreWorkload::ZERO_PADDING_DEFAULT) << std::endl;
  std::cout << "recordcount: " << props.GetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY) << std::endl;
  std::cout << "operationcount: " << props.GetProperty(ycsbc::CoreWorkload::OPERATION_COUNT_PROPERTY) << std::endl;
  std::cout << "load_seconds: " << props.GetProperty("load_seconds", "0") << std::endl;
  std::cout << "load_only: " << props.GetProperty("load_only", "false") << std::endl;
  std::cout << "skip_load: " << props.GetProperty("skip_load", "false") << std::endl;
  std::cout << "send_pause_after_run: "
            << props.GetProperty("send_pause_after_run", "false")
            << std::endl;
  std::cout << "send_stop_on_exit: " << props.GetProperty("send_stop_on_exit", "true") << std::endl;
  std::cout << "runtime_seconds: " << props.GetProperty("runtime_seconds", "0") << std::endl;
  std::cout << "phase_pause_seconds: " << phase_pause_seconds << std::endl;
  std::cout << "requestdistribution: " << props.GetProperty(ycsbc::CoreWorkload::REQUEST_DISTRIBUTION_PROPERTY) << std::endl;
  std::cout << "zipfianconstant: "
            << props.GetProperty(ycsbc::CoreWorkload::ZIPFIAN_CONSTANT_PROPERTY,
                                 ycsbc::CoreWorkload::ZIPFIAN_CONSTANT_DEFAULT)
            << std::endl;
#endif

  vector<shared_ptr<Histogram>> hists;
  vector<shared_ptr<atomic<int>>> qps_records;
  if (g_handler_latency_export_file.empty()) {
    g_handler_latency_export_file =
        props.GetProperty("handler_latency_export_file");
  }
  if (g_handler_latency_export_file.empty()) {
    g_handler_latency_export_file =
        props.GetProperty("nofdb_full_handler_latency_file");
  }
  const bool skip_load = ParseBoolProperty(props, "skip_load", false);
  const bool send_pause_after_run =
      ParseBoolProperty(props, "send_pause_after_run", false);
  const bool send_stop_on_exit = ParseBoolProperty(props, "send_stop_on_exit", true);
  if (skip_load && ParseBoolProperty(props, "load_only", false)) {
    std::cerr << "skip_load=true is incompatible with load_only=true" << std::endl;
    exit(EXIT_FAILURE);
  }
#ifdef QPS_RECORD
  vector<int> qps_results;  // 存储每秒的QPS记录
  atomic<bool> record_stop_flag(false);
#endif
  utils::Timer timer;
  vector<future<size_t>> actual_ops;
  size_t total_ops;
  size_t sum = 0;
  double duration = 0;
  // Loads data
  if (!skip_load) {
#ifdef QPS_RECORD
  thread qps_thread_load(RecordQPS, ref(qps_results), ref(qps_records), ref(record_stop_flag), true);
#endif

  timer.Reset();
#ifdef TWITTER_TRACE
  total_ops = ((ycsbc::TwitterTraceWorkload*)wl)->GetRecordCount();
#else
  total_ops = std::stoul(props.GetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY));
#endif
  const size_t load_seconds = std::stoul(props.GetProperty("load_seconds", "0"));
  const bool load_only = ParseBoolProperty(props, "load_only", false);
  auto load_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(load_seconds);
  for (int i = 0; i < num_threads; ++i) {
    auto hist = make_shared<Histogram>();
    auto qps_record = make_shared<atomic<int>>(0);
    hist->Clear();
    hists.emplace_back(hist);
    qps_records.emplace_back(qps_record);
    // 传入 thread_id
    if (load_seconds > 0) {
      actual_ops.emplace_back(async(launch::async,
          DelegateLoadForDuration, db, wl, load_deadline, hist, qps_record,
          static_cast<size_t>(i)));
    } else {
      actual_ops.emplace_back(async(launch::async,
          DelegateClient, db, wl, total_ops / num_threads, true, hist, nullptr,
          nullptr, qps_record, static_cast<size_t>(i), nullptr));
    }
  }
  assert(actual_ops.size() == (size_t)num_threads);

  sum = 0;
  for (auto &n : actual_ops) {
    assert(n.valid());
    sum += n.get();
  }
  duration = timer.GetDurationMs();
  // Send Special Command
  const int pause_rc = db->Special("PAUSE");

#ifdef QPS_RECORD
  record_stop_flag.store(true); // 通知QPS记录线程退出
  if (qps_thread_load.joinable()) { // 等待QPS记录线程完成
      qps_thread_load.join();
  }
#endif

  if (pause_rc != ycsbc::DB::kOK) {
    std::cerr << "Special Command: PAUSE failed, rc=" << pause_rc << std::endl;
#ifdef YCSB_USE_GLOG
    google::ShutdownGoogleLogging();
#endif
    delete db;
    return EXIT_FAILURE;
  }

  for (int i = 1; i < num_threads; i++) {
    hists[0]->Merge(*hists[i]);
  }
  WriteHistogramCsv("load", "insert", *hists[0], false);
#ifdef RPC_REPLICA
  // 获取 Connection 保存的的延迟信息
  size_t total_requests = db->GetTotalRequests();
  auto total_latencies_pair = db->GetTotalLatenciesPair();
  uint64_t total_send_latencies = total_latencies_pair.first;
  uint64_t total_receive_latencies = total_latencies_pair.second;
  // assert(total_requests == total_ops);
  double avg_send_latency_us = total_send_latencies / total_requests * 1.0;
  double avg_receive_latency_us = total_receive_latencies / total_requests * 1.0;
#endif
  // 如果开启了文件流
  if (g_export_file.size())
  {
    std::ofstream fout(g_export_file);
    if (!fout)
    {
      std::cerr << "Cannot open export file!" << std::endl;
      exit(EXIT_FAILURE);
    }
    fout << "\n" << props["dbname"] << '\t' << file_name << '\t' << num_threads << '\n';
    fout << "# Load duration (sec): " << duration / 1000.0 << endl;
    fout << "# Loading records:\t" << sum << endl;
    fout << "# Load target duration (sec): " << load_seconds << endl;
    fout << "# Load throughput (KOPS): ";
    fout << sum / duration << endl;
    fout << hists[0]->ToString() << endl;
    fout << endl;
#ifdef RPC_REPLICA
    fout << "---------- RPC REPLICA STATISTICS -----------" << endl;
    fout << "Avg send latency (us):\t" << avg_send_latency_us << endl;
    fout << "Avg receive latency (us):\t" << avg_receive_latency_us << endl;
    fout << endl;
#endif
  } // close filestream automatically
  else
  {
    cout << "\n" << props["dbname"] << '\t' << file_name << '\t' << num_threads << '\n';
    cout << "# Load duration (sec): " << duration / 1000.0 << endl;
    cout << "# Loading records:\t" << sum << endl;
    cout << "# Load target duration (sec): " << load_seconds << endl;
    cout << "# Load throughput (KOPS): ";
    cout << sum / duration << endl;
    cout << hists[0]->ToString() << endl;
    cout << endl;
#ifdef RPC_REPLICA
    cout << "---------- RPC REPLICA STATISTICS -----------" << endl;
    cout << "Avg send latency (us):\t" << avg_send_latency_us << endl;
    cout << "Avg receive latency (us):\t" << avg_receive_latency_us << endl;
    cout << endl;
#endif
  }

  if (load_only) {
    if (send_stop_on_exit) {
      const int stop_rc = db->Special("STOP");
      if (stop_rc != ycsbc::DB::kOK) {
        std::cerr << "Special Command: STOP failed, rc=" << stop_rc << std::endl;
#ifdef YCSB_USE_GLOG
        google::ShutdownGoogleLogging();
#endif
        delete db;
        return EXIT_FAILURE;
      }
    }
#ifdef YCSB_USE_GLOG
    google::ShutdownGoogleLogging();
#endif
    delete db;
    return 0;
  }

  std::cout << "Waiting " << phase_pause_seconds
            << "s before performing transactions......" << std::endl;
  std::this_thread::sleep_for(std::chrono::seconds(phase_pause_seconds));
  }
  std::cout << "Starting performing transactions......" << std::endl << std::endl;

  const bool pre_run_update_constant_key =
      ParseBoolProperty(props, "pre_run_update_constant_key", false);
  if (pre_run_update_constant_key) {
#ifdef TWITTER_TRACE
    std::cerr << "pre_run_update_constant_key is unsupported for Twitter traces"
              << std::endl;
    delete db;
    return EXIT_FAILURE;
#else
    const std::string request_distribution = props.GetProperty(
        ycsbc::CoreWorkload::REQUEST_DISTRIBUTION_PROPERTY,
        ycsbc::CoreWorkload::REQUEST_DISTRIBUTION_DEFAULT);
    if (request_distribution != "constant") {
      std::cerr << "pre_run_update_constant_key requires "
                   "requestdistribution=constant"
                << std::endl;
      delete db;
      return EXIT_FAILURE;
    }

    const std::string table = wl->NextTable();
    const std::string key = wl->NextTransactionKey();
    std::vector<ycsbc::DB::KVPair> values;
    wl->BuildValues(values);
    const int update_rc = db->Update(table, key, values);
    if (update_rc != ycsbc::DB::kOK) {
      std::cerr << "Pre-run constant-key update failed, rc=" << update_rc
                << " key=" << key << std::endl;
      delete db;
      return EXIT_FAILURE;
    }
    std::cout << "# Pre-run constant-key update: logical_key="
              << props.GetProperty(ycsbc::CoreWorkload::REQUEST_KEY_PROPERTY,
                                   ycsbc::CoreWorkload::REQUEST_KEY_DEFAULT)
              << " key=" << key << " status=ok" << std::endl;
#endif
  }

  const std::string special_before_run =
      props.GetProperty("nofdb_full_special_before_run");
  if (!special_before_run.empty()) {
    const int special_rc = db->Special(special_before_run);
    if (special_rc != ycsbc::DB::kOK) {
      std::cerr << "Special command before run failed, rc=" << special_rc
                << " command=" << special_before_run << std::endl;
#ifdef YCSB_USE_GLOG
      google::ShutdownGoogleLogging();
#endif
      delete db;
      return EXIT_FAILURE;
    }
  }

  const std::string run_ready_file =
      props.GetProperty("nofdb_full_run_ready_file");
  if (!run_ready_file.empty()) {
    std::ofstream ready_out(run_ready_file, std::ios::out);
    if (!ready_out) {
      std::cerr << "Cannot open run ready file: " << run_ready_file
                << std::endl;
#ifdef YCSB_USE_GLOG
      google::ShutdownGoogleLogging();
#endif
      delete db;
      return EXIT_FAILURE;
    }
    const uint64_t system_time_ns =
        static_cast<uint64_t>(chrono::duration_cast<chrono::nanoseconds>(
                                  chrono::system_clock::now().time_since_epoch())
                                  .count());
    ready_out << "event\tns" << std::endl;
    ready_out << "run_ready\t" << system_time_ns << std::endl;
  }

  // Peforms transactions
  hists.clear();
  actual_ops.clear();
#ifdef TWITTER_TRACE
  total_ops = ((ycsbc::TwitterTraceWorkload*)wl)->GetOperationCount();
  // 使 Reader 迭代器归位
  ((ycsbc::TwitterTraceWorkload*)wl)->ResetIterator();
  const size_t runtime_seconds = 0;
#else
  total_ops = std::stoul(props.GetProperty(ycsbc::CoreWorkload::OPERATION_COUNT_PROPERTY));
  const size_t runtime_seconds = std::stoul(props.GetProperty("runtime_seconds", "0"));
#endif
  vector<shared_ptr<Histogram>> hists_read;
  vector<shared_ptr<Histogram>> hists_write;
  vector<shared_ptr<HandlerLatencyStats>> handler_stats;
  const size_t handler_count =
      g_handler_latency_export_file.empty() ? 0 : db->HandlerCount();

  qps_records.clear();
#ifdef QPS_RECORD
  qps_results.clear();
  record_stop_flag.store(false);
  thread qps_thread_run(RecordQPS, ref(qps_results), ref(qps_records), ref(record_stop_flag), false);
#endif

  timer.Reset();
  auto run_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(runtime_seconds);
  for (int i = 0; i < num_threads; ++i) {
    auto qps_record = make_shared<atomic<int>>(0);
    auto hist = make_shared<Histogram>();
    hist->Clear();
    hists.emplace_back(hist);
    auto hist_read = make_shared<Histogram>();
    hist_read->Clear();
    hists_read.emplace_back(hist_read);
    auto hist_write = make_shared<Histogram>();
    hist_write->Clear();
    hists_write.emplace_back(hist_write);
    qps_records.emplace_back(qps_record);
    shared_ptr<HandlerLatencyStats> thread_handler_stats;
    if (handler_count > 0) {
      thread_handler_stats = make_shared<HandlerLatencyStats>(handler_count);
      handler_stats.emplace_back(thread_handler_stats);
    }
    if (runtime_seconds > 0) {
      actual_ops.emplace_back(async(launch::async,
          DelegateClientForDuration, db, wl, run_deadline, hist, hist_read,
          hist_write, qps_record, static_cast<size_t>(i),
          thread_handler_stats));
    } else {
      actual_ops.emplace_back(async(launch::async,
          DelegateClient, db, wl, total_ops / num_threads, false, hist,
          hist_read, hist_write, qps_record, static_cast<size_t>(i),
          thread_handler_stats));
    }
  }
  assert(actual_ops.size() == (size_t)num_threads);

  sum = 0;
  for (auto &n : actual_ops) {
    assert(n.valid());
    sum += n.get();
  }
  duration = timer.GetDurationMs();

#ifdef QPS_RECORD
  record_stop_flag.store(true); // 通知QPS记录线程退出
  if (qps_thread_run.joinable()) { // 等待QPS记录线程完成
      qps_thread_run.join();
  }
#endif

  for (int i = 1; i < num_threads; i++) {
    hists[0]->Merge(*hists[i]);
  }
  for (int i = 1; i < num_threads; i++) {
    hists_read[0]->Merge(*hists_read[i]);
  }
  for (int i = 1; i < num_threads; i++) {
    hists_write[0]->Merge(*hists_write[i]);
  }
  WriteHistogramCsv("run", "all", *hists[0], false);
  WriteHistogramCsv("run", "read", *hists_read[0], true);
  WriteHistogramCsv("run", "write", *hists_write[0], true);
  if (!g_handler_latency_export_file.empty()) {
    std::vector<HandlerLatencyStats> owned_stats;
    owned_stats.reserve(handler_stats.size());
    for (const auto& stats : handler_stats) {
      if (stats) {
        owned_stats.push_back(*stats);
      }
    }
    WriteHandlerLatencyTsv(g_handler_latency_export_file, owned_stats,
                           *hists_read[0]);
  }
  // 如果开启了文件流
  if (g_export_file.size())
  {
    std::ofstream fout(g_export_file, std::ios::app);
    if (!fout)
    {
      std::cerr << "Cannot open export file!" << std::endl;
      exit(EXIT_FAILURE);
    }
    fout << "# Run duration (sec): " << duration / 1000.0 << endl;
    fout << "# Run operations:\t" << sum << endl;
    fout << "# Run target duration (sec): " << runtime_seconds << endl;
    fout << "# Run throughput (KOPS): ";
    fout << sum / duration << endl;
    fout << hists[0]->ToString() << endl;
    fout << "Read info: " << endl;
    fout << hists_read[0]->ToString() << endl;
    fout << "Write info: " << endl;
    fout << hists_write[0]->ToString() << endl;
    fout << endl;
  } // close filestream automatically
  else
  {
  cout << "# Run duration (sec): " << duration / 1000.0 << endl;
  cout << "# Run operations:\t" << sum << endl;
  cout << "# Run target duration (sec): " << runtime_seconds << endl;
  cout << "# Run throughput (KOPS): ";
  cout << sum / duration << endl;
  cout << hists[0]->ToString() << endl;
    cout << "Read info: " << endl;
    cout << hists_read[0]->ToString() << endl;
    cout << "Write info: " << endl;
    cout << hists_write[0]->ToString() << endl;
  }

  // Send Special Command after exporting YCSB latency statistics. Some storage
  // backends export server-side phase snapshots from PAUSE. Keep this separate
  // from STOP so run-only harnesses can collect read-path diagnostics without
  // also shutting the server down.
  int final_rc = 0;
  if (send_pause_after_run) {
    const int pause_rc = db->Special("PAUSE");
    if (pause_rc != ycsbc::DB::kOK) {
      std::cerr << "Special Command: PAUSE after run failed, rc=" << pause_rc
                << std::endl;
      final_rc = EXIT_FAILURE;
    }
  }
  if ((!props.GetProperty("nofdb_full_read_cache_stats_file").empty() ||
       !props.GetProperty("nofdb_full_wal_buffer_stats_file").empty()) &&
      !send_pause_after_run) {
    const int pause_rc = db->Special("PAUSE");
    if (pause_rc != ycsbc::DB::kOK) {
      std::cerr << "Special Command: PAUSE for cache stats failed, rc="
                << pause_rc << std::endl;
      final_rc = EXIT_FAILURE;
    }
  }

  // Some storage backends may need extra teardown handling inside STOP, and the
  // benchmark result should already be durable before that backend-specific path
  // runs.
  if (send_stop_on_exit) {
    const int stop_rc = db->Special("STOP");
    if (stop_rc != ycsbc::DB::kOK) {
      std::cerr << "Special Command: STOP failed, rc=" << stop_rc << std::endl;
      final_rc = EXIT_FAILURE;
    }
  }

#ifdef YCSB_USE_GLOG
  google::ShutdownGoogleLogging();
#endif
  delete db;
  return final_rc;
}

string ParseCommandLine(int argc, const char *argv[], utils::Properties &props) {
  int argindex = 1;
  string filename;
  string twitter_trace;
  while (argindex < argc && StrStartWith(argv[argindex], "-")) {
    if (strcmp(argv[argindex], "-threads") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("threadcount", argv[argindex]);
      argindex++;
    } else if (strcmp(argv[argindex], "-twitter_file") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      twitter_trace.assign(argv[argindex]);
      props.SetProperty("tracefile", argv[argindex]);
      argindex++;
    } else if (strcmp(argv[argindex], "-db") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("dbname", argv[argindex]);
      argindex++;
    } else if (strcmp(argv[argindex], "-db_path") == 0 ||
               strcmp(argv[argindex], "-rocksdb_path") == 0) {
      const std::string key =
          strcmp(argv[argindex], "-db_path") == 0 ? "db_path" : "rocksdb_path";
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty(key, argv[argindex]);
      argindex++;
    }
    // 添加 server 参数
    else if (strcmp(argv[argindex], "-server") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("server", argv[argindex]);
        argindex++;
    }
    // 添加 fieldlength 参数
    else if (strcmp(argv[argindex], "-fieldlength") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("fieldlength", argv[argindex]);
        argindex++;
    }
    // 添加 fieldcount 参数
    else if (strcmp(argv[argindex], "-fieldcount") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("fieldcount", argv[argindex]);
        argindex++;
    }
    // 添加 recordcount 参数
    else if (strcmp(argv[argindex], "-recordcount") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("recordcount", argv[argindex]);
        argindex++;
    }
    // 添加 operationcount 参数
    else if (strcmp(argv[argindex], "-operationcount") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("operationcount", argv[argindex]);
        argindex++;
    }
    // 添加 runtime_seconds 参数；大于 0 时 run 阶段按时长结束
    else if (strcmp(argv[argindex], "-runtime_seconds") == 0 || strcmp(argv[argindex], "-run_seconds") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("runtime_seconds", argv[argindex]);
        argindex++;
    }
    // 添加 load_seconds 参数；大于 0 时 load 阶段按时长结束
    else if (strcmp(argv[argindex], "-load_seconds") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("load_seconds", argv[argindex]);
        argindex++;
    }
    // 添加 load_only 参数；true 时只执行 load 阶段，不进入 run 阶段
    else if (strcmp(argv[argindex], "-load_only") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("load_only", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-skip_load") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("skip_load", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-send_stop_on_exit") == 0 ||
             strcmp(argv[argindex], "-stop_on_exit") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("send_stop_on_exit", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-send_pause_after_run") == 0 ||
             strcmp(argv[argindex], "-pause_after_run") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("send_pause_after_run", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-histogram_export_file") == 0 ||
             strcmp(argv[argindex], "-histogram_exportfile") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        g_histogram_export_file = argv[argindex];
        argindex++;
    }
    else if (strcmp(argv[argindex], "-handler_latency_export_file") == 0 ||
             strcmp(argv[argindex], "-handler_latency_exportfile") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        g_handler_latency_export_file = argv[argindex];
        argindex++;
    }
    else if (strcmp(argv[argindex], "-qps_output_file") == 0 ||
             strcmp(argv[argindex], "-qps_output") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        g_qps_output_file = argv[argindex];
        argindex++;
    }
    else if (strcmp(argv[argindex], "-qps_timestamped") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("qps_timestamped", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-run_ready_file") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("nofdb_full_run_ready_file", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-phase_pause_seconds") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("phase_pause_seconds", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-zipfianconstant") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("zipfianconstant", argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-eval09_trace_enabled") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_method") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_phase") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_output") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_samples_output") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_summary_output") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_sample_start_op") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_sample_limit") == 0 ||
             strcmp(argv[argindex], "-eval09_trace_sample_stride") == 0)
    {
        std::string key = argv[argindex];
        key.erase(0, 1);
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty(key, argv[argindex]);
        argindex++;
    }
    // 添加 requestdistribution 参数
    else if (strcmp(argv[argindex], "-requestdistribution") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("requestdistribution", argv[argindex]);
        argindex++;
    }
    // 添加 rdma_device 参数
    else if (strcmp(argv[argindex], "-rdma_device") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("rdma_device", argv[argindex]);
        argindex++;
    }
    // 添加 use_rdma 参数
    else if (strcmp(argv[argindex], "-use_rdma") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        props.SetProperty("use_rdma", argv[argindex]);
        argindex++;
    }
    // 添加 exportfile 参数
    else if (strcmp(argv[argindex], "-exportfile") == 0)
    {
        argindex++;
        if (argindex >= argc)
        {
            UsageMessage(argv[0]);
            exit(0);
        }
        g_export_file = std::string(argv[argindex]);
        argindex++;
    }
    else if (strcmp(argv[argindex], "-host") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("host", argv[argindex]);
      argindex++;
    } else if (strcmp(argv[argindex], "-port") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("port", argv[argindex]);
      argindex++;
    } else if (strcmp(argv[argindex], "-slaves") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("slaves", argv[argindex]);
      argindex++;
    } else if (strcmp(argv[argindex], "-P") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      filename.assign(argv[argindex]);
      if(!twitter_trace.empty()){
        filename.append("_").append(twitter_trace);
      }
      ifstream input(argv[argindex]);
      try {
        props.Load(input);
      } catch (const string &message) {
        cout << message << endl;
        exit(0);
      }
      input.close();
      argindex++;
    } else {
      cout << "Unknown option '" << argv[argindex] << "'" << endl;
      exit(0);
    }
  }

  if (argindex == 1 || argindex != argc) {
    UsageMessage(argv[0]);
    exit(0);
  }

  return filename;
}

void UsageMessage(const char *command) {
  cout << "Usage: " << command << " [options]" << endl;
  cout << "Options:" << endl;
  cout << "  -threads n: execute using n threads (default: 1)" << endl;
  cout << "  -db dbname: specify the name of the DB to use (default: basic)" << endl;
  cout << "  -db_path path: path for local direct RocksDB-style backends" << endl;
  cout << "  -rocksdb_path path: path for local direct RocksDB backend" << endl;
  cout << "  -server server: (Deprecated) specify the server address, e.g. 127.0.0.1:50051" << endl;
  cout << "  -P propertyfile: load properties from the given file. Multiple files can" << endl;
  cout << "                   be specified, and will be processed in the order specified" << endl;
  cout << "  Be sure that the two following args are after the \'-P\'" << endl;
  cout << "  -fieldlength: specify the fieldlength, cover the attribute in workload file" << endl;
  cout << "  -recordcount: specify the recordcount, cover the attribute in workload file" << endl;
  cout << "  -operationcount: specify the operationcount, cover the attribute in workload file" << endl;
  cout << "  -load_seconds: load records for n seconds when n > 0" << endl;
  cout << "  -load_only: true or false; skip transaction run stage when true" << endl;
  cout << "  -skip_load: true or false; skip the load stage and run transactions against an existing DB" << endl;
  cout << "  -send_pause_after_run: true or false; send backend PAUSE after run before optional STOP" << endl;
  cout << "  -send_stop_on_exit: true or false; send backend STOP before exiting (default: true)" << endl;
  cout << "  -runtime_seconds: run transactions for n seconds when n > 0" << endl;
  cout << "  -phase_pause_seconds: wait n seconds between load and run stages (default: 10)" << endl;
  cout << "  -requestdistribution: specify the requestdistribution, cover the attribute in workload file" << endl;
  cout << "  -zipfianconstant: specify theta for requestdistribution=zipfian" << endl;
  cout << "  -use_rdma: true or false for bRPC channel RDMA transport" << endl;
  cout << "  -exportfile: the \'Load\' and \'Run\' Stage's statistics output file" << endl;
  cout << "  -histogram_export_file: machine-readable latency histogram CSV output file" << endl;
  cout << "  -handler_latency_export_file: per-handler read latency TSV output file" << endl;
  cout << "  -qps_output_file: per-second QPS output file when QPS_RECORD is enabled" << endl;
  cout << "  -qps_timestamped: true or false; include sample_idx, elapsed_ms, and system_time_ns in QPS output" << endl;
  cout << "  -run_ready_file: optional marker file written after pre-run special commands and before run threads start" << endl;
  cout << "  -eval09_trace_enabled: true or false; enable sampled KV/storage split trace" << endl;
  cout << "  -eval09_trace_samples_output: sampled request trace TSV output file" << endl;
  cout << "  -eval09_trace_summary_output: sampled trace summary TSV output file" << endl;
}

bool ParseBoolProperty(const utils::Properties &props, const std::string &key, bool default_value) {
  std::string value = props.GetProperty(key, default_value ? "true" : "false");
  for (char &ch : value) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }

  if (value == "1" || value == "true" || value == "yes" || value == "on") {
    return true;
  }
  if (value == "0" || value == "false" || value == "no" || value == "off") {
    return false;
  }

  std::cerr << "Invalid boolean value for " << key << ": " << value << std::endl;
  exit(EXIT_FAILURE);
}

inline bool StrStartWith(const char *str, const char *pre) {
  return strncmp(str, pre, strlen(pre)) == 0;
}
