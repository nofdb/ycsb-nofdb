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
set(NOFDB_ROOT "" CACHE PATH "NoFDB repository root, required for BlobFS backend")
set(NOFDB_SPDK_ROOT "" CACHE PATH "SPDK root, required for BlobFS backend")
set(NOFDB_BRPC_PREFIX "" CACHE PATH "Install prefix for default-mode brpc-nofdb")
set(NOFDB_BRPC_SOURCE_DIR "" CACHE PATH "Optional brpc-nofdb source directory")
set(NOFDB_ROCKSDB_PREFIX "" CACHE PATH "Install prefix for native RocksDB")
option(BRPC_ROCKSDB_BLOBFS_BACKEND "Build BlobFS/replicated-bdev backend support" OFF)
option(BRPC_ROCKSDB_BLOBFS_NO_RTTI
    "Build BlobFS RocksDB Env sources without RTTI to match native RocksDB" ON)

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
message(STATUS "BRPC_ROCKSDB_BLOBFS_BACKEND: ${BRPC_ROCKSDB_BLOBFS_BACKEND}")
message(STATUS "BRPC_ROCKSDB_BLOBFS_NO_RTTI: ${BRPC_ROCKSDB_BLOBFS_NO_RTTI}")
add_definitions(-DBRPC_WITH_RDMA=1)

set(BRPC_ROCKSDB_EXTRA_SOURCES)
set(BRPC_ROCKSDB_EXTRA_INCLUDE_DIRS)
set(BRPC_ROCKSDB_EXTRA_COMPILE_OPTIONS)
set(BRPC_ROCKSDB_EXTRA_LINK_LIBS)

if(BRPC_ROCKSDB_BLOBFS_BACKEND)
    if(NOT NOFDB_ROOT)
        message(FATAL_ERROR "NOFDB_ROOT is required when BRPC_ROCKSDB_BLOBFS_BACKEND=ON")
    endif()
    if(NOT NOFDB_SPDK_ROOT)
        message(FATAL_ERROR "NOFDB_SPDK_ROOT is required when BRPC_ROCKSDB_BLOBFS_BACKEND=ON")
    endif()
    if(NOT EXISTS "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc")
        message(FATAL_ERROR
            "SPDK BlobFS RocksDB Env source not found: "
            "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc")
    endif()

    find_package(PkgConfig REQUIRED)
    set(BRPC_ROCKSDB_SPDK_PKG_CONFIG_PATH "${NOFDB_SPDK_ROOT}/build/lib/pkgconfig")
    if(NOT IS_DIRECTORY "${BRPC_ROCKSDB_SPDK_PKG_CONFIG_PATH}")
        message(FATAL_ERROR
            "SPDK pkg-config directory not found: "
            "${BRPC_ROCKSDB_SPDK_PKG_CONFIG_PATH}. Build deps/spdk-nofdb "
            "before enabling BRPC_ROCKSDB_BLOBFS_BACKEND.")
    endif()
    set(ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:${BRPC_ROCKSDB_SPDK_PKG_CONFIG_PATH}")
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --cflags
            spdk_event spdk_event_bdev spdk_env_dpdk
        OUTPUT_VARIABLE BRPC_ROCKSDB_SPDK_CFLAGS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE BRPC_ROCKSDB_SPDK_CFLAGS_RESULT)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --libs
            spdk_event spdk_event_bdev spdk_env_dpdk
        OUTPUT_VARIABLE BRPC_ROCKSDB_SPDK_LIBS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE BRPC_ROCKSDB_SPDK_LIBS_RESULT)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --libs --static spdk_syslibs
        OUTPUT_VARIABLE BRPC_ROCKSDB_SPDK_SYSLIBS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE BRPC_ROCKSDB_SPDK_SYSLIBS_RESULT)
    if(NOT BRPC_ROCKSDB_SPDK_CFLAGS_RESULT EQUAL 0 OR
       NOT BRPC_ROCKSDB_SPDK_LIBS_RESULT EQUAL 0 OR
       NOT BRPC_ROCKSDB_SPDK_SYSLIBS_RESULT EQUAL 0)
        message(FATAL_ERROR
            "pkg-config failed for SPDK BlobFS linkage. "
            "PKG_CONFIG_PATH=${BRPC_ROCKSDB_SPDK_PKG_CONFIG_PATH}")
    endif()
    separate_arguments(BRPC_ROCKSDB_SPDK_CFLAGS UNIX_COMMAND
        "${BRPC_ROCKSDB_SPDK_CFLAGS_RAW}")
    separate_arguments(BRPC_ROCKSDB_SPDK_LIBS UNIX_COMMAND
        "${BRPC_ROCKSDB_SPDK_LIBS_RAW}")
    separate_arguments(BRPC_ROCKSDB_SPDK_SYSLIBS UNIX_COMMAND
        "${BRPC_ROCKSDB_SPDK_SYSLIBS_RAW}")

    list(APPEND BRPC_ROCKSDB_EXTRA_SOURCES
        "${NOFDB_ROOT}/src/storage/kv_latency_trace/src/request_trace.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_env_monitor.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_instrumented_env.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/rocksdb_blobfs_env.cc"
        "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc")
    list(APPEND BRPC_ROCKSDB_EXTRA_INCLUDE_DIRS
        "${NOFDB_ROOT}"
        "${NOFDB_ROOT}/src/storage/kv_latency_trace/include"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/include"
        "${NOFDB_ROOT}/src/storage/replicated_bdev/include"
        "${NOFDB_ROOT}/src/storage/replicated_bdev/src/spdk"
        "${NOFDB_SPDK_ROOT}/include")
    list(APPEND BRPC_ROCKSDB_EXTRA_COMPILE_OPTIONS
        ${BRPC_ROCKSDB_SPDK_CFLAGS})
    list(APPEND BRPC_ROCKSDB_EXTRA_LINK_LIBS
        -Wl,--whole-archive
        -Wl,-Bstatic
        ${BRPC_ROCKSDB_SPDK_LIBS}
        -Wl,-Bdynamic
        -Wl,--no-whole-archive
        ${BRPC_ROCKSDB_SPDK_SYSLIBS})
