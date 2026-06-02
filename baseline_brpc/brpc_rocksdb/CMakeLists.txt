cmake_minimum_required(VERSION 3.14)

project(brpcrocksdb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17")
# 指定静态库输出路径
# baseline/lib/librocksdb.a
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/../lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/../lib)

find_package(Threads REQUIRED)
include(FindProtobuf)
protobuf_generate_cpp(PROTO_SRC PROTO_HEADER "${CMAKE_SOURCE_DIR}/../proto/test.proto")

# DEBUG mode
# cmake -DDEBUG=ON
option(DEBUG "debug" OFF)
if(DEBUG)
    add_definitions(-DDEBUG)
endif()
message(STATUS "DEBUG: ${DEBUG}")

# enable CPU monitor
# cmake -DCPU_MONITOR=ON
option(CPU_MONITOR "CPU monitor" ON)
if (CPU_MONITOR)
    add_definitions(-DCPU_MONITOR)
endif()
message(STATUS "CPU_MONITOR: ${CPU_MONITOR}")

# enable stats recorder
# cmake -DSTATS_RECORDER=ON
option(STATS_RECORDER "stats recorder" ON)
if (STATS_RECORDER)
    add_definitions(-DSTATS_RECORDER)
endif()
message(STATUS "STATS_RECORDER: ${STATS_RECORDER}")

# find brpc installation
find_library(GLOG_LIB NAMES glog REQUIRED)
find_library(BRPC_LIB NAMES brpc REQUIRED)
find_library(GFLAGS_LIBRARY NAMES gflags REQUIRED)
find_library(LEVELDB_LIB NAMES leveldb REQUIRED)
find_library(EVENT_LIB NAMES event REQUIRED)

set(DYNAMIC_LIB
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

# include directories
set(PROJECT_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/../include")

include_directories(
  ${ROCKSDB_INCLUDE_DIR}
  ${PROJECT_INCLUDE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}
)

message(STATUS "INCLUDE_DIRS: ${ROCKSDB_INCLUDE_DIR} ${PROJECT_INCLUDE_DIR} ${CMAKE_CURRENT_BINARY_DIR}")

add_executable(rocksdb_server_brpc 
              ${CMAKE_SOURCE_DIR}/rocksdb_client_brpc.cc
              ${CMAKE_SOURCE_DIR}/rocksdb_server_brpc.cc
              ${PROTO_SRC} ${PROTO_HEADER})

target_link_libraries(rocksdb_server_brpc
                      ${BRPC_LIB}
                      ${ROCKSDB_STATIC_LIB}
                      ${DYNAMIC_LIB}
                      -lpthread -ldl -lrt -lsnappy -lgflags -lz -lbz2 -llz4 -lzstd
                      -lssl -lcrypto)

add_executable(rocksdb_server_brpc_rtc
            ${CMAKE_SOURCE_DIR}/rocksdb_client_brpc.cc
            ${CMAKE_SOURCE_DIR}/rocksdb_server_brpc_rtc.cc
            ${PROTO_SRC} ${PROTO_HEADER})
        
target_link_libraries(rocksdb_server_brpc_rtc
                        ${BRPC_LIB}
                        ${ROCKSDB_STATIC_LIB}
                        ${DYNAMIC_LIB}
                        -lpthread -ldl -lrt -lsnappy -lgflags -lz -lbz2 -llz4 -lzstd
                        -lssl -lcrypto)