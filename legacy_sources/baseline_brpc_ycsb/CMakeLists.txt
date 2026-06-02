cmake_minimum_required(VERSION 3.14)

project(ycsb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17")

# ycsb 根目录作为 include 起始路径
set(YCSB_INCLUDE_DIR 
    ${CMAKE_SOURCE_DIR})

set(BRPC_ROCKSDB_INCLUDE_DIR
    ${CMAKE_SOURCE_DIR}/../include)

find_package(Threads REQUIRED)
include(FindProtobuf)
protobuf_generate_cpp(PROTO_SRC PROTO_HEADER "${CMAKE_SOURCE_DIR}/../proto/test.proto")

# find TBB
find_package(TBB REQUIRED)
message(STATUS "Using TBB ${TBB_VERSION}")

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

# find rocksdb static_lib
# /usr/local/lib/librocksdb.a
find_library(ROCKSDB_STATIC_LIB rocksdb REQUIRED)
if(ROCKSDB_STATIC_LIB)
    message(STATUS "rocksdb static_lib is found: ${ROCKSDB_STATIC_LIB}")
else()
    # exit
    message(FATAL_ERROR "rocksdb static_lib is not found")
endif()

# find rocksdb static_lib headers
# /usr/local/include/rocksdb
find_path(ROCKSDB_INCLUDE_DIR "rocksdb/db.h" REQUIRED)
if (ROCKSDB_INCLUDE_DIR)
    message(STATUS "rocksdb headers are found: ${ROCKSDB_INCLUDE_DIR}")
else()
    # exit
    message(FATAL_ERROR "rocksdb header is not found")
endif()

# 递归获取源文件
file(GLOB_RECURSE SOURCES
    ${CMAKE_SOURCE_DIR}/db/*.cc
    ${CMAKE_SOURCE_DIR}/lib/*.cc
    ${CMAKE_SOURCE_DIR}/core/*.cc
)

add_executable(ycsb)
# 指定源文件
target_sources(ycsb PUBLIC 
               ${CMAKE_SOURCE_DIR}/ycsbc.cc 
               ${SOURCES}
               ${CMAKE_SOURCE_DIR}/../brpc_rocksdb/rocksdb_client_brpc.cc
               ${PROTO_SRC} ${PROTO_HEADER})

# 指定包含目录
target_include_directories(ycsb PRIVATE
    ${ROCKSDB_INCLUDE_DIR}
    ${BRPC_ROCKSDB_INCLUDE_DIR}
    ${YCSB_INCLUDE_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
    )
message(STATUS "INCLUDE_DIRS: ${ROCKSDB_INCLUDE_DIR} ${BRPC_ROCKSDB_INCLUDE_DIR} ${YCSB_INCLUDE_DIR}")

target_link_libraries(ycsb PRIVATE
        TBB::tbb
        ${ROCKSDB_STATIC_LIB}
        ${BRPC_LIB}
        ${BRPC_DYNAMIC_LIB}
        -lpthread -ldl -lrt -lsnappy -lgflags -lz -lbz2 -llz4 -lzstd
        -lssl -lcrypto)