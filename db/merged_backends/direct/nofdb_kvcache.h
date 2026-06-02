#ifndef NOFDB_KVCache_H
#define NOFDB_KVCache_H

#include <unordered_map>
#include <iostream>
#include <optional>
#include <mutex>
#include <butil/containers/flat_map.h>

template<typename K, typename V>
struct CacheNode {
  K key;
  V value;
  bool exist_in_lru;  // 标记节点所在层级
  CacheNode* node_prev;
  CacheNode* node_next;
  // 构造函数
  CacheNode(const K& k, const V& v) 
    : key(k), value(v), exist_in_lru(false), 
      node_prev(nullptr), node_next(nullptr) {}
};

struct KVCacheLockFree {
  void lock() {}
  void unlock() {}
};

struct KVCacheWithLock {
  std::mutex mtx;
  void lock() { mtx.lock(); }
  void unlock() { mtx.unlock(); }
};

// Two Level KV Cache (FIFO + LRU)
template<typename K, typename V, typename LockPolicy = KVCacheLockFree>
class TLKVCache {
public:
  TLKVCache(uint64_t l1_cap, uint64_t l2_cap) 
    : fifo_cap(l1_cap), lru_cap(l2_cap),
      fifo_size(0), lru_size(0)
  {
    // 初始化一级缓存哨兵节点
    fifo_head = new CacheNode<K, V>(K(), V());
    fifo_tail = new CacheNode<K, V>(K(), V());
    fifo_head->node_next = fifo_tail;
    fifo_tail->node_prev = fifo_head;

    // 初始化二级缓存哨兵节点
    lru_head = new CacheNode<K, V>(K(), V());
    lru_tail = new CacheNode<K, V>(K(), V());
    lru_head->node_next = lru_tail;
    lru_tail->node_prev = lru_head;

    hash_table.init(l1_cap+l2_cap);
  }
  // 析构函数，释放内存
  ~TLKVCache() {
    clearList(fifo_head, fifo_tail);
    delete fifo_head;
    delete fifo_tail;
    clearList(lru_head, lru_tail);
    delete lru_head;
    delete lru_tail;
  }

  // 插入或更新缓存值: 只更新 fifo 缓存，不涉及二级缓存问题
  int put(const K& key, const V& value) {
    lock_policy.lock();
    auto it = hash_table.seek(key);
    if (it != nullptr) { // Cache hit
      CacheNode<K, V>* node = *it;
      node->value = value;
      moveToHead(node);
    } else { // Cache miss
      // 创建新节点并插入一级缓存
      CacheNode<K, V>* newNode = new CacheNode<K, V>(key, value);
      hash_table[key] = newNode;
      addToHead(newNode);
      if (fifo_size > fifo_cap) { // 一级缓存溢出
        CacheNode<K, V>* tail = fifo_tail->node_prev;
        removeFromList(tail);
        hash_table.erase(tail->key);
        delete tail;
      }
    }
    lock_policy.unlock();
    return 0;
  }

  // 获取缓存值
  int get(const K& key, V& value) {
    lock_policy.lock();
    auto it = hash_table.seek(key);
    if (it == nullptr) {
      lock_policy.unlock();
      return -1; // not found
    }

    CacheNode<K, V>* node = *it;
    if (!node->exist_in_lru) {  // 命中一级缓存，迁移到二级缓存
      removeFromList(node); // 从 FIFO 移除
      node->exist_in_lru = true;
      addToHead(node);  // 插入 LRU
      if (lru_size > lru_cap) { // 处理二级缓存溢出
        CacheNode<K, V>* tail = lru_tail->node_prev;
        removeFromList(tail);
        hash_table.erase(tail->key);
        delete tail;
      }
    } else { // 命中二级缓存，更新访问顺序
      moveToHead(node);
    }
    value = node->value;
    lock_policy.unlock();
    return 0;
  }
  
  // 从缓存中移除指定键的缓存项, 需要释放内存
  int erase(const K& key) {
    lock_policy.lock();
    auto it = hash_table.seek(key);
    if (it != nullptr) { // Cache hit
      CacheNode<K, V>* node = *it;
      removeFromList(node);
      hash_table.erase(key);
      delete node;
    }
    lock_policy.unlock();
    return 0;
  }

private:
  LockPolicy lock_policy;

  // KV Cache Hash Table
  // std::unordered_map<K, CacheNode<K, V>*> hash_table;
  butil::FlatMap<K, CacheNode<K, V>*> hash_table;

  //链表头尾指针
  CacheNode<K, V>* fifo_head, *fifo_tail;  
  CacheNode<K, V>* lru_head, *lru_tail;  
  const size_t fifo_cap, lru_cap;  
  size_t fifo_size, lru_size;

  // 从链表中移除节点
  void removeFromList(CacheNode<K, V>* node) {
    node->node_prev->node_next = node->node_next;
    node->node_next->node_prev = node->node_prev;
    if (node->exist_in_lru) --lru_size; // LRU
    else --fifo_size; // FIFO
  }

  // 将节点移动到链表头部
  void moveToHead(CacheNode<K, V>* node) {
    removeFromList(node);
    addToHead(node);
  }

  // 将节点添加到链表头部
  void addToHead(CacheNode<K, V>* node) {
    if (node->exist_in_lru) { // LRU
      node->node_next = lru_head->node_next;
      lru_head->node_next->node_prev = node;
      lru_head->node_next = node;
      node->node_prev = lru_head;
      ++lru_size;
    } else { // FIFO
      node->node_next = fifo_head->node_next;
      fifo_head->node_next->node_prev = node;
      fifo_head->node_next = node;
      node->node_prev = fifo_head;
      ++fifo_size;
    }
  }

  // 清空链表并释放内存
  void clearList(CacheNode<K, V>* head, CacheNode<K, V>* tail) {
    while (head->node_next != tail) {
      CacheNode<K, V>* node = head->node_next;
      removeFromList(node);
      hash_table.erase(node->key);
      delete node;
    }
  }
};

template<typename K, typename V, typename LockPolicy = KVCacheLockFree>
class LRUKVCache {
public:
LRUKVCache(uint64_t cap) 
    : lru_cap(cap), lru_size(0)
  {
    // 初始化哨兵节点
    lru_head = new CacheNode<K, V>(K(), V());
    lru_tail = new CacheNode<K, V>(K(), V());
    lru_head->node_next = lru_tail;
    lru_tail->node_prev = lru_head;
    hash_table.init(lru_cap);
  }
  // 析构函数，释放内存
  ~LRUKVCache() {
    clearList(lru_head, lru_tail);
    delete lru_head;
    delete lru_tail;
  }
  // 插入或更新缓存值
  int put(const K& key, const V& value) {
    lock_policy.lock();
    auto it = hash_table.seek(key);
    if (it != nullptr) { // Cache hit
      CacheNode<K, V>* node = *it;
      node->value = value;
      moveToHead(node);
    } else { // Cache miss
      // 创建新节点并插入
      CacheNode<K, V>* newNode = new CacheNode<K, V>(key, value);
      hash_table[key] = newNode;
      addToHead(newNode);
      if (lru_size > lru_cap) { // 缓存溢出
        CacheNode<K, V>* tail = lru_tail->node_prev;
        removeFromList(tail);
        hash_table.erase(tail->key);
        delete tail;
      }
    }
    lock_policy.unlock();
    return 0;
  }

  // 获取缓存值
  int get(const K& key, V& value) {
    lock_policy.lock();
    auto it = hash_table.seek(key);
    if (it == nullptr) {
      lock_policy.unlock();
      return -1; // not found
    }
    CacheNode<K, V>* node = *it;
    moveToHead(node);
    value = node->value;
    lock_policy.unlock();
    return 0;
  }
  
  // 从缓存中移除指定键的缓存项
  int erase(const K& key) {
    lock_policy.lock();
    auto it = hash_table.seek(key);
    if (it != nullptr) { // Cache hit
      CacheNode<K, V>* node = *it;
      removeFromList(node);
      hash_table.erase(key);
      delete node;
    }
    lock_policy.unlock();
    return 0;
  }

private:
  LockPolicy lock_policy;

  // KV Cache Hash Table
  butil::FlatMap<K, CacheNode<K, V>*> hash_table;

  CacheNode<K, V>* lru_head, *lru_tail;  
  const size_t lru_cap;  
  size_t lru_size;

  // 从链表中移除节点
  void removeFromList(CacheNode<K, V>* node) {
    node->node_prev->node_next = node->node_next;
    node->node_next->node_prev = node->node_prev;
    --lru_size; // LRU
  }

  // 将节点移动到链表头部
  void moveToHead(CacheNode<K, V>* node) {
    removeFromList(node);
    addToHead(node);
  }

  // 将节点添加到链表头部
  void addToHead(CacheNode<K, V>* node) {
    node->node_next = lru_head->node_next;
    lru_head->node_next->node_prev = node;
    lru_head->node_next = node;
    node->node_prev = lru_head;
    ++lru_size;
  }

  // 清空链表并释放内存
  void clearList(CacheNode<K, V>* head, CacheNode<K, V>* tail) {
    while (head->node_next != tail) {
      CacheNode<K, V>* node = head->node_next;
      removeFromList(node);
      hash_table.erase(node->key);
      delete node;
    }
  }
};

#endif // NOFDB_KVCache_H