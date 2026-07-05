#include <cassert>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/core_workload.h"
#include "core/histogram.h"
#include "core/properties.h"
#include "core/timer.h"
#include "core/twitter_trace_workload.h"
#include "core/utils.h"
#include "db/nofdb/nofdb_config_default.h"
#include "db/merged_backends/local_owner_nofdb/local_owner_nofdb_db.h"
#include "kv_latency_trace/request_trace.h"

namespace {

using Clock = std::chrono::steady_clock;

std::string g_export_file;
std::string g_ioengine_export_file;
std::unique_ptr<kv_latency_trace::RequestTraceRecorder> g_eval09_trace_recorder;
bool g_quiet = false;

[[noreturn]] void FailWorker(const std::string& message) {
  throw std::runtime_error(message);
}

struct AsyncWriteSlot {
  ycsbc::LocalOwnerNoFDB::WriteTicket ticket;
  bool active = false;
  Clock::time_point start;
  uint64_t trace_op_id = 0;
  uint64_t trace_start_ns = 0;
  bool trace_sampled = false;
  std::string key;
  std::string value;
};

struct AsyncReadSlot {
  ycsbc::LocalOwnerNoFDB::ReadTicket ticket;
  bool active = false;
  Clock::time_point start;
  uint64_t trace_op_id = 0;
  uint64_t trace_start_ns = 0;
  bool trace_sampled = false;
  std::string key;
  std::string value;
};

enum class AsyncRunOp {
  kRead,
  kUpdate,
  kInsert,
  kReadModifyWriteRead,
  kReadModifyWriteWrite,
};

struct AsyncRunSlot {
  ycsbc::LocalOwnerNoFDB::ReadTicket read_ticket;
  ycsbc::LocalOwnerNoFDB::WriteTicket write_ticket;
  bool active = false;
  AsyncRunOp op = AsyncRunOp::kRead;
  Clock::time_point start;
  uint64_t trace_op_id = 0;
  uint64_t trace_start_ns = 0;
  bool trace_sampled = false;
  std::string key;
  std::string value;
  std::string read_value;
  uint64_t insert_key_num = 0;
};

void UsageMessage(const char* command) {
  std::cout << "Usage: " << command << " [options]\n"
            << "Options:\n"
            << "  -db nofdb_local_owner\n"
            << "  -threads n\n"
            << "  -async_iodepth n | -iodepth n\n"
            << "  -P propertyfile\n"
            << "  -fieldlength n\n"
            << "  -fieldcount n\n"
            << "  -recordcount n\n"
            << "  -operationcount n\n"
            << "  -load_only true|false\n"
            << "  -skip_load true|false\n"
            << "  -twitter_file trace_path\n"
            << "  -load_seconds n\n"
            << "  -runtime_seconds n | -run_seconds n\n"
            << "  -sync true|false | -rocksdb_sync true|false\n"
            << "  -wal_buffer_size n\n"
            << "  -nofdb_thread_num n\n"
            << "  -nofdb_memtable_target_size_bytes n\n"
            << "  -nofdb_whoami n\n"
            << "  -nofdb_db_path path\n"
            << "  -nofdb_force_fresh true|false\n"
            << "  -nofdb_recovery_open_export path\n"
            << "  -nofdb_owner_core_ids comma-separated-cores\n"
            << "  -nofdb_require_owner_affinity true|false\n"
            << "  -eval09_batch_manifest path\n"
            << "  -eval09_trace_enabled true|false\n"
            << "  -eval09_trace_samples_output path\n"
            << "  -eval09_trace_summary_output path\n"
            << "  -exportfile path\n"
            << "  -nofdb_ioengine_export path\n"
            << "  -quiet true|false\n";
}

bool ParseBool(const std::string& value, bool default_value = false) {
  if (value.empty()) {
    return default_value;
  }
  std::string lowered = value;
  for (char& ch : lowered) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return lowered == "1" || lowered == "true" || lowered == "yes" ||
         lowered == "on";
}

bool EnvBool(const char* name, bool default_value = false) {
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return default_value;
  }
  return ParseBool(value, default_value);
}

bool HasProperty(const utils::Properties& props, const std::string& key) {
  return props.properties().find(key) != props.properties().end();
}

uint64_t GetUint64Property(const utils::Properties& props,
                           const std::string& key,
                           uint64_t default_value) {
  if (!HasProperty(props, key)) {
    return default_value;
  }
  return std::stoull(props.GetProperty(key));
}

std::string ResolveEval09TracePhase(const utils::Properties& props) {
  const std::string explicit_phase = props.GetProperty("eval09_trace_phase");
  if (!explicit_phase.empty()) {
    return explicit_phase;
  }
  return ParseBool(props.GetProperty("skip_load", "false")) ? "run" : "load";
}

std::unique_ptr<kv_latency_trace::RequestTraceRecorder>
BuildEval09TraceRecorder(const utils::Properties& props) {
  const bool enabled = ParseBool(props.GetProperty("eval09_trace_enabled", "false"));
  const std::string samples_output = props.GetProperty(
      "eval09_trace_samples_output",
      props.GetProperty("eval09_trace_output", ""));
  const std::string summary_output =
      props.GetProperty("eval09_trace_summary_output");
  const bool effective_enabled =
      enabled || !samples_output.empty() || !summary_output.empty();
  if (!effective_enabled) {
    return nullptr;
  }
  return kv_latency_trace::MakeRecorderFromRawValues(
      effective_enabled,
      props.GetProperty("eval09_trace_method",
                        props.GetProperty("dbname", "nofdb_local_owner")),
      ResolveEval09TracePhase(props), samples_output, summary_output,
      GetUint64Property(props, "eval09_trace_sample_start_op", 10000),
      GetUint64Property(props, "eval09_trace_sample_limit", 10000),
      GetUint64Property(props, "eval09_trace_sample_stride", 1));
}

std::vector<int> ParseCoreIds(const std::string& value) {
  std::vector<int> cores;
  std::stringstream ss(value);
  std::string item;
  while (std::getline(ss, item, ',')) {
    if (item.empty()) {
      continue;
    }
    cores.push_back(std::stoi(item));
  }
  return cores;
}

std::string JoinCoreIds(const std::vector<int>& cores) {
  std::ostringstream oss;
  for (size_t i = 0; i < cores.size(); ++i) {
    if (i != 0) {
      oss << ',';
    }
    oss << cores[i];
  }
  return oss.str();
}

void CpuRelax() {
#if defined(__x86_64__) || defined(__i386__)
  __asm__ __volatile__("pause" ::: "memory");
#else
  std::this_thread::yield();
#endif
}

const char* RequireValue(int argc, const char* argv[], int* argindex) {
  ++(*argindex);
  if (*argindex >= argc) {
    UsageMessage(argv[0]);
    std::exit(EXIT_FAILURE);
  }
  return argv[*argindex];
}

