# Yahoo! Cloud System Benchmark
# Workload A: read/update 1:1
# Request distribution: zipfian

recordcount=70000000
operationcount=70000000
workload=com.yahoo.ycsb.workloads.CoreWorkload

readallfields=true

readproportion=0.5
updateproportion=0.5
scanproportion=0
insertproportion=0

requestdistribution=zipfian

