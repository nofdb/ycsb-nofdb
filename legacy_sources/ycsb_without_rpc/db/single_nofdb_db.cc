#include "single_nofdb_db.h"

#ifdef USE_NOFDB_TAG
#ifdef NOFDB_ENABLE_DIAGNOSTICS
#include "core/timer.h"
#include "core/ycsb_diagnostics.h"
#include "db/nofdb/utils/nofdb_diagnostics.h"
#endif

namespace ycsbc
{
  SingleNoFDB::SingleNoFDB(const char *dbPath, uint64_t thread_num,
                           uint64_t wal_buffer_size, uint64_t whoami)
      : db_(nullptr), whoami_(whoami)
  {
    rocksdb::Options options;
    rocksdb::DBOptions db_options;

#ifdef NOFDB_ENABLE_DIAGNOSTICS
    rocksdb::NoFDBDiagnosticsReset();
    rocksdb::NoFDBDiagnosticsSetEnabled(
        YCSBDiagnostics::Enabled() ||
        rocksdb::NoFDBDiagnosticsRequestTraceEnabled());
#endif

    db_options.create_if_missing = true;
    db_options.use_nofdb_impl = true;
    db_options.nofdb_thread_num = thread_num;
    db_options.wal_buffer_size = wal_buffer_size;
    db_options.whoami = static_cast<uint8_t>(whoami);
    db_options.whoami_of_current_process = whoami;
    db_options.is_degraded_service = false;

    options = rocksdb::Options(db_options, rocksdb::ColumnFamilyOptions());

    rocksdb::Status s = rocksdb::DB::Open(options, dbPath, &db_);
    if (!s.ok()) {
        std::cerr << "Can't open nofdb: " << s.ToString() << std::endl;
        exit(EXIT_FAILURE);
    }
#ifdef WITH_KVCACHE
    this->_kvcache = new LRUKVCache<std::string, std::string, KVCacheWithLock>(30000000);
#endif
  }

  int SingleNoFDB::Read(const std::string &table, const std::string &key,
                    const std::vector<std::string> *fields,
                    std::vector<KVPair> &result)
  {
    std::string value;
    rocksdb::Status s;
#ifdef WITH_KVCACHE
    if(this->_kvcache->get(key, value) == -1){
      s = db_->Get(rocksdb::ReadOptions(), key, &value);
      this->_kvcache->put(key, value);
    } else {
      s = rocksdb::Status::OK();
    }
#else
    s = db_->Get(rocksdb::ReadOptions(), key, &value);
#endif
    
    if (s.ok())
    {
        result.emplace_back(key, value);
        return DB::kOK;
    }
    else if (s.IsNotFound())
        return DB::kOK;
    else
    {
        std::cerr << "read error" << std::endl;
        return DB::kErrorNoData;
    }
  }

  int SingleNoFDB::Scan(const std::string &table, const std::string &key, int len,
                    const std::vector<std::string> *fields,
                    std::vector<std::vector<KVPair>> &result)
  {
    auto it = db_->NewIterator(rocksdb::ReadOptions(), key);
    it->Seek(key);
    std::string val;
    std::string k;
    int i;
    int cnt = 0;
    for (i = 0; i < len && it->Valid(); i++)
    {
        k = it->key().ToString();
        val = it->value().ToString();
        it->Next();
        if (val.empty())
            cnt++;
    }
    if (cnt > 0)
    {
        std::cout << cnt << " empty values" << std::endl;
    }
    delete it;
    return DB::kOK;
  }

  int SingleNoFDB::Update(const std::string &table, const std::string &key,
                      std::vector<KVPair> &values, uint64_t thread_id)
  {
    return Insert(table, key, values, thread_id);
  }

  int SingleNoFDB::Update(const std::string &table, const std::string &key,
              std::vector<KVPair> &values)
  {
    return Insert(table, key, values);
  }

  int SingleNoFDB::Insert(const std::string &table, const std::string &key,
              std::vector<KVPair> &values){
                return Insert(table, key, values, 0);
  }

  int SingleNoFDB::Insert(const std::string &table, const std::string &key,
                      std::vector<KVPair> &values, uint64_t thread_id)
  {
    (void)table;
    rocksdb::Status s;
    auto wo = rocksdb::WriteOptions();
#ifdef NOFDB_ENABLE_DIAGNOSTICS
    utils::Timer backend_timer;
#endif
    for (KVPair &p : values)
    {
#ifdef WITH_KVCACHE
      this->_kvcache->put(key, p.second);
#endif
#ifdef NOFDB_ENABLE_DIAGNOSTICS
      utils::Timer put_timer;
#endif
      s = db_->Put(wo, key, p.second, thread_id);
#ifdef NOFDB_ENABLE_DIAGNOSTICS
      double put_us = put_timer.GetDurationUs();
      YCSBDiagnostics::Record("backend_put_call_us", put_us);
      rocksdb::NoFDBDiagnosticsRecordTraceEvent(
          "single_nofdb", "backend_put_call_us",
          static_cast<uint64_t>(put_us));
#endif
      if (!s.ok())
      {
          std::cerr << "insert error " << s.ToString() << std::endl;
          return DB::kErrorNoData;
      }
    }
#ifdef NOFDB_ENABLE_DIAGNOSTICS
    double insert_us = backend_timer.GetDurationUs();
    YCSBDiagnostics::Record("backend_insert_total_us", insert_us);
    rocksdb::NoFDBDiagnosticsRecordTraceEvent(
        "single_nofdb", "backend_insert_total_us",
        static_cast<uint64_t>(insert_us));
    YCSBDiagnostics::Record("backend_values_per_op",
                            static_cast<double>(values.size()));
#endif
    return DB::kOK;
  }

  int SingleNoFDB::Delete(const std::string &table, const std::string &key)
  {
    rocksdb::Status s;
    auto wo = rocksdb::WriteOptions();
#ifdef WITH_KVCACHE
    this->_kvcache->erase(key);
#endif
    s = db_->Delete(wo, key);
    if (s.ok())
    {
      return DB::kOK;
    }
    else if (s.IsNotFound())
    {
      return DB::kOK;
    }
    else
    {
      std::cerr << "Delete error" << std::endl;
      return DB::kErrorNoData;
    }
  }

  SingleNoFDB::~SingleNoFDB()
  {
#ifdef NOFDB_ENABLE_DIAGNOSTICS
    rocksdb::NoFDBDiagnosticsSetEnabled(false);
#endif
#ifdef NOFDB_DIRECT_SINGLE_PROCESS
    // The direct smoke process exits after export; avoid the NoFInitiator teardown race.
    db_ = nullptr;
#else
    delete db_;
#endif
  }
}
#endif
