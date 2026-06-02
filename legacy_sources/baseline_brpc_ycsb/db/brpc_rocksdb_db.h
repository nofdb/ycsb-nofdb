#ifndef YCSB_C_ROCKSDB_DB_H_
#define YCSB_C_ROCKSDB_DB_H_

#include "core/db.h"
#include "core/properties.h"
#include <iostream>
#include <string>
#include <cstdint>
#include <memory>

#include "../../include/rocksdb_client_brpc.h"

namespace ycsbc
{

class BrpcRocksDB : public DB
{
public:
  BrpcRocksDB(const std::string &server_address_list_str, const std::string &rdma_device, const std::string &use_rdma);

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

  // @CS0522
  int Special(const std::string &command);

  ~BrpcRocksDB();

private:
  RocksDBClientBrpc *db_;
};

}

#endif