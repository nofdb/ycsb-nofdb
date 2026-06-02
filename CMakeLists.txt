cmake_minimum_required(VERSION 3.14)

project(ycsb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17")

# DEBUG mode
# 一些信息内容输出
# cmake -DDEBUG=ON
option(DEBUG "debug" OFF)
if(DEBUG)
    add_definitions(-DDEBUG)
endif()
message(STATUS "*** DEBUG: ${DEBUG}")

# 是否开启心跳检测
# cmake -DCHECK_ALIVE=ON
option(CHECK_ALIVE "check alive" OFF)
if (CHECK_ALIVE)
    add_definitions(-DCHECK_ALIVE)
endif()
message(STATUS "*** CHECK_ALIVE: ${CHECK_ALIVE}")

# 是否记录实时 QPS
# cmake -DQPS_RECORD=ON
option(QPS_RECORD "qps record" OFF)
if (QPS_RECORD)
    add_definitions(-DQPS_RECORD)
endif()
message(STATUS "*** QPS_RECORD: ${QPS_RECORD}")

# 是否开启 RPC 副本
# cmake -DRPC_REPLICA=ON
option(RPC_REPLICA "rpc replica" OFF)
if (RPC_REPLICA)
    add_definitions(-DRPC_REPLICA)
endif()
message(STATUS "*** RPC_REPLICA: ${RPC_REPLICA}")

option(TWITTER_TRACE "twitter trace" OFF)
if(TWITTER_TRACE)
    add_definitions(-DTWITTER_TRACE)
endif()
message(STATUS "*** TWITTER_TRACE: ${TWITTER_TRACE}")

find_package(Threads REQUIRED)

# find TBB
find_package(TBB REQUIRED)
message(STATUS "Using TBB ${TBB_VERSION}")

# find Protobuf installation
include(FindProtobuf)

# Proto file
protobuf_generate_cpp(PROTO_SRC PROTO_HEADER "${CMAKE_SOURCE_DIR}/../rpc_brpc/proto/db.proto")

# find brpc installation
find_library(GLOG_LIB NAMES glog REQUIRED)
find_library(BRPC_LIB NAMES brpc REQUIRED)
find_library(GFLAGS_LIBRARY NAMES gflags REQUIRED)
find_library(LEVELDB_LIB NAMES leveldb REQUIRED)
find_library(EVENT_LIB NAMES event REQUIRED)

set(BRPC_DYNAMIC_LIB
    ${CMAKE_THREAD_LIBS_INIT}
    ${GFLAGS_LIBRARY}
    ${PROTOBUF_LIBRARIES}
    ${LEVELDB_LIB}
    ${OPENSSL_CRYPTO_LIBRARY}
    ${OPENSSL_SSL_LIBRARY}
    ${GLOG_LIB}
    ${EVENT_LIB}
    dl
    )

# ycsb 根目录作为 include 起始路径
set(YCSB_INCLUDE_DIR
    ${CMAKE_SOURCE_DIR})
set(NOFDB_INCLUDE_DIRS
    ${CMAKE_SOURCE_DIR}/../rpc_brpc/include
    ${CMAKE_SOURCE_DIR}/../monitor/include
    ${CMAKE_SOURCE_DIR}/../rocksdb)

# 指定包含目录
include_directories(
    ${CMAKE_CURRENT_BINARY_DIR}
    ${ROCKSDB_INCLUDE_DIR}
    ${NOFDB_INCLUDE_DIRS}
    ${YCSB_INCLUDE_DIR})
message(STATUS "INCLUDE_DIRS: ${CMAKE_CURRENT_BINARY_DIR} ${ROCKSDB_INCLUDE_DIR} ${NOFDB_INCLUDE_DIRS} ${YCSB_INCLUDE_DIR}")

# 递归获取源文件
file(GLOB_RECURSE SOURCES
    ${CMAKE_SOURCE_DIR}/db/*.cc
    ${CMAKE_SOURCE_DIR}/lib/*.cc
    ${CMAKE_SOURCE_DIR}/core/*.cc
    ${CMAKE_SOURCE_DIR}/modules/*.cc)

add_executable(ycsb ${CMAKE_SOURCE_DIR}/ycsbc.cc 
                    ${SOURCES}
                    ${CMAKE_SOURCE_DIR}/../rpc_brpc/src/nofdb_client.cc
                    ${CMAKE_SOURCE_DIR}/../rpc_brpc/src/nofdb_connection.cc
                    ${CMAKE_SOURCE_DIR}/../monitor/src/nofdb_monitor_brpc.cc
                    ${PROTO_SRC} ${PROTO_HEADER})

target_link_libraries(ycsb
        TBB::tbb
        ${BRPC_LIB}
        ${BRPC_DYNAMIC_LIB}
        -lpthread -ldl -lrt -lsnappy -lgflags -lz -lbz2 -llz4 -lzstd
        -lssl -lcrypto)