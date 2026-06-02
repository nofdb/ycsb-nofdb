#include "brpc_rocksdb_db.h"
#include <vector>
#include <sstream>

using namespace std;

namespace ycsbc
{
  BrpcRocksDB::BrpcRocksDB(const std::string &server_address_list, const std::string &rdma_device, const std::string &use_rdma)
  {
    bool use_rdma_bool = false;
    if (use_rdma == "true") {
      use_rdma_bool = true;
    } else if (use_rdma == "false") {
      use_rdma_bool = false;
    } else {
      std::cerr << "BrpcRocksDB Invalid use rdma: " << use_rdma << std::endl;
      exit(0);
    }
    db_ = new RocksDBClientBrpc(server_address_list, rdma_device, use_rdma_bool);
  }

  int BrpcRocksDB::Read(const std::string &table, const std::string &key,
                    const std::vector<std::string> *fields,
                    std::vector<KVPair> &result)
  {
    string value;
    if (db_->Get(key, value))
    {
      cerr << "Read error" << endl;
      exit(0);
    }
    result.emplace_back(key, value);
    return DB::kOK;
  }

  int BrpcRocksDB::Scan(const std::string &table, const std::string &key, int len,
                    const std::vector<std::string> *fields,
                    std::vector<std::vector<KVPair>> &result)
  {
    db_->Scan(key, len);
    return DB::kOK;
  }

  int BrpcRocksDB::Update(const std::string &table, const std::string &key,
                      std::vector<KVPair> &values)
  {
    return Insert(table, key, values);
  }

  int BrpcRocksDB::Insert(const std::string &table, const std::string &key,
                      std::vector<KVPair> &values)
  {
    for (KVPair &p : values)
    {
      // TODO: 这里 Batch 的逻辑最好直接实现在客户端，防止一次大量修改多次调用 rpc
      if (db_->Put(key, p.second))
      {
        cerr << "Insert error" << endl;
        exit(0);
      }
    }
    return DB::kOK;
  }

  int BrpcRocksDB::Delete(const std::string &table, const std::string &key)
  {
    if (db_->Delete(key))
    {
      cerr << "Delete error" << endl;
      exit(0);
    }
    return DB::kOK;
  }

  int BrpcRocksDB::Special(const std::string &command)
  {
    if (db_->Special(command))
    {
      std::cerr << "Send special command error" << std::endl;
      exit(0);
    } else {
      std::cout << "Special Command: " << command << ", Send SUCCESS" << std::endl;
    }
    return DB::kOK;
  }

  BrpcRocksDB::~BrpcRocksDB()
  {
    db_->~RocksDBClientBrpc();
    delete db_;
  }

}