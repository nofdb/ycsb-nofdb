#include "brpc_rocksdb_db.h"
#include <cstdlib>
#include <vector>
#include <sstream>

using namespace std;

namespace ycsbc
{
  namespace {
  bool BrpcBool(const utils::Properties &props, const std::string &key,
                bool default_value) {
    std::string value = props.GetProperty(key, default_value ? "true" : "false");
    return value == "1" || value == "true" || value == "TRUE" ||
           value == "yes" || value == "YES" || value == "on" ||
           value == "ON";
  }

  uint64_t BrpcU64(const utils::Properties &props, const std::string &key,
                   uint64_t default_value) {
    std::string value = props.GetProperty(key, std::to_string(default_value));
    return static_cast<uint64_t>(std::stoull(value));
  }
  }  // namespace

  BrpcRocksDB::BrpcRocksDB(const utils::Properties &props)
  {
    std::string server_address_list = props.GetProperty("server");
    std::string rdma_device = props.GetProperty("rdma_device");
    std::string use_rdma = props.GetProperty("use_rdma", "true");
    bool use_rdma_bool = false;
    if (use_rdma == "true") {
      use_rdma_bool = true;
    } else if (use_rdma == "false") {
      use_rdma_bool = false;
    } else {
      std::cerr << "BrpcRocksDB Invalid use rdma: " << use_rdma << std::endl;
      exit(EXIT_FAILURE);
    }
    int rf = std::stoi(props.GetProperty("brpc_rocksdb_rf", "1"));
    bool latency_breakdown =
        BrpcBool(props, "brpc_rocksdb_latency_breakdown", false);
    std::string breakdown_dir =
        props.GetProperty("brpc_rocksdb_breakdown_dir", "");
    uint64_t sample_start_op =
        BrpcU64(props, "brpc_rocksdb_sample_start_op", 1);
    uint64_t sample_limit =
        BrpcU64(props, "brpc_rocksdb_sample_limit", 0);
    int rdma_pool_initial_mb =
        std::stoi(props.GetProperty("brpc_rocksdb_rdma_pool_initial_mb", "1024"));
    int rdma_pool_increase_mb =
        std::stoi(props.GetProperty("brpc_rocksdb_rdma_pool_increase_mb", "1024"));
    int rdma_pool_max_regions =
        std::stoi(props.GetProperty("brpc_rocksdb_rdma_pool_max_regions", "4"));
    int rdma_prepared_qp_cnt =
        std::stoi(props.GetProperty("brpc_rocksdb_rdma_prepared_qp_cnt", "1024"));
    std::string replication_mode =
        props.GetProperty("brpc_rocksdb_replication_mode", "rpc_replicated");
    bool warmup_replicas =
        BrpcBool(props, "brpc_rocksdb_warmup_replicas", false);
    db_ = new RocksDBClientBrpc(server_address_list, rdma_device, use_rdma_bool,
                                rf, latency_breakdown, breakdown_dir,
                                sample_start_op, sample_limit,
                                rdma_pool_initial_mb, rdma_pool_increase_mb,
                                rdma_pool_max_regions, rdma_prepared_qp_cnt,
                                replication_mode);
    if (warmup_replicas && replication_mode == "rpc_replicated" && rf > 1) {
      if (db_->Special("WARMUP_REPLICAS") != 0) {
        std::cerr << "bRPC RocksDB replica warmup failed" << std::endl;
        exit(EXIT_FAILURE);
      }
    }
  }

  int BrpcRocksDB::Read(const std::string &table, const std::string &key,
                    const std::vector<std::string> *fields,
                    std::vector<KVPair> &result)
  {
    string value;
    if (db_->Get(key, value))
    {
      cerr << "Read error" << endl;
      return DB::kErrorConflict;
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
        return DB::kErrorConflict;
      }
    }
    return DB::kOK;
  }

  int BrpcRocksDB::Delete(const std::string &table, const std::string &key)
  {
    if (db_->Delete(key))
    {
      cerr << "Delete error" << endl;
      return DB::kErrorConflict;
    }
    return DB::kOK;
  }

  int BrpcRocksDB::Special(const std::string &command)
  {
    if (db_->Special(command))
    {
      std::cerr << "Send special command error" << std::endl;
      return DB::kErrorConflict;
    } else {
      std::cout << "Special Command: " << command << ", Send SUCCESS" << std::endl;
    }
    return DB::kOK;
  }

  BrpcRocksDB::~BrpcRocksDB()
  {
    delete db_;
  }

}
