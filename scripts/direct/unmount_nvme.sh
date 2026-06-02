#!/usr/bin/env bash

# Unmount NVMe SSD
# Run as root

mount_point=$1
nofdb_nvme=$2

function unmount_nvme()
{
    if mountpoint -q ${mount_point}; then
        echo "Unmounting ${mount_point}..."
        umount ${mount_point}
        if [ $? -eq 0 ]; then
            echo "Successfully unmounted ${mount_point}"
        else
            echo "Failed to unmount ${mount_point}" >&2
            exit 1
        fi
    fi

    if [ -d ${mount_point} ]; then
        rmdir ${mount_point} 2>/dev/null
        if [ $? -eq 0 ]; then
            echo "Removed mount directory ${mount_point}"
        fi
    fi
}

function cleanup_device()
{
    wipefs -a /dev/${nofdb_nvme} 2>/dev/null
    echo "Cleaned up device signatures on /dev/${nofdb_nvme}"
}

unmount_nvme
cleanup_device