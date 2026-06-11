cmake_minimum_required(VERSION 3.14)

project(ycsb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O2")
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=address -g")

get_filename_component(NOFDB_DEFAULT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(NOFDB_ROOT "${NOFDB_DEFAULT_ROOT}" CACHE PATH "NoFDB superproject root")
set(NOFDB_DEPS_PREFIX "" CACHE PATH "Optional install prefix for NoFDB dependencies")
set(NOFDB_SPDK_ROOT "${NOFDB_ROOT}/deps/spdk-nofdb" CACHE PATH "SPDK source root for NoFDB plugin")
set(NOFDB_BRPC_ROOT "${NOFDB_ROOT}/deps/brpc-nofdb" CACHE PATH "brpc-nofdb source root for NoFDB plugin")
set(NOFDB_ROCKSDB_BUILD_DIR "${NOFDB_ROOT}/build/deps/rocksdb-nofdb" CACHE PATH "Existing rocksdb-nofdb build dir")

if(NOT EXISTS "${NOFDB_ROOT}/deps/rocksdb-nofdb/CMakeLists.txt")
  message(FATAL_ERROR "NOFDB_ROOT must point to the NoFDB superproject: ${NOFDB_ROOT}")
endif()

option(NOFDB_PLUGIN "allow the NOFDB plugin" ON)
if(NOFDB_PLUGIN)
  add_definitions(-DNOFDB_PLUGIN_ENABLED)
endif()

option(USE_NOFDB_TAG "use nofdb tag" ON)
if(USE_NOFDB_TAG)
  add_definitions(-DUSE_NOFDB_TAG)
endif()
message(STATUS "*** USE_NOFDB_TAG: ${USE_NOFDB_TAG}")

option(NOFDB_ENABLE_DIAGNOSTICS
  "Enable NoFDB/YCSB internal diagnostics and request tracing instrumentation" OFF)
if(NOFDB_ENABLE_DIAGNOSTICS)
  add_definitions(-DNOFDB_ENABLE_DIAGNOSTICS)
endif()
message(STATUS "*** NOFDB_ENABLE_DIAGNOSTICS: ${NOFDB_ENABLE_DIAGNOSTICS}")

option(NOFDB_DIRECT_SINGLE_PROCESS
  "Build single_nofdb for direct single-process diagnostics" OFF)
if(NOFDB_DIRECT_SINGLE_PROCESS)
  add_definitions(-DNOFDB_DIRECT_SINGLE_PROCESS)
endif()
message(STATUS "*** NOFDB_DIRECT_SINGLE_PROCESS: ${NOFDB_DIRECT_SINGLE_PROCESS}")

option(TWITTER_TRACE "twitter trace" OFF)
if(TWITTER_TRACE)
    add_definitions(-DTWITTER_TRACE)
endif()
message(STATUS "*** TWITTER_TRACE: ${TWITTER_TRACE}")

list(APPEND CMAKE_PREFIX_PATH "/usr/local")

set(SOURCE_DIRS 
    ${CMAKE_SOURCE_DIR}/db 
    ${CMAKE_SOURCE_DIR}/core 
    ${CMAKE_SOURCE_DIR}/lib)

set(PROJECT_INCLUDE_DIRS 
    ${CMAKE_SOURCE_DIR})

find_package(Threads REQUIRED)
find_library(GLOG_LIB NAMES glog REQUIRED)

###### brpc ######
#include(FindProtobuf)
#find_library(GLOG_LIB NAMES glog REQUIRED)
#find_library(BRPC_LIB NAMES brpc REQUIRED)
#find_library(GFLAGS_LIBRARY NAMES gflags REQUIRED)
#find_library(LEVELDB_LIB NAMES leveldb REQUIRED)
#find_library(EVENT_LIB NAMES event REQUIRED)

#set(BRPC_DYNAMIC_LIB
#    ${CMAKE_THREAD_LIBS_INIT}
#    ${GFLAGS_LIBRARY}
#    ${PROTOBUF_LIBRARIES}
#    ${LEVELDB_LIB}
#    ${OPENSSL_CRYPTO_LIBRARY}
#    ${OPENSSL_SSL_LIBRARY}
#    ${GLOG_LIB}
#    ${EVENT_LIB}
#    dl
#)
###### brpc end ######

# find TBB
find_package(TBB REQUIRED)
message(STATUS "Using TBB ${TBB_VERSION}")

set(NOFDB_ROCKSDB_IMPORTED_LIB "${NOFDB_ROCKSDB_BUILD_DIR}/librocksdb.a")
if(EXISTS "${NOFDB_ROCKSDB_IMPORTED_LIB}")
  add_library(rocksdb_nofdb STATIC IMPORTED)
  set_target_properties(rocksdb_nofdb PROPERTIES
    IMPORTED_LOCATION "${NOFDB_ROCKSDB_IMPORTED_LIB}"
    INTERFACE_INCLUDE_DIRECTORIES "${NOFDB_ROOT}/deps/rocksdb-nofdb/include;${NOFDB_ROOT}/deps/rocksdb-nofdb")
  include("${NOFDB_ROOT}/deps/rocksdb-nofdb/db/nofdb/table/cmake/FindSPDK.cmake")
  set(NOFDB_ROCKSDB_TARGET rocksdb_nofdb)
else()
  set(NOFDB_PLUGIN ON CACHE BOOL "allow the NOFDB plugin" FORCE)
  add_subdirectory("${NOFDB_ROOT}/deps/rocksdb-nofdb" "${CMAKE_BINARY_DIR}/rocksdb-nofdb")
  set(NOFDB_ROCKSDB_TARGET rocksdb)
endif()

# 递归获取源文件
file(GLOB_RECURSE SOURCES
    ${CMAKE_SOURCE_DIR}/db/*.cc
    ${CMAKE_SOURCE_DIR}/lib/*.cc
    ${CMAKE_SOURCE_DIR}/core/*.cc
    ${CMAKE_SOURCE_DIR}/modules/*.cc
)

add_executable(ycsb)
# 指定源文件
target_sources(ycsb PUBLIC ${CMAKE_SOURCE_DIR}/ycsbc.cc ${SOURCES})
# 指定包含目录
target_include_directories(ycsb PRIVATE
    ${PROJECT_INCLUDE_DIRS}
    "${NOFDB_ROOT}/deps/rocksdb-nofdb/include"
    "${NOFDB_ROOT}/deps/rocksdb-nofdb")
message(STATUS "INCLUDE_DIRS: ${PROJECT_INCLUDE_DIRS}")

target_link_libraries(ycsb PRIVATE
        TBB::tbb
        ${NOFDB_ROCKSDB_TARGET}
        ${SPDK_LIBRARY_DEPENDENCIES}
        ${GLOG_LIB}
        pthread
        dl
        rt
        snappy
        gflags
        z
        lz4
        zstd
        ssl
        crypto)

message(STATUS "NOFDB_ROOT: ${NOFDB_ROOT}")
message(STATUS "NOFDB_ROCKSDB_BUILD_DIR: ${NOFDB_ROCKSDB_BUILD_DIR}")
message(STATUS "NOFDB_SPDK_ROOT: ${NOFDB_SPDK_ROOT}")
