#!/usr/bin/env bash

home_path="/users/icewater/setups"
rocksdb_original_archive="rocksdb-7.0.1.zip"
archives_path="https://github.com/CS0522/CSBlog/releases/download/nofdb_files"

function install_dependencies()
{
    sudo apt-get update
    sudo apt-get install -y libgflags-dev libsnappy-dev \
                          zlib1g-dev libbz2-dev liblz4-dev libzstd-dev \
                          libboost-all-dev
}

function build_rocksdb()
{
    cd ${home_path}
    wget ${archives_path}/${rocksdb_original_archive}
    unzip -q ${rocksdb_original_archive}
    cd rocksdb
    mkdir -p build
    cd build
    cmake -DCMAKE_CXX_FLAGS="-Wno-error=maybe-uninitialized -Wno-error=range-loop-construct" .. -DCMAKE_CXX_COMPILER=g++ 
    make -j`nproc`
    sudo make install
    sudo ldconfig
}

function setup_nofdb_fn()
{
    install_dependencies
    build_rocksdb
}

setup_nofdb_fn
