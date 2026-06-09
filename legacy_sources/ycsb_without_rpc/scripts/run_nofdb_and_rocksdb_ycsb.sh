#!/bin/bash

db_names=("single_nofdb")

trap 'kill $(jobs -p)' SIGINT

home_path="/users/icewater/setups"
nofdb_nvme="${NOFDB_TEST_NVME:-}"
nofdb_repo="${NOFDB_REPO_ROOT:-${NOFDB_EVAL_REMOTE_REPO:-${HOME}/setups/NoFDB}}"
spdk_common="${NOFDB_EVAL_SPDK_COMMON_SH:-${nofdb_repo}/setup/evaluation/spdk/spdk_common.sh}"
# shellcheck source=/dev/null
source "$spdk_common"
spdk_dir="$(nofdb_spdk_root)"
nofdb_nvme="$(nofdb_spdk_target_namespace "$nofdb_nvme")"
ycsb_dir=~/setups/nofdb/ycsb_without_rpc
scripts_path=${ycsb_dir}/scripts
twitter_trace_path="${home_path}/twitter_trace"

spdk_target_bdf="$(nofdb_spdk_resolve_target_bdf "/dev/${nofdb_nvme}" 2>/dev/null || true)"

workload_dir=workloads

tns=(16)
workload=(workloada.spec workloadb.spec workloadc.spec workloadd.spec workloadf.spec workloadg.spec)
twitter_traces=("cluster12.sort.sample100"
                "cluster15.sort.sample100"
                "cluster19.sort.sample100"
                "cluster27.sort.sample100"
                "cluster31.sort.sample100"
                "cluster37.sort.sample100")
output_file=output.result
mount_point=/mnt/nvme1
rocksdb_data=${mount_point}/rocksdb_data
record_count=1000000
operation_count=1000000
twitter_trace_record_count=1000000
twitter_trace_operation_count=1000000

rm $output_file

function clean_spdk_env() {
  cd $spdk_dir
  nofdb_spdk_kill_target "$spdk_dir"
  sleep 3
  if [[ -n "$spdk_target_bdf" ]]; then
    nofdb_spdk_reset_device "$spdk_dir" "$spdk_target_bdf"
  else
    echo "skip SPDK reset: cannot resolve BDF for /dev/${nofdb_nvme}"
  fi
  sleep 3
}

function run_ycsb() {
  run_nofdb_or_rocksdb_ycsb=$1
  if [ $run_nofdb_or_rocksdb_ycsb == "single_nofdb" ]; then
    for file_name in ${workload[*]}; do
      for tn in ${tns[*]}; do
        echo "Running single_nofdb with $tn threads for $file_name"
        cd ${scripts_path}
        sudo bash ./prepare_spdk_env.sh 0 ${nofdb_nvme}
        sleep 3
        cd $ycsb_dir
        sudo ./build/ycsb -db single_nofdb -threads $tn -wal_buffer_size 4096 -P ${workload_dir}/${file_name} -recordcount ${record_count} -operationcount ${operation_count} 2>> $output_file
        cd $spdk_dir
        sudo ./scripts/rpc.py spdk_kill_instance SIGINT
        wait
      done
    done
  elif [ $run_nofdb_or_rocksdb_ycsb == "rocksdb" ]; then
    for file_name in ${workload[*]}; do
      for tn in ${tns[*]}; do
        rm -rf $rocksdb_data
        echo "Running rocksdb with $tn threads for $file_name" 
        cd $ycsb_dir
        ./build/ycsb -db rocksdb -threads $tn -P ${workload_dir}/${file_name} -recordcount ${record_count} -operationcount ${operation_count} 2>> $output_file
        wait
      done
    done
  fi
}

function run_twitter_trace() {
  run_nofdb_or_rocksdb_ycsb=$1
  if [ $run_nofdb_or_rocksdb_ycsb == "single_nofdb" ]; then
    for file_name in ${twitter_traces[*]}; do
      for tn in ${tns[*]}; do
        twitter_tarace_file_path=${twitter_trace_path}/${file_name}
        echo "Running single_nofdb with $tn threads for $file_name" 
        cd ${scripts_path}
        sudo bash ./prepare_spdk_env.sh 0 ${nofdb_nvme}
        sleep 3
        cd $ycsb_dir
        sudo ./build/ycsb -db single_nofdb -threads $tn -wal_buffer_size 4096 -twitter_file ${twitter_tarace_file_path} -P ${workload_dir}/twittertrace.spec -recordcount ${twitter_trace_record_count} -operationcount ${twitter_trace_operation_count} 2>> $output_file
        cd $spdk_dir
        sudo ./scripts/rpc.py spdk_kill_instance SIGINT
        wait
      done
    done
  elif [ $run_nofdb_or_rocksdb_ycsb == "rocksdb" ]; then
    for file_name in ${twitter_traces[*]}; do
      for tn in ${tns[*]}; do
        twitter_tarace_file_path=${twitter_trace_path}/${file_name}
        rm -rf $rocksdb_data
        echo "Running rocksdb with $tn threads for $file_name" 
        cd $ycsb_dir
        ./build/ycsb -db rocksdb -threads $tn -twitter_file ${twitter_tarace_file_path} -P ${workload_dir}/twittertrace.spec -recordcount ${twitter_trace_record_count} -operationcount ${twitter_trace_operation_count} 2>> $output_file
        wait
      done
    done
  fi
}

echo "***** Cleaning old twitter_trace ......"
sudo rm -rf ${twitter_trace_path}/*

echo "***** Downloading and unpacking twitter_trace ......"
for trace in ${twitter_traces[*]}; do
  cd ${scripts_path}
  sudo bash ./download_twitter_tarce.sh ${twitter_trace_path} ${trace}.zst
done

echo "***** Uninstall rocksdb_lib ......"
cd ${scripts_path}
sudo bash ./uninstall_rocksdb.sh

echo "***** Build nofdb_lib ......"
cd ${scripts_path}
sudo bash ./build_nofdb_or_rocksdb.sh nofdb false true

echo "***** Running YCSB with NoFDB ......"
run_ycsb single_nofdb

echo "***** Build nofdb_lib_with_twitter_trace......"
cd ${scripts_path}
sudo bash ./build_nofdb_or_rocksdb.sh nofdb true false

echo "***** Running Twitter Trace with NoFDB ......"
run_twitter_trace single_nofdb

echo "***** Clean spdk_env ......"
clean_spdk_env

echo "***** Mount NVMe device ......"
cd ${scripts_path}
sudo bash ./mount_nvme.sh ${mount_point} ${nofdb_nvme}

echo "***** Uninstall nofdb_lib ......"
cd ${scripts_path}
sudo bash ./uninstall_rocksdb.sh

echo "***** Build rocksdb_lib ......"
cd ${scripts_path}
sudo bash ./build_nofdb_or_rocksdb.sh rocksdb false true

echo "***** Running YCSB with RocksDB ......"
run_ycsb rocksdb

echo "***** Build rocksdb_lib_with_twitter_trace......"
cd ${scripts_path}
sudo bash ./build_nofdb_or_rocksdb.sh rocksdb true false

echo "***** Running Twitter Trace with RocksDB ......"
run_twitter_trace rocksdb

echo "***** Unmount nvme_env......"
cd ${scripts_path}
sudo bash ./unmount_nvme.sh ${mount_point} ${nofdb_nvme}
