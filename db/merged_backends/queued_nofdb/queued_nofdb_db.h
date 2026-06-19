#ifndef YCSB_C_QUEUED_NOFDB_DB_H_
#define YCSB_C_QUEUED_NOFDB_DB_H_

#ifdef YCSB_NOFDB_ASYNC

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

class QueuedSingleNoFDB {
 public:
  static constexpr uint64_t kDefaultWALBufferSize =
      ROCKSDB_NAMESPACE::NoFDBConfig::blocks_foreach_wal *
      ROCKSDB_NAMESPACE::NoFDBConfig::wal_block_size;

  struct WriteTicket {
    ROCKSDB_NAMESPACE::NoFDBQueuedForegroundTicket queued;
  };

  struct ReadTicket {
    ROCKSDB_NAMESPACE::NoFDBQueuedForegroundTicket queued;
  };
  using Ticket = WriteTicket;

  QueuedSingleNoFDB(const char* db_path, uint64_t thread_num,
                    uint64_t wal_buffer_size = kDefaultWALBufferSize,
                    uint64_t whoami = 0, bool force_fresh = false,
                    uint64_t memtable_target_size_bytes = 0);
  ~QueuedSingleNoFDB();

  QueuedSingleNoFDB(const QueuedSingleNoFDB&) = delete;
  QueuedSingleNoFDB& operator=(const QueuedSingleNoFDB&) = delete;

  ROCKSDB_NAMESPACE::Status SubmitPut(const std::string& key,
                                      const std::string& value,
                                      uint64_t thread_id, WriteTicket* ticket);
  ROCKSDB_NAMESPACE::Status SubmitDelete(const std::string& key,
                                         uint64_t thread_id,
                                         WriteTicket* ticket);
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
  ROCKSDB_NAMESPACE::NoFDBForegroundReadStats GetReadStats() const;
  ROCKSDB_NAMESPACE::NoFDBWriteByteStats GetWriteByteStatsForExport();
  NoFIOEngineBreakdownStats GetIOEngineBreakdownStatsForExport(bool reset);
  uint64_t RouteOwnerForKey(const std::string& key) const;
  uint64_t OwnerCount() const { return owner_count_; }
  const char* RoutingModeName() const;
  const char* RouteHashName() const { return "fnv1a64"; }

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
  uint64_t owner_count_ = 0;

  static uint64_t StableHash(const std::string& key);
};

}  // namespace ycsbc

#endif  // YCSB_NOFDB_ASYNC

#endif  // YCSB_C_QUEUED_NOFDB_DB_H_
