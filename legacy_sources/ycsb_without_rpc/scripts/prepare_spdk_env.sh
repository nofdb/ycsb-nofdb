#!/usr/bin/env bash

nqn_id=$1
nofdb_nvme=$2

trap 'kill $(jobs -p)' SIGINT

# 确保每次运行都有 nvme-cli 命令能够执行
sudo apt update && sudo apt install -y nvme-cli

home_path="/users/icewater/setups"
nofdb_repo="${NOFDB_REPO_ROOT:-${NOFDB_EVAL_REMOTE_REPO:-${HOME}/setups/NoFDB}}"
spdk_common="${NOFDB_EVAL_SPDK_COMMON_SH:-${nofdb_repo}/setup/evaluation/spdk/spdk_common.sh}"
# shellcheck source=/dev/null
source "$spdk_common"
spdk_setup_path="$(nofdb_spdk_root)"
nofdb_nvme="$(nofdb_spdk_target_namespace "$nofdb_nvme")"
nvmf_tgt_cpu_mask="0x1"

device_bdf="$(nofdb_spdk_resolve_target_bdf "/dev/${nofdb_nvme}")"

cd ${spdk_setup_path}

nofdb_spdk_kill_target "${spdk_setup_path}"
nofdb_spdk_reset_device "${spdk_setup_path}" "${device_bdf}"

sleep 3
# sudo dd if=/dev/zero of=/dev/${nofdb_nvme} bs=1M count=10000 status=progress
sudo nvme format -s 1 /dev/${nofdb_nvme}

echo "Format NVMe successfully"
local_ip=`rdma link show | awk '$4 == "ACTIVE" {print $8}' | xargs -I {} ip -4 -o addr show {} | awk '{print $4}' | cut -d'/' -f1 | grep "10.10."`
echo "local_ip: ${local_ip}"

nofdb_spdk_setup_device "${spdk_setup_path}" "${device_bdf}" 16384
device_bdf="$(nofdb_spdk_confirm_bound "${spdk_setup_path}" "${device_bdf}")"
echo "device_bdf: ${device_bdf}"
[[ -n "${device_bdf}" ]] || { echo "failed to bind target NVMe to SPDK"; exit 2; }
# 这里的参数是否需要调整？
sudo ./build/examples/nvmf -m ${nvmf_tgt_cpu_mask} -r /var/tmp/spdk.sock &>/dev/null &
ps -aux | grep nvmf
sleep 5
sudo scripts/rpc.py nvmf_create_transport -t RDMA -u 8192 -i 131072 -c 8192 -q 16384
sleep 2
# 在这里获取输出的 nvme controller
nvme_attach_ctlr=$(sudo ./scripts/rpc.py bdev_nvme_attach_controller -b NVMe1 -t PCIe -a ${device_bdf} 2>&1)
echo "nvme_attach_ctlr: ${nvme_attach_ctlr}"
sudo ./scripts/rpc.py nvmf_create_subsystem nqn.2024-12.io.spdk:${nqn_id} -a -s SPDK00000000000001 -d SPDK_Controller1
sleep 2
sudo ./scripts/rpc.py nvmf_subsystem_add_ns nqn.2024-12.io.spdk:${nqn_id} ${nvme_attach_ctlr}
sleep 2
sudo ./scripts/rpc.py nvmf_subsystem_add_listener nqn.2024-12.io.spdk:${nqn_id} -t rdma -a ${local_ip} -s 4420
sleep 2
sudo ./scripts/rpc.py nvmf_get_subsystems
