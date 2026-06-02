#!/bin/

set -

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # 无颜色

info() { echo -e "${GREEN}[INFO]${NC} $1"; }
warn() { echo -e "${YELLOW}[WARN]${NC} $1"; }
error() { echo -e "${RED}[ERROR]${NC} $1"; }

check_root() {
    if [[ $EUID -ne 0 ]]; then
        error "此脚本需要 root 权限。请使用 sudo 运行。"
        exit 1
    fi
}

confirm_uninstall() {
    warn "此操作将卸载系统上的 RocksDB。"
    warn "以下文件/目录将被删除:"
    echo "  /usr/local/include/rocksdb"
    echo "  /usr/local/lib/librocksdb.*"
    echo "  /usr/local/lib/pkgconfig/rocksdb.pc"
    echo "  /usr/local/bin/ldb"
    echo "  /usr/local/bin/sst_dump"
    echo ""
    read -p "确定要继续吗? (y/N): " -n 1 -r
    echo
    if [[ ! $REPLY =~ ^[Yy]$ ]]; then
        info "取消卸载操作。"
        exit 0
    fi
}

remove_rocksdb_files() {
    info "查找 RocksDB 文件..."
    
    # 删除头文件
    if [[ -d "/usr/local/include/rocksdb" ]]; then
        info "删除头文件: /usr/local/include/rocksdb"
        rm -rf "/usr/local/include/rocksdb"
    else
        warn "未找到 /usr/local/include/rocksdb"
    fi
    
    # 删除静态库
    if [[ -f "/usr/local/lib/librocksdb.a" ]]; then
        info "删除静态库: /usr/local/lib/librocksdb.a"
        rm -f "/usr/local/lib/librocksdb.a"
    else
        warn "未找到 /usr/local/lib/librocksdb.a"
    fi
    
    # 删除动态库
    local found_so=0
    for so_file in /usr/local/lib/librocksdb.so*; do
        if [[ -f "$so_file" ]]; then
            info "删除动态库: $so_file"
            rm -f "$so_file"
            found_so=1
        fi
    done
    if [[ $found_so -eq 0 ]]; then
        warn "未找到 /usr/local/lib/librocksdb.so* 文件"
    fi
    
    # 删除 pkg-config 文件
    if [[ -f "/usr/local/lib/pkgconfig/rocksdb.pc" ]]; then
        info "删除 pkg-config 文件: /usr/local/lib/pkgconfig/rocksdb.pc"
        rm -f "/usr/local/lib/pkgconfig/rocksdb.pc"
    else
        warn "未找到 /usr/local/lib/pkgconfig/rocksdb.pc"
    fi
    
    # 删除可执行文件
    if [[ -f "/usr/local/bin/ldb" ]]; then
        info "删除可执行文件: /usr/local/bin/ldb"
        rm -f "/usr/local/bin/ldb"
    else
        warn "未找到 /usr/local/bin/ldb"
    fi
    
    if [[ -f "/usr/local/bin/sst_dump" ]]; then
        info "删除可执行文件: /usr/local/bin/sst_dump"
        rm -f "/usr/local/bin/sst_dump"
    else
        warn "未找到 /usr/local/bin/sst_dump"
    fi
}

update_library_cache() {
    if command -v ldconfig &> /dev/null; then
        ldconfig
        info "库缓存已更新。"
    else
        warn "未找到 ldconfig 命令，跳过库缓存更新。"
    fi
}

main() {
    echo "=== RocksDB 卸载脚本 ==="
    check_root
    #confirm_uninstall
    remove_rocksdb_files
    update_library_cache
    info "RocksDB 卸载完成!"
}

main "$@"