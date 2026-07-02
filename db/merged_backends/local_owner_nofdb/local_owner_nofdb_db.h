#ifndef YCSB_C_LOCAL_OWNER_NOFDB_DB_H_
#define YCSB_C_LOCAL_OWNER_NOFDB_DB_H_

#ifdef YCSB_NOFDB_LOCAL_OWNER

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "butil/containers/mpsc_queue.h"
#include "core/db.h"
#include "db/nofdb/nofdb_impl.h"
#include "rocksdb/db.h"
#include "rocksdb/options.h"
#include "rocksdb/slice.h"
#include "rocksdb/status.h"

namespace ycsbc {

class LocalOwnerNoFDB {
 public:
  static constexpr uint64_t kDefaultWALBufferSize =
      ROCKSDB_NAMESPACE::NoFDBConfig::blocks_foreach_wal *
      ROCKSDB_NAMESPACE::NoFDBConfig::wal_block_size;

  class LocalOwnerRequest {
   public:
    enum class Op : uint8_t {
      kPut,
      kDelete,
      kGet,
    };

    enum State : uint8_t {
      kEmpty = 0,
      kEnqueued = 1,
      kSubmitted = 2,
      kCompleted = 3,
    };

    LocalOwnerRequest() = default;
    LocalOwnerRequest(const LocalOwnerRequest&) = delete;
    LocalOwnerRequest& operator=(const LocalOwnerRequest&) = delete;

    ROCKSDB_NAMESPACE::Status ResetForPut(uint64_t owner,
                                          const std::string* key,
                                          const std::string* value,
                                          bool enable_trace = false);
    ROCKSDB_NAMESPACE::Status ResetForDelete(uint64_t owner,
                                             const std::string* key,
                                             bool enable_trace = false);
    ROCKSDB_NAMESPACE::Status ResetForGet(uint64_t owner,
                                          const std::string* key,
                                          std::string* value,
                                          bool enable_trace = false);
    void MarkSubmitted();
    void CaptureCompletedTrace();
    void Complete(const ROCKSDB_NAMESPACE::Status& status);
    void ReapCompleted();

    bool Completed() const {
      return state.load(std::memory_order_acquire) == kCompleted;
    }
    const ROCKSDB_NAMESPACE::NoFDBForegroundWriteTrace& CompletedWriteTrace()
        const {
      return completed_write_trace;
    }
    const ROCKSDB_NAMESPACE::NoFDBForegroundReadTrace& CompletedReadTrace()
        const {
      return completed_read_trace;
    }

    std::atomic<uint8_t> state{kEmpty};
    Op op = Op::kPut;
    uint64_t owner_id = 0;
    const std::string* key = nullptr;
    const std::string* value = nullptr;
    std::string* read_value = nullptr;
    bool trace_enabled = false;
    ROCKSDB_NAMESPACE::Status status;
    ROCKSDB_NAMESPACE::NoFDBOwnerRuntimeTicket runtime;
    ROCKSDB_NAMESPACE::NoFDBForegroundWriteTrace completed_write_trace;
    ROCKSDB_NAMESPACE::NoFDBForegroundReadTrace completed_read_trace;
  };

  struct WriteTicket {
    LocalOwnerRequest request;
  };

  struct ReadTicket {
    LocalOwnerRequest request;
  };

  using Ticket = WriteTicket;

  LocalOwnerNoFDB(const char* db_path, uint64_t owner_count,
                  uint64_t wal_buffer_size = kDefaultWALBufferSize,
                  uint64_t whoami = 0, bool force_fresh = false,
                  uint64_t memtable_target_size_bytes = 0,
                  std::vector<int> owner_core_ids = {},
                  bool require_owner_affinity = false,
                  bool sync_writes = false);
  ~LocalOwnerNoFDB();

  LocalOwnerNoFDB(const LocalOwnerNoFDB&) = delete;
  LocalOwnerNoFDB& operator=(const LocalOwnerNoFDB&) = delete;

  ROCKSDB_NAMESPACE::Status SubmitPut(const std::string& key,
                                      const std::string& value,
                                      uint64_t thread_id, WriteTicket* ticket,
                                      bool enable_trace = false);
  ROCKSDB_NAMESPACE::Status SubmitDelete(const std::string& key,
                                         uint64_t thread_id,
                                         WriteTicket* ticket,
                                         bool enable_trace = false);
  ROCKSDB_NAMESPACE::Status CheckWrite(WriteTicket* ticket, bool* ready);
  ROCKSDB_NAMESPACE::Status WaitWrite(WriteTicket* ticket);
  void ReapWrite(WriteTicket* ticket);
  uint32_t PollWrite(uint64_t thread_id, uint32_t budget = 0);

  ROCKSDB_NAMESPACE::Status SubmitRead(const std::string& key,
                                       uint64_t thread_id, std::string* value,
                                       ReadTicket* ticket,
                                       bool enable_trace = false);
  ROCKSDB_NAMESPACE::Status CheckRead(ReadTicket* ticket, bool* ready);
  ROCKSDB_NAMESPACE::Status WaitRead(ReadTicket* ticket);
  void ReapRead(ReadTicket* ticket);
  uint32_t PollRead(uint64_t thread_id, uint32_t budget = 0);
  ROCKSDB_NAMESPACE::NoFDBForegroundReadStats GetReadStats() const;
  ROCKSDB_NAMESPACE::NoFDBWriteByteStats GetWriteByteStatsForExport();
  NoFIOEngineBreakdownStats GetIOEngineBreakdownStatsForExport(bool reset);
  ROCKSDB_NAMESPACE::NoFDBRecoveryOpenStats GetRecoveryOpenStats() const;
  uint64_t OpenWallMicros() const { return db_open_wall_us_; }
  uint64_t RouteOwnerForKey(const std::string& key) const;
  uint64_t OwnerCount() const { return owner_count_; }
  const std::vector<int>& OwnerCoreIds() const { return owner_core_ids_; }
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
  struct OwnerState {
    explicit OwnerState(uint64_t owner) : owner_id(owner) {}

    uint64_t owner_id = 0;
    int core_id = -1;
    std::atomic<bool> stop{false};
    butil::MPSCQueue<LocalOwnerRequest*> incoming;
    std::vector<LocalOwnerRequest*> pending_admission;
    std::vector<LocalOwnerRequest*> outstanding;
    std::thread thread;
  };

  ROCKSDB_NAMESPACE::DB* db_ = nullptr;
  ROCKSDB_NAMESPACE::NoFDBImpl* nofdb_ = nullptr;
  uint64_t db_open_wall_us_ = 0;
  uint64_t owner_count_ = 0;
  std::vector<int> owner_core_ids_;
  bool require_owner_affinity_ = false;
  bool sync_writes_ = false;
  std::vector<std::unique_ptr<OwnerState>> owners_;

  static uint64_t StableHash(const std::string& key);
  void StartOwnerThreads();
  void StopOwnerThreads();
  void OwnerLoop(OwnerState* owner);
  bool DrainIncoming(OwnerState* owner);
  bool SubmitPending(OwnerState* owner);
  bool CompleteOutstanding(OwnerState* owner);
  ROCKSDB_NAMESPACE::Status Enqueue(LocalOwnerRequest* request);
  void ApplyOwnerAffinity(OwnerState* owner);
  static void CpuRelax();
};

}  // namespace ycsbc

#endif  // YCSB_NOFDB_LOCAL_OWNER

#endif  // YCSB_C_LOCAL_OWNER_NOFDB_DB_H_
