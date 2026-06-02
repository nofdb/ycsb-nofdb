#!/usr/bin/env bash

home_path=~/setups
build_nofdb_or_rocksdb=$1
use_twitter_trace=$2
rebuild=$3
echo "Building $build_nofdb_or_rocksdb with Twitter trace: $use_twitter_trace"
ycsb_dir=${home_path}/nofdb/ycsb_without_rpc

function build_ycsb() {
    cd ${ycsb_dir}
    mkdir -p build
    cd build
    if [ $use_twitter_trace == "true" ]; then
        if [ $build_nofdb_or_rocksdb == "nofdb" ]; then
          cmake .. -DCMAKE_CXX_COMPILER=g++ -DUSE_NOFDB_TAG=ON -DTWITTER_TRACE=ON
        elif [ $build_nofdb_or_rocksdb == "rocksdb" ]; then
          cmake .. -DCMAKE_CXX_COMPILER=g++ -DUSE_NOFDB_TAG=OFF -DTWITTER_TRACE=ON
        fi
    else
        if [ $build_nofdb_or_rocksdb == "nofdb" ]; then
            cmake .. -DCMAKE_CXX_COMPILER=g++ -DUSE_NOFDB_TAG=ON -DTWITTER_TRACE=OFF
        elif [ $build_nofdb_or_rocksdb == "rocksdb" ]; then
            cmake .. -DCMAKE_CXX_COMPILER=g++ -DUSE_NOFDB_TAG=OFF -DTWITTER_TRACE=OFF
        fi
    fi
    make -j`nproc`
}

function build_nofdb_ycsb()
{
    if [ $rebuild == "true" ]; then
        cd ${home_path}/nofdb/rocksdb
        rm -rf build
        mkdir -p build
        cd build
        cmake .. -DCMAKE_CXX_COMPILER=g++
        sudo make install -j`nproc`
        sudo ldconfig
    fi
    build_ycsb nofdb
}

function build_rocksdb_ycsb()
{
    if [ $rebuild == "true" ]; then
        cd ${home_path}
        cd rocksdb
        rm -rf build
        mkdir -p build
        cd build
        cmake -DCMAKE_CXX_FLAGS="-Wno-error=maybe-uninitialized -Wno-error=range-loop-construct" .. -DCMAKE_CXX_COMPILER=g++
        sudo make install -j`nproc`
        sudo ldconfig
    fi
    build_ycsb rocksdb
}

function setup_fn()
{
    if [ $build_nofdb_or_rocksdb == "rocksdb" ]; then
        build_rocksdb_ycsb
    elif [ $build_nofdb_or_rocksdb == "nofdb" ]; then
        build_nofdb_ycsb
    fi
}

setup_fn
