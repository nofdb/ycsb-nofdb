//
//  ycsbc.cc
//  YCSB-C
//
//  Created by Jinglei Ren on 12/19/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <future>
#include <memory>
#include <thread>
#include <vector>
#include "core/utils.h"
#include "core/timer.h"
#include "core/client.h"
#include "core/core_workload.h"
#include "core/histogram.h"
#include "core/ycsb_diagnostics.h"
#include "db/db_factory.h"
#include "core/twitter_trace_workload.h"
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
#include "db/nofdb/utils/nofdb_diagnostics.h"
#endif

using namespace std;

static std::string g_export_file;
static bool g_quiet = false;

void UsageMessage(const char *command);
bool StrStartWith(const char *str, const char *pre);
string ParseCommandLine(int argc, const char *argv[], utils::Properties &props);
bool ParseBoolProperty(const utils::Properties &props, const std::string &key, bool default_value);
std::string RequestTracePathFor(const std::string &diagnostic_path);

size_t DelegateClient(ycsbc::DB *db, ycsbc::CoreWorkload *wl, const size_t num_ops,
    bool is_loading, shared_ptr<Histogram> hist, size_t thread_id) {
  db->Init();
  ycsbc::Client client(*db, wl);
  size_t oks = 0;
  utils::Timer timer;
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
  const bool request_trace_enabled =
      rocksdb::NoFDBDiagnosticsRequestTraceEnabled();
#endif
  for (size_t i = 0; i < num_ops; ++i) {
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
    if (request_trace_enabled) {
      uint64_t request_id = rocksdb::NoFDBDiagnosticsNextRequestId(thread_id);
      rocksdb::NoFDBDiagnosticsSetRequestContext(request_id, thread_id);
    }
#endif
    timer.Reset();
    if (is_loading) {
      oks += client.DoInsert(thread_id);
    } else {
      oks += client.DoTransaction(thread_id);
    }
    double duration = timer.GetDurationUs();
    hist->Add(duration);
#ifdef NOFDB_ENABLE_DIAGNOSTICS
    ycsbc::YCSBDiagnostics::Record("ycsb_op_total_us", duration);
#ifdef USE_NOFDB_TAG
    if (request_trace_enabled) {
      rocksdb::NoFDBDiagnosticsRecordTraceEvent(
          "ycsb", "ycsb_op_total_us", static_cast<uint64_t>(duration));
      rocksdb::NoFDBDiagnosticsClearRequestContext();
    }
#endif
#endif
    if(!g_quiet && oks % 100000 == 0){
      cout << "thread_id: " << thread_id << "oks: " << oks << std::endl;
    }
  }
  return oks;
}

size_t DelegateLoadForDuration(ycsbc::DB *db, ycsbc::CoreWorkload *wl,
    const std::chrono::steady_clock::time_point deadline,
    shared_ptr<Histogram> hist, size_t thread_id) {
  db->Init();
  ycsbc::Client client(*db, wl);
  size_t oks = 0;
  utils::Timer timer;
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
  const bool request_trace_enabled =
      rocksdb::NoFDBDiagnosticsRequestTraceEnabled();
#endif
  while (std::chrono::steady_clock::now() < deadline) {
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
    if (request_trace_enabled) {
      uint64_t request_id = rocksdb::NoFDBDiagnosticsNextRequestId(thread_id);
      rocksdb::NoFDBDiagnosticsSetRequestContext(request_id, thread_id);
    }
#endif
    timer.Reset();
    oks += client.DoInsert(thread_id);
    double duration = timer.GetDurationUs();
    hist->Add(duration);
#ifdef NOFDB_ENABLE_DIAGNOSTICS
    ycsbc::YCSBDiagnostics::Record("ycsb_op_total_us", duration);
#ifdef USE_NOFDB_TAG
    if (request_trace_enabled) {
      rocksdb::NoFDBDiagnosticsRecordTraceEvent(
          "ycsb", "ycsb_op_total_us", static_cast<uint64_t>(duration));
      rocksdb::NoFDBDiagnosticsClearRequestContext();
    }
#endif
#endif
    if(!g_quiet && oks % 100000 == 0){
      cout << "thread_id: " << thread_id << "oks: " << oks << std::endl;
    }
  }
  return oks;
}

