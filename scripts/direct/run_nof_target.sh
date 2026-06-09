#!/bin/bash

trap 'kill $(jobs -p)' SIGINT

nofdb_repo="${NOFDB_REPO_ROOT:-${NOFDB_EVAL_REMOTE_REPO:-${HOME}/setups/NoFDB}}"
spdk_common="${NOFDB_EVAL_SPDK_COMMON_SH:-${nofdb_repo}/setup/evaluation/spdk/spdk_common.sh}"
# shellcheck source=/dev/null
source "$spdk_common"
spdk_dir="$(nofdb_spdk_root)"
nofdb_nvme="${NOFDB_TEST_NVME:-}"
nofdb_nvme="$(nofdb_spdk_target_namespace "$nofdb_nvme")"
ip_addr=10.10.1.2
whoami=0

device_bdf="$(nofdb_spdk_resolve_target_bdf "/dev/${nofdb_nvme}")"

echo "Running nof_target" 
cd $spdk_dir
nofdb_spdk_kill_target "$spdk_dir"
sleep 3
nofdb_spdk_reset_device "$spdk_dir" "$device_bdf"
sleep 3
sudo wipefs -a /dev/${nofdb_nvme}
sleep 3
#sudo nvme format /dev/${nofdb_nvme} -s 1
sudo dd if=/dev/zero of=/dev/${nofdb_nvme} bs=1M status=progress count=700000
sleep 3
lsblk
sleep 3
nofdb_spdk_setup_device "$spdk_dir" "$device_bdf" 16384
sleep 3
nofdb_spdk_confirm_bound "$spdk_dir" "$device_bdf" >/dev/null
sudo ./build/examples/nvmf -m 0x1 -r /var/tmp/spdk.sock &>/dev/null &
sleep 3
sudo scripts/rpc.py nvmf_create_transport -t RDMA -u 8192 -i 131072 -c 8192 -q 16384 && sudo ./scripts/rpc.py bdev_nvme_attach_controller -b NVMe1 -t PCIe -a $device_bdf && sudo ./scripts/rpc.py nvmf_create_subsystem nqn.2024-12.io.spdk:$whoami -a -s SPDK00000000000001 -d SPDK_Controller1 && sudo ./scripts/rpc.py nvmf_subsystem_add_ns nqn.2024-12.io.spdk:$whoami NVMe1n1 && sudo ./scripts/rpc.py nvmf_subsystem_add_listener nqn.2024-12.io.spdk:$whoami -t rdma -a $ip_addr -s 4420
sleep 3
#wait
