# ycsb-nofdb

NoFDB's modified YCSB-C harness.

This repository is managed as the `deps/ycsb-nofdb` submodule of NoFDB.
The initial import keeps the legacy sources traceable while preparing the
backend split needed by the refactor.

## Imported Sources

- Root source tree: `nofdb_legacy/ycsb_brpc`
- Direct local backends: `nofdb_legacy/ycsb_without_rpc`
- bRPC baseline backends: `nofdb_legacy/baseline_brpc/ycsb`
- bRPC baseline helper code: `nofdb_legacy/baseline_brpc/{include,proto,brpc_rocksdb}`

## Backend Groups

- `db/nofdb_db.*`: NoFDB bRPC client backend.
- `db/merged_backends/direct/`: RocksDB and single-node NoFDB direct backends.
- `db/merged_backends/brpc_baseline/`: bRPC RocksDB and TLKV cache baseline backends.
- `legacy_sources/`: unmodified source snapshots for comparison during cleanup.

The current root `CMakeLists.txt` is still the legacy bRPC build. It directly
references NoFDB source paths outside this repository, which will be replaced
by linking against NoFDB's exported bRPC client library in the next cleanup
step.

## Quick Start

To build YCSB-C on Ubuntu, for example:

```
$ sudo apt-get install libtbb-dev
$ make
```

Run Workload A with a [TBB](https://www.threadingbuildingblocks.org)-based
implementation of the database, for example:

```
./ycsbc -db tbb_rand -threads 4 -P workloads/workloada.spec
```

Note that we do not have load and run commands as the original YCSB. Specify
how many records to load by the recordcount property. Reference properties
files in the workloads dir.
