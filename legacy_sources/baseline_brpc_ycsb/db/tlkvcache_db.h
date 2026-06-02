#ifndef YCSB_C_TLKVCACHE_DB_H_
#define YCSB_C_TLKVCACHE_DB_H_

#include "core/db.h"
#include "core/properties.h"
#include <iostream>
#include <string>
#include <cstdint>
#include <memory>

#include "../../include/tlkvcache.h"

namespace ycsbc
{
  class TLKVCacheDB : public DB
  {
  public:
    TLKVCacheDB(int l1_cap, int l2_cap);

    int Read(const std::string &table, const std::string &key,
             const std::vector<std::string> *fields, std::vector<KVPair> &result);

    int Scan(const std::string &table, const std::string &key, int len,
             const std::vector<std::string> *fields,
             std::vector<std::vector<KVPair>> &result);

    int Update(const std::string &table, const std::string &key,
               std::vector<KVPair> &values);

    int Insert(const std::string &table, const std::string &key,
               std::vector<KVPair> &values);

    int Delete(const std::string &table, const std::string &key);

    ~TLKVCacheDB();

  private:
      TLKVCache<std::string, std::string> *db_;
  };

}

#endif // YCSB_C_TLKVCACHE_DB_H_