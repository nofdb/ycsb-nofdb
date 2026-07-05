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

option(YCSB_USE_GLOG "Initialize and link glog from the YCSB main program" ON)
if(YCSB_USE_GLOG)
    add_compile_definitions(YCSB_USE_GLOG)
endif()
message(STATUS "*** YCSB_USE_GLOG: ${YCSB_USE_GLOG}")

find_package(Threads REQUIRED)
find_package(Protobuf REQUIRED)

option(YCSB_BRPC_ROCKSDB_BASELINE "Enable bRPC + native RocksDB YCSB baseline backend" ON)
message(STATUS "*** YCSB_BRPC_ROCKSDB_BASELINE: ${YCSB_BRPC_ROCKSDB_BASELINE}")

option(YCSB_DIRECT_ROCKSDB_BACKEND
    "Enable local native RocksDB YCSB backend for filesystem baselines" OFF)
message(STATUS "*** YCSB_DIRECT_ROCKSDB_BACKEND: ${YCSB_DIRECT_ROCKSDB_BACKEND}")
option(YCSB_DIRECT_ROCKSDB_NO_RTTI
    "Build direct RocksDB Env monitor sources without RTTI to match the default RocksDB static library" ON)
message(STATUS "*** YCSB_DIRECT_ROCKSDB_NO_RTTI: ${YCSB_DIRECT_ROCKSDB_NO_RTTI}")

option(YCSB_BLOBFS_ROCKSDB_BACKEND
    "Enable local RocksDB backend backed by SPDK BlobFS Env" OFF)
message(STATUS "*** YCSB_BLOBFS_ROCKSDB_BACKEND: ${YCSB_BLOBFS_ROCKSDB_BACKEND}")
option(YCSB_BLOBFS_ROCKSDB_NO_RTTI
    "Build BlobFS RocksDB backend without RTTI to match the default RocksDB static library" ON)
message(STATUS "*** YCSB_BLOBFS_ROCKSDB_NO_RTTI: ${YCSB_BLOBFS_ROCKSDB_NO_RTTI}")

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

if(YCSB_USE_GLOG)
    find_library(YCSB_GLOG_LIB NAMES glog HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_GLOG_LIB "glog library")
endif()

option(YCSB_NOFDB_BACKEND "Enable NoFDB YCSB backend" ON)
message(STATUS "*** YCSB_NOFDB_BACKEND: ${YCSB_NOFDB_BACKEND}")
option(YCSB_NOFDB_LEGACY_BACKEND
    "Enable legacy monitor-backed NoFDB YCSB backend" ON)
message(STATUS "*** YCSB_NOFDB_LEGACY_BACKEND: ${YCSB_NOFDB_LEGACY_BACKEND}")

option(YCSB_NOFDB_LOCAL_OWNER
    "Build dedicated local-owner NoFDB YCSB runner" OFF)
option(USE_NOFDB_TAG "Enable direct NoFDB backend sources" ON)
option(NOFDB_LOCAL_PROCESS_PROFILE
    "Build NoFDB local-process performance profile for local-owner YCSB diagnostics" OFF)
option(NOFDB_ENABLE_DIAGNOSTICS
    "Enable NoFDB/YCSB diagnostics in local runners" OFF)
option(NOFDB_IO_ENGINE_BREAKDOWN_STATS
    "Enable source-aware NoFDB io engine traffic counter export" OFF)
option(NOFDB_WAL_BUFFERED_NVMEOF_MODE
    "Build NoFDB/YCSB objects with WAL buffered NVMe-oF mode enabled" OFF)
option(NOFDB_BACKGROUND_CHUNKED_WRITE
    "Build NoFDB/YCSB objects with chunked background write enabled" ON)
option(NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL
    "Build NoFDB/YCSB objects with the larger SST slot pool used only by Eval11 recovery-image construction" OFF)
set(NOFDB_SPDK_ROOT "${NOFDB_ROOT}/deps/spdk-nofdb" CACHE PATH
    "SPDK source root for NoFDB plugin")
set(NOFDB_BRPC_ROOT "${NOFDB_ROOT}/deps/brpc-nofdb" CACHE PATH
    "brpc-nofdb source root for NoFDB plugin")
set(NOFDB_ROCKSDB_BUILD_DIR "${NOFDB_ROOT}/build/deps/rocksdb-nofdb" CACHE PATH
    "Existing rocksdb-nofdb build dir")
message(STATUS "*** YCSB_NOFDB_LOCAL_OWNER: ${YCSB_NOFDB_LOCAL_OWNER}")
message(STATUS "*** USE_NOFDB_TAG: ${USE_NOFDB_TAG}")
message(STATUS "*** NOFDB_LOCAL_PROCESS_PROFILE: ${NOFDB_LOCAL_PROCESS_PROFILE}")
message(STATUS "*** NOFDB_ENABLE_DIAGNOSTICS: ${NOFDB_ENABLE_DIAGNOSTICS}")
message(STATUS "*** NOFDB_IO_ENGINE_BREAKDOWN_STATS: ${NOFDB_IO_ENGINE_BREAKDOWN_STATS}")
message(STATUS "*** NOFDB_WAL_BUFFERED_NVMEOF_MODE: ${NOFDB_WAL_BUFFERED_NVMEOF_MODE}")
message(STATUS "*** NOFDB_BACKGROUND_CHUNKED_WRITE: ${NOFDB_BACKGROUND_CHUNKED_WRITE}")
if(NOFDB_BACKGROUND_CHUNKED_WRITE)
    add_compile_definitions(NOFDB_BACKGROUND_CHUNKED_WRITE=1)
else()
    add_compile_definitions(NOFDB_BACKGROUND_CHUNKED_WRITE=0)
endif()

if(YCSB_NOFDB_BACKEND)
    add_compile_definitions(YCSB_NOFDB_BACKEND)
    if(YCSB_NOFDB_LEGACY_BACKEND)
        add_compile_definitions(YCSB_NOFDB_LEGACY_BACKEND)
    endif()
    set(NOFDB_BRPC_BUILD_LEGACY_CLIENT "${YCSB_NOFDB_LEGACY_BACKEND}"
        CACHE BOOL "Build legacy monitor-backed NoFDBClient wrapper" FORCE)
    set(NOFDB_BRPC_BUILD_SERVERS OFF CACHE BOOL "Build NoFDB brpc server binaries" FORCE)
    if(NOT TARGET nofdb_brpc_client)
        add_subdirectory("${NOFDB_ROOT}/src/rpc/brpc" "${CMAKE_BINARY_DIR}/nofdb_brpc")
    endif()
endif()

set(YCSB_SOURCES
    db/db_factory.cc
    db/hashtable_db.cc
    core/core_workload.cc
    core/histogram.cc
    core/twitter_trace_workload.cc
    modules/twitter_trace_reader.cc
)

if(YCSB_NOFDB_BACKEND)
    list(APPEND YCSB_SOURCES
        db/merged_backends/full_nofdb/full_nofdb_db.cc)
    if(YCSB_NOFDB_LEGACY_BACKEND)
        list(APPEND YCSB_SOURCES db/nofdb_db.cc)
    endif()
endif()

if(YCSB_BRPC_ROCKSDB_BASELINE)
    find_package(OpenSSL REQUIRED)
    find_path(YCSB_BRPC_INCLUDE_DIR
        NAMES brpc/rdma/rdma_helper.h
        HINTS "${NOFDB_DEPS_PREFIX}/include")
    ycsb_require_found(YCSB_BRPC_INCLUDE_DIR "bRPC headers")

    find_library(YCSB_BRPC_LIB
        NAMES brpc libbrpc.a
        HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_BRPC_LIB "bRPC library")
    find_library(YCSB_GFLAGS_LIB NAMES gflags HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_GFLAGS_LIB "gflags library")
    find_library(YCSB_GLOG_LIB NAMES glog HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_GLOG_LIB "glog library for bRPC baseline")
    find_library(YCSB_LEVELDB_LIB NAMES leveldb HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_LEVELDB_LIB "LevelDB library")
    find_library(YCSB_EVENT_LIB NAMES event HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_EVENT_LIB "libevent library")
    find_library(YCSB_IBVERBS_LIB NAMES ibverbs HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_IBVERBS_LIB "libibverbs library")
    find_library(YCSB_RDMACM_LIB NAMES rdmacm HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_RDMACM_LIB "librdmacm library")

    add_compile_definitions(YCSB_BRPC_ROCKSDB_BASELINE)
    protobuf_generate_cpp(YCSB_BRPC_ROCKSDB_PROTO_SRCS YCSB_BRPC_ROCKSDB_PROTO_HDRS
        "${CMAKE_CURRENT_SOURCE_DIR}/baseline_brpc/proto/test.proto")
    list(APPEND YCSB_SOURCES
        db/merged_backends/brpc_baseline/brpc_rocksdb_db.cc
        baseline_brpc/brpc_rocksdb/rocksdb_client_brpc.cc
        ${YCSB_BRPC_ROCKSDB_PROTO_SRCS}
        ${YCSB_BRPC_ROCKSDB_PROTO_HDRS}
    )
endif()

if(YCSB_DIRECT_ROCKSDB_BACKEND)
    find_path(YCSB_DIRECT_ROCKSDB_INCLUDE_DIR
        NAMES rocksdb/db.h
        HINTS "${NOFDB_DEPS_PREFIX}/include")
    ycsb_require_found(YCSB_DIRECT_ROCKSDB_INCLUDE_DIR
        "native RocksDB headers for direct RocksDB backend")

    find_library(YCSB_DIRECT_ROCKSDB_LIB
        NAMES rocksdb librocksdb.a
        HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64")
    ycsb_require_found(YCSB_DIRECT_ROCKSDB_LIB
        "native RocksDB library for direct RocksDB backend")

    set(YCSB_DIRECT_ROCKSDB_EXTRA_LIBS)
    foreach(_rocksdb_dep IN ITEMS snappy lz4 zstd bz2 z)
        string(TOUPPER "${_rocksdb_dep}" _rocksdb_dep_upper)
        find_library(YCSB_DIRECT_ROCKSDB_${_rocksdb_dep_upper}_LIB
            NAMES ${_rocksdb_dep}
            HINTS "${NOFDB_DEPS_PREFIX}/lib" "${NOFDB_DEPS_PREFIX}/lib64")
        if(YCSB_DIRECT_ROCKSDB_${_rocksdb_dep_upper}_LIB)
            list(APPEND YCSB_DIRECT_ROCKSDB_EXTRA_LIBS
                ${YCSB_DIRECT_ROCKSDB_${_rocksdb_dep_upper}_LIB})
        endif()
    endforeach()

    list(APPEND YCSB_SOURCES
        db/merged_backends/direct/rocksdb_db.cc
        "${NOFDB_ROOT}/src/storage/kv_latency_trace/src/request_trace.cc"
        "${NOFDB_ROOT}/src/storage/rocksdb_env_monitor/src/env_latency_monitor.cc"
        "${NOFDB_ROOT}/src/storage/rocksdb_env_monitor/src/instrumented_env.cc")
endif()

if(YCSB_BLOBFS_ROCKSDB_BACKEND)
    if(NOT YCSB_DIRECT_ROCKSDB_BACKEND)
        message(FATAL_ERROR
            "YCSB_BLOBFS_ROCKSDB_BACKEND requires YCSB_DIRECT_ROCKSDB_BACKEND=ON")
    endif()
    if(NOT EXISTS "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc")
        message(FATAL_ERROR
            "SPDK BlobFS RocksDB Env source not found: "
            "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc")
    endif()

    find_package(PkgConfig REQUIRED)
    set(YCSB_SPDK_PKG_CONFIG_PATH "${NOFDB_SPDK_ROOT}/build/lib/pkgconfig")
    if(NOT IS_DIRECTORY "${YCSB_SPDK_PKG_CONFIG_PATH}")
        message(FATAL_ERROR
            "SPDK pkg-config directory not found: ${YCSB_SPDK_PKG_CONFIG_PATH}. "
            "Build deps/spdk-nofdb before enabling YCSB_BLOBFS_ROCKSDB_BACKEND.")
    endif()
    set(ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:${YCSB_SPDK_PKG_CONFIG_PATH}")
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --cflags
            spdk_event spdk_event_bdev spdk_env_dpdk
        OUTPUT_VARIABLE YCSB_SPDK_CFLAGS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE YCSB_SPDK_CFLAGS_RESULT)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --libs
            spdk_event spdk_event_bdev spdk_env_dpdk
        OUTPUT_VARIABLE YCSB_SPDK_LIBS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE YCSB_SPDK_LIBS_RESULT)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --libs --static spdk_syslibs
        OUTPUT_VARIABLE YCSB_SPDK_SYSLIBS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE YCSB_SPDK_SYSLIBS_RESULT)
    if(NOT YCSB_SPDK_CFLAGS_RESULT EQUAL 0 OR
       NOT YCSB_SPDK_LIBS_RESULT EQUAL 0 OR
       NOT YCSB_SPDK_SYSLIBS_RESULT EQUAL 0)
        message(FATAL_ERROR
            "pkg-config failed for SPDK BlobFS linkage. "
            "PKG_CONFIG_PATH=${YCSB_SPDK_PKG_CONFIG_PATH}")
    endif()
    separate_arguments(YCSB_SPDK_CFLAGS UNIX_COMMAND "${YCSB_SPDK_CFLAGS_RAW}")
    separate_arguments(YCSB_SPDK_LIBS UNIX_COMMAND "${YCSB_SPDK_LIBS_RAW}")
    separate_arguments(YCSB_SPDK_SYSLIBS UNIX_COMMAND "${YCSB_SPDK_SYSLIBS_RAW}")
    set(YCSB_SPDK_LINK_LIBS
        -Wl,--whole-archive
        -Wl,-Bstatic
        ${YCSB_SPDK_LIBS}
        -Wl,-Bdynamic
        -Wl,--no-whole-archive
        ${YCSB_SPDK_SYSLIBS})

    list(APPEND YCSB_SOURCES
        db/merged_backends/direct/blobfs_rocksdb_db.cc
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_env_monitor.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_instrumented_env.cc"
        "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/rocksdb_blobfs_env.cc"
        "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc")
endif()

add_executable(ycsb ycsbc.cc ${YCSB_SOURCES})

