//
//  basic_db.cc
//  YCSB-C
//
//  Created by Jinglei Ren on 12/17/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#include "db/db_factory.h"

#include <filesystem>
#include <string>
#include "db/basic_db.h"
#include "db/lock_stl_db.h"
#include "db/tbb_rand_db.h"
#include "db/tbb_scan_db.h"
// #include "db/rocksdb_db.h"
#ifdef YCSB_NOFDB_BACKEND
#include "db/nofdb_db.h"
#endif
#ifdef YCSB_BRPC_ROCKSDB_BASELINE
#include "db/merged_backends/brpc_baseline/brpc_rocksdb_db.h"
#endif

const std::string rocksdb_path{"/mnt/nvme1/rocksdb_data"};

using namespace std;
using ycsbc::DB;
using ycsbc::DBFactory;

DB* DBFactory::CreateDB(utils::Properties &props) {
  if (props["dbname"] == "basic") {
    return new BasicDB;
  } else if (props["dbname"] == "lock_stl") {
    return new LockStlDB;
  } else if (props["dbname"] == "tbb_rand") {
    return new TbbRandDB;
  } else if (props["dbname"] == "tbb_scan") {
    return new TbbScanDB;
#ifdef YCSB_BRPC_ROCKSDB_BASELINE
  } else if (props["dbname"] == "brpc_rocksdb" ||
             (props["dbname"] == "rocksdb" && !props.GetProperty("server").empty())) {
    return new BrpcRocksDB(
        props.GetProperty("server"),
        props.GetProperty("rdma_device"),
        props.GetProperty("use_rdma", "true"));
#endif
  } else if (props["dbname"] == "rocksdb") {
    std::filesystem::create_directories(rocksdb_path);
    return nullptr;
#ifdef YCSB_NOFDB_BACKEND
  } else if (props["dbname"] == "nofdb") {
    return new NoFDB(props["rdma_device"]);
#endif
  } else {
    return NULL;
  }
}