std::string ParseCommandLine(int argc, const char* argv[],
                             utils::Properties* props) {
  if (argc == 2 &&
      (std::strcmp(argv[1], "-h") == 0 ||
       std::strcmp(argv[1], "--help") == 0)) {
    UsageMessage(argv[0]);
    std::exit(EXIT_SUCCESS);
  }

  std::string filename;
  for (int argindex = 1; argindex < argc;) {
    const std::string arg = argv[argindex];
    if (arg == "-threads") {
      props->SetProperty("threadcount", RequireValue(argc, argv, &argindex));
    } else if (arg == "-db") {
      props->SetProperty("dbname", RequireValue(argc, argv, &argindex));
    } else if (arg == "-P") {
      const char* path = RequireValue(argc, argv, &argindex);
      filename.assign(path);
      std::ifstream input(path);
      try {
        props->Load(input);
      } catch (const std::string& message) {
        std::cerr << message << std::endl;
        std::exit(EXIT_FAILURE);
      }
      input.close();
    } else if (arg == "-fieldlength") {
      props->SetProperty("fieldlength", RequireValue(argc, argv, &argindex));
    } else if (arg == "-fieldcount") {
      props->SetProperty("fieldcount", RequireValue(argc, argv, &argindex));
    } else if (arg == "-recordcount") {
      props->SetProperty("recordcount", RequireValue(argc, argv, &argindex));
    } else if (arg == "-operationcount") {
      props->SetProperty("operationcount", RequireValue(argc, argv, &argindex));
    } else if (arg == "-load_only") {
      props->SetProperty("load_only", RequireValue(argc, argv, &argindex));
    } else if (arg == "-skip_load") {
      props->SetProperty("skip_load", RequireValue(argc, argv, &argindex));
    } else if (arg == "-twitter_file") {
      props->SetProperty("tracefile", RequireValue(argc, argv, &argindex));
    } else if (arg == "-load_seconds") {
      props->SetProperty("load_seconds", RequireValue(argc, argv, &argindex));
    } else if (arg == "-runtime_seconds" || arg == "-run_seconds") {
      props->SetProperty("runtime_seconds",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-wal_buffer_size") {
      props->SetProperty("wal_buffer_size",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-sync" || arg == "-rocksdb_sync") {
      props->SetProperty(arg == "-sync" ? "sync" : "rocksdb_sync",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_thread_num") {
      props->SetProperty("nofdb_thread_num",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_memtable_target_size_bytes") {
      props->SetProperty("nofdb_memtable_target_size_bytes",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_whoami") {
      props->SetProperty("nofdb_whoami", RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_db_path") {
      props->SetProperty("nofdb_db_path", RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_force_fresh") {
      props->SetProperty("nofdb_force_fresh",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_recovery_open_export") {
      props->SetProperty("nofdb_recovery_open_export",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_owner_core_ids") {
      props->SetProperty("nofdb_owner_core_ids",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-nofdb_require_owner_affinity") {
      props->SetProperty("nofdb_require_owner_affinity",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-eval09_batch_manifest") {
      props->SetProperty("eval09_batch_manifest",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-eval09_trace_enabled" ||
               arg == "-eval09_trace_method" ||
               arg == "-eval09_trace_phase" ||
               arg == "-eval09_trace_output" ||
               arg == "-eval09_trace_samples_output" ||
               arg == "-eval09_trace_summary_output" ||
               arg == "-eval09_trace_sample_start_op" ||
               arg == "-eval09_trace_sample_limit" ||
               arg == "-eval09_trace_sample_stride") {
      props->SetProperty(arg.substr(1), RequireValue(argc, argv, &argindex));
    } else if (arg == "-rocksdb_path" || arg == "-db_path") {
      props->SetProperty(arg == "-db_path" ? "db_path" : "rocksdb_path",
                         RequireValue(argc, argv, &argindex));
    } else if (arg == "-async_iodepth" || arg == "-iodepth") {
      props->SetProperty("async_iodepth", RequireValue(argc, argv, &argindex));
    } else if (arg == "-exportfile") {
      g_export_file.assign(RequireValue(argc, argv, &argindex));
      props->SetProperty("exportfile", g_export_file);
    } else if (arg == "-nofdb_ioengine_export") {
      g_ioengine_export_file.assign(RequireValue(argc, argv, &argindex));
      props->SetProperty("nofdb_ioengine_export", g_ioengine_export_file);
    } else if (arg == "-quiet") {
      const char* value = RequireValue(argc, argv, &argindex);
      g_quiet = ParseBool(value);
      props->SetProperty("quiet", value);
    } else if (arg == "-nofdb_diag_export" ||
               arg == "-nofdb_diag_level" ||
               arg == "-nofdb_request_trace" ||
               arg == "-nofdb_request_trace_sample_rate" ||
               arg == "-nofdb_request_trace_max_events") {
      props->SetProperty(arg.substr(1), RequireValue(argc, argv, &argindex));
    } else if (arg == "-server" || arg == "-rdma_device" ||
               arg == "-use_rdma" || arg == "-host" || arg == "-port" ||
               arg == "-slaves") {
      props->SetProperty(arg.substr(1), RequireValue(argc, argv, &argindex));
    } else {
      std::cerr << "Unknown option '" << arg << "'" << std::endl;
      UsageMessage(argv[0]);
      std::exit(EXIT_FAILURE);
    }
    ++argindex;
  }
  return filename;
}

bool TwitterTraceMode(const utils::Properties& props) {
  return !props.GetProperty(ycsbc::TwitterTraceWorkload::TRACE_FILE_PROPERTY,
                            "")
              .empty();
}

ycsbc::TwitterTraceWorkload* TwitterWorkload(ycsbc::CoreWorkload* workload) {
  return static_cast<ycsbc::TwitterTraceWorkload*>(workload);
}

std::string FirstValueOrEmpty(const std::vector<ycsbc::DB::KVPair>& values) {
  return values.empty() ? std::string() : values.front().second;
}

void BuildOneValue(ycsbc::CoreWorkload* workload, std::string* key,
                   std::string* value, size_t thread_id, bool twitter_trace) {
  if (!twitter_trace) {
    workload->BuildSingleRecord(key, value);
    return;
  }
  ycsbc::TwitterTraceWorkload* twitter = TwitterWorkload(workload);
  if (key != nullptr) {
    *key = twitter->NextSequenceKey(thread_id);
  }
  std::vector<ycsbc::DB::KVPair> values;
  twitter->BuildValues(values, thread_id);
  if (value != nullptr) {
    *value = FirstValueOrEmpty(values);
  }
}

ycsbc::Operation NextRunOperation(ycsbc::CoreWorkload* workload,
                                  size_t thread_id, bool twitter_trace) {
  if (twitter_trace) {
    return TwitterWorkload(workload)->NextOperation(thread_id);
  }
  return workload->NextOperation();
}

std::string NextRunKey(ycsbc::CoreWorkload* workload, size_t thread_id,
                       bool twitter_trace) {
  if (twitter_trace) {
    return TwitterWorkload(workload)->NextTransactionKey(thread_id);
  }
  return workload->NextTransactionKey();
}

void BuildRunValue(ycsbc::CoreWorkload* workload, std::string* value,
                   size_t thread_id, bool twitter_trace) {
  if (!twitter_trace) {
    workload->BuildSingleValue(value);
    return;
  }
  ycsbc::TwitterTraceWorkload* twitter = TwitterWorkload(workload);
  std::vector<ycsbc::DB::KVPair> values;
  if (twitter->write_all_fields()) {
    twitter->BuildValues(values, thread_id);
  } else {
    twitter->BuildUpdate(values, thread_id);
  }
  if (value != nullptr) {
    *value = FirstValueOrEmpty(values);
  }
}

template <typename Slot>
void StartEval09Trace(Slot* slot, kv_latency_trace::OperationType operation,
                      size_t thread_id) {
  if (slot == nullptr || !g_eval09_trace_recorder ||
      !g_eval09_trace_recorder->enabled()) {
    if (slot != nullptr) {
      slot->trace_sampled = false;
      slot->trace_op_id = 0;
      slot->trace_start_ns = 0;
    }
    return;
  }
  slot->trace_op_id = g_eval09_trace_recorder->NextOpId();
  slot->trace_sampled =
      g_eval09_trace_recorder->ShouldSample(slot->trace_op_id);
  slot->trace_start_ns =
      slot->trace_sampled ? kv_latency_trace::NowNs() : 0;
  (void)operation;
  (void)thread_id;
}

std::vector<kv_latency_trace::StorageEvent> BuildNoFDBWriteStorageEvents(
    const ROCKSDB_NAMESPACE::NoFDBForegroundWriteTrace& trace, bool ok) {
  std::vector<kv_latency_trace::StorageEvent> events;
  if (!trace.enabled) {
    return events;
  }
  kv_latency_trace::StorageEvent wal;
  wal.layer = "nofdb_io";
  wal.file_type = "wal";
  wal.operation = "foreground_wal_submit_wait";
  wal.bytes = trace.aligned_wal_bytes;
  wal.latency_ns = (trace.wal_submit_us + trace.wal_wait_us) * 1000ULL;
  wal.ok = ok;
  events.push_back(std::move(wal));
  return events;
}

std::vector<kv_latency_trace::StorageEvent> BuildNoFDBReadStorageEvents(
    const ROCKSDB_NAMESPACE::NoFDBForegroundReadTrace& trace, bool ok) {
  std::vector<kv_latency_trace::StorageEvent> events;
  if (!trace.enabled) {
    return events;
  }
  const uint64_t storage_us =
      trace.value_io_prepare_submit_us + trace.value_io_wait_us;
  if (storage_us == 0 && trace.value_io_subop_count == 0) {
    return events;
  }
  kv_latency_trace::StorageEvent value_io;
  value_io.layer = "nofdb_io";
  value_io.file_type = "value";
  value_io.operation = "foreground_value_read_submit_wait";
  value_io.bytes = trace.value_io_bytes;
  value_io.latency_ns = storage_us * 1000ULL;
  value_io.ok = ok;
  events.push_back(std::move(value_io));
  return events;
}

void RecordEval09WriteTrace(const AsyncWriteSlot& slot, size_t thread_id,
                            bool ok) {
  if (!slot.trace_sampled || !g_eval09_trace_recorder) {
    return;
  }
  const auto& trace = slot.ticket.request.CompletedWriteTrace();
  g_eval09_trace_recorder->RecordSynthetic(
      kv_latency_trace::OperationType::kInsert, thread_id, slot.trace_op_id,
      slot.trace_start_ns, kv_latency_trace::NowNs(), ok,
      BuildNoFDBWriteStorageEvents(trace, ok));
}

void RecordEval09ReadTrace(const AsyncReadSlot& slot, size_t thread_id,
                           bool ok) {
  if (!slot.trace_sampled || !g_eval09_trace_recorder) {
    return;
  }
  const auto& trace = slot.ticket.request.CompletedReadTrace();
  g_eval09_trace_recorder->RecordSynthetic(
      kv_latency_trace::OperationType::kRead, thread_id, slot.trace_op_id,
      slot.trace_start_ns, kv_latency_trace::NowNs(), ok,
      BuildNoFDBReadStorageEvents(trace, ok));
}

void RecordEval09RunWriteTrace(const AsyncRunSlot& slot, size_t thread_id,
                               bool ok) {
  if (!slot.trace_sampled || !g_eval09_trace_recorder) {
    return;
  }
  const auto& trace = slot.write_ticket.request.CompletedWriteTrace();
  g_eval09_trace_recorder->RecordSynthetic(
      kv_latency_trace::OperationType::kInsert, thread_id, slot.trace_op_id,
      slot.trace_start_ns, kv_latency_trace::NowNs(), ok,
      BuildNoFDBWriteStorageEvents(trace, ok));
}

void RecordEval09RunReadTrace(const AsyncRunSlot& slot, size_t thread_id,
                              bool ok) {
  if (!slot.trace_sampled || !g_eval09_trace_recorder) {
    return;
  }
  const auto& trace = slot.read_ticket.request.CompletedReadTrace();
  g_eval09_trace_recorder->RecordSynthetic(
      kv_latency_trace::OperationType::kRead, thread_id, slot.trace_op_id,
      slot.trace_start_ns, kv_latency_trace::NowNs(), ok,
      BuildNoFDBReadStorageEvents(trace, ok));
}

void DrainWriteReady(ycsbc::LocalOwnerNoFDB* db, size_t thread_id,
                     std::deque<size_t>* pending,
                     std::vector<AsyncWriteSlot>* slots, Histogram* hist,
                     size_t* completed, bool* saw_progress) {
  db->PollWrite(thread_id, 0);
  for (auto iter = pending->begin(); iter != pending->end();) {
    const size_t slot_index = *iter;
    AsyncWriteSlot& slot = (*slots)[slot_index];
    bool ready = false;
    ROCKSDB_NAMESPACE::Status status = db->CheckWrite(&slot.ticket, &ready);
    if (!status.ok() && !ready) {
      FailWorker("local owner NoFDB check failed: " + status.ToString());
    }
    if (!ready) {
      ++iter;
      continue;
    }
    if (!status.ok()) {
      RecordEval09WriteTrace(slot, thread_id, false);
      db->ReapWrite(&slot.ticket);
      slot.active = false;
      iter = pending->erase(iter);
      FailWorker("local owner NoFDB write completed with error: " +
                 status.ToString());
    }
    const auto end = Clock::now();
    const double duration_us =
        std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(
            end - slot.start)
            .count();
    hist->Add(duration_us);
    RecordEval09WriteTrace(slot, thread_id, true);
    db->ReapWrite(&slot.ticket);
    slot.active = false;
    iter = pending->erase(iter);
    ++(*completed);
    *saw_progress = true;
  }
}

size_t DelegateAsyncLoad(ycsbc::LocalOwnerNoFDB* db,
                         ycsbc::CoreWorkload* workload, size_t op_count,
                         Clock::time_point deadline, bool use_deadline,
                         size_t iodepth, std::shared_ptr<Histogram> hist,
                         size_t thread_id, bool twitter_trace) {
  std::vector<AsyncWriteSlot> slots(iodepth);
  std::deque<size_t> free_slots;
  std::deque<size_t> pending;
  for (size_t i = 0; i < iodepth; ++i) {
    free_slots.push_back(i);
  }

  size_t submitted = 0;
  size_t completed = 0;
  while ((use_deadline ? Clock::now() < deadline : submitted < op_count) ||
         !pending.empty()) {
    bool saw_progress = false;
    while (!free_slots.empty() &&
           (use_deadline ? Clock::now() < deadline : submitted < op_count)) {
      const size_t slot_index = free_slots.front();
      free_slots.pop_front();
      AsyncWriteSlot& slot = slots[slot_index];

      BuildOneValue(workload, &slot.key, &slot.value, thread_id, twitter_trace);
      StartEval09Trace(&slot, kv_latency_trace::OperationType::kInsert,
                       thread_id);
      slot.start = Clock::now();
      ROCKSDB_NAMESPACE::Status status =
          db->SubmitPut(slot.key, slot.value, thread_id, &slot.ticket,
                        slot.trace_sampled);
      while (status.IsBusy()) {
        if (use_deadline && Clock::now() >= deadline) {
          free_slots.push_front(slot_index);
          saw_progress = true;
          break;
        }
        DrainWriteReady(db, thread_id, &pending, &slots, hist.get(),
                        &completed, &saw_progress);
        CpuRelax();
        status = db->SubmitPut(slot.key, slot.value, thread_id, &slot.ticket,
                               slot.trace_sampled);
      }
      if (status.IsBusy()) {
        break;
      }
      if (!status.ok()) {
        FailWorker("local owner NoFDB submit failed: " + status.ToString());
      }

      slot.active = true;
      pending.push_back(slot_index);
      ++submitted;
      saw_progress = true;
    }

    DrainWriteReady(db, thread_id, &pending, &slots, hist.get(), &completed,
                    &saw_progress);
    for (size_t i = 0; i < slots.size(); ++i) {
      if (!slots[i].active) {
        bool already_free = false;
        for (size_t index : free_slots) {
          if (index == i) {
            already_free = true;
            break;
          }
        }
        if (!already_free) {
          free_slots.push_back(i);
        }
      }
    }
    if (!saw_progress) {
      CpuRelax();
    }
  }
  return completed;
}

struct AsyncReadResult {
  size_t completed = 0;
  size_t notfound = 0;
};

struct AsyncRunResult {
  size_t completed = 0;
  size_t reads = 0;
  size_t updates = 0;
  size_t inserts = 0;
  size_t read_modify_writes = 0;
  size_t read_notfound = 0;
};

void DrainReadReady(ycsbc::LocalOwnerNoFDB* db, size_t thread_id,
                    std::deque<size_t>* pending,
                    std::vector<AsyncReadSlot>* slots, Histogram* hist,
                    AsyncReadResult* result, bool* saw_progress) {
  db->PollRead(thread_id, 0);
  for (auto iter = pending->begin(); iter != pending->end();) {
    const size_t slot_index = *iter;
    AsyncReadSlot& slot = (*slots)[slot_index];
    bool ready = false;
    ROCKSDB_NAMESPACE::Status status = db->CheckRead(&slot.ticket, &ready);
    if (!status.ok() && !status.IsNotFound() && !ready) {
      FailWorker("local owner NoFDB read check failed: " + status.ToString());
    }
    if (!ready) {
      ++iter;
      continue;
    }
    if (!status.ok() && !status.IsNotFound()) {
      RecordEval09ReadTrace(slot, thread_id, false);
      db->ReapRead(&slot.ticket);
      slot.active = false;
      iter = pending->erase(iter);
      FailWorker("local owner NoFDB read completed with error: " +
                 status.ToString());
    }
    const auto end = Clock::now();
    const double duration_us =
        std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(
            end - slot.start)
            .count();
    hist->Add(duration_us);
    if (status.IsNotFound()) {
      ++result->notfound;
    }
    RecordEval09ReadTrace(slot, thread_id, status.ok() || status.IsNotFound());
    db->ReapRead(&slot.ticket);
    slot.active = false;
    iter = pending->erase(iter);
    ++result->completed;
    *saw_progress = true;
  }
}

AsyncReadResult DelegateAsyncReadRun(ycsbc::LocalOwnerNoFDB* db,
                                     ycsbc::CoreWorkload* workload,
                                     size_t op_count,
                                     Clock::time_point deadline,
                                     bool use_deadline, size_t iodepth,
                                     std::shared_ptr<Histogram> hist,
                                     size_t thread_id, bool twitter_trace) {
  std::vector<AsyncReadSlot> slots(iodepth);
  std::deque<size_t> free_slots;
  std::deque<size_t> pending;
  for (size_t i = 0; i < iodepth; ++i) {
    free_slots.push_back(i);
  }

  size_t submitted = 0;
  AsyncReadResult result;
  while ((use_deadline ? Clock::now() < deadline : submitted < op_count) ||
         !pending.empty()) {
    bool saw_progress = false;
    while (!free_slots.empty() &&
           (use_deadline ? Clock::now() < deadline : submitted < op_count)) {
      const size_t slot_index = free_slots.front();
      free_slots.pop_front();
      AsyncReadSlot& slot = slots[slot_index];

      slot.key = NextRunKey(workload, thread_id, twitter_trace);
      slot.value.clear();
      StartEval09Trace(&slot, kv_latency_trace::OperationType::kRead,
                       thread_id);
      slot.start = Clock::now();
      ROCKSDB_NAMESPACE::Status status =
          db->SubmitRead(slot.key, thread_id, &slot.value, &slot.ticket,
                         slot.trace_sampled);
      while (status.IsBusy()) {
        DrainReadReady(db, thread_id, &pending, &slots, hist.get(), &result,
                       &saw_progress);
        CpuRelax();
        status = db->SubmitRead(slot.key, thread_id, &slot.value, &slot.ticket,
                                slot.trace_sampled);
      }
      if (!status.ok()) {
        FailWorker("local owner NoFDB read submit failed: " + status.ToString());
      }

      slot.active = true;
      pending.push_back(slot_index);
      ++submitted;
      saw_progress = true;
    }

    DrainReadReady(db, thread_id, &pending, &slots, hist.get(), &result,
                   &saw_progress);
    for (size_t i = 0; i < slots.size(); ++i) {
      if (!slots[i].active) {
        bool already_free = false;
        for (size_t index : free_slots) {
          if (index == i) {
            already_free = true;
            break;
          }
        }
        if (!already_free) {
          free_slots.push_back(i);
        }
      }
    }
    if (!saw_progress) {
      CpuRelax();
    }
  }
  return result;
}

void DrainRunReady(ycsbc::LocalOwnerNoFDB* db, size_t thread_id,
                   ycsbc::CoreWorkload* workload,
                   std::deque<size_t>* pending,
                   std::vector<AsyncRunSlot>* slots, Histogram* read_hist,
                   Histogram* update_hist, AsyncRunResult* result,
                   bool* saw_progress) {
  db->PollWrite(thread_id, 0);
  db->PollRead(thread_id, 0);
  for (auto iter = pending->begin(); iter != pending->end();) {
    const size_t slot_index = *iter;
    AsyncRunSlot& slot = (*slots)[slot_index];
    bool ready = false;
    ROCKSDB_NAMESPACE::Status status;
    if (slot.op == AsyncRunOp::kRead ||
        slot.op == AsyncRunOp::kReadModifyWriteRead) {
      status = db->CheckRead(&slot.read_ticket, &ready);
    } else {
      status = db->CheckWrite(&slot.write_ticket, &ready);
    }
    if (!status.ok() && !status.IsNotFound() && !ready) {
      FailWorker("local owner NoFDB mixed run check failed: " + status.ToString());
    }
    if (!ready) {
      ++iter;
      continue;
    }
    if (!status.ok() && !status.IsNotFound()) {
      if (slot.op == AsyncRunOp::kRead ||
          slot.op == AsyncRunOp::kReadModifyWriteRead) {
        RecordEval09RunReadTrace(slot, thread_id, false);
        db->ReapRead(&slot.read_ticket);
      } else {
        RecordEval09RunWriteTrace(slot, thread_id, false);
        db->ReapWrite(&slot.write_ticket);
      }
      slot.active = false;
      iter = pending->erase(iter);
      FailWorker("local owner NoFDB mixed run completed with error: " +
                 status.ToString());
    }

    const auto end = Clock::now();
    const double duration_us =
        std::chrono::duration_cast<std::chrono::duration<double, std::micro>>(
            end - slot.start)
            .count();
    if (slot.op == AsyncRunOp::kRead) {
      read_hist->Add(duration_us);
      if (status.IsNotFound()) {
        ++result->read_notfound;
      }
      RecordEval09RunReadTrace(slot, thread_id,
                               status.ok() || status.IsNotFound());
      db->ReapRead(&slot.read_ticket);
      ++result->reads;
      slot.active = false;
      iter = pending->erase(iter);
      ++result->completed;
      *saw_progress = true;
      continue;
    }
    if (slot.op == AsyncRunOp::kReadModifyWriteRead) {
      if (status.IsNotFound()) {
        ++result->read_notfound;
      }
      RecordEval09RunReadTrace(slot, thread_id,
                               status.ok() || status.IsNotFound());
      db->ReapRead(&slot.read_ticket);
      slot.op = AsyncRunOp::kReadModifyWriteWrite;
      StartEval09Trace(&slot, kv_latency_trace::OperationType::kInsert,
                       thread_id);
      ROCKSDB_NAMESPACE::Status write_status =
          db->SubmitPut(slot.key, slot.value, thread_id, &slot.write_ticket,
                        slot.trace_sampled);
      while (write_status.IsBusy()) {
        CpuRelax();
        write_status =
            db->SubmitPut(slot.key, slot.value, thread_id, &slot.write_ticket,
                          slot.trace_sampled);
      }
      if (!write_status.ok()) {
        slot.active = false;
        iter = pending->erase(iter);
        FailWorker("local owner NoFDB read-modify-write submit failed: " +
                   write_status.ToString());
      }
      ++iter;
      *saw_progress = true;
      continue;
    }

    update_hist->Add(duration_us);
    RecordEval09RunWriteTrace(slot, thread_id, true);
    db->ReapWrite(&slot.write_ticket);
    if (slot.op == AsyncRunOp::kInsert) {
      workload->AcknowledgeTransactionInsert(slot.insert_key_num);
      ++result->inserts;
    } else if (slot.op == AsyncRunOp::kReadModifyWriteWrite) {
      ++result->read_modify_writes;
    } else {
      ++result->updates;
    }
    slot.active = false;
    iter = pending->erase(iter);
    ++result->completed;
    *saw_progress = true;
  }
}

AsyncRunResult DelegateAsyncRun(ycsbc::LocalOwnerNoFDB* db,
                                ycsbc::CoreWorkload* workload,
                                size_t op_count, Clock::time_point deadline,
                                bool use_deadline, size_t iodepth,
                                std::shared_ptr<Histogram> read_hist,
                                std::shared_ptr<Histogram> update_hist,
                                size_t thread_id, bool twitter_trace) {
  std::vector<AsyncRunSlot> slots(iodepth);
  std::deque<size_t> free_slots;
  std::deque<size_t> pending;
  for (size_t i = 0; i < iodepth; ++i) {
    free_slots.push_back(i);
  }

  size_t submitted = 0;
  AsyncRunResult result;
  while ((use_deadline ? Clock::now() < deadline : submitted < op_count) ||
         !pending.empty()) {
    bool saw_progress = false;
    while (!free_slots.empty() &&
           (use_deadline ? Clock::now() < deadline : submitted < op_count)) {
      const size_t slot_index = free_slots.front();
      free_slots.pop_front();
      AsyncRunSlot& slot = slots[slot_index];

      const ycsbc::Operation op =
          NextRunOperation(workload, thread_id, twitter_trace);
      if (op == ycsbc::READ) {
        slot.op = AsyncRunOp::kRead;
        slot.key = NextRunKey(workload, thread_id, twitter_trace);
        slot.read_value.clear();
        StartEval09Trace(&slot, kv_latency_trace::OperationType::kRead,
                         thread_id);
        slot.start = Clock::now();
        ROCKSDB_NAMESPACE::Status status =
            db->SubmitRead(slot.key, thread_id, &slot.read_value,
                           &slot.read_ticket, slot.trace_sampled);
        while (status.IsBusy()) {
          DrainRunReady(db, thread_id, workload, &pending, &slots,
                        read_hist.get(), update_hist.get(), &result,
                        &saw_progress);
          CpuRelax();
          status = db->SubmitRead(slot.key, thread_id, &slot.read_value,
                                  &slot.read_ticket, slot.trace_sampled);
        }
        if (!status.ok()) {
          FailWorker("local owner NoFDB read submit failed: " + status.ToString());
        }
      } else if (op == ycsbc::UPDATE) {
        slot.op = AsyncRunOp::kUpdate;
        slot.key = NextRunKey(workload, thread_id, twitter_trace);
        BuildRunValue(workload, &slot.value, thread_id, twitter_trace);
        StartEval09Trace(&slot, kv_latency_trace::OperationType::kInsert,
                         thread_id);
        slot.start = Clock::now();
        ROCKSDB_NAMESPACE::Status status =
            db->SubmitPut(slot.key, slot.value, thread_id, &slot.write_ticket,
                          slot.trace_sampled);
        while (status.IsBusy()) {
          DrainRunReady(db, thread_id, workload, &pending, &slots,
                        read_hist.get(), update_hist.get(), &result,
                        &saw_progress);
          CpuRelax();
          status = db->SubmitPut(slot.key, slot.value, thread_id,
                                 &slot.write_ticket, slot.trace_sampled);
        }
        if (!status.ok()) {
          FailWorker("local owner NoFDB update submit failed: " + status.ToString());
        }
      } else if (op == ycsbc::INSERT) {
        slot.op = AsyncRunOp::kInsert;
        slot.key = workload->NextTransactionInsertKey(&slot.insert_key_num);
        BuildRunValue(workload, &slot.value, thread_id, twitter_trace);
        StartEval09Trace(&slot, kv_latency_trace::OperationType::kInsert,
                         thread_id);
        slot.start = Clock::now();
        ROCKSDB_NAMESPACE::Status status =
            db->SubmitPut(slot.key, slot.value, thread_id, &slot.write_ticket,
                          slot.trace_sampled);
        while (status.IsBusy()) {
          DrainRunReady(db, thread_id, workload, &pending, &slots,
                        read_hist.get(), update_hist.get(), &result,
                        &saw_progress);
          CpuRelax();
          status = db->SubmitPut(slot.key, slot.value, thread_id,
                                 &slot.write_ticket, slot.trace_sampled);
        }
        if (!status.ok()) {
          FailWorker("local owner NoFDB insert submit failed: " +
                     status.ToString());
        }
      } else if (op == ycsbc::READMODIFYWRITE) {
        slot.op = AsyncRunOp::kReadModifyWriteRead;
        slot.key = NextRunKey(workload, thread_id, twitter_trace);
        BuildRunValue(workload, &slot.value, thread_id, twitter_trace);
        slot.read_value.clear();
        StartEval09Trace(&slot, kv_latency_trace::OperationType::kRead,
                         thread_id);
        slot.start = Clock::now();
        ROCKSDB_NAMESPACE::Status status =
            db->SubmitRead(slot.key, thread_id, &slot.read_value,
                           &slot.read_ticket, slot.trace_sampled);
        while (status.IsBusy()) {
          DrainRunReady(db, thread_id, workload, &pending, &slots,
                        read_hist.get(), update_hist.get(), &result,
                        &saw_progress);
          CpuRelax();
          status = db->SubmitRead(slot.key, thread_id, &slot.read_value,
                                  &slot.read_ticket, slot.trace_sampled);
        }
        if (!status.ok()) {
          FailWorker("local owner NoFDB read-modify-write read submit failed: " +
                     status.ToString());
        }
      } else {
        FailWorker("ycsb_nofdb_local_owner does not support SCAN");
      }

      slot.active = true;
      pending.push_back(slot_index);
      ++submitted;
      saw_progress = true;
    }

    DrainRunReady(db, thread_id, workload, &pending, &slots, read_hist.get(),
                  update_hist.get(), &result, &saw_progress);
    for (size_t i = 0; i < slots.size(); ++i) {
      if (!slots[i].active) {
        bool already_free = false;
        for (size_t index : free_slots) {
          if (index == i) {
            already_free = true;
            break;
          }
        }
        if (!already_free) {
          free_slots.push_back(i);
        }
      }
    }
    if (!saw_progress) {
      CpuRelax();
    }
  }
  return result;
}

void WriteSummary(std::ostream& out, const utils::Properties& props,
                  const std::string& file_name, int num_threads,
                  size_t completed, double duration_ms, const Histogram& hist,
                  size_t load_seconds, size_t iodepth) {
  out << "\n" << props.GetProperty("dbname", "nofdb_local_owner") << '\t'
      << file_name << '\t' << num_threads << '\n';
  out << "# Async iodepth:\t" << iodepth << '\n';
  out << "# Local owner backend:\towner_runtime_polling\n";
  out << "# NoFDB routing mode:\t"
      << props.GetProperty("nofdb_routing_mode", "key_hash_local_owner_runtime")
      << '\n';
  out << "# NoFDB route hash:\t"
      << props.GetProperty("nofdb_route_hash", "fnv1a64") << '\n';
  out << "# NoFDB owner count:\t"
      << props.GetProperty("nofdb_owner_count", "0") << '\n';
  out << "# NoFDB owner core ids:\t"
      << props.GetProperty("nofdb_owner_core_ids", "") << '\n';
  out << "# NoFDB memtable target bytes:\t"
      << props.GetProperty("nofdb_memtable_target_size_bytes", "0") << '\n';
  out << "# Payload storage:\tslot_string_fill\n";
  out << "# Load duration (sec): " << duration_ms / 1000.0 << '\n';
  out << "# Loading records:\t" << completed << '\n';
  out << "# Load target duration (sec): " << load_seconds << '\n';
  out << "# Load throughput (KOPS): " << completed / duration_ms << '\n';
  out << hist.ToString() << '\n';
}

void WriteForegroundReadLatencyStats(
    std::ostream& out,
    const ROCKSDB_NAMESPACE::NoFDBForegroundReadStats& stats) {
  for (size_t i = 0;
       i < ROCKSDB_NAMESPACE::kNoFDBForegroundReadLatencyStageCount; ++i) {
    const auto& latency = stats.latency[i];
    if (latency.count == 0) {
      continue;
    }
    const auto stage =
        static_cast<ROCKSDB_NAMESPACE::NoFDBForegroundReadLatencyStage>(i);
    const double avg_us =
        static_cast<double>(latency.total_ns) /
        static_cast<double>(latency.count) / 1000.0;
    const double max_us = static_cast<double>(latency.max_ns) / 1000.0;
    out << "# Foreground read latency stage:\t"
        << ROCKSDB_NAMESPACE::NoFDBForegroundReadLatencyStageName(stage)
        << "\tcount:\t" << latency.count
        << "\ttotal_ns:\t" << latency.total_ns
        << "\tavg_us:\t" << avg_us
        << "\tmax_us:\t" << max_us << '\n';
  }
}

void WriteReadSummary(std::ostream& out, const utils::Properties& props,
                      const std::string& file_name, int num_threads,
                      const AsyncReadResult& result, double duration_ms,
                      const Histogram& hist, size_t runtime_seconds,
                      size_t iodepth,
                      const ROCKSDB_NAMESPACE::NoFDBForegroundReadStats& stats) {
  out << "\n" << props.GetProperty("dbname", "nofdb_local_owner") << '\t'
      << file_name << '\t' << num_threads << '\n';
  out << "# Local owner read iodepth:\t" << iodepth << '\n';
  out << "# Local owner backend:\towner_runtime_polling\n";
  out << "# NoFDB routing mode:\t"
      << props.GetProperty("nofdb_routing_mode", "key_hash_local_owner_runtime")
      << '\n';
  out << "# NoFDB route hash:\t"
      << props.GetProperty("nofdb_route_hash", "fnv1a64") << '\n';
  out << "# NoFDB owner count:\t"
      << props.GetProperty("nofdb_owner_count", "0") << '\n';
  out << "# NoFDB owner core ids:\t"
      << props.GetProperty("nofdb_owner_core_ids", "") << '\n';
  out << "# NoFDB memtable target bytes:\t"
      << props.GetProperty("nofdb_memtable_target_size_bytes", "0") << '\n';
  out << "# Run read duration (sec): " << duration_ms / 1000.0 << '\n';
  out << "# Run read operations:\t" << result.completed << '\n';
  out << "# Run read target duration (sec): " << runtime_seconds << '\n';
  out << "# Run read throughput (KOPS): " << result.completed / duration_ms
      << '\n';
  out << "# Run read notfound:\t" << result.notfound << '\n';
  out << "# Foreground read submitted:\t" << stats.submitted << '\n';
  out << "# Foreground read completed:\t" << stats.completed << '\n';
  out << "# Foreground read-kv-cache completed:\t"
      << stats.read_kv_cache_completed << '\n';
  out << "# Foreground read memtable completed:\t" << stats.memtable_completed
      << '\n';
  out << "# Foreground read deleted-index-entry completed:\t"
      << stats.deleted_index_entry_completed << '\n';
  out << "# Foreground read value-IO submitted:\t"
      << stats.value_io_submitted << '\n';
  out << "# Foreground read failed:\t" << stats.failed << '\n';
  out << "# ReadKVCache lookup:\t" << stats.read_kv_cache_lookup << '\n';
  out << "# ReadKVCache hit:\t" << stats.read_kv_cache_hit << '\n';
  out << "# ReadKVCache miss:\t" << stats.read_kv_cache_miss << '\n';
  out << "# ReadKVCache read insert:\t"
      << stats.read_kv_cache_read_insert << '\n';
  out << "# ReadKVCache put update hit:\t"
      << stats.read_kv_cache_put_update_hit << '\n';
  out << "# ReadKVCache put update miss noop:\t"
      << stats.read_kv_cache_put_update_miss_noop << '\n';
  out << "# ReadKVCache recent-write insert:\t"
      << stats.read_kv_cache_recent_write_insert << '\n';
  out << "# ReadKVCache recent-write hit:\t"
      << stats.read_kv_cache_recent_write_hit << '\n';
  out << "# ReadKVCache recent-write promote:\t"
      << stats.read_kv_cache_recent_write_promote << '\n';
  out << "# ReadKVCache put stale ignored:\t"
      << stats.read_kv_cache_put_stale_ignored << '\n';
  out << "# ReadKVCache invalidate:\t"
      << stats.read_kv_cache_invalidate << '\n';
  out << "# ReadKVCache evict:\t" << stats.read_kv_cache_evict << '\n';
  out << "# ReadKVCache read-partition evict:\t"
      << stats.read_kv_cache_read_partition_evict << '\n';
  out << "# ReadKVCache recent-write-partition evict:\t"
      << stats.read_kv_cache_recent_write_partition_evict << '\n';
  out << "# ReadKVCache entries:\t" << stats.read_kv_cache_entries << '\n';
  out << "# ReadKVCache read-partition entries:\t"
      << stats.read_kv_cache_read_partition_entries << '\n';
  out << "# ReadKVCache recent-write-partition entries:\t"
      << stats.read_kv_cache_recent_write_partition_entries << '\n';
  WriteForegroundReadLatencyStats(out, stats);
  out << hist.ToString() << '\n';
}

void WriteRunSummary(std::ostream& out, const utils::Properties& props,
                     const std::string& file_name, int num_threads,
                     const AsyncRunResult& result, double duration_ms,
                     const Histogram& read_hist, const Histogram& update_hist,
                     size_t runtime_seconds, size_t iodepth,
                     const ROCKSDB_NAMESPACE::NoFDBForegroundReadStats& stats) {
  out << "\n" << props.GetProperty("dbname", "nofdb_local_owner") << '\t'
      << file_name << '\t' << num_threads << '\n';
  out << "# Local owner run iodepth:\t" << iodepth << '\n';
  out << "# Local owner backend:\towner_runtime_polling\n";
  out << "# NoFDB routing mode:\t"
      << props.GetProperty("nofdb_routing_mode", "key_hash_local_owner_runtime")
      << '\n';
  out << "# NoFDB route hash:\t"
      << props.GetProperty("nofdb_route_hash", "fnv1a64") << '\n';
  out << "# NoFDB owner count:\t"
      << props.GetProperty("nofdb_owner_count", "0") << '\n';
  out << "# NoFDB owner core ids:\t"
      << props.GetProperty("nofdb_owner_core_ids", "") << '\n';
  out << "# NoFDB memtable target bytes:\t"
      << props.GetProperty("nofdb_memtable_target_size_bytes", "0") << '\n';
  out << "# Run duration (sec): " << duration_ms / 1000.0 << '\n';
  out << "# Run target duration (sec): " << runtime_seconds << '\n';
  out << "# Run operations:\t" << result.completed << '\n';
  out << "# Run throughput (KOPS): " << result.completed / duration_ms << '\n';
  out << "# Run read duration (sec): " << duration_ms / 1000.0 << '\n';
  out << "# Run read target duration (sec): " << runtime_seconds << '\n';
  out << "# Run read operations:\t" << result.reads << '\n';
  out << "# Run read throughput (KOPS): " << result.reads / duration_ms << '\n';
  out << "# Run read notfound:\t" << result.read_notfound << '\n';
  out << "# Run update operations:\t" << result.updates << '\n';
  out << "# Run update throughput (KOPS): " << result.updates / duration_ms
      << '\n';
  out << "# Run insert operations:\t" << result.inserts << '\n';
  out << "# Run insert throughput (KOPS): " << result.inserts / duration_ms
      << '\n';
  out << "# Run read-modify-write operations:\t"
      << result.read_modify_writes << '\n';
  out << "# Run read-modify-write throughput (KOPS): "
      << result.read_modify_writes / duration_ms << '\n';
  out << "# Foreground read submitted:\t" << stats.submitted << '\n';
  out << "# Foreground read completed:\t" << stats.completed << '\n';
  out << "# Foreground read-kv-cache completed:\t"
      << stats.read_kv_cache_completed << '\n';
  out << "# Foreground read memtable completed:\t" << stats.memtable_completed
      << '\n';
  out << "# Foreground read deleted-index-entry completed:\t"
      << stats.deleted_index_entry_completed << '\n';
  out << "# Foreground read value-IO submitted:\t"
      << stats.value_io_submitted << '\n';
  out << "# Foreground read failed:\t" << stats.failed << '\n';
  out << "# ReadKVCache lookup:\t" << stats.read_kv_cache_lookup << '\n';
  out << "# ReadKVCache hit:\t" << stats.read_kv_cache_hit << '\n';
  out << "# ReadKVCache miss:\t" << stats.read_kv_cache_miss << '\n';
  out << "# ReadKVCache read insert:\t"
      << stats.read_kv_cache_read_insert << '\n';
  out << "# ReadKVCache put update hit:\t"
      << stats.read_kv_cache_put_update_hit << '\n';
  out << "# ReadKVCache put update miss noop:\t"
      << stats.read_kv_cache_put_update_miss_noop << '\n';
  out << "# ReadKVCache recent-write insert:\t"
      << stats.read_kv_cache_recent_write_insert << '\n';
  out << "# ReadKVCache recent-write hit:\t"
      << stats.read_kv_cache_recent_write_hit << '\n';
  out << "# ReadKVCache recent-write promote:\t"
      << stats.read_kv_cache_recent_write_promote << '\n';
  out << "# ReadKVCache put stale ignored:\t"
      << stats.read_kv_cache_put_stale_ignored << '\n';
  out << "# ReadKVCache invalidate:\t"
      << stats.read_kv_cache_invalidate << '\n';
  out << "# ReadKVCache evict:\t" << stats.read_kv_cache_evict << '\n';
  out << "# ReadKVCache read-partition evict:\t"
      << stats.read_kv_cache_read_partition_evict << '\n';
  out << "# ReadKVCache recent-write-partition evict:\t"
      << stats.read_kv_cache_recent_write_partition_evict << '\n';
  out << "# ReadKVCache entries:\t" << stats.read_kv_cache_entries << '\n';
  out << "# ReadKVCache read-partition entries:\t"
      << stats.read_kv_cache_read_partition_entries << '\n';
  out << "# ReadKVCache recent-write-partition entries:\t"
      << stats.read_kv_cache_recent_write_partition_entries << '\n';
  WriteForegroundReadLatencyStats(out, stats);
  out << "# Run read latency histogram:\n";
  out << read_hist.ToString() << '\n';
  if (result.updates + result.inserts + result.read_modify_writes > 0) {
    out << "# Run write latency histogram:\n";
    out << update_hist.ToString() << '\n';
  }
}

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
void WriteIOEngineBreakdownCSV(const std::string& path, const char* phase,
                               double duration_sec, uint64_t user_ops,
                               uint64_t user_bytes,
                               const NoFIOEngineBreakdownStats& stats,
                               bool append) {
  if (path.empty()) {
    return;
  }
  std::ofstream out(
      path, append ? std::ios::app : (std::ios::out | std::ios::trunc));
  if (!out) {
    throw std::runtime_error("Cannot open NoFDB ioengine export file: " + path);
  }
  if (!append) {
    out << "phase,duration_sec,user_ops,user_bytes,direction,source,"
        << "submitted_ops,submitted_bytes,completed_ops,completed_bytes,"
        << "failed_ops\n";
  }
  out << std::setprecision(12);
  for (size_t direction = 0;
       direction < NoFIOEngineBreakdownStats::kDirectionCount; ++direction) {
    const char* direction_name = direction == 0 ? "write" : "read";
    for (size_t source = 0; source < NoFIOEngineBreakdownStats::kSourceCount;
         ++source) {
      const auto source_enum = static_cast<NoFIOEngineSource>(source);
      const NoFIOEngineCounter& counter = stats.counters[direction][source];
      out << phase << ',' << duration_sec << ',' << user_ops << ','
          << user_bytes << ',' << direction_name << ','
          << NoFIOEngineSourceName(source_enum) << ','
          << counter.submitted_ops << ',' << counter.submitted_bytes << ','
          << counter.completed_ops << ',' << counter.completed_bytes << ','
          << counter.failed_ops << '\n';
    }
  }
}
#endif

void WriteNoFDBRecoveryOpenTSV(const std::string& path,
                               const utils::Properties& props,
                               const ycsbc::LocalOwnerNoFDB& db) {
  if (path.empty()) {
    return;
  }
  const std::filesystem::path output_path(path);
  if (!output_path.parent_path().empty()) {
    std::filesystem::create_directories(output_path.parent_path());
  }
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("Cannot open NoFDB recovery open export file: " +
                             path);
  }
  const ROCKSDB_NAMESPACE::NoFDBRecoveryOpenStats stats =
      db.GetRecoveryOpenStats();
  out << "dbname\trecordcount\tfieldlength\tfieldcount\tforce_fresh\t"
      << "open_wall_us\topen_total_us\tinit_nof_us\tinit_db_us\t"
      << "wal_buffer_init_us\tfresh_reset_us\t"
      << "version_manifest_recover_us\tmanifest_recover_us\t"
      << "runtime_index_rebuild_foreground_us\t"
      << "runtime_index_rebuild_submit_us\t"
      << "runtime_index_rebuild_background_us\t"
      << "runtime_index_rebuild_count\t"
      << "runtime_index_rebuild_requested\t"
      << "runtime_index_rebuild_done\t"
      << "wal_replay_us\tbackground_flow_us\t"
      << "recover_total_us\n";
  out << props.GetProperty("dbname", "nofdb_local_owner") << '\t'
      << props.GetProperty("recordcount", "") << '\t'
      << props.GetProperty("fieldlength", "") << '\t'
      << props.GetProperty("fieldcount", "") << '\t'
      << (stats.force_fresh ? "true" : "false") << '\t'
      << db.OpenWallMicros() << '\t'
      << stats.open_total_us << '\t'
      << stats.init_nof_us << '\t'
      << stats.init_db_us << '\t'
      << stats.wal_buffer_init_us << '\t'
      << stats.fresh_reset_us << '\t'
      << stats.version_manifest_recover_us << '\t'
      << stats.manifest_recover_us << '\t'
      << stats.runtime_index_rebuild_foreground_us << '\t'
      << stats.runtime_index_rebuild_submit_us << '\t'
      << stats.runtime_index_rebuild_background_us << '\t'
      << stats.runtime_index_rebuild_count << '\t'
      << (stats.runtime_index_rebuild_requested ? "true" : "false") << '\t'
      << (stats.runtime_index_rebuild_done ? "true" : "false") << '\t'
      << stats.wal_replay_us << '\t'
      << stats.background_flow_us << '\t'
      << stats.recover_total_us << '\n';
}

bool HasUnsupportedScanWorkload(const utils::Properties& props) {
  const double scan = std::stod(props.GetProperty(
      ycsbc::CoreWorkload::SCAN_PROPORTION_PROPERTY,
      ycsbc::CoreWorkload::SCAN_PROPORTION_DEFAULT));
  return scan > 0.0;
}

struct Eval09BatchPhase {
  std::string workload;
  std::string phase;
  std::string profile;
  std::string export_file;
  std::string ioengine_file;
};

std::vector<std::string> SplitTabLine(const std::string& line) {
  std::vector<std::string> fields;
  std::stringstream ss(line);
  std::string field;
  while (std::getline(ss, field, '\t')) {
    fields.push_back(field);
  }
  return fields;
}

std::vector<Eval09BatchPhase> LoadEval09BatchManifest(
    const std::string& path) {
  std::ifstream input(path);
  if (!input) {
    throw std::runtime_error("Cannot open Eval09 batch manifest: " + path);
  }
  std::vector<Eval09BatchPhase> phases;
  std::string line;
  while (std::getline(input, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::vector<std::string> fields = SplitTabLine(line);
    if (fields.size() != 5) {
      throw std::runtime_error("Invalid Eval09 batch manifest line: " + line);
    }
    Eval09BatchPhase phase;
    phase.workload = fields[0];
    phase.phase = fields[1];
    phase.profile = fields[2];
    phase.export_file = fields[3];
    phase.ioengine_file = fields[4];
    phases.push_back(std::move(phase));
  }
  if (phases.empty()) {
    throw std::runtime_error("Eval09 batch manifest is empty: " + path);
  }
  return phases;
}

utils::Properties LoadPhaseProperties(const utils::Properties& base,
                                      const std::string& profile_path) {
  utils::Properties props = base;
  std::ifstream input(profile_path);
  if (!input) {
    throw std::runtime_error("Cannot open phase profile: " + profile_path);
  }
  try {
    props.Load(input);
  } catch (const std::string& message) {
    throw std::runtime_error(message);
  }
  input.close();
  return props;
}

std::unique_ptr<ycsbc::CoreWorkload> NewWorkload(
    const utils::Properties& props, int num_threads, bool* twitter_trace) {
  const bool is_twitter = TwitterTraceMode(props);
  if (twitter_trace != nullptr) {
    *twitter_trace = is_twitter;
  }
  std::unique_ptr<ycsbc::CoreWorkload> workload;
  if (is_twitter) {
    workload.reset(
        new ycsbc::TwitterTraceWorkload(static_cast<size_t>(num_threads)));
  } else {
    workload.reset(new ycsbc::CoreWorkload());
  }
  workload->Init(props);
  return workload;
}

void OpenOutputFile(const std::string& path,
                    std::unique_ptr<std::ofstream>* file_out,
                    std::ostream** out) {
  file_out->reset(new std::ofstream(path));
  if (!**file_out) {
    throw std::runtime_error("Cannot open export file: " + path);
  }
  *out = file_out->get();
}

size_t RunEval09LoadPhase(ycsbc::LocalOwnerNoFDB* db,
                          const utils::Properties& props,
                          const std::string& file_name, int num_threads,
                          size_t iodepth,
                          const std::string& export_file,
                          const std::string& ioengine_file) {
  bool twitter_trace = false;
  std::unique_ptr<ycsbc::CoreWorkload> workload_storage =
      NewWorkload(props, num_threads, &twitter_trace);
  ycsbc::CoreWorkload* workload = workload_storage.get();
  const size_t record_count =
      twitter_trace
          ? TwitterWorkload(workload)->GetRecordCount()
          : std::stoull(
                props.GetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY));
  const size_t load_seconds =
      std::stoull(props.GetProperty("load_seconds", "0"));
  const bool use_deadline = load_seconds > 0;
  const auto deadline = Clock::now() + std::chrono::seconds(load_seconds);
  const uint64_t field_length =
      std::stoull(props.GetProperty("fieldlength",
                                    ycsbc::CoreWorkload::FIELD_LENGTH_DEFAULT));
  const uint64_t field_count =
      std::stoull(props.GetProperty("fieldcount",
                                    ycsbc::CoreWorkload::FIELD_COUNT_DEFAULT));

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
  db->GetIOEngineBreakdownStatsForExport(true);
#endif

  std::vector<std::future<size_t>> futures;
  std::vector<std::shared_ptr<Histogram>> hists;
  futures.reserve(num_threads);
  hists.reserve(num_threads);
  utils::Timer timer;
  size_t completed = 0;
  for (int i = 0; i < num_threads; ++i) {
    auto hist = std::make_shared<Histogram>();
    hist->Clear();
    hists.push_back(hist);
    const size_t per_thread_ops =
        record_count / num_threads +
        (static_cast<size_t>(i) < record_count % num_threads ? 1 : 0);
    futures.emplace_back(std::async(
        std::launch::async, DelegateAsyncLoad, db, workload, per_thread_ops,
        deadline, use_deadline, iodepth, hist, static_cast<size_t>(i),
        twitter_trace));
  }
  bool failed = false;
  std::string error;
  for (auto& future : futures) {
    try {
      completed += future.get();
    } catch (const std::exception& e) {
      failed = true;
      if (error.empty()) {
        error = e.what();
      }
    }
  }
  if (failed) {
    throw std::runtime_error(error);
  }
  const double duration_ms = timer.GetDurationMs();
  for (size_t i = 1; i < hists.size(); ++i) {
    hists[0]->Merge(*hists[i]);
  }

  std::unique_ptr<std::ofstream> file_out;
  std::ostream* out = &std::cout;
  OpenOutputFile(export_file, &file_out, &out);
  WriteSummary(*out, props, file_name, num_threads, completed, duration_ms,
               *hists[0], load_seconds, iodepth);
  out->flush();
  file_out->close();

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
  WriteIOEngineBreakdownCSV(
      ioengine_file, "load", duration_ms / 1000.0, completed,
      completed * field_length * field_count,
      db->GetIOEngineBreakdownStatsForExport(true), false);
#endif
  return completed;
}

void RunEval09RunPhase(ycsbc::LocalOwnerNoFDB* db,
                       const utils::Properties& input_props,
                       const std::string& file_name, int num_threads,
                       size_t iodepth, size_t loaded_records,
                       const std::string& export_file,
                       const std::string& ioengine_file) {
  utils::Properties props = input_props;
  props.SetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY,
                    std::to_string(loaded_records));
  if (HasUnsupportedScanWorkload(props)) {
    throw std::runtime_error("ycsb_nofdb_local_owner does not support SCAN");
  }
  bool twitter_trace = false;
  std::unique_ptr<ycsbc::CoreWorkload> workload_storage =
      NewWorkload(props, num_threads, &twitter_trace);
  ycsbc::CoreWorkload* workload = workload_storage.get();
  if (twitter_trace) {
    TwitterWorkload(workload)->ResetIterator();
  }
  const size_t operation_count =
      twitter_trace
          ? TwitterWorkload(workload)->GetOperationCount()
          : std::stoull(
                props.GetProperty(ycsbc::CoreWorkload::OPERATION_COUNT_PROPERTY,
                                  std::to_string(loaded_records)));
  const size_t runtime_seconds =
      std::stoull(props.GetProperty("runtime_seconds", "0"));
  const bool use_deadline = runtime_seconds > 0;
  const auto deadline = Clock::now() + std::chrono::seconds(runtime_seconds);
  const uint64_t field_length =
      std::stoull(props.GetProperty("fieldlength",
                                    ycsbc::CoreWorkload::FIELD_LENGTH_DEFAULT));
  const uint64_t field_count =
      std::stoull(props.GetProperty("fieldcount",
                                    ycsbc::CoreWorkload::FIELD_COUNT_DEFAULT));

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
  db->GetIOEngineBreakdownStatsForExport(true);
#endif

  std::vector<std::future<AsyncRunResult>> futures;
  std::vector<std::shared_ptr<Histogram>> read_hists;
  std::vector<std::shared_ptr<Histogram>> update_hists;
  futures.reserve(num_threads);
  read_hists.reserve(num_threads);
  update_hists.reserve(num_threads);
  utils::Timer timer;
  for (int i = 0; i < num_threads; ++i) {
    auto read_hist = std::make_shared<Histogram>();
    read_hist->Clear();
    read_hists.push_back(read_hist);
    auto update_hist = std::make_shared<Histogram>();
    update_hist->Clear();
    update_hists.push_back(update_hist);
    const size_t per_thread_ops =
        operation_count / num_threads +
        (static_cast<size_t>(i) < operation_count % num_threads ? 1 : 0);
    futures.emplace_back(std::async(
        std::launch::async, DelegateAsyncRun, db, workload, per_thread_ops,
        deadline, use_deadline, iodepth, read_hist, update_hist,
        static_cast<size_t>(i), twitter_trace));
  }

  AsyncRunResult result;
  bool failed = false;
  std::string error;
  for (auto& future : futures) {
    try {
      AsyncRunResult partial = future.get();
      result.completed += partial.completed;
      result.reads += partial.reads;
      result.updates += partial.updates;
      result.inserts += partial.inserts;
      result.read_modify_writes += partial.read_modify_writes;
      result.read_notfound += partial.read_notfound;
    } catch (const std::exception& e) {
      failed = true;
      if (error.empty()) {
        error = e.what();
      }
    }
  }
  if (failed) {
    throw std::runtime_error(error);
  }
  const double duration_ms = timer.GetDurationMs();
  for (size_t i = 1; i < read_hists.size(); ++i) {
    read_hists[0]->Merge(*read_hists[i]);
    update_hists[0]->Merge(*update_hists[i]);
  }

  std::unique_ptr<std::ofstream> file_out;
  std::ostream* out = &std::cout;
  OpenOutputFile(export_file, &file_out, &out);
  if (result.updates + result.inserts + result.read_modify_writes == 0) {
    AsyncReadResult read_result;
    read_result.completed = result.reads;
    read_result.notfound = result.read_notfound;
    WriteReadSummary(*out, props, file_name, num_threads, read_result,
                     duration_ms, *read_hists[0], runtime_seconds, iodepth,
                     db->GetReadStats());
  } else {
    WriteRunSummary(*out, props, file_name, num_threads, result, duration_ms,
                    *read_hists[0], *update_hists[0], runtime_seconds,
                    iodepth, db->GetReadStats());
  }
  out->flush();
  file_out->close();

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
  WriteIOEngineBreakdownCSV(
      ioengine_file, "run", duration_ms / 1000.0, result.completed,
      result.completed * field_length * field_count,
      db->GetIOEngineBreakdownStatsForExport(true), false);
#endif
}

}  // namespace

int main(int argc, const char* argv[]) {
  utils::Properties props;
  const std::string file_name = ParseCommandLine(argc, argv, &props);
  g_eval09_trace_recorder = BuildEval09TraceRecorder(props);

  const std::string dbname =
      props.GetProperty("dbname", "nofdb_local_owner");
  if (dbname != "nofdb_local_owner") {
    std::cerr << "ycsb_nofdb_local_owner only supports -db nofdb_local_owner"
              << std::endl;
    return EXIT_FAILURE;
  }

  const int num_threads = std::stoi(props.GetProperty("threadcount", "1"));
  const size_t iodepth =
      std::stoull(props.GetProperty("async_iodepth", "1"));
  if (num_threads <= 0 || iodepth == 0) {
    std::cerr << "threads and async_iodepth must be positive" << std::endl;
    return EXIT_FAILURE;
  }
  if (std::stoull(props.GetProperty("fieldcount",
                                    ycsbc::CoreWorkload::FIELD_COUNT_DEFAULT)) !=
      1) {
    std::cerr << "ycsb_nofdb_local_owner currently requires -fieldcount 1"
              << std::endl;
    return EXIT_FAILURE;
  }

  const bool load_only = ParseBool(props.GetProperty("load_only", "true"));
  const bool skip_load = ParseBool(props.GetProperty("skip_load", "false"));
  const bool twitter_trace = TwitterTraceMode(props);
  if (skip_load && load_only) {
    std::cerr << "skip_load=true is incompatible with load_only=true"
              << std::endl;
    return EXIT_FAILURE;
  }
  if (!load_only && HasUnsupportedScanWorkload(props)) {
    std::cerr << "ycsb_nofdb_local_owner does not support scan workloads"
              << std::endl;
    return EXIT_FAILURE;
  }

  std::unique_ptr<ycsbc::CoreWorkload> workload_storage;
  if (twitter_trace) {
    workload_storage.reset(
        new ycsbc::TwitterTraceWorkload(static_cast<size_t>(num_threads)));
  } else {
    workload_storage.reset(new ycsbc::CoreWorkload());
  }
  ycsbc::CoreWorkload* workload = workload_storage.get();
  workload->Init(props);

  const std::string default_db_path = "/tmp/nofdb_local_owner_ycsb";
  const std::string db_path =
      props.GetProperty("nofdb_db_path",
                        props.GetProperty("rocksdb_path",
                                          props.GetProperty("db_path",
                                                            default_db_path)));
  const uint64_t default_wal_buffer_size =
      ROCKSDB_NAMESPACE::NoFDBConfig::blocks_foreach_wal *
      ROCKSDB_NAMESPACE::NoFDBConfig::wal_block_size;
  const uint64_t wal_buffer_size =
      std::stoull(props.GetProperty("wal_buffer_size",
                                    std::to_string(default_wal_buffer_size)));
  const uint64_t nofdb_thread_num =
      std::stoull(props.GetProperty("nofdb_thread_num",
                                    props.GetProperty("threadcount", "1")));
  const uint64_t nofdb_memtable_target_size_bytes =
      std::stoull(props.GetProperty("nofdb_memtable_target_size_bytes", "0"));
  const uint64_t whoami = std::stoull(props.GetProperty("nofdb_whoami", "0"));
  const bool nofdb_force_fresh =
      ParseBool(props.GetProperty("nofdb_force_fresh", "false"));
  const bool sync_writes =
      ParseBool(props.GetProperty("rocksdb_sync",
                                  props.GetProperty("sync", "false")));
  const std::vector<int> owner_core_ids =
      ParseCoreIds(props.GetProperty("nofdb_owner_core_ids", ""));
  const bool require_owner_affinity = ParseBool(
      props.GetProperty("nofdb_require_owner_affinity", "false"));
  props.SetProperty("nofdb_backend", "local_owner_runtime");

  if (!g_quiet) {
    std::cout << "dbname: " << dbname << '\n'
              << "nofdb_backend: local_owner_runtime\n"
              << "threads: " << num_threads << '\n'
              << "async_iodepth: " << iodepth << '\n'
              << "nofdb_thread_num: " << nofdb_thread_num << '\n'
              << "nofdb_memtable_target_size_bytes: "
              << nofdb_memtable_target_size_bytes << '\n'
              << "wal_buffer_size: " << wal_buffer_size << '\n'
              << "nofdb_force_fresh: " << nofdb_force_fresh << '\n'
              << "sync_writes: " << sync_writes << '\n'
              << "twitter_trace: " << twitter_trace << '\n'
              << "skip_load: " << skip_load << '\n'
              << "nofdb_owner_core_ids: " << JoinCoreIds(owner_core_ids)
              << '\n'
              << "nofdb_require_owner_affinity: "
              << require_owner_affinity << '\n'
              << "nofdb_db_path: " << db_path << std::endl;
  }

  ycsbc::LocalOwnerNoFDB db(db_path.c_str(), nofdb_thread_num,
                             wal_buffer_size, whoami, nofdb_force_fresh,
                             nofdb_memtable_target_size_bytes,
                             owner_core_ids, require_owner_affinity,
                             sync_writes);
  try {
    WriteNoFDBRecoveryOpenTSV(
        props.GetProperty("nofdb_recovery_open_export", ""), props, db);
  } catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return EXIT_FAILURE;
  }
  props.SetProperty("nofdb_routing_mode", db.RoutingModeName());
  props.SetProperty("nofdb_route_hash", db.RouteHashName());
  props.SetProperty("nofdb_owner_count", std::to_string(db.OwnerCount()));
  props.SetProperty("nofdb_owner_core_ids", JoinCoreIds(db.OwnerCoreIds()));
  if (!g_quiet) {
    std::cout << "nofdb_routing_mode: " << db.RoutingModeName() << '\n'
              << "nofdb_route_hash: " << db.RouteHashName() << '\n'
              << "nofdb_owner_count: " << db.OwnerCount() << std::endl;
  }

  const std::string eval09_batch_manifest =
      props.GetProperty("eval09_batch_manifest", "");
  if (!eval09_batch_manifest.empty()) {
    try {
      const std::vector<Eval09BatchPhase> phases =
          LoadEval09BatchManifest(eval09_batch_manifest);
      size_t loaded_records = 0;
      for (const Eval09BatchPhase& phase : phases) {
        utils::Properties phase_props = LoadPhaseProperties(props, phase.profile);
        if (g_eval09_trace_recorder) {
          g_eval09_trace_recorder->ResetForPhase(
              phase.phase == "load" ? "load" : "run");
        }
        phase_props.SetProperty("nofdb_routing_mode", db.RoutingModeName());
        phase_props.SetProperty("nofdb_route_hash", db.RouteHashName());
        phase_props.SetProperty("nofdb_owner_count",
                                std::to_string(db.OwnerCount()));
        phase_props.SetProperty("nofdb_owner_core_ids",
                                JoinCoreIds(db.OwnerCoreIds()));
        if (phase.phase == "load") {
          loaded_records =
              RunEval09LoadPhase(&db, phase_props, phase.profile, num_threads,
                                  iodepth, phase.export_file,
                                  phase.ioengine_file);
          if (g_eval09_trace_recorder) {
            g_eval09_trace_recorder->Export("load");
          }
        } else if (phase.phase == "run") {
          if (loaded_records == 0) {
            throw std::runtime_error(
                "Eval09 batch run phase appears before successful load");
          }
          RunEval09RunPhase(&db, phase_props, phase.profile, num_threads,
                            iodepth, loaded_records, phase.export_file,
                            phase.ioengine_file);
          if (g_eval09_trace_recorder) {
            g_eval09_trace_recorder->Export("run");
          }
        } else {
          throw std::runtime_error("unknown Eval09 batch phase: " +
                                   phase.phase);
        }
      }
    } catch (const std::exception& e) {
      std::cerr << e.what() << std::endl;
      return EXIT_FAILURE;
    }
#ifdef NOFDB_LOCAL_PROCESS_PROFILE
    const auto write_stats = db.GetWriteByteStatsForExport();
    std::cerr << "Client Write Bytes: " << write_stats.client_write_bytes
              << std::endl;
    std::cerr << "Wal Write Bytes: " << write_stats.wal_write_bytes
              << std::endl;
    std::cerr << "Flush Write Bytes: " << write_stats.flush_write_bytes
              << std::endl;
    std::cerr << "Compaction Write Bytes: "
              << write_stats.compaction_write_bytes << std::endl;
    std::cerr << "All Disk Write Bytes: " << write_stats.all_disk_write_bytes
              << std::endl;
    if (write_stats.client_write_bytes != 0) {
      std::cerr << "Write Amplification: " << std::setprecision(8)
                << write_stats.WriteAmplification() << std::endl;
    } else {
      std::cerr << "Write Amplification: nullptr" << std::endl;
    }
    std::cout.flush();
    std::cerr.flush();
    if (EnvBool("YCSB_NOFDB_LOCAL_OWNER_GRACEFUL_EXIT", false)) {
      return EXIT_SUCCESS;
    }
    std::_Exit(EXIT_SUCCESS);
#else
    return EXIT_SUCCESS;
#endif
  }

  const uint64_t field_length =
      std::stoull(props.GetProperty("fieldlength",
                                    ycsbc::CoreWorkload::FIELD_LENGTH_DEFAULT));
  const uint64_t field_count =
      std::stoull(props.GetProperty("fieldcount",
                                    ycsbc::CoreWorkload::FIELD_COUNT_DEFAULT));
  const uint64_t user_bytes_per_op = field_length * field_count;

  const size_t record_count =
      twitter_trace
          ? TwitterWorkload(workload)->GetRecordCount()
          : std::stoull(
                props.GetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY));
  const size_t load_seconds =
      std::stoull(props.GetProperty("load_seconds", "0"));
  const bool use_deadline = load_seconds > 0;
  const auto deadline = Clock::now() + std::chrono::seconds(load_seconds);

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
  db.GetIOEngineBreakdownStatsForExport(true);
#endif

  std::vector<std::future<size_t>> futures;
  std::vector<std::shared_ptr<Histogram>> hists;
  futures.reserve(num_threads);
  hists.reserve(num_threads);

  utils::Timer timer;
  size_t completed = record_count;
  double duration_ms = 0.0;

  if (!skip_load) {
    timer.Reset();
    completed = 0;
    for (int i = 0; i < num_threads; ++i) {
      auto hist = std::make_shared<Histogram>();
      hist->Clear();
      hists.push_back(hist);
      const size_t per_thread_ops = record_count / num_threads +
                                    (static_cast<size_t>(i) <
                                             record_count % num_threads
                                         ? 1
                                         : 0);
      futures.emplace_back(std::async(
          std::launch::async, DelegateAsyncLoad, &db, workload, per_thread_ops,
          deadline, use_deadline, iodepth, hist, static_cast<size_t>(i),
          twitter_trace));
    }

    bool load_failed = false;
    std::string load_error;
    for (auto& future : futures) {
      assert(future.valid());
      try {
        completed += future.get();
      } catch (const std::exception& e) {
        load_failed = true;
        if (load_error.empty()) {
          load_error = e.what();
        }
      }
    }
    if (load_failed) {
      std::cerr << load_error << std::endl;
      return EXIT_FAILURE;
    }
    duration_ms = timer.GetDurationMs();

    for (size_t i = 1; i < hists.size(); ++i) {
      hists[0]->Merge(*hists[i]);
    }
  }

  std::unique_ptr<std::ofstream> file_out;
  std::ostream* out = &std::cout;
  if (!g_export_file.empty()) {
    file_out.reset(new std::ofstream(g_export_file));
    if (!*file_out) {
      std::cerr << "Cannot open export file: " << g_export_file << std::endl;
      return EXIT_FAILURE;
    }
    out = file_out.get();
  }
  if (!skip_load) {
    WriteSummary(*out, props, file_name, num_threads, completed, duration_ms,
                 *hists[0], load_seconds, iodepth);
  }

#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
  if (!skip_load) {
    WriteIOEngineBreakdownCSV(
        g_ioengine_export_file, "load", duration_ms / 1000.0, completed,
        completed * user_bytes_per_op,
        db.GetIOEngineBreakdownStatsForExport(true), false);
  }
#endif
  if (!skip_load && g_eval09_trace_recorder) {
    g_eval09_trace_recorder->Export("load");
  }

  if (!load_only) {
    if (completed == 0) {
      std::cerr << "No records loaded; cannot run transactions" << std::endl;
      return EXIT_FAILURE;
    }
    utils::Properties run_props = props;
    run_props.SetProperty(ycsbc::CoreWorkload::RECORD_COUNT_PROPERTY,
                          std::to_string(completed));
    std::unique_ptr<ycsbc::CoreWorkload> run_workload_storage;
    if (twitter_trace) {
      run_workload_storage.reset(
          new ycsbc::TwitterTraceWorkload(static_cast<size_t>(num_threads)));
    } else {
      run_workload_storage.reset(new ycsbc::CoreWorkload());
    }
    ycsbc::CoreWorkload* run_workload = run_workload_storage.get();
    run_workload->Init(run_props);
    if (twitter_trace) {
      TwitterWorkload(run_workload)->ResetIterator();
    }
    if (g_eval09_trace_recorder) {
      g_eval09_trace_recorder->ResetForPhase("run");
    }

    const size_t operation_count =
        twitter_trace
            ? TwitterWorkload(run_workload)->GetOperationCount()
            : std::stoull(
                  props.GetProperty(ycsbc::CoreWorkload::OPERATION_COUNT_PROPERTY,
                                    std::to_string(record_count)));
    const size_t runtime_seconds =
        std::stoull(props.GetProperty("runtime_seconds", "0"));
    const bool use_run_deadline = runtime_seconds > 0;
    const auto run_deadline =
        Clock::now() + std::chrono::seconds(runtime_seconds);

    std::vector<std::future<AsyncRunResult>> read_futures;
    std::vector<std::shared_ptr<Histogram>> read_hists;
    std::vector<std::shared_ptr<Histogram>> update_hists;
    read_futures.reserve(num_threads);
    read_hists.reserve(num_threads);
    update_hists.reserve(num_threads);

    timer.Reset();
    for (int i = 0; i < num_threads; ++i) {
      auto read_hist = std::make_shared<Histogram>();
      read_hist->Clear();
      read_hists.push_back(read_hist);
      auto update_hist = std::make_shared<Histogram>();
      update_hist->Clear();
      update_hists.push_back(update_hist);
      const size_t per_thread_ops =
          operation_count / num_threads +
          (static_cast<size_t>(i) < operation_count % num_threads ? 1 : 0);
      read_futures.emplace_back(std::async(
          std::launch::async, DelegateAsyncRun, &db, run_workload,
          per_thread_ops, run_deadline, use_run_deadline, iodepth, read_hist,
          update_hist, static_cast<size_t>(i), twitter_trace));
    }

    AsyncRunResult run_result;
    bool read_failed = false;
    std::string read_error;
    for (auto& future : read_futures) {
      assert(future.valid());
      try {
        AsyncRunResult partial = future.get();
        run_result.completed += partial.completed;
        run_result.reads += partial.reads;
        run_result.updates += partial.updates;
        run_result.inserts += partial.inserts;
        run_result.read_modify_writes += partial.read_modify_writes;
        run_result.read_notfound += partial.read_notfound;
      } catch (const std::exception& e) {
        read_failed = true;
        if (read_error.empty()) {
          read_error = e.what();
        }
      }
    }
    if (read_failed) {
      std::cerr << read_error << std::endl;
      return EXIT_FAILURE;
    }
    const double read_duration_ms = timer.GetDurationMs();
    for (size_t i = 1; i < read_hists.size(); ++i) {
      read_hists[0]->Merge(*read_hists[i]);
      update_hists[0]->Merge(*update_hists[i]);
    }
    if (run_result.updates + run_result.inserts +
            run_result.read_modify_writes ==
        0) {
      AsyncReadResult read_result;
      read_result.completed = run_result.reads;
      read_result.notfound = run_result.read_notfound;
      WriteReadSummary(*out, props, file_name, num_threads, read_result,
                       read_duration_ms, *read_hists[0], runtime_seconds,
                       iodepth, db.GetReadStats());
    } else {
      WriteRunSummary(*out, props, file_name, num_threads, run_result,
                      read_duration_ms, *read_hists[0], *update_hists[0],
                      runtime_seconds, iodepth, db.GetReadStats());
    }
#ifdef NOFDB_IO_ENGINE_BREAKDOWN_STATS
    WriteIOEngineBreakdownCSV(
        g_ioengine_export_file, "run", read_duration_ms / 1000.0,
        run_result.completed, run_result.completed * user_bytes_per_op,
        db.GetIOEngineBreakdownStatsForExport(true), !skip_load);
#endif
    if (g_eval09_trace_recorder) {
      g_eval09_trace_recorder->Export("run");
    }
  }

  out->flush();
  if (file_out) {
    file_out->close();
  }

#ifdef NOFDB_LOCAL_PROCESS_PROFILE
  const auto write_stats = db.GetWriteByteStatsForExport();
  std::cerr << "Client Write Bytes: " << write_stats.client_write_bytes
            << std::endl;
  std::cerr << "Wal Write Bytes: " << write_stats.wal_write_bytes
            << std::endl;
  std::cerr << "Flush Write Bytes: " << write_stats.flush_write_bytes
            << std::endl;
  std::cerr << "Compaction Write Bytes: "
            << write_stats.compaction_write_bytes << std::endl;
  std::cerr << "All Disk Write Bytes: " << write_stats.all_disk_write_bytes
            << std::endl;
  if (write_stats.client_write_bytes != 0) {
    std::cerr << "Write Amplification: " << std::setprecision(8)
              << write_stats.WriteAmplification() << std::endl;
  } else {
    std::cerr << "Write Amplification: nullptr" << std::endl;
  }
  std::cout.flush();
  std::cerr.flush();
  if (EnvBool("YCSB_NOFDB_LOCAL_OWNER_GRACEFUL_EXIT", false)) {
    return EXIT_SUCCESS;
  }
  std::_Exit(EXIT_SUCCESS);
#else
  return EXIT_SUCCESS;
#endif
}
