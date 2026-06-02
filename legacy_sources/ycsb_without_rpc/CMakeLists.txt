cmake_minimum_required(VERSION 3.14)

project(ycsb CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O2")
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=address -g")

option(NOFDB_PLUGIN "allow the NOFDB plugin" ON)
if(NOFDB_PLUGIN)
  add_definitions(-DNOFDB_PLUGIN_ENABLED)
endif()

option(USE_NOFDB_TAG "use nofdb tag" ON)
if(USE_NOFDB_TAG)
  add_definitions(-DUSE_NOFDB_TAG)
endif()
message(STATUS "*** USE_NOFDB_TAG: ${USE_NOFDB_TAG}")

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
    ${PROJECT_INCLUDE_DIRS})
message(STATUS "INCLUDE_DIRS: ${PROJECT_INCLUDE_DIRS}")

target_link_libraries(ycsb PRIVATE
        TBB::tbb
        #${BRPC_LIB}
        #${BRPC_DYNAMIC_LIB}
        -lrocksdb -lpthread -ldl -lrt -lsnappy -lgflags -lz -llz4 -lzstd
        -lssl -lcrypto)
