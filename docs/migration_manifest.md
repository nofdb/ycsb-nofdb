# ycsb-nofdb Migration Manifest

Date: 2026-06-02

## Initial Import

The initial submodule content is intentionally conservative: it preserves the
legacy YCSB variants and marks the places that need build cleanup before this
dependency becomes a standalone harness.

## Source Mapping

| Legacy path | Imported location | Purpose |
| --- | --- | --- |
| `ycsb_brpc/` | repository root | Main NoFDB bRPC YCSB harness. |
| `ycsb_without_rpc/` | `legacy_sources/ycsb_without_rpc/` | Direct RocksDB and single-node NoFDB comparison. |
| `ycsb_without_rpc/db/{rocksdb_db.*,single_nofdb_db.*,nofdb_kvcache.h}` | `db/merged_backends/direct/` | Direct backend candidates for integration. |
| `ycsb_without_rpc/scripts/` | `scripts/direct/` | Single-node/direct experiment helpers. |
| `baseline_brpc/ycsb/` | `legacy_sources/baseline_brpc_ycsb/` | bRPC baseline YCSB snapshot. |
| `baseline_brpc/ycsb/db/{brpc_rocksdb_db.*,tlkvcache_db.*}` | `db/merged_backends/brpc_baseline/` | bRPC RocksDB and TLKV cache backend candidates. |
| `baseline_brpc/{include,proto,brpc_rocksdb}/` | `baseline_brpc/{include,proto,brpc_rocksdb}/` | Helper client/proto/server-side baseline code used by motivation/evaluation scripts. |

## Excluded

- `nofdb_legacy/ycsb/`: gRPC NoFDB backend.
- `nofdb_legacy/baseline/ycsb/`: gRPC baseline YCSB.
- Large traces and generated results.

## Known Cleanup Items

1. Root `CMakeLists.txt` still references `../rpc_brpc`, `../monitor`, and `../rocksdb`.
   Replace those with imported NoFDB targets after `src/rpc/brpc` is migrated.
2. `db/nofdb_db.cc` includes a legacy path to `../../rpc/include/rpc_utils.h`;
   this should point to the brpc utility header or be removed if unused.
3. Merge backend registration into one `db/db_factory.cc` after the build target
   split is decided.
4. Keep YCSB workload specs here, but keep large Twitter trace data under the
   NoFDB main repository's `data/` hierarchy.
