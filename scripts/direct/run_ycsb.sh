#!/bin/bash

db_names=("single_nofdb")

trap 'kill $(jobs -p)' SIGINT

ycsb_dir=~/expriment/nofdb/ycsb_without_rpc

workload_dir=workloads

tns=(16)
workload=($workload_dir/workloadc.spec)
output_file=output.result

rm $output_file

for file_name in ${workload[*]}; do
    for db_name in ${db_names[@]}; do
      for tn in ${tns[*]}; do
        echo "Running $db_name with $tn threads for $file_name" 
        cd $ycsb_dir
        sudo ./build/ycsb -db $db_name -threads $tn -wal_buffer_size 4096 -P $file_name 2>> $output_file
        wait
      done
    done
done
