#include "single_nofdb_db.h"

#ifdef USE_NOFDB_TAG

namespace ycsbc
{
  SingleNoFDB::SingleNoFDB(const char *dbPath, uint64_t thread_num, uint64_t wal_buffer_size)
  {
    rocksdb::Options options;
    rocksdb::DBOptions db_options;

    db_options.create_if_missing = true;
    db_options.use_nofdb_impl = true;
    db_options.nofdb_thread_num = thread_num;
    db_options.wal_buffer_size = wal_buffer_size;
    db_options.whoami = 0;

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
    rocksdb::Status s;
    auto wo = rocksdb::WriteOptions();
    for (KVPair &p : values)
    {
#ifdef WITH_KVCACHE
      this->_kvcache->put(key, p.second);
#endif
      s = db_->Put(wo, key, p.second, thread_id);
      if (!s.ok())
      {
          std::cerr << "insert error " << s.ToString() << std::endl;
          return DB::kErrorNoData;
      }
    }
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
    delete db_;
  }
}
#endif