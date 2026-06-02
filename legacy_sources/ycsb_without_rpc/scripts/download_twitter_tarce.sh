#!/usr/bin/env bash

trace_base_url="https://ftp.pdl.cmu.edu/pub/datasets/twemcacheWorkload/open_source/"
trace_base_url_sample10="https://ftp.pdl.cmu.edu/pub/datasets/twemcacheWorkload/open_source/sample10/"
trace_base_url_sample100="https://ftp.pdl.cmu.edu/pub/datasets/twemcacheWorkload/open_source/sample100/"

twitter_trace_path=$1
twitter_trace=$2

function wget_from_url()
{
  url=$1
  echo "Downloading ${url} ... to ${twitter_trace_path}"
  cd ${twitter_trace_path}
  wget "${url}"
}

function download_trace_fn()
{
    if [[ "$twitter_trace" == *"sample100"* ]]; then
        wget_from_url "${trace_base_url_sample100}${twitter_trace}"
    elif [[ "$twitter_trace" == *"sample10"* ]]; then
        wget_from_url "${trace_base_url_sample10}${twitter_trace}"
    else
        wget_from_url "${trace_base_url}${twitter_trace}"
    fi
}

function unpack_trace_fn()
{
  cd ${twitter_trace_path}
  sudo apt install -y zstd
  zstd -d ${twitter_trace}
}

if [ -z "${twitter_trace_path}" ]; then
  echo "Error: Twitter trace path is not specified."
  exit 1
fi

if [ ! -d "${twitter_trace_path}" ]; then
  echo "Creating directory: ${twitter_trace_path}"
  mkdir -p ${twitter_trace_path}
fi

download_trace_fn
unpack_trace_fn