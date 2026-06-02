#include "tlkvcache_db.h"
#include <vector>
#include <sstream>

using namespace std;

namespace ycsbc
{
  TLKVCacheDB::TLKVCacheDB(int l1_cap, int l2_cap)
  {
    db_ = new TLKVCache<std::string, std::string>(l1_cap, l2_cap);
  }

  int TLKVCacheDB::Read(const std::string &table, const std::string &key,
                    const std::vector<std::string> *fields,
                    std::vector<KVPair> &result)
  {
    string value;
    if (db_->get(key, value))
    {
      cerr << "read error" << endl;
    }
    result.emplace_back(key, value);
    return DB::kOK;
  }

  int TLKVCacheDB::Scan(const std::string &table, const std::string &key, int len,
                    const std::vector<std::string> *fields,
                    std::vector<std::vector<KVPair>> &result)
  {
    cerr << "Scan is not implemented" << endl;
    return DB::kOK;
  }

  int TLKVCacheDB::Update(const std::string &table, const std::string &key,
                      std::vector<KVPair> &values)
  {
    return Insert(table, key, values);
  }

  int TLKVCacheDB::Insert(const std::string &table, const std::string &key,
                      std::vector<KVPair> &values)
  {
    for (KVPair &p : values)
    {
      if (db_->put(key, p.second))
      {
        cerr << "insert error" << endl;
      }
    }
    return DB::kOK;
  }

  int TLKVCacheDB::Delete(const std::string &table, const std::string &key)
  {
    if (db_->erase(key))
    {
      cerr << "Delete error" << endl;
    }
    return DB::kOK;
  }

  TLKVCacheDB::~TLKVCacheDB()
  {
    db_->~TLKVCache();
    delete db_;
  }
}