//
//  basic_db.cc
//  YCSB-C
//
//  Created by Jinglei Ren on 12/17/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#include "db_factory.h"

#include <filesystem>
#include <string>
#include "db/basic_db.h"
#include "db/lock_stl_db.h"
#include "db/tbb_rand_db.h"
#include "db/tbb_scan_db.h"
#include "db/rocksdb_db.h"
#include "db/single_nofdb_db.h"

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
  } else if (props["dbname"] == "rocksdb") {
    const std::string db_path =
        props.GetProperty("rocksdb_path", props.GetProperty("db_path", rocksdb_path));
    std::filesystem::create_directories(db_path);
    return new RocksDB(db_path.c_str());
  }else if (props["dbname"] == "single_nofdb") {
    const std::string db_path = props.GetProperty(
        "nofdb_db_path", props.GetProperty("rocksdb_path",
                                           props.GetProperty("db_path", rocksdb_path)));
    const uint64_t wal_buffer_size = std::stoull(props.GetProperty("wal_buffer_size", "4096"));
    const uint64_t thread_num =
        std::stoull(props.GetProperty("nofdb_thread_num",
                                      props.GetProperty("threadcount", "1")));
    const uint64_t whoami =
        std::stoull(props.GetProperty("nofdb_whoami", "0"));
    std::filesystem::create_directories(db_path);
#ifdef USE_NOFDB_TAG
    return new SingleNoFDB(db_path.c_str(), thread_num, wal_buffer_size, whoami);
#else
    std::cerr << "Can't use single_nofdb while USE_NOFDB_TAG is undefined" << std::endl;
    return NULL;
#endif
  }else {
    return NULL;
  }
}
