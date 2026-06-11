#ifndef YCSB_C_SINGLE_NOFDB_DB_H_
#define YCSB_C_SINGLE_NOFDB_DB_H_

#ifdef USE_NOFDB_TAG

//#define WITH_KVCACHE

#include "core/db.h"
#include "core/properties.h"
#ifdef WITH_KVCACHE
#include "nofdb_kvcache.h"
#endif
#include <rocksdb/db.h>
#include <rocksdb/status.h>
#include <rocksdb/options.h>
#include <rocksdb/write_batch.h>
#include <iostream>
#include <string>
#include <cstdint>
#include <memory>

namespace ycsbc
{
  class SingleNoFDB : public DB
  {
  public:
    SingleNoFDB(const char *dbPath, uint64_t thread_num,
                uint64_t wal_buffer_size = 4096, uint64_t whoami = 0);

    int Read(const std::string &table, const std::string &key,
              const std::vector<std::string> *fields, std::vector<KVPair> &result);

    int Scan(const std::string &table, const std::string &key, int len,
              const std::vector<std::string> *fields,
              std::vector<std::vector<KVPair>> &result);

    int Update(const std::string &table, const std::string &key,
                std::vector<KVPair> &values);
    int Update(const std::string &table, const std::string &key,
                std::vector<KVPair> &values, uint64_t thread_id) override;

    int Insert(const std::string &table, const std::string &key,
                std::vector<KVPair> &values);
    int Insert(const std::string &table, const std::string &key,
                std::vector<KVPair> &values, uint64_t thread_id) override;

    int Delete(const std::string &table, const std::string &key);

    ~SingleNoFDB();

  private:
    rocksdb::DB *db_;
    uint64_t whoami_;
    rocksdb::Iterator *it{nullptr};
#ifdef WITH_KVCACHE
    LRUKVCache<std::string, std::string, KVCacheWithLock>* _kvcache;
#endif
  };
}

#endif

#endif
