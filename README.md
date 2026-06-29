# ycsb-nofdb

NoFDB's modified YCSB-C harness.

This repository is managed as the `deps/ycsb-nofdb` submodule of NoFDB.
The active tree keeps only the harness code used by the current NoFDB
evaluation and baseline builds. Original import snapshots are tracked by git
history instead of duplicated source directories.

## Imported Sources

- Root source tree: `nofdb_legacy/ycsb_brpc`
- Direct local RocksDB backends: `nofdb_legacy/ycsb_without_rpc`
- bRPC baseline backends: `nofdb_legacy/baseline_brpc/ycsb`
- bRPC baseline helper code: `nofdb_legacy/baseline_brpc/{include,proto,brpc_rocksdb}`

## Backend Groups

- `db/nofdb_db.*`: NoFDB bRPC client backend.
- `db/merged_backends/direct/`: direct RocksDB backends retained for baseline
  harness builds.
- `db/merged_backends/local_owner_nofdb/`: local-owner NoFDB backend used by
  `ycsb_nofdb_local_owner`.
- `db/merged_backends/brpc_baseline/`: bRPC RocksDB and TLKV cache baseline backends.

The root `CMakeLists.txt` consumes the NoFDB superproject through `NOFDB_ROOT`
and links the exported `nofdb_brpc_client` target. It no longer directly
compiles NoFDB RPC or monitor sources.

## Quick Start

To build YCSB-C on Ubuntu, for example:

```bash
cmake -S deps/ycsb-nofdb -B build/ycsb \
  -DNOFDB_ROOT=$PWD \
  -DNOFDB_DEPS_PREFIX=<cloudlab-install-prefix>
cmake --build build/ycsb
```

Run Workload A with a [TBB](https://www.threadingbuildingblocks.org)-based
implementation of the database, for example:

```bash
./ycsbc -db tbb_rand -threads 4 -P workloads/workloada.spec
```

Note that we do not have load and run commands as the original YCSB. Specify
how many records to load by the recordcount property. Reference properties
files in the workloads dir.