endif()

# find brpc installation
find_path(BRPC_INCLUDE_DIR NAMES brpc/server.h HINTS ${NOFDB_BRPC_HINT_INCLUDES} REQUIRED)
find_library(BRPC_LIB NAMES brpc libbrpc.a HINTS ${NOFDB_BRPC_HINT_LIBS} REQUIRED)
find_path(GFLAGS_INCLUDE_DIR NAMES gflags/gflags.h HINTS "${NOFDB_DEPS_PREFIX}/include" REQUIRED)
find_library(GFLAGS_LIBRARY NAMES gflags HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_path(GLOG_INCLUDE_DIR NAMES glog/logging.h HINTS "${NOFDB_DEPS_PREFIX}/include" REQUIRED)
find_library(GLOG_LIB NAMES glog HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_library(LEVELDB_LIB NAMES leveldb HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_library(EVENT_LIB NAMES event HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_library(IBVERBS_LIB NAMES ibverbs HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)
find_library(RDMACM_LIB NAMES rdmacm HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64" REQUIRED)

set(DYNAMIC_LIB
    ${CMAKE_THREAD_LIBS_INIT}
    ${GFLAGS_LIBRARY}
    ${PROTOBUF_LIBRARIES}
    ${LEVELDB_LIB}
    OpenSSL::Crypto
    OpenSSL::SSL
    ${GLOG_LIB}
    ${EVENT_LIB}
    ${IBVERBS_LIB}
    ${RDMACM_LIB}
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
  ${BRPC_ROCKSDB_EXTRA_INCLUDE_DIRS}
  ${CMAKE_CURRENT_BINARY_DIR}
)

message(STATUS "BRPC_LIB: ${BRPC_LIB}")
message(STATUS "BRPC_INCLUDE_DIR: ${BRPC_INCLUDE_DIR}")
message(STATUS "ROCKSDB_STATIC_LIB: ${ROCKSDB_STATIC_LIB}")
message(STATUS "INCLUDE_DIRS: ${ROCKSDB_INCLUDE_DIR} ${BRPC_INCLUDE_DIR} ${PROJECT_INCLUDE_DIR} ${CMAKE_CURRENT_BINARY_DIR}")

add_executable(rocksdb_server_brpc 
              ${CMAKE_SOURCE_DIR}/rocksdb_client_brpc.cc
              ${CMAKE_SOURCE_DIR}/rocksdb_server_brpc.cc
              ${BRPC_ROCKSDB_EXTRA_SOURCES}
              ${PROTO_SRC} ${PROTO_HEADER})
target_compile_definitions(rocksdb_server_brpc PRIVATE BRPC_WITH_RDMA=1)

if(BRPC_ROCKSDB_BLOBFS_BACKEND)
  target_compile_definitions(rocksdb_server_brpc PRIVATE BRPC_ROCKSDB_ENABLE_BLOBFS)
  target_compile_options(rocksdb_server_brpc PRIVATE ${BRPC_ROCKSDB_EXTRA_COMPILE_OPTIONS})
  if(BRPC_ROCKSDB_BLOBFS_NO_RTTI)
    set_source_files_properties(
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_env_monitor.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_instrumented_env.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/rocksdb_blobfs_env.cc"
        "${NOFDB_ROOT}/src/storage/kv_latency_trace/src/request_trace.cc"
        "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc"
        PROPERTIES COMPILE_OPTIONS "-fno-rtti")
  endif()
endif()

target_link_libraries(rocksdb_server_brpc
                      ${BRPC_LIB}
                      ${ROCKSDB_STATIC_LIB}
                      ${BRPC_ROCKSDB_EXTRA_LINK_LIBS}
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
