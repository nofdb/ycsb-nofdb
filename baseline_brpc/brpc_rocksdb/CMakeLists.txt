cmake_minimum_required(VERSION 3.14)

project(brpcrocksdb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17")
# 指定静态库输出路径
# baseline/lib/librocksdb.a
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/../lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/../lib)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
include(FindProtobuf)
protobuf_generate_cpp(PROTO_SRC PROTO_HEADER "${CMAKE_SOURCE_DIR}/../proto/test.proto")

set(NOFDB_DEPS_PREFIX "" CACHE PATH "Optional common install prefix for dependencies")
set(NOFDB_BRPC_PREFIX "" CACHE PATH "Install prefix for default-mode brpc-nofdb")
set(NOFDB_BRPC_SOURCE_DIR "" CACHE PATH "Optional brpc-nofdb source directory")
set(NOFDB_ROCKSDB_PREFIX "" CACHE PATH "Install prefix for native RocksDB")

set(NOFDB_BRPC_HINT_LIBS
    "${NOFDB_BRPC_PREFIX}/lib"
    "${NOFDB_BRPC_PREFIX}/lib64"
    "${NOFDB_DEPS_PREFIX}/lib"
    "${NOFDB_DEPS_PREFIX}/lib64")
set(NOFDB_BRPC_HINT_INCLUDES
    "${NOFDB_BRPC_PREFIX}/include"
    "${NOFDB_BRPC_SOURCE_DIR}/src"
    "${NOFDB_DEPS_PREFIX}/include")
set(NOFDB_ROCKSDB_HINT_LIBS
    "${NOFDB_ROCKSDB_PREFIX}/lib"
    "${NOFDB_ROCKSDB_PREFIX}/lib64"
    "${NOFDB_DEPS_PREFIX}/lib"
    "${NOFDB_DEPS_PREFIX}/lib64")
set(NOFDB_ROCKSDB_HINT_INCLUDES
    "${NOFDB_ROCKSDB_PREFIX}/include"
    "${NOFDB_DEPS_PREFIX}/include")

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

option(BUILD_RTC_SERVER "Build the RTC variant server" OFF)
message(STATUS "BUILD_RTC_SERVER: ${BUILD_RTC_SERVER}")

# find brpc installation
find_path(BRPC_INCLUDE_DIR NAMES brpc/server.h HINTS ${NOFDB_BRPC_HINT_INCLUDES} REQUIRED)
find_library(BRPC_LIB NAMES brpc libbrpc.a HINTS ${NOFDB_BRPC_HINT_LIBS} REQUIRED)
find_path(GFLAGS_INCLUDE_DIR NAMES gflags/gflags.h HINTS "${NOFDB_DEPS_PREFIX}/include" REQUIRED)
find_library(GFLAGS_LIBRARY NAMES gflags HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_path(GLOG_INCLUDE_DIR NAMES glog/logging.h HINTS "${NOFDB_DEPS_PREFIX}/include" REQUIRED)
find_library(GLOG_LIB NAMES glog HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_library(LEVELDB_LIB NAMES leveldb HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_library(EVENT_LIB NAMES event HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)

set(DYNAMIC_LIB
    ${CMAKE_THREAD_LIBS_INIT}
    ${GFLAGS_LIBRARY}
    ${PROTOBUF_LIBRARIES}
    ${LEVELDB_LIB}
    OpenSSL::Crypto
    OpenSSL::SSL
    ${GLOG_LIB}
    ${EVENT_LIB}
    dl
    )

# find rocksdb static_lib
# /usr/local/lib/librocksdb.a
find_library(ROCKSDB_STATIC_LIB NAMES rocksdb librocksdb.a HINTS ${NOFDB_ROCKSDB_HINT_LIBS} REQUIRED)
if(ROCKSDB_STATIC_LIB)
    message(STATUS "rocksdb static_lib is found: ${ROCKSDB_STATIC_LIB}")
else()
    # exit
    message(FATAL_ERROR "rocksdb static_lib is not found")
endif()

# find rocksdb static_lib headers
# /usr/local/include/rocksdb
find_path(ROCKSDB_INCLUDE_DIR "rocksdb/db.h" HINTS ${NOFDB_ROCKSDB_HINT_INCLUDES} REQUIRED)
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
  ${BRPC_INCLUDE_DIR}
  ${GFLAGS_INCLUDE_DIR}
  ${GLOG_INCLUDE_DIR}
  ${Protobuf_INCLUDE_DIRS}
  ${PROJECT_INCLUDE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}
)

message(STATUS "BRPC_LIB: ${BRPC_LIB}")
message(STATUS "BRPC_INCLUDE_DIR: ${BRPC_INCLUDE_DIR}")
message(STATUS "ROCKSDB_STATIC_LIB: ${ROCKSDB_STATIC_LIB}")
message(STATUS "INCLUDE_DIRS: ${ROCKSDB_INCLUDE_DIR} ${BRPC_INCLUDE_DIR} ${PROJECT_INCLUDE_DIR} ${CMAKE_CURRENT_BINARY_DIR}")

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

if(BUILD_RTC_SERVER)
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
endif()
