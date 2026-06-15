#include "db/merged_backends/queued_nofdb/queued_nofdb_db.h"

#ifdef YCSB_NOFDB_ASYNC

#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace ycsbc {

uint64_t QueuedSingleNoFDB::StableHash(const std::string& key) {
  uint64_t hash = 1469598103934665603ull;
  for (unsigned char ch : key) {
    hash ^= static_cast<uint64_t>(ch);
    hash *= 1099511628211ull;
  }
  return hash;
}

QueuedSingleNoFDB::QueuedSingleNoFDB(const char* db_path, uint64_t thread_num,
                                     uint64_t wal_buffer_size, uint64_t whoami,
                                     bool force_fresh,
                                     uint64_t memtable_target_size_bytes)
    : owner_count_(thread_num) {
  std::filesystem::create_directories(db_path);

  ROCKSDB_NAMESPACE::DBOptions db_options;
  db_options.create_if_missing = true;
  db_options.use_nofdb_impl = true;
  db_options.nofdb_thread_num = thread_num;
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
  ROCKSDB_NAMESPACE::Status status =
      ROCKSDB_NAMESPACE::DB::Open(options, db_path, &db_);
  if (!status.ok()) {
    std::cerr << "Can't open queued single NoFDB: " << status.ToString()
              << std::endl;
    std::exit(EXIT_FAILURE);
  }

  nofdb_ = static_cast<ROCKSDB_NAMESPACE::NoFDBImpl*>(db_);
  if (nofdb_ == nullptr) {
    std::cerr << "Opened DB is not a NoFDBImpl; queued NoFDB YCSB requires "
                 "rocksdb-nofdb with use_nofdb_impl=true"
              << std::endl;
    std::exit(EXIT_FAILURE);
  }
}

QueuedSingleNoFDB::~QueuedSingleNoFDB() { delete db_; }

uint64_t QueuedSingleNoFDB::RouteOwnerForKey(const std::string& key) const {
  return owner_count_ == 0 ? 0 : StableHash(key) % owner_count_;
}

const char* QueuedSingleNoFDB::RoutingModeName() const {
  return "key_hash_owner_queue";
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::SubmitPut(
    const std::string& key, const std::string& value, uint64_t thread_id,
    WriteTicket* ticket) {
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB write ticket");
  }
  ROCKSDB_NAMESPACE::WriteOptions options;
  options.sync = false;
  (void)thread_id;
  const uint64_t owner = RouteOwnerForKey(key);
  return nofdb_->SubmitQueuedPut(options, ROCKSDB_NAMESPACE::Slice(key),
                                 ROCKSDB_NAMESPACE::Slice(value), owner,
                                 &ticket->queued);
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::SubmitDelete(
    const std::string& key, uint64_t thread_id, WriteTicket* ticket) {
  (void)thread_id;
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB delete ticket");
  }
  ROCKSDB_NAMESPACE::WriteOptions options;
  options.sync = false;
  const uint64_t owner = RouteOwnerForKey(key);
  return nofdb_->SubmitQueuedDelete(options, ROCKSDB_NAMESPACE::Slice(key),
                                    owner, &ticket->queued);
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::CheckWrite(WriteTicket* ticket,
                                                        bool* ready) {
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB write ticket");
  }
  return nofdb_->CheckQueuedWrite(&ticket->queued, ready);
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::WaitWrite(WriteTicket* ticket) {
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB write ticket");
  }
  return nofdb_->WaitQueuedWrite(&ticket->queued);
}

void QueuedSingleNoFDB::ReapWrite(WriteTicket* ticket) {
  if (ticket == nullptr) {
    return;
  }
  nofdb_->ReapQueuedWrite(&ticket->queued);
}

uint32_t QueuedSingleNoFDB::PollWrite(uint64_t thread_id, uint32_t budget) {
  return nofdb_->PollQueuedWrite(thread_id, budget);
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::SubmitRead(
    const std::string& key, uint64_t thread_id, std::string* value,
    ReadTicket* ticket) {
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB read ticket");
  }
  ROCKSDB_NAMESPACE::ReadOptions options;
  (void)thread_id;
  const uint64_t owner = RouteOwnerForKey(key);
  return nofdb_->SubmitQueuedGet(options, ROCKSDB_NAMESPACE::Slice(key),
                                 owner, value, &ticket->queued);
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::CheckRead(ReadTicket* ticket,
                                                       bool* ready) {
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB read ticket");
  }
  return nofdb_->CheckQueuedRead(&ticket->queued, ready);
}

ROCKSDB_NAMESPACE::Status QueuedSingleNoFDB::WaitRead(ReadTicket* ticket) {
  if (ticket == nullptr) {
    return ROCKSDB_NAMESPACE::Status::InvalidArgument(
        "invalid async NoFDB read ticket");
  }
  return nofdb_->WaitQueuedRead(&ticket->queued);
}

void QueuedSingleNoFDB::ReapRead(ReadTicket* ticket) {
  if (ticket == nullptr) {
    return;
  }
  nofdb_->ReapQueuedRead(&ticket->queued);
}

uint32_t QueuedSingleNoFDB::PollRead(uint64_t thread_id, uint32_t budget) {
  return nofdb_->PollQueuedRead(thread_id, budget);
}

ROCKSDB_NAMESPACE::NoFDBForegroundReadStats
QueuedSingleNoFDB::GetReadStats() const {
  return nofdb_->GetForegroundReadStats();
}

ROCKSDB_NAMESPACE::NoFDBWriteByteStats
QueuedSingleNoFDB::GetWriteByteStatsForExport() {
  return nofdb_->GetWriteByteStatsForExport();
}

NoFIOEngineBreakdownStats
QueuedSingleNoFDB::GetIOEngineBreakdownStatsForExport(bool reset) {
  return nofdb_->GetIOEngineBreakdownStatsForExport(reset);
}

}  // namespace ycsbc

#endif  // YCSB_NOFDB_ASYNC
