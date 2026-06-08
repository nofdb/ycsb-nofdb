cmake_minimum_required(VERSION 3.14)

project(ycsb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(NOFDB_DEFAULT_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(NOFDB_ROOT "${NOFDB_DEFAULT_ROOT}" CACHE PATH "NoFDB superproject root")
set(NOFDB_DEPS_PREFIX "" CACHE PATH "Optional install prefix for NoFDB dependencies")

if(NOT EXISTS "${NOFDB_ROOT}/src/rpc/brpc/CMakeLists.txt")
    message(FATAL_ERROR
        "NOFDB_ROOT must point to the NoFDB superproject. "
        "Expected '${NOFDB_ROOT}/src/rpc/brpc/CMakeLists.txt' to exist.")
endif()

function(ycsb_require_found variable description)
    if(NOT DEFINED ${variable} OR "${${variable}}" STREQUAL "" OR "${${variable}}" MATCHES "-NOTFOUND$")
        message(FATAL_ERROR
            "Missing ${description}. Install CloudLab dependencies first or set "
            "NOFDB_DEPS_PREFIX/CMAKE_PREFIX_PATH explicitly. ${variable}='${${variable}}'")
    endif()
endfunction()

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

find_package(TBB QUIET)
if(NOT TARGET TBB::tbb)
    find_path(TBB_INCLUDE_DIR
        NAMES tbb/concurrent_hash_map.h
        HINTS "${NOFDB_DEPS_PREFIX}/include")
    ycsb_require_found(TBB_INCLUDE_DIR "TBB headers")

    find_library(TBB_LIBRARY
        NAMES tbb
        HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(TBB_LIBRARY "TBB library")

    add_library(TBB::tbb UNKNOWN IMPORTED)
    set_target_properties(TBB::tbb PROPERTIES
        IMPORTED_LOCATION "${TBB_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${TBB_INCLUDE_DIR}")
endif()

set(NOFDB_BRPC_BUILD_SERVERS OFF CACHE BOOL "Build NoFDB brpc server binaries" FORCE)
if(NOT TARGET nofdb_brpc_client)
    add_subdirectory("${NOFDB_ROOT}/src/rpc/brpc" "${CMAKE_BINARY_DIR}/nofdb_brpc")
endif()

set(YCSB_SOURCES
    db/db_factory.cc
    db/hashtable_db.cc
    db/nofdb_db.cc
    core/core_workload.cc
    core/histogram.cc
    core/twitter_trace_workload.cc
    modules/twitter_trace_reader.cc
)

add_executable(ycsb ycsbc.cc ${YCSB_SOURCES})

target_include_directories(ycsb PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(ycsb
    PRIVATE
        TBB::tbb
        nofdb_brpc_client
)

message(STATUS "NOFDB_ROOT: ${NOFDB_ROOT}")
message(STATUS "NOFDB_DEPS_PREFIX: ${NOFDB_DEPS_PREFIX}")
