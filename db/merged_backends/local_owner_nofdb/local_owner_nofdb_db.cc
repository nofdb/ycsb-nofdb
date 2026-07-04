#include "db/merged_backends/local_owner_nofdb/local_owner_nofdb_db.h"

#ifdef YCSB_NOFDB_LOCAL_OWNER

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <utility>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <cstring>
#endif

namespace ycsbc {

namespace {

ROCKSDB_NAMESPACE::Status InvalidTicket(const char* message) {
  return ROCKSDB_NAMESPACE::Status::InvalidArgument(message);
}

uint64_t ElapsedMicros(std::chrono::steady_clock::time_point start,
                       std::chrono::steady_clock::time_point end) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(end - start)
          .count());
}

}  // namespace

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::LocalOwnerRequest::ResetForPut(
    uint64_t owner, const std::string* request_key,
    const std::string* request_value, bool enable_trace) {
  if (request_key == nullptr || request_value == nullptr) {
    return InvalidTicket("invalid local owner put request storage");
  }
  uint8_t expected = kEmpty;
  if (!state.compare_exchange_strong(expected, kEnqueued,
                                     std::memory_order_acq_rel,
                                     std::memory_order_acquire)) {
    return InvalidTicket("local owner put ticket is active");
  }
  op = Op::kPut;
  owner_id = owner;
  key = request_key;
  value = request_value;
  read_value = nullptr;
  trace_enabled = enable_trace;
  completed_write_trace.Reset();
  completed_read_trace.Reset();
  status = ROCKSDB_NAMESPACE::Status::OK();
  return status;
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::LocalOwnerRequest::ResetForDelete(
    uint64_t owner, const std::string* request_key, bool enable_trace) {
  if (request_key == nullptr) {
    return InvalidTicket("invalid local owner delete request storage");
  }
  uint8_t expected = kEmpty;
  if (!state.compare_exchange_strong(expected, kEnqueued,
                                     std::memory_order_acq_rel,
                                     std::memory_order_acquire)) {
    return InvalidTicket("local owner delete ticket is active");
  }
  op = Op::kDelete;
  owner_id = owner;
  key = request_key;
  value = nullptr;
  read_value = nullptr;
  trace_enabled = enable_trace;
  completed_write_trace.Reset();
  completed_read_trace.Reset();
  status = ROCKSDB_NAMESPACE::Status::OK();
  return status;
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::LocalOwnerRequest::ResetForGet(
    uint64_t owner, const std::string* request_key, std::string* result_value,
    bool enable_trace) {
  if (request_key == nullptr || result_value == nullptr) {
    return InvalidTicket("invalid local owner get request storage");
  }
  uint8_t expected = kEmpty;
  if (!state.compare_exchange_strong(expected, kEnqueued,
                                     std::memory_order_acq_rel,
                                     std::memory_order_acquire)) {
    return InvalidTicket("local owner get ticket is active");
  }
  op = Op::kGet;
  owner_id = owner;
  key = request_key;
  value = nullptr;
  read_value = result_value;
  trace_enabled = enable_trace;
  completed_write_trace.Reset();
  completed_read_trace.Reset();
  status = ROCKSDB_NAMESPACE::Status::OK();
  return status;
}

void LocalOwnerNoFDB::LocalOwnerRequest::MarkSubmitted() {
  state.store(kSubmitted, std::memory_order_release);
}

void LocalOwnerNoFDB::LocalOwnerRequest::CaptureCompletedTrace() {
  completed_write_trace.Reset();
  completed_read_trace.Reset();
  if (!trace_enabled) {
    return;
  }
  switch (op) {
    case Op::kPut:
    case Op::kDelete:
      completed_write_trace = runtime.write_trace();
      break;
    case Op::kGet:
      completed_read_trace = runtime.read_trace();
      break;
  }
}

void LocalOwnerNoFDB::LocalOwnerRequest::Complete(
    const ROCKSDB_NAMESPACE::Status& complete_status) {
  status = complete_status;
  state.store(kCompleted, std::memory_order_release);
}

void LocalOwnerNoFDB::LocalOwnerRequest::ReapCompleted() {
  if (state.load(std::memory_order_acquire) != kCompleted) {
    return;
  }
  op = Op::kPut;
  owner_id = 0;
  key = nullptr;
  value = nullptr;
  read_value = nullptr;
  trace_enabled = false;
  completed_write_trace.Reset();
  completed_read_trace.Reset();
  status = ROCKSDB_NAMESPACE::Status::OK();
  state.store(kEmpty, std::memory_order_release);
}

uint64_t LocalOwnerNoFDB::StableHash(const std::string& key) {
  uint64_t hash = 1469598103934665603ull;
  for (unsigned char ch : key) {
    hash ^= static_cast<uint64_t>(ch);
    hash *= 1099511628211ull;
  }
  return hash;
}

LocalOwnerNoFDB::LocalOwnerNoFDB(
    const char* db_path, uint64_t owner_count, uint64_t wal_buffer_size,
    uint64_t whoami, bool force_fresh, uint64_t memtable_target_size_bytes,
    std::vector<int> owner_core_ids, bool require_owner_affinity,
    bool sync_writes)
    : owner_count_(owner_count),
      owner_core_ids_(std::move(owner_core_ids)),
      require_owner_affinity_(require_owner_affinity),
      sync_writes_(sync_writes) {
  if (owner_count_ == 0) {
    std::cerr << "NoFDB local owner count must be positive" << std::endl;
    std::exit(EXIT_FAILURE);
  }
  if (require_owner_affinity_ && owner_core_ids_.size() < owner_count_) {
    std::cerr << "NoFDB local owner affinity is required, but fewer core ids "
              << "than owners were provided" << std::endl;
    std::exit(EXIT_FAILURE);
  }

  std::filesystem::create_directories(db_path);

  ROCKSDB_NAMESPACE::DBOptions db_options;
  db_options.create_if_missing = true;
  db_options.use_nofdb_impl = true;
  db_options.nofdb_thread_num = owner_count_;
  db_options.wal_buffer_size = wal_buffer_size;
  db_options.whoami = static_cast<uint8_t>(whoami);
  db_options.whoami_of_current_process = whoami;
  db_options.is_degraded_service = false;
  db_options.nofdb_force_fresh = force_fresh;

  ROCKSDB_NAMESPACE::ColumnFamilyOptions cf_options;
  if (memtable_target_size_bytes != 0) {
    cf_options.write_buffer_size = memtable_target_size_bytes;
  }
  ROCKSDB_NAMESPACE::Options options(db_options, cf_options);
  const auto open_begin = std::chrono::steady_clock::now();
  ROCKSDB_NAMESPACE::Status open_status =
      ROCKSDB_NAMESPACE::DB::Open(options, db_path, &db_);
  db_open_wall_us_ =
      ElapsedMicros(open_begin, std::chrono::steady_clock::now());
  if (!open_status.ok()) {
    std::cerr << "Can't open local owner NoFDB: " << open_status.ToString()
              << std::endl;
    std::exit(EXIT_FAILURE);
  }

  nofdb_ = static_cast<ROCKSDB_NAMESPACE::NoFDBImpl*>(db_);
  if (nofdb_ == nullptr) {
    std::cerr << "Opened DB is not a NoFDBImpl; local owner NoFDB YCSB "
              << "requires rocksdb-nofdb with use_nofdb_impl=true"
              << std::endl;
    std::exit(EXIT_FAILURE);
  }

  owners_.reserve(owner_count_);
  for (uint64_t owner = 0; owner < owner_count_; ++owner) {
    owners_.emplace_back(new OwnerState(owner));
    if (owner < owner_core_ids_.size()) {
      owners_.back()->core_id = owner_core_ids_[owner];
    }
    owners_.back()->pending_admission.reserve(
        ROCKSDB_NAMESPACE::NoFDBConfig::foreground_queue_batch_max_records);
    owners_.back()->outstanding.reserve(
        ROCKSDB_NAMESPACE::NoFDBConfig::foreground_queue_capacity);
  }
  StartOwnerThreads();
}

LocalOwnerNoFDB::~LocalOwnerNoFDB() {
  StopOwnerThreads();
  delete db_;
}

uint64_t LocalOwnerNoFDB::RouteOwnerForKey(const std::string& key) const {
  return owner_count_ == 0 ? 0 : StableHash(key) % owner_count_;
}

const char* LocalOwnerNoFDB::RoutingModeName() const {
  return "key_hash_local_owner_runtime";
}

void LocalOwnerNoFDB::StartOwnerThreads() {
  for (auto& owner : owners_) {
    owner->thread = std::thread(&LocalOwnerNoFDB::OwnerLoop, this, owner.get());
    ApplyOwnerAffinity(owner.get());
  }
}

void LocalOwnerNoFDB::StopOwnerThreads() {
  for (auto& owner : owners_) {
    owner->stop.store(true, std::memory_order_release);
  }
  for (auto& owner : owners_) {
    if (owner->thread.joinable()) {
      owner->thread.join();
    }
  }
}

void LocalOwnerNoFDB::ApplyOwnerAffinity(OwnerState* owner) {
  if (owner == nullptr || owner->core_id < 0) {
    return;
  }
#if defined(__linux__)
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(owner->core_id, &set);
  const int rc =
      pthread_setaffinity_np(owner->thread.native_handle(), sizeof(set), &set);
  if (rc != 0) {
    std::cerr << "Failed to pin nofdb_local_owner " << owner->owner_id
              << " to core " << owner->core_id << ": " << std::strerror(rc)
              << std::endl;
    if (require_owner_affinity_) {
      std::exit(EXIT_FAILURE);
    }
  }
#else
  std::cerr << "Owner affinity requested for nofdb_local_owner "
            << owner->owner_id << " but this platform has no implementation"
            << std::endl;
  if (require_owner_affinity_) {
    std::exit(EXIT_FAILURE);
  }
#endif
}

void LocalOwnerNoFDB::CpuRelax() {
#if defined(__x86_64__) || defined(__i386__)
  __asm__ __volatile__("pause" ::: "memory");
#else
  std::this_thread::yield();
#endif
}

void LocalOwnerNoFDB::OwnerLoop(OwnerState* owner) {
  if (owner == nullptr) {
    return;
  }
#if defined(__linux__)
  pthread_setname_np(pthread_self(), "nof_local_owner");
#endif

  for (;;) {
    bool progress = false;
    progress = DrainIncoming(owner) || progress;
    progress = SubmitPending(owner) || progress;
    if (nofdb_->PollOwnerRuntime(owner->owner_id, 0) != 0) {
      progress = true;
    }
    progress = CompleteOutstanding(owner) || progress;

    if (owner->stop.load(std::memory_order_acquire) &&
        owner->pending_admission.empty() && owner->outstanding.empty()) {
      LocalOwnerRequest* request = nullptr;
      if (!owner->incoming.Dequeue(request)) {
        break;
      }
      if (request != nullptr) {
        owner->pending_admission.push_back(request);
      }
      progress = true;
    }

    if (!progress) {
      CpuRelax();
    }
  }
}

bool LocalOwnerNoFDB::DrainIncoming(OwnerState* owner) {
  bool progress = false;
  LocalOwnerRequest* request = nullptr;
  while (owner->incoming.Dequeue(request)) {
    if (request != nullptr) {
      owner->pending_admission.push_back(request);
    }
    progress = true;
  }
  return progress;
}

bool LocalOwnerNoFDB::SubmitPending(OwnerState* owner) {
  bool progress = false;
  std::vector<LocalOwnerRequest*> retry;
  retry.reserve(owner->pending_admission.size());

  for (LocalOwnerRequest* request : owner->pending_admission) {
    if (request == nullptr) {
      continue;
    }
    if (request->state.load(std::memory_order_acquire) !=
        LocalOwnerRequest::kEnqueued) {
      continue;
    }

    ROCKSDB_NAMESPACE::Status status;
    switch (request->op) {
      case LocalOwnerRequest::Op::kPut: {
        ROCKSDB_NAMESPACE::WriteOptions options;
        // The owner-runtime API is already asynchronous and reports completion
        // through NoFDBOwnerRuntimeTicket. It rejects RocksDB synchronous
        // WriteOptions because that would mix two different completion models.
        options.sync = false;
        request->runtime.EnableWriteTrace(request->trace_enabled);
        status = nofdb_->SubmitOwnerRuntimePut(
            options, ROCKSDB_NAMESPACE::Slice(*request->key),
            ROCKSDB_NAMESPACE::Slice(*request->value), request->owner_id,
            &request->runtime);
        break;
      }
      case LocalOwnerRequest::Op::kDelete: {
        ROCKSDB_NAMESPACE::WriteOptions options;
        options.sync = false;
        request->runtime.EnableWriteTrace(request->trace_enabled);
        status = nofdb_->SubmitOwnerRuntimeDelete(
            options, ROCKSDB_NAMESPACE::Slice(*request->key),
            request->owner_id, &request->runtime);
        break;
      }
      case LocalOwnerRequest::Op::kGet: {
        ROCKSDB_NAMESPACE::ReadOptions options;
        request->runtime.EnableReadTrace(request->trace_enabled);
        status = nofdb_->SubmitOwnerRuntimeGet(
            options, ROCKSDB_NAMESPACE::Slice(*request->key),
            request->owner_id, request->read_value, &request->runtime);
        break;
      }
    }

    if (status.IsBusy()) {
      retry.push_back(request);
      continue;
    }
    if (!status.ok()) {
      request->Complete(status);
      progress = true;
      continue;
    }
    request->MarkSubmitted();
    owner->outstanding.push_back(request);
    progress = true;
  }

  owner->pending_admission.swap(retry);
  return progress;
}

bool LocalOwnerNoFDB::CompleteOutstanding(OwnerState* owner) {
  bool progress = false;
  for (auto iter = owner->outstanding.begin();
       iter != owner->outstanding.end();) {
    LocalOwnerRequest* request = *iter;
    bool ready = false;
    ROCKSDB_NAMESPACE::Status status =
        nofdb_->CheckOwnerRuntime(&request->runtime, &ready);
    if (!status.ok() && !ready) {
      request->Complete(status);
      iter = owner->outstanding.erase(iter);
      progress = true;
      continue;
    }
    if (!ready) {
      ++iter;
      continue;
    }
    request->CaptureCompletedTrace();
    nofdb_->ReapOwnerRuntime(&request->runtime);
    request->Complete(status);
    iter = owner->outstanding.erase(iter);
    progress = true;
  }
  return progress;
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::Enqueue(
    LocalOwnerRequest* request) {
  if (request == nullptr) {
    return InvalidTicket("invalid local owner request");
  }
  if (request->owner_id >= owners_.size()) {
    ROCKSDB_NAMESPACE::Status status =
        ROCKSDB_NAMESPACE::Status::InvalidArgument("invalid NoFDB local owner id");
    request->Complete(status);
    return status;
  }
  owners_[request->owner_id]->incoming.Enqueue(request);
  return ROCKSDB_NAMESPACE::Status::OK();
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::SubmitPut(
    const std::string& key, const std::string& value, uint64_t thread_id,
    WriteTicket* ticket, bool enable_trace) {
  (void)thread_id;
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner write ticket");
  }
  const uint64_t owner = RouteOwnerForKey(key);
  ROCKSDB_NAMESPACE::Status status =
      ticket->request.ResetForPut(owner, &key, &value, enable_trace);
  if (!status.ok()) {
    return status;
  }
  return Enqueue(&ticket->request);
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::SubmitDelete(
    const std::string& key, uint64_t thread_id, WriteTicket* ticket,
    bool enable_trace) {
  (void)thread_id;
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner delete ticket");
  }
  const uint64_t owner = RouteOwnerForKey(key);
  ROCKSDB_NAMESPACE::Status status =
      ticket->request.ResetForDelete(owner, &key, enable_trace);
  if (!status.ok()) {
    return status;
  }
  return Enqueue(&ticket->request);
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::CheckWrite(WriteTicket* ticket,
                                                      bool* ready) {
  if (ready == nullptr) {
    return InvalidTicket("invalid local owner ready pointer");
  }
  *ready = false;
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner write ticket");
  }
  if (!ticket->request.Completed()) {
    return ROCKSDB_NAMESPACE::Status::OK();
  }
  *ready = true;
  return ticket->request.status;
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::WaitWrite(WriteTicket* ticket) {
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner write ticket");
  }
  for (;;) {
    bool ready = false;
    ROCKSDB_NAMESPACE::Status status = CheckWrite(ticket, &ready);
    if (!status.ok() && !ready) {
      return status;
    }
    if (ready) {
      return status;
    }
    CpuRelax();
  }
}

void LocalOwnerNoFDB::ReapWrite(WriteTicket* ticket) {
  if (ticket == nullptr) {
    return;
  }
  ticket->request.ReapCompleted();
}

uint32_t LocalOwnerNoFDB::PollWrite(uint64_t thread_id, uint32_t budget) {
  (void)thread_id;
  (void)budget;
  return 0;
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::SubmitRead(
    const std::string& key, uint64_t thread_id, std::string* value,
    ReadTicket* ticket, bool enable_trace) {
  (void)thread_id;
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner read ticket");
  }
  const uint64_t owner = RouteOwnerForKey(key);
  ROCKSDB_NAMESPACE::Status status =
      ticket->request.ResetForGet(owner, &key, value, enable_trace);
  if (!status.ok()) {
    return status;
  }
  return Enqueue(&ticket->request);
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::CheckRead(ReadTicket* ticket,
                                                     bool* ready) {
  if (ready == nullptr) {
    return InvalidTicket("invalid local owner ready pointer");
  }
  *ready = false;
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner read ticket");
  }
  if (!ticket->request.Completed()) {
    return ROCKSDB_NAMESPACE::Status::OK();
  }
  *ready = true;
  return ticket->request.status;
}

ROCKSDB_NAMESPACE::Status LocalOwnerNoFDB::WaitRead(ReadTicket* ticket) {
  if (ticket == nullptr) {
    return InvalidTicket("invalid local owner read ticket");
  }
  for (;;) {
    bool ready = false;
    ROCKSDB_NAMESPACE::Status status = CheckRead(ticket, &ready);
    if (!status.ok() && !ready) {
      return status;
    }
    if (ready) {
      return status;
    }
    CpuRelax();
  }
}

void LocalOwnerNoFDB::ReapRead(ReadTicket* ticket) {
  if (ticket == nullptr) {
    return;
  }
  ticket->request.ReapCompleted();
}

uint32_t LocalOwnerNoFDB::PollRead(uint64_t thread_id, uint32_t budget) {
  (void)thread_id;
  (void)budget;
  return 0;
}

ROCKSDB_NAMESPACE::NoFDBForegroundReadStats
LocalOwnerNoFDB::GetReadStats() const {
  return nofdb_->GetForegroundReadStats();
}

ROCKSDB_NAMESPACE::NoFDBWriteByteStats
LocalOwnerNoFDB::GetWriteByteStatsForExport() {
  return nofdb_->GetWriteByteStatsForExport();
}

NoFIOEngineBreakdownStats LocalOwnerNoFDB::GetIOEngineBreakdownStatsForExport(
    bool reset) {
  return nofdb_->GetIOEngineBreakdownStatsForExport(reset);
}

ROCKSDB_NAMESPACE::NoFDBRecoveryOpenStats
LocalOwnerNoFDB::GetRecoveryOpenStats() const {
  if (nofdb_ == nullptr) {
    return ROCKSDB_NAMESPACE::NoFDBRecoveryOpenStats();
  }
  return nofdb_->GetRecoveryOpenStats();
}

}  // namespace ycsbc

#endif  // YCSB_NOFDB_LOCAL_OWNER