target_include_directories(ycsb PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

if(YCSB_BRPC_ROCKSDB_BASELINE)
    target_include_directories(ycsb
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/baseline_brpc/include"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "${YCSB_BRPC_INCLUDE_DIR}"
    )
endif()

if(YCSB_DIRECT_ROCKSDB_BACKEND)
    target_compile_definitions(ycsb PRIVATE YCSB_DIRECT_ROCKSDB_BACKEND)
    target_include_directories(ycsb
        PRIVATE
            "${YCSB_DIRECT_ROCKSDB_INCLUDE_DIR}"
            "${NOFDB_ROOT}/src/storage/kv_latency_trace/include"
            "${NOFDB_ROOT}/src/storage/rocksdb_env_monitor/include")
    if(YCSB_DIRECT_ROCKSDB_NO_RTTI)
        set_source_files_properties(
            "${NOFDB_ROOT}/src/storage/rocksdb_env_monitor/src/env_latency_monitor.cc"
            "${NOFDB_ROOT}/src/storage/rocksdb_env_monitor/src/instrumented_env.cc"
            "${NOFDB_ROOT}/src/storage/kv_latency_trace/src/request_trace.cc"
            PROPERTIES COMPILE_OPTIONS "-fno-rtti")
    endif()
endif()

if(YCSB_BLOBFS_ROCKSDB_BACKEND)
    target_compile_definitions(ycsb PRIVATE YCSB_BLOBFS_ROCKSDB_BACKEND)
    target_compile_options(ycsb PRIVATE ${YCSB_SPDK_CFLAGS})
    target_include_directories(ycsb
        PRIVATE
            "${NOFDB_ROOT}"
            "${NOFDB_ROOT}/src/storage/kv_latency_trace/include"
            "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/include"
            "${NOFDB_ROOT}/src/storage/replicated_bdev/include"
            "${NOFDB_ROOT}/src/storage/replicated_bdev/src/spdk"
            "${NOFDB_SPDK_ROOT}/include"
    )
    if(YCSB_BLOBFS_ROCKSDB_NO_RTTI)
        set_source_files_properties(
            "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_env_monitor.cc"
            "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/blobfs_instrumented_env.cc"
            "${NOFDB_ROOT}/src/storage/blobfs_rocksdb/src/rocksdb_blobfs_env.cc"
            "${NOFDB_ROOT}/src/storage/kv_latency_trace/src/request_trace.cc"
            "${NOFDB_SPDK_ROOT}/lib/rocksdb/env_spdk.cc"
            PROPERTIES COMPILE_OPTIONS "-fno-rtti")
    endif()
endif()

target_link_libraries(ycsb
    PRIVATE
        TBB::tbb
        ${Protobuf_LIBRARIES}
)

if(YCSB_NOFDB_BACKEND)
    target_link_libraries(ycsb PRIVATE nofdb_brpc_client)
endif()

if(YCSB_BRPC_ROCKSDB_BASELINE)
    target_link_libraries(ycsb
        PRIVATE
            ${YCSB_BRPC_LIB}
            ${YCSB_GFLAGS_LIB}
            ${YCSB_GLOG_LIB}
            ${YCSB_LEVELDB_LIB}
            ${YCSB_EVENT_LIB}
            ${YCSB_IBVERBS_LIB}
            ${YCSB_RDMACM_LIB}
            OpenSSL::SSL
            OpenSSL::Crypto
            dl
            z
    )
endif()

if(YCSB_DIRECT_ROCKSDB_BACKEND)
    target_link_libraries(ycsb
        PRIVATE
            ${YCSB_DIRECT_ROCKSDB_LIB}
            ${YCSB_DIRECT_ROCKSDB_EXTRA_LIBS}
            Threads::Threads
    )
    if(UNIX AND NOT APPLE)
        target_link_libraries(ycsb PRIVATE dl rt)
    endif()
endif()

if(YCSB_BLOBFS_ROCKSDB_BACKEND)
    target_link_libraries(ycsb
        PRIVATE
            ${YCSB_SPDK_LINK_LIBS}
    )
endif()

if(YCSB_USE_GLOG)
    target_link_libraries(ycsb PRIVATE ${YCSB_GLOG_LIB})
endif()

if(YCSB_NOFDB_LOCAL_OWNER)
    if(NOT USE_NOFDB_TAG)
        message(FATAL_ERROR "YCSB_NOFDB_LOCAL_OWNER requires USE_NOFDB_TAG=ON")
    endif()

    find_package(OpenSSL REQUIRED)
    find_library(YCSB_NOFDB_LOCAL_OWNER_GLOG_LIB NAMES glog HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_NOFDB_LOCAL_OWNER_GLOG_LIB "glog library for local-owner NoFDB")
    find_library(YCSB_NOFDB_LOCAL_OWNER_GFLAGS_LIB NAMES gflags HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_NOFDB_LOCAL_OWNER_GFLAGS_LIB "gflags library for local-owner NoFDB")
    find_library(YCSB_NOFDB_LOCAL_OWNER_SNAPPY_LIB NAMES snappy HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_NOFDB_LOCAL_OWNER_SNAPPY_LIB "snappy library for local-owner NoFDB")
    find_library(YCSB_NOFDB_LOCAL_OWNER_LZ4_LIB NAMES lz4 HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_NOFDB_LOCAL_OWNER_LZ4_LIB "lz4 library for local-owner NoFDB")
    find_library(YCSB_NOFDB_LOCAL_OWNER_ZSTD_LIB NAMES zstd HINTS "${NOFDB_DEPS_PREFIX}/lib")
    ycsb_require_found(YCSB_NOFDB_LOCAL_OWNER_ZSTD_LIB "zstd library for local-owner NoFDB")
    find_path(YCSB_NOFDB_LOCAL_OWNER_BRPC_INCLUDE_DIR
        NAMES butil/containers/flat_map.h
        HINTS "${NOFDB_DEPS_PREFIX}/include" "${NOFDB_BRPC_ROOT}/src")
    ycsb_require_found(YCSB_NOFDB_LOCAL_OWNER_BRPC_INCLUDE_DIR
        "bRPC/butil headers for local-owner NoFDB")

    set(NOFDB_ROCKSDB_IMPORTED_LIB "${NOFDB_ROCKSDB_BUILD_DIR}/librocksdb.a")
    if(EXISTS "${NOFDB_ROCKSDB_IMPORTED_LIB}" AND NOT NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL)
        if(NOT TARGET rocksdb_nofdb)
            add_library(rocksdb_nofdb STATIC IMPORTED)
            set_target_properties(rocksdb_nofdb PROPERTIES
                IMPORTED_LOCATION "${NOFDB_ROCKSDB_IMPORTED_LIB}"
                INTERFACE_INCLUDE_DIRECTORIES
                    "${NOFDB_ROOT}/deps/rocksdb-nofdb/include;${NOFDB_ROOT}/deps/rocksdb-nofdb")
        endif()
        include("${NOFDB_ROOT}/deps/rocksdb-nofdb/db/nofdb/table/cmake/FindSPDK.cmake")
        set(NOFDB_ROCKSDB_TARGET rocksdb_nofdb)
    else()
        if(NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL AND EXISTS "${NOFDB_ROCKSDB_IMPORTED_LIB}")
            message(STATUS
                "NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL=ON: ignoring imported rocksdb-nofdb "
                "library and building an isolated Eval11 RocksDB/NoFDB binary")
        endif()
        if(NOT DEFINED SPDK_LIBRARY_DEPENDENCIES)
            include("${NOFDB_ROOT}/deps/rocksdb-nofdb/db/nofdb/table/cmake/FindSPDK.cmake")
        endif()
        set(NOFDB_PLUGIN ON CACHE BOOL "allow the NoFDB plugin" FORCE)
        set(NOFDB_ENABLE_DIAGNOSTICS "${NOFDB_ENABLE_DIAGNOSTICS}" CACHE BOOL
            "Enable NoFDB diagnostics" FORCE)
        set(NOFDB_LOCAL_PROCESS_PROFILE "${NOFDB_LOCAL_PROCESS_PROFILE}" CACHE BOOL
            "Build NoFDB local-process performance profile" FORCE)
        set(NOFDB_IO_ENGINE_BREAKDOWN_STATS "${NOFDB_IO_ENGINE_BREAKDOWN_STATS}" CACHE BOOL
            "Enable source-aware NoFDB io engine traffic counters" FORCE)
        set(NOFDB_WAL_BUFFERED_NVMEOF_MODE "${NOFDB_WAL_BUFFERED_NVMEOF_MODE}" CACHE BOOL
            "Enable NoFDB WAL buffered NVMe-oF mode" FORCE)
        set(NOFDB_BACKGROUND_CHUNKED_WRITE "${NOFDB_BACKGROUND_CHUNKED_WRITE}" CACHE BOOL
            "Enable NoFDB chunked background write path" FORCE)
        set(NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL
            "${NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL}" CACHE BOOL
            "Enable the Eval11 recovery-only large NoFDB SST slot pool" FORCE)
        add_subdirectory("${NOFDB_ROOT}/deps/rocksdb-nofdb"
            "${CMAKE_BINARY_DIR}/rocksdb-nofdb")
        set(NOFDB_ROCKSDB_TARGET rocksdb)
    endif()

    add_executable(ycsb_nofdb_local_owner
        ycsb_nofdb_local_owner.cc
        db/merged_backends/local_owner_nofdb/local_owner_nofdb_db.cc
        "${NOFDB_ROOT}/src/storage/kv_latency_trace/src/request_trace.cc"
        core/core_workload.cc
        core/twitter_trace_workload.cc
        core/histogram.cc
        modules/twitter_trace_reader.cc
    )
    target_include_directories(ycsb_nofdb_local_owner PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${NOFDB_ROOT}/src/storage/kv_latency_trace/include"
        "${NOFDB_ROOT}/deps/rocksdb-nofdb/include"
        "${NOFDB_ROOT}/deps/rocksdb-nofdb"
        ${SPDK_INCLUDE_DIRS}
        "${YCSB_NOFDB_LOCAL_OWNER_BRPC_INCLUDE_DIR}")
    target_compile_definitions(ycsb_nofdb_local_owner PRIVATE
        YCSB_NOFDB_LOCAL_OWNER
        USE_NOFDB_TAG
        NOFDB_PLUGIN_ENABLED)
    if(NOFDB_ENABLE_DIAGNOSTICS)
        target_compile_definitions(ycsb_nofdb_local_owner PRIVATE NOFDB_ENABLE_DIAGNOSTICS)
    endif()
    if(NOFDB_LOCAL_PROCESS_PROFILE)
        target_compile_definitions(ycsb_nofdb_local_owner PRIVATE NOFDB_LOCAL_PROCESS_PROFILE)
    endif()
    if(NOFDB_IO_ENGINE_BREAKDOWN_STATS)
        target_compile_definitions(ycsb_nofdb_local_owner PRIVATE NOFDB_IO_ENGINE_BREAKDOWN_STATS)
    endif()
    if(NOFDB_WAL_BUFFERED_NVMEOF_MODE)
        target_compile_definitions(ycsb_nofdb_local_owner PRIVATE NOFDB_WAL_BUFFERED_NVMEOF_MODE)
    endif()
    if(NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL)
        target_compile_definitions(ycsb_nofdb_local_owner PRIVATE NOFDB_EVAL11_RECOVERY_LARGE_SST_POOL)
    endif()
    target_link_libraries(ycsb_nofdb_local_owner PRIVATE
        TBB::tbb
        ${NOFDB_ROCKSDB_TARGET}
        ${SPDK_LIBRARY_DEPENDENCIES}
        ${YCSB_NOFDB_LOCAL_OWNER_GLOG_LIB}
        ${YCSB_NOFDB_LOCAL_OWNER_GFLAGS_LIB}
        ${YCSB_NOFDB_LOCAL_OWNER_SNAPPY_LIB}
        ${YCSB_NOFDB_LOCAL_OWNER_LZ4_LIB}
        ${YCSB_NOFDB_LOCAL_OWNER_ZSTD_LIB}
        OpenSSL::SSL
        OpenSSL::Crypto
        Threads::Threads
        dl
        rt
        z)
endif()

message(STATUS "NOFDB_ROOT: ${NOFDB_ROOT}")
message(STATUS "NOFDB_DEPS_PREFIX: ${NOFDB_DEPS_PREFIX}")
message(STATUS "NOFDB_ROCKSDB_BUILD_DIR: ${NOFDB_ROCKSDB_BUILD_DIR}")
message(STATUS "NOFDB_SPDK_ROOT: ${NOFDB_SPDK_ROOT}")
