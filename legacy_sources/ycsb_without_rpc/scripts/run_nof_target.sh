#!/bin/bash

trap 'kill $(jobs -p)' SIGINT

spdk_dir=~/setups/spdk-24.05.x
nofdb_nvme=nvme0n1
device_bdf=0000:c1:00.0
ip_addr=10.10.1.2
whoami=0

echo "Running nof_target" 
cd $spdk_dir
sudo ./scripts/rpc.py spdk_kill_instance SIGINT
sleep 3
sudo ./scripts/setup.sh reset
sleep 3
sudo wipefs -a /dev/nvme0n1
sleep 3
#sudo nvme format /dev/nvme0n1 -s 1
sudo dd if=/dev/zero of=/dev/nvme0n1 bs=1M status=progress count=700000
sleep 3
lsblk
sleep 3
sudo sysctl -w vm.nr_hugepages=16384
sudo ./scripts/setup.sh
sleep 3
sudo ./scripts/setup.sh status && sudo ./build/examples/nvmf -m 0x1 -r /var/tmp/spdk.sock &>/dev/null &
sleep 3
sudo scripts/rpc.py nvmf_create_transport -t RDMA -u 8192 -i 131072 -c 8192 -q 16384 && sudo ./scripts/rpc.py bdev_nvme_attach_controller -b NVMe1 -t PCIe -a $device_bdf && sudo ./scripts/rpc.py nvmf_create_subsystem nqn.2024-12.io.spdk:$whoami -a -s SPDK00000000000001 -d SPDK_Controller1 && sudo ./scripts/rpc.py nvmf_subsystem_add_ns nqn.2024-12.io.spdk:$whoami NVMe1n1 && sudo ./scripts/rpc.py nvmf_subsystem_add_listener nqn.2024-12.io.spdk:$whoami -t rdma -a $ip_addr -s 4420
sleep 3
#wait