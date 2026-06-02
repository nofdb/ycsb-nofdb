#!/bin/bash

db_names=("single_nofdb")

trap 'kill $(jobs -p)' SIGINT

spdk_dir=~/setups/spdk-24.05.x
ycsb_dir=~/setups/nofdb/ycsb_without_rpc
nofdb_test_dir=/users/icewater/setups/nofdb/rocksdb/nofdb_test
nofdb_nvme=nvme0n1
device_bdf=0000:c1:00.0
ip_addr=10.10.1.1

workload_dir=workloads

tns=(50)
workload=($workload_dir/workloada.spec)
output_file=output.result
rocksdb_data=/mnt/nvme/rocksdb_data

#rm $output_file

sudo apt update && sudo apt install -y nvme-cli

for file_name in ${workload[*]}; do
    for db_name in ${db_names[@]}; do
      for tn in ${tns[*]}; do
        echo "Running $db_name with $tn threads for $file_name" 
        cd $spdk_dir
        sudo ./scripts/rpc.py spdk_kill_instance SIGINT
        sleep 3
        sudo ./scripts/setup.sh reset
        sleep 10
        sudo wipefs -a /dev/nvme0n1
        sleep 3
        sudo nvme format -s 1 /dev/${nofdb_nvme}
        #sudo dd if=/dev/zero of=/dev/$nofdb_nvme bs=1M status=progress
        sleep 3
        lsblk
        sleep 3
        sudo sysctl -w vm.nr_hugepages=32768
        sudo ./scripts/setup.sh
        sleep 3
        sudo ./scripts/setup.sh status && sudo ./build/examples/nvmf -m 0x1 -r /var/tmp/spdk.sock &>/dev/null &
        sleep 3
        sudo scripts/rpc.py nvmf_create_transport -t RDMA -u 8192 -i 131072 -c 8192 -q 1024 && sudo ./scripts/rpc.py bdev_nvme_attach_controller -b NVMe1 -t PCIe -a $device_bdf && sudo ./scripts/rpc.py nvmf_create_subsystem nqn.2024-12.io.spdk:0 -a -s SPDK00000000000001 -d SPDK_Controller1 && sudo ./scripts/rpc.py nvmf_subsystem_add_ns nqn.2024-12.io.spdk:0 NVMe1n1 && sudo ./scripts/rpc.py nvmf_subsystem_add_listener nqn.2024-12.io.spdk:0 -t rdma -a $ip_addr -s 4420
        sleep 3
        cd $ycsb_dir
        #cd $nofdb_test_dir
        #g++ -o nofdb_mutlithread_test nofdb_mutlithread_test.cc -std=c++17 -lrocksdb -lpthread -lsnappy -lgflags -lz
        #sudo ./nofdb_mutlithread_test  2>> $output_file
        sudo ./build/ycsb -db $db_name -threads $tn -wal_buffer_size 4096 -P $file_name 2>> $output_file
        cd $spdk_dir
        sudo ./scripts/rpc.py spdk_kill_instance SIGINT
        wait
      done
    done
done
