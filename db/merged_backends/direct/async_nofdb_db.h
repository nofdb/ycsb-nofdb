#ifndef YCSB_C_ASYNC_NOFDB_DB_H_
#define YCSB_C_ASYNC_NOFDB_DB_H_

#ifdef YCSB_NOFDB_ASYNC_DIRECT

#include <cstdint>
#include <string>
#include <vector>

#include "core/db.h"
#include "db/nofdb/nofdb_impl.h"
#include "rocksdb/db.h"
#include "rocksdb/options.h"
#include "rocksdb/slice.h"
#include "rocksdb/status.h"

namespace ycsbc {

class AsyncSingleNoFDB {
 public:
  enum class BackendMode {
    kDirect,
    kQueued,
  };

  struct WriteTicket {
    BackendMode mode = BackendMode::kDirect;
    ROCKSDB_NAMESPACE::NoFDBAsyncWriteTicket direct;
    ROCKSDB_NAMESPACE::NoFDBQueuedWriteTicket queued;
  };

  using ReadTicket = ROCKSDB_NAMESPACE::NoFDBAsyncReadTicket;
  using Ticket = WriteTicket;

  AsyncSingleNoFDB(const char* db_path, uint64_t thread_num,
                   uint64_t wal_buffer_size = 4096, uint64_t whoami = 0,
                   bool force_fresh = false,
                   BackendMode backend_mode = BackendMode::kDirect);
  ~AsyncSingleNoFDB();

  AsyncSingleNoFDB(const AsyncSingleNoFDB&) = delete;
  AsyncSingleNoFDB& operator=(const AsyncSingleNoFDB&) = delete;

  ROCKSDB_NAMESPACE::Status SubmitPut(const std::string& key,
                                      const std::string& value,
                                      uint64_t thread_id, WriteTicket* ticket);
  ROCKSDB_NAMESPACE::Status CheckWrite(WriteTicket* ticket, bool* ready);
  ROCKSDB_NAMESPACE::Status WaitWrite(WriteTicket* ticket);
  void ReapWrite(WriteTicket* ticket);
  uint32_t PollWrite(uint64_t thread_id, uint32_t budget = 0);

  ROCKSDB_NAMESPACE::Status SubmitRead(const std::string& key,
                                       uint64_t thread_id, std::string* value,
                                       ReadTicket* ticket);
  ROCKSDB_NAMESPACE::Status CheckRead(ReadTicket* ticket, bool* ready);
  ROCKSDB_NAMESPACE::Status WaitRead(ReadTicket* ticket);
  void ReapRead(ReadTicket* ticket);
  uint32_t PollRead(uint64_t thread_id, uint32_t budget = 0);
  ROCKSDB_NAMESPACE::NoFDBAsyncReadStats GetReadStats() const;
  ROCKSDB_NAMESPACE::NoFDBWriteByteStats GetWriteByteStatsForExport();
  NoFIOEngineBreakdownStats GetIOEngineBreakdownStatsForExport(bool reset);

  ROCKSDB_NAMESPACE::Status Check(Ticket* ticket, bool* ready) {
    return CheckWrite(ticket, ready);
  }
  ROCKSDB_NAMESPACE::Status Wait(Ticket* ticket) { return WaitWrite(ticket); }
  void Reap(Ticket* ticket) { ReapWrite(ticket); }
  uint32_t Poll(uint64_t thread_id, uint32_t budget = 0) {
    return PollWrite(thread_id, budget);
  }

 private:
  ROCKSDB_NAMESPACE::DB* db_ = nullptr;
  ROCKSDB_NAMESPACE::NoFDBImpl* nofdb_ = nullptr;
  BackendMode backend_mode_ = BackendMode::kDirect;
};

}  // namespace ycsbc

#endif  // YCSB_NOFDB_ASYNC_DIRECT

#endif  // YCSB_C_ASYNC_NOFDB_DB_H_