int main(const int argc, const char *argv[]) {
#ifdef TWITTER_TRACE
  YCSB_C_LOG_INFO("TWITTER_TRACE mode is enabled");
#endif
  utils::Properties props;
  string file_name = ParseCommandLine(argc, argv, props);
  const std::string diag_level = props.GetProperty("nofdb_diag_level", "off");
  ycsbc::YCSBDiagnostics::Configure(
      props.GetProperty("nofdb_diag_export"),
      diag_level);
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
  const bool request_trace =
      ParseBoolProperty(props, "nofdb_request_trace", false);
  rocksdb::NoFDBDiagnosticsSetStageHistogramEnabled(diag_level == "hist");
  rocksdb::NoFDBDiagnosticsSetRequestTraceEnabled(
      request_trace);
  rocksdb::NoFDBDiagnosticsSetRequestTraceSampling(
      std::stoull(props.GetProperty("nofdb_request_trace_sample_rate", "1000")),
      std::stoull(props.GetProperty("nofdb_request_trace_max_events", "200000")));
#endif
  ycsbc::YCSBDiagnostics::SetMetadata("dbname", props.GetProperty("dbname", ""));
  ycsbc::YCSBDiagnostics::SetMetadata("workload_file", file_name);

  ycsbc::DB *db = ycsbc::DBFactory::CreateDB(props);
  if (!db) {
    cout << "Unknown database name " << props["dbname"] << endl;
    exit(0);
  }

  const int num_threads = stoi(props.GetProperty("threadcount", "1"));
  ycsbc::YCSBDiagnostics::SetMetadata("threadcount", props.GetProperty("threadcount", "1"));
  
  ycsbc::CoreWorkload *wl = nullptr;
#ifdef TWITTER_TRACE
  wl = new ycsbc::TwitterTraceWorkload((size_t)num_threads);
#else
  wl = new ycsbc::CoreWorkload();
#endif
  wl->Init(props);

  // print some infos
  if (!g_quiet) {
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
#endif
  }
  ycsbc::YCSBDiagnostics::SetMetadata(
      "recordcount", props.GetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY, ""));
  ycsbc::YCSBDiagnostics::SetMetadata(
      "fieldcount", props.GetProperty(ycsbc::CoreWorkload::FIELD_COUNT_PROPERTY,
                                       ycsbc::CoreWorkload::FIELD_COUNT_DEFAULT));
  ycsbc::YCSBDiagnostics::SetMetadata(
      "fieldlength", props.GetProperty(ycsbc::CoreWorkload::FIELD_LENGTH_PROPERTY,
                                        ycsbc::CoreWorkload::FIELD_LENGTH_DEFAULT));
  ycsbc::YCSBDiagnostics::SetMetadata("nofdb_whoami", props.GetProperty("nofdb_whoami", "0"));
  ycsbc::YCSBDiagnostics::SetMetadata("nofdb_thread_num", props.GetProperty("nofdb_thread_num", props.GetProperty("threadcount", "1")));
  ycsbc::YCSBDiagnostics::SetMetadata("wal_buffer_size", props.GetProperty("wal_buffer_size", "4096"));
  ycsbc::YCSBDiagnostics::SetMetadata("nofdb_diag_level", diag_level);
  ycsbc::YCSBDiagnostics::SetMetadata("nofdb_request_trace", props.GetProperty("nofdb_request_trace", "false"));
  ycsbc::YCSBDiagnostics::SetMetadata("nofdb_request_trace_sample_rate", props.GetProperty("nofdb_request_trace_sample_rate", "1000"));
  ycsbc::YCSBDiagnostics::SetMetadata("nofdb_request_trace_max_events", props.GetProperty("nofdb_request_trace_max_events", "200000"));

  vector<shared_ptr<Histogram>> hists;
  // Loads data
  utils::Timer timer;
  timer.Reset();
  vector<future<size_t>> actual_ops;
  size_t total_ops;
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
    hist->Clear();
    hists.emplace_back(hist);
    if (load_seconds > 0) {
      actual_ops.emplace_back(async(launch::async,
          DelegateLoadForDuration, db, wl, load_deadline, hist, static_cast<size_t>(i)));
    } else {
      actual_ops.emplace_back(async(launch::async,
          DelegateClient, db, wl, total_ops / num_threads, true, hist, static_cast<size_t>(i)));
    }
  }
  assert(actual_ops.size() == (size_t)num_threads);

  size_t sum = 0;
  for (auto &n : actual_ops) {
    assert(n.valid());
    sum += n.get();
  }
  double duration = timer.GetDurationMs();
  for (int i = 1; i < num_threads; i++) {
    hists[0]->Merge(*hists[i]);
  }
  auto write_load_summary = [&](std::ostream& out) {
    out << "\n" << props["dbname"] << '\t' << file_name << '\t' << num_threads << '\n';
    out << "# Load duration (sec): " << duration / 1000.0 << endl;
    out << "# Loading records:\t" << sum << endl;
    out << "# Load target duration (sec): " << load_seconds << endl;
    out << "# Load throughput (KOPS): ";
    out << sum / duration << endl;
    out << hists[0]->ToString() << endl;
  };
  if (!g_export_file.empty()) {
    std::ofstream fout(g_export_file);
    if (!fout) {
      std::cerr << "Cannot open export file: " << g_export_file << std::endl;
      exit(EXIT_FAILURE);
    }
    write_load_summary(fout);
  } else {
    write_load_summary(cerr);
  }
