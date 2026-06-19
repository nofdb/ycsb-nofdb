//
//  basic_db.cc
//  YCSB-C
//
//  Created by Jinglei Ren on 12/17/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#include "db/db_factory.h"

#include <string>
#include "db/basic_db.h"
#include "db/lock_stl_db.h"
#include "db/tbb_rand_db.h"
#include "db/tbb_scan_db.h"
#ifdef YCSB_NOFDB_LEGACY_BACKEND
#include "db/nofdb_db.h"
#endif
#ifdef YCSB_NOFDB_BACKEND
#include "db/merged_backends/full_nofdb/full_nofdb_db.h"
#endif
#ifdef YCSB_BRPC_ROCKSDB_BASELINE
#include "db/merged_backends/brpc_baseline/brpc_rocksdb_db.h"
#endif
#ifdef YCSB_DIRECT_ROCKSDB_BACKEND
#include "db/merged_backends/direct/rocksdb_db.h"
#endif
#ifdef YCSB_BLOBFS_ROCKSDB_BACKEND
#include "db/merged_backends/direct/blobfs_rocksdb_db.h"
#endif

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
#ifdef YCSB_DIRECT_ROCKSDB_BACKEND
  } else if (props["dbname"] == "rocksdb") {
    return new RocksDB(props);
#else
  } else if (props["dbname"] == "rocksdb") {
    return nullptr;
#endif
#ifdef YCSB_BLOBFS_ROCKSDB_BACKEND
  } else if (props["dbname"] == "rocksdb_blobfs") {
    return new BlobfsRocksDB(props);
#else
  } else if (props["dbname"] == "rocksdb_blobfs") {
    return nullptr;
#endif
#ifdef YCSB_NOFDB_LEGACY_BACKEND
  } else if (props["dbname"] == "nofdb") {
    return new NoFDB(props["rdma_device"]);
#endif
#ifdef YCSB_NOFDB_BACKEND
  } else if (props["dbname"] == "nofdb_full" ||
             props["dbname"] == "nofdb_full_tcp" ||
             props["dbname"] == "nofdb_full_tcp_legacy" ||
             props["dbname"] == "nofdb_full_rdma") {
    return new FullNoFDB(props);
#endif
  } else {
    return NULL;
  }
}
