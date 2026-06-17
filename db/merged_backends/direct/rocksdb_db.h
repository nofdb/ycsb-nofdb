#ifndef YCSB_C_ROCKSDB_DB_H_
#define YCSB_C_ROCKSDB_DB_H_

#include "core/db.h"
#include "core/properties.h"

#include <rocksdb/db.h>
#include <rocksdb/options.h>

#include <string>
#include <vector>

namespace ycsbc
{
    class RocksDB : public DB
    {
    public:
        explicit RocksDB(const utils::Properties &props);

        int Read(const std::string &table, const std::string &key,
                 const std::vector<std::string> *fields,
                 std::vector<KVPair> &result) override;

        int Scan(const std::string &table, const std::string &key, int len,
                 const std::vector<std::string> *fields,
                 std::vector<std::vector<KVPair>> &result) override;

        int Update(const std::string &table, const std::string &key,
                   std::vector<KVPair> &values) override;

        int Insert(const std::string &table, const std::string &key,
                   std::vector<KVPair> &values) override;

        int Delete(const std::string &table, const std::string &key) override;

        ~RocksDB() override;

    private:
        void FinalizePrefillIfRequested();

        rocksdb::DB *db_ = nullptr;
        rocksdb::ReadOptions read_options_;
        rocksdb::WriteOptions write_options_;
        std::string db_path_;
        bool prefill_flush_wal_on_close_ = false;
        bool prefill_flush_on_close_ = false;
        bool prefill_compact_on_close_ = false;
    };

}

#endif