#if defined(USE_NOFDB_TAG) && defined(NOFDB_ENABLE_DIAGNOSTICS)
  ycsbc::YCSBDiagnostics::SetExtraJsonObject(
      "nofdb_internal", rocksdb::NoFDBDiagnosticsBuildJson());
  ycsbc::YCSBDiagnostics::SetExtraCsv(rocksdb::NoFDBDiagnosticsBuildCsv());
  if (rocksdb::NoFDBDiagnosticsRequestTraceEnabled() &&
      !ycsbc::YCSBDiagnostics::ExportPath().empty()) {
    std::string trace_path =
        RequestTracePathFor(ycsbc::YCSBDiagnostics::ExportPath());
    std::ofstream trace_out(trace_path);
    if (!trace_out) {
      std::cerr << "Cannot open request trace file: " << trace_path << std::endl;
      exit(EXIT_FAILURE);
    }
    trace_out << rocksdb::NoFDBDiagnosticsBuildRequestTraceCsv();
  }
#endif
  ycsbc::YCSBDiagnostics::Export();
  if (load_only) {
#if defined(USE_NOFDB_TAG) && defined(NOFDB_DIRECT_SINGLE_PROCESS)
    // Export is complete; exit the direct smoke process before SPDK teardown races.
    std::_Exit(0);
#endif
    delete db;
    delete wl;
    return 0;
  }
  // Load 与 Run 之间停 30 秒
  std::cout << "Waiting 30s before performing transactions......" << std::endl;
  std::this_thread::sleep_for(std::chrono::seconds(30));
  std::cout << "Starting performing transactions......" << std::endl << std::endl;

  // Peforms transactions
  hists.clear();
  actual_ops.clear();
#ifdef TWITTER_TRACE
  total_ops = ((ycsbc::TwitterTraceWorkload*)wl)->GetOperationCount();
  ((ycsbc::TwitterTraceWorkload*)wl)->ResetIterator();
#else
  total_ops = std::stoul(props.GetProperty(ycsbc::CoreWorkload::OPERATION_COUNT_PROPERTY));
