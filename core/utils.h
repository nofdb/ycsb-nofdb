//
//  utils.h
//  YCSB-C
//
//  Created by Jinglei Ren on 12/5/14.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#ifndef YCSB_C_UTILS_H_
#define YCSB_C_UTILS_H_

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <random>

#define COLOR_GREEN   "\033[32m"
#define COLOR_RED     "\033[31m"
#define COLOR_RESET   "\033[0m"

#define YCSB_C_LOG_INFO(fmt, ...) \
  printf("[INFO]: " fmt "\n", ##__VA_ARGS__)

#define YCSB_C_LOG_ERROR(fmt, ...) \
  printf(COLOR_RED "[ERROR] %s:%d: " fmt COLOR_RESET "\n", __FILE__, __LINE__, ##__VA_ARGS__)

namespace utils {

const uint64_t kFNVOffsetBasis64 = 0xCBF29CE484222325;
const uint64_t kFNVPrime64 = 1099511628211;

inline uint64_t FNVHash64(uint64_t val) {
  uint64_t hash = kFNVOffsetBasis64;

  for (int i = 0; i < 8; i++) {
    uint64_t octet = val & 0x00ff;
    val = val >> 8;

    hash = hash ^ octet;
    hash = hash * kFNVPrime64;
  }
  return hash;
}

inline uint64_t Hash(uint64_t val) { return FNVHash64(val); }

inline uint64_t RandomThreadSeed() {
  static std::atomic<uint64_t> seed_counter{0};
  const uint64_t seq = seed_counter.fetch_add(1, std::memory_order_relaxed);
  return 0x9e3779b97f4a7c15ULL ^ (seq * 0xbf58476d1ce4e5b9ULL);
}

inline double RandomDouble(double min = 0.0, double max = 1.0) {
  thread_local std::mt19937_64 generator(RandomThreadSeed());
  if (min == 0.0 && max == 1.0) {
    thread_local std::uniform_real_distribution<double> uniform01(0.0, 1.0);
    return uniform01(generator);
  }
  std::uniform_real_distribution<double> uniform(min, max);
  return uniform(generator);
}

///
/// Returns an ASCII code that can be printed to desplay
///
inline char RandomPrintChar() {
  thread_local std::mt19937_64 generator(RandomThreadSeed());
  thread_local std::uniform_int_distribution<int> printable_ascii(33, 126);
  return static_cast<char>(printable_ascii(generator));
}

class Exception : public std::exception {
 public:
  Exception(const std::string &message) : message_(message) { }
  const char* what() const noexcept {
    return message_.c_str();
  }
 private:
  std::string message_;
};

inline bool StrToBool(std::string str) {
  std::transform(str.begin(), str.end(), str.begin(), ::tolower);
  if (str == "true" || str == "1") {
    return true;
  } else if (str == "false" || str == "0") {
    return false;
  } else {
    throw Exception("Invalid bool string: " + str);
  }
}

inline std::string Trim(const std::string &str) {
  auto front = std::find_if_not(str.begin(), str.end(), [](int c){ return std::isspace(c); });
  return std::string(front, std::find_if_not(str.rbegin(), std::string::const_reverse_iterator(front),
      [](int c){ return std::isspace(c); }).base());
}

} // utils

#endif // YCSB_C_UTILS_H_
