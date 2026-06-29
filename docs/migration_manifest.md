# ycsb-nofdb Migration Manifest

Date: 2026-06-02

## Current Import

The submodule now keeps active harness and baseline sources only. Original
import snapshots that were previously kept under `legacy_sources/` were removed
after the active backend split stabilized; git history remains the reference
for those deleted snapshots.

## Source Mapping

| Legacy path | Imported location | Purpose |
| --- | --- | --- |
| `ycsb_brpc/` | repository root | Main NoFDB bRPC YCSB harness. |
| `ycsb_without_rpc/db/{rocksdb_db.*,blobfs_rocksdb_db.*}` | `db/merged_backends/direct/` | Direct RocksDB backend candidates retained for baseline harness builds. |
| local-owner NoFDB implementation | `db/merged_backends/local_owner_nofdb/` | Active NoFDB backend. It routes requests to local owner-runtime queues and does not use the deleted legacy direct single-node NoFDB backend. |
| `ycsb_without_rpc/scripts/` | `scripts/direct/` | Single-node/direct experiment helpers. |
| `baseline_brpc/ycsb/db/{brpc_rocksdb_db.*,tlkvcache_db.*}` | `db/merged_backends/brpc_baseline/` | bRPC RocksDB and TLKV cache backend candidates. |
| `baseline_brpc/{include,proto,brpc_rocksdb}/` | `baseline_brpc/{include,proto,brpc_rocksdb}/` | Helper client/proto/server-side baseline code used by motivation/evaluation scripts. |

## Excluded

- `nofdb_legacy/ycsb/`: gRPC NoFDB backend.
- `nofdb_legacy/baseline/ycsb/`: gRPC baseline YCSB.
- Large traces and generated results.

## Build Cleanup Status

1. Root `CMakeLists.txt` now consumes the NoFDB superproject through
   `NOFDB_ROOT` and links the exported `nofdb_brpc_client` target.
2. Active NoFDB bRPC backend sources include `nofdb_client.h`, `rpc_utils.h`,
   and `db/nofdb/nofdb_config_default.h` through target include paths instead
   of legacy relative paths.
3. Direct and bRPC baseline backend snapshots remain in `db/merged_backends/`,
   but they are not compiled by the default `ycsb` target until their build
   targets are split explicitly.
4. Merge backend registration into one `db/db_factory.cc` after the optional
   backend target split is decided.
5. Keep YCSB workload specs here, but keep large Twitter trace data under the
   NoFDB main repository's `data/` hierarchy.