#endif

  timer.Reset();
  for (int i = 0; i < num_threads; ++i) {
    auto hist = make_shared<Histogram>();
    hist->Clear();
    hists.emplace_back(hist);
    actual_ops.emplace_back(async(launch::async,
        DelegateClient, db, wl, total_ops / num_threads, false, hist, static_cast<size_t>(i)));
  }
  assert(actual_ops.size() == (size_t)num_threads);

  sum = 0;
  for (auto &n : actual_ops) {
    assert(n.valid());
    sum += n.get();
  }
  duration = timer.GetDurationMs();
  for (int i = 1; i < num_threads; i++) {
    hists[0]->Merge(*hists[i]);
  }
  cerr << "# Run duration (s): " << duration / 1000.0 << endl;
  cerr << "# Run operations:\t" << sum << endl;
  cerr << "# Run throughput (KOPS): ";
  cerr << total_ops / duration << endl;
  cerr << hists[0]->ToString() << endl;
  std::this_thread::sleep_for(std::chrono::seconds(30));
  delete db;
  timer.Reset();
  db = ycsbc::DBFactory::CreateDB(props);
  duration = timer.GetDurationUs();
  cerr << "# Recover duration (us): " << duration << endl;
  delete db;
  delete wl;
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
    }else if (strcmp(argv[argindex], "-wal_buffer_size") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("wal_buffer_size", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-load_only") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("load_only", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-load_seconds") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("load_seconds", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-runtime_seconds") == 0 || strcmp(argv[argindex], "-run_seconds") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("runtime_seconds", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-exportfile") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      g_export_file.assign(argv[argindex]);
      props.SetProperty("exportfile", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-quiet") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      std::string quiet_value(argv[argindex]);
      for (char &c : quiet_value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      g_quiet = quiet_value == "1" || quiet_value == "true" ||
                quiet_value == "yes" || quiet_value == "on";
      props.SetProperty("quiet", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_diag_export") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_diag_export", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_diag_level") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_diag_level", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_request_trace") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_request_trace", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_request_trace_sample_rate") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_request_trace_sample_rate", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_request_trace_max_events") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_request_trace_max_events", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_db_path") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_db_path", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-rocksdb_path") == 0 || strcmp(argv[argindex], "-db_path") == 0) {
      const std::string key = argv[argindex][1] == 'd' ? "db_path" : "rocksdb_path";
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty(key, argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_whoami") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_whoami", argv[argindex]);
      argindex++;
    }else if (strcmp(argv[argindex], "-nofdb_thread_num") == 0) {
      argindex++;
      if (argindex >= argc) {
        UsageMessage(argv[0]);
        exit(0);
      }
      props.SetProperty("nofdb_thread_num", argv[argindex]);
      argindex++;
    }else {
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
  cout << "  -server server: specify the server address, e.g. 127.0.0.1:50051" << endl;
  cout << "  -P propertyfile: load properties from the given file. Multiple files can" << endl;
  cout << "                   be specified, and will be processed in the order specified" << endl;
  cout << "  Be sure that the two following args are after the \'-P\'" << endl;
  cout << "  -fieldlength: specify the fieldlength, cover the attribute in workload file" << endl;
  cout << "  -recordcount: specify the recordcount, cover the attribute in workload file" << endl;
  cout << "  -load_only true|false: run only the load phase" << endl;
  cout << "  -exportfile path: write YCSB load/run summary to a file" << endl;
  cout << "  -quiet true|false: suppress progress and setup stdout" << endl;
  cout << "  -nofdb_diag_export path: write S4 diagnostic JSON and CSV" << endl;
  cout << "  -nofdb_request_trace true|false: write per-request trace CSV when diagnostics are enabled" << endl;
  cout << "  -nofdb_request_trace_sample_rate n: trace every nth request" << endl;
  cout << "  -nofdb_request_trace_max_events n: cap request trace events in memory" << endl;
}

inline bool StrStartWith(const char *str, const char *pre) {
  return strncmp(str, pre, strlen(pre)) == 0;
}

bool ParseBoolProperty(const utils::Properties &props, const std::string &key, bool default_value) {
  std::string value = props.GetProperty(key, default_value ? "true" : "false");
  for (char &c : value) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return value == "1" || value == "true" || value == "yes" || value == "on";
}

std::string RequestTracePathFor(const std::string &diagnostic_path) {
  const std::string suffix = ".json";
  if (diagnostic_path.size() >= suffix.size() &&
      diagnostic_path.compare(diagnostic_path.size() - suffix.size(),
                              suffix.size(), suffix) == 0) {
    return diagnostic_path.substr(0, diagnostic_path.size() - suffix.size()) +
           ".request_trace.csv";
  }
  return diagnostic_path + ".request_trace.csv";
}
