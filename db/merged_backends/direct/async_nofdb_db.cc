#include "db/merged_backends/direct/async_nofdb_db.h"

#ifdef YCSB_NOFDB_ASYNC_DIRECT

#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace ycsbc {

AsyncSingleNoFDB::AsyncSingleNoFDB(const char* db_path, uint64_t thread_num,
                                   uint64_t wal_buffer_size, uint64_t whoami,
                                   bool force_fresh) {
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

  ROCKSDB_NAMESPACE::Options options(
      db_options, ROCKSDB_NAMESPACE::ColumnFamilyOptions());
  ROCKSDB_NAMESPACE::Status status =
      ROCKSDB_NAMESPACE::DB::Open(options, db_path, &db_);
  if (!status.ok()) {
    std::cerr << "Can't open async single NoFDB: " << status.ToString()
              << std::endl;
    std::exit(EXIT_FAILURE);
  }

  nofdb_ = static_cast<ROCKSDB_NAMESPACE::NoFDBImpl*>(db_);
  if (nofdb_ == nullptr) {
    std::cerr << "Opened DB is not a NoFDBImpl; async direct YCSB requires "
                 "rocksdb-nofdb with use_nofdb_impl=true"
              << std::endl;
    std::exit(EXIT_FAILURE);
  }
}

AsyncSingleNoFDB::~AsyncSingleNoFDB() { delete db_; }

ROCKSDB_NAMESPACE::Status AsyncSingleNoFDB::SubmitPut(
    const std::string& key, const std::string& value, uint64_t thread_id,
    WriteTicket* ticket) {
  ROCKSDB_NAMESPACE::WriteOptions options;
  options.sync = false;
  return nofdb_->SubmitAsyncPut(options, ROCKSDB_NAMESPACE::Slice(key),
                                ROCKSDB_NAMESPACE::Slice(value), thread_id,
                                ticket);
}

ROCKSDB_NAMESPACE::Status AsyncSingleNoFDB::CheckWrite(WriteTicket* ticket,
                                                       bool* ready) {
  return nofdb_->CheckAsyncWrite(ticket, ready);
}

ROCKSDB_NAMESPACE::Status AsyncSingleNoFDB::WaitWrite(WriteTicket* ticket) {
  return nofdb_->WaitAsyncWrite(ticket);
}

void AsyncSingleNoFDB::ReapWrite(WriteTicket* ticket) {
  nofdb_->ReapAsyncWrite(ticket);
}

uint32_t AsyncSingleNoFDB::PollWrite(uint64_t thread_id, uint32_t budget) {
  return nofdb_->PollAsyncWrite(thread_id, budget);
}

ROCKSDB_NAMESPACE::Status AsyncSingleNoFDB::SubmitRead(
    const std::string& key, uint64_t thread_id, std::string* value,
    ReadTicket* ticket) {
  ROCKSDB_NAMESPACE::ReadOptions options;
  return nofdb_->SubmitAsyncGet(options, ROCKSDB_NAMESPACE::Slice(key),
                                thread_id, value, ticket);
}

ROCKSDB_NAMESPACE::Status AsyncSingleNoFDB::CheckRead(ReadTicket* ticket,
                                                      bool* ready) {
  return nofdb_->CheckAsyncRead(ticket, ready);
}

ROCKSDB_NAMESPACE::Status AsyncSingleNoFDB::WaitRead(ReadTicket* ticket) {
  return nofdb_->WaitAsyncRead(ticket);
}

void AsyncSingleNoFDB::ReapRead(ReadTicket* ticket) {
  nofdb_->ReapAsyncRead(ticket);
}

uint32_t AsyncSingleNoFDB::PollRead(uint64_t thread_id, uint32_t budget) {
  return nofdb_->PollAsyncRead(thread_id, budget);
}

ROCKSDB_NAMESPACE::NoFDBAsyncReadStats AsyncSingleNoFDB::GetReadStats() const {
  return nofdb_->GetAsyncReadStats();
}

}  // namespace ycsbc

#endif  // YCSB_NOFDB_ASYNC_DIRECT
