#!/usr/bin/env bash

# Mount NVMe SSD
# Need a raw NVMe device
# Run as root

mount_point=$1
nofdb_nvme=$2

function format_nvme_dev()
{
    apt update
    apt install -y nvme-cli
    rm -rf ${mount_point}/*
    umount ${mount_point}
    nvme format -s 1 /dev/${nofdb_nvme}
    parted -s /dev/${nofdb_nvme} mklabel gpt
    parted -s /dev/${nofdb_nvme} mkpart primary 0% 100%
    sleep 1
    mkfs -F -t ext4 /dev/${nofdb_nvme}
}

function mount_nvme()
{
    mkdir -p ${mount_point}
    mount "/dev/${nofdb_nvme}" ${mount_point}
    rm -rf ${mount_point}/*
}

format_nvme_dev
mount_nvme