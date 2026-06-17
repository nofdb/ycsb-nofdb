#ifdef YCSB_NOFDB_BACKEND

#include "db/merged_backends/full_nofdb/full_nofdb_db.h"

#include <cctype>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#include "db.pb.h"
#include "rocksdb/slice.h"
#include "rocksdb/status.h"

namespace ycsbc {

namespace {

std::string TrimCopy(const std::string& input) {
  size_t begin = 0;
  while (begin < input.size() &&
         std::isspace(static_cast<unsigned char>(input[begin]))) {
    ++begin;
  }
  size_t end = input.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(input[end - 1]))) {
    --end;
  }
  return input.substr(begin, end - begin);
}

std::vector<std::string> SplitList(const std::string& input) {
  std::vector<std::string> out;
  std::string item;
  std::stringstream ss(input);
  while (std::getline(ss, item, ',')) {
    item = TrimCopy(item);
    if (!item.empty()) {
      out.push_back(item);
    }
  }
  return out;
}

bool ParseBool(const utils::Properties& props, const std::string& key,
               bool default_value) {
  std::string raw = props.GetProperty(key, default_value ? "true" : "false");
  for (char& ch : raw) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return raw == "1" || raw == "true" || raw == "yes" || raw == "on";
}

uint32_t ParseUint32(const utils::Properties& props, const std::string& key,
                     uint32_t default_value) {
  const std::string raw = props.GetProperty(key);
  if (raw.empty()) {
    return default_value;
  }
  const unsigned long value = std::stoul(raw);
  if (value > std::numeric_limits<uint32_t>::max()) {
    throw std::invalid_argument(key + " exceeds uint32_t");
  }
  return static_cast<uint32_t>(value);
}

uint16_t ParseUint16(const std::string& raw, const std::string& label) {
  const unsigned long value = std::stoul(raw);
  if (value == 0 || value > std::numeric_limits<uint16_t>::max()) {
    throw std::invalid_argument(label + " must be in [1, 65535]");
  }
  return static_cast<uint16_t>(value);
}

size_t ParseSizeT(const utils::Properties& props, const std::string& key,
                  size_t default_value) {
  const std::string raw = props.GetProperty(key);
  if (raw.empty()) {
    return default_value;
  }
  return static_cast<size_t>(std::stoull(raw));
}

int ParseInt(const utils::Properties& props, const std::string& key,
             int default_value) {
  const std::string raw = props.GetProperty(key);
  if (raw.empty()) {
    return default_value;
  }
  return std::stoi(raw);
}

void CpuRelax() {
#if defined(__x86_64__) || defined(__i386__)
  _mm_pause();
#else
  asm volatile("" ::: "memory");
#endif
}

int StatusToYcsbCode(const ROCKSDB_NAMESPACE::Status& status) {
  if (status.ok()) {
    return DB::kOK;
  }
  if (status.IsNotFound()) {
    return DB::kErrorNoData;
  }
  return DB::kErrorConflict;
}

}  // namespace

FullNoFDB::FullNoFDB(const utils::Properties& props) : props_(props) {
  transport_ = ParseTransport(props_);
  ParseEndpoints(props_);
  rdma_options_ = BuildRdmaOptions(props_);
}

FullNoFDB::~FullNoFDB() { Close(); }

FullNoFDB::Transport FullNoFDB::ParseTransport(
    const utils::Properties& props) const {
  std::string transport = props.GetProperty("nofdb_full_transport");
  if (transport.empty()) {
    const std::string dbname = props.GetProperty("dbname");
    if (dbname == "nofdb_full_rdma") {
      transport = "rdma";
    } else {
      transport = "tcp";
    }
  }
  for (char& ch : transport) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  if (transport == "rdma" || transport == "native_rdma") {
    return Transport::kNativeRdma;
  }
  if (transport == "tcp" || transport == "tcp_baidu_std" ||
      transport == "baidu_std") {
    return Transport::kTcpBaiduStd;
  }
  throw std::invalid_argument("unsupported nofdb_full_transport: " +
                              transport);
}

void FullNoFDB::ParseEndpoints(const utils::Properties& props) {
  std::string raw = props.GetProperty("owner_addrs");
  if (raw.empty()) {
    raw = props.GetProperty("owners");
  }
  if (raw.empty()) {
    raw = props.GetProperty("server");
  }
  if (raw.empty()) {
    const std::string host = props.GetProperty("host");
    const std::string port = props.GetProperty("port");
    if (!host.empty() && !port.empty()) {
      raw = host + ":" + port;
    }
  }
  if (raw.empty()) {
    throw std::invalid_argument(
        "nofdb_full backend requires owner_addrs=host:port[,host:port...]");
  }

  for (const std::string& item : SplitList(raw)) {
    const size_t colon = item.rfind(':');
    if (colon == std::string::npos || colon == 0 ||
        colon + 1 >= item.size()) {
      throw std::invalid_argument("invalid owner endpoint: " + item);
    }
    ParsedEndpoint endpoint;
    endpoint.host = item.substr(0, colon);
    endpoint.port = ParseUint16(item.substr(colon + 1), "owner port");
    endpoint.printable = endpoint.host + ":" + std::to_string(endpoint.port);
    endpoints_.push_back(endpoint);
    endpoint_strings_.push_back(endpoint.printable);
  }
  if (endpoints_.empty()) {
    throw std::invalid_argument("owner_addrs resolved to an empty endpoint set");
  }
}

nofdb_rpc::NoFDBHighPerformanceClientOptions FullNoFDB::BuildRdmaOptions(
    const utils::Properties& props) const {
  nofdb_rpc::NoFDBHighPerformanceClientOptions options;
  for (const ParsedEndpoint& endpoint : endpoints_) {
    nofdb_rpc::NoFDBHighPerformanceClientEndpoint rdma_endpoint;
    rdma_endpoint.host = endpoint.host;
    rdma_endpoint.port = endpoint.port;
    options.owners.push_back(rdma_endpoint);
  }

  options.rdma.device_name = props.GetProperty("nofdb_rdma_device");
  const uint32_t nofdb_rdma_ib_port =
      ParseUint32(props, "nofdb_rdma_ib_port", 1);
  if (nofdb_rdma_ib_port == 0 || nofdb_rdma_ib_port > 255) {
    throw std::invalid_argument("nofdb_rdma_ib_port must be in [1, 255]");
  }
  options.rdma.ib_port = static_cast<uint8_t>(nofdb_rdma_ib_port);
  options.rdma.gid_index = ParseInt(props, "nofdb_rdma_gid_index", -1);
  options.rdma.send_queue_depth =
      ParseUint32(props, "nofdb_rdma_send_queue_depth", 1024);
  options.rdma.recv_queue_depth =
      ParseUint32(props, "nofdb_rdma_recv_queue_depth", 1024);
  options.rdma.cq_depth = ParseUint32(props, "nofdb_rdma_cq_depth", 2048);
  options.rdma.send_buffer_count =
      ParseUint32(props, "nofdb_rdma_send_buffer_count", 1024);
  options.rdma.recv_buffer_count =
      ParseUint32(props, "nofdb_rdma_recv_buffer_count", 1024);
  options.rdma.buffer_size =
      ParseSizeT(props, "nofdb_rdma_buffer_size", 64ULL * 1024ULL);
  options.rdma.poll_cq_batch =
      ParseUint32(props, "nofdb_rdma_poll_cq_batch", 32);
  options.max_response_size =
      ParseSizeT(props, "max_response_size", 64ULL * 1024ULL * 1024ULL);

  const bool require_rdma =
      transport_ == Transport::kNativeRdma ||
      ParseBool(props, "nofdb_full_require_rdma", false);
  if (require_rdma && options.rdma.device_name.empty()) {
    throw std::invalid_argument(
        "native RDMA full NoFDB backend requires nofdb_rdma_device");
  }
  return options;
}

void FullNoFDB::Init() {
  std::call_once(connect_once_, &FullNoFDB::ConnectOnce, this);
  if (!connect_ok_) {
    std::cerr << "NoFDB full backend failed to connect: " << connect_error_
              << std::endl;
    std::exit(EXIT_FAILURE);
  }
}

void FullNoFDB::ConnectOnce() {
  try {
    if (transport_ == Transport::kTcpBaiduStd) {
      tcp_.reset(new NoFDBConnection(endpoint_strings_));
      connect_ok_ = true;
      return;
    }

    rdma_.reset(new nofdb_rpc::NoFDBHighPerformanceClient(rdma_options_));
    const ROCKSDB_NAMESPACE::Status status = rdma_->Connect();
    if (!status.ok()) {
      connect_error_ = status.ToString();
      rdma_.reset();
      connect_ok_ = false;
      return;
    }
    connect_ok_ = true;
  } catch (const std::exception& e) {
    connect_error_ = e.what();
    connect_ok_ = false;
  }
}

void FullNoFDB::Close() {
  if (rdma_) {
    rdma_->Close();
  }
}

int FullNoFDB::TcpPut(const std::string& key, const std::string& value) {
  DBRequest request;
  DBReply reply;
  request.set_key(key);
  request.set_value(value);
  request.set_type(nofdb::PUT);
  const size_t owner = tcp_->SelectConnection(key);
  if (!tcp_->SendRequest(static_cast<int>(owner), request, &reply)) {
    return DB::kErrorConflict;
  }
  return reply.ok() ? DB::kOK : DB::kErrorConflict;
}

int FullNoFDB::TcpGet(const std::string& key, std::string* value) {
  DBRequest request;
  DBReply reply;
  request.set_key(key);
  request.set_type(nofdb::GET);
  const size_t owner = tcp_->SelectConnection(key);
  if (!tcp_->SendRequest(static_cast<int>(owner), request, &reply)) {
    return DB::kErrorConflict;
  }
  if (!reply.ok()) {
    return DB::kErrorNoData;
  }
  if (value != nullptr) {
    *value = reply.value();
  }
  return DB::kOK;
}

int FullNoFDB::TcpDelete(const std::string& key) {
  DBRequest request;
  DBReply reply;
  request.set_key(key);
  request.set_type(nofdb::DELETE);
  const size_t owner = tcp_->SelectConnection(key);
  if (!tcp_->SendRequest(static_cast<int>(owner), request, &reply)) {
    return DB::kErrorConflict;
  }
  return reply.ok() ? DB::kOK : DB::kErrorConflict;
}

int FullNoFDB::WaitRdmaTicket(
    nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket, std::string* value) {
  if (ticket == nullptr) {
    return DB::kErrorConflict;
  }
  while (!ticket->completed()) {
    rdma_->Poll(0);
    CpuRelax();
  }
  const ROCKSDB_NAMESPACE::Status status = ticket->status();
  if (status.ok() && value != nullptr) {
    *value = ticket->value();
  }
  int code = StatusToYcsbCode(status);
  while (!ticket->reapable()) {
    rdma_->Poll(0);
    CpuRelax();
  }
  rdma_->Reap(ticket);
  return code;
}

int FullNoFDB::RdmaPut(const std::string& key, const std::string& value) {
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  ROCKSDB_NAMESPACE::Status status = rdma_->SubmitPut(
      ROCKSDB_NAMESPACE::Slice(key), ROCKSDB_NAMESPACE::Slice(value), &ticket);
  if (!status.ok()) {
    return StatusToYcsbCode(status);
  }
  return WaitRdmaTicket(ticket, nullptr);
}

int FullNoFDB::RdmaGet(const std::string& key, std::string* value) {
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  ROCKSDB_NAMESPACE::Status status =
      rdma_->SubmitGet(ROCKSDB_NAMESPACE::Slice(key), &ticket);
  if (!status.ok()) {
    return StatusToYcsbCode(status);
  }
  return WaitRdmaTicket(ticket, value);
}

int FullNoFDB::RdmaDelete(const std::string& key) {
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  ROCKSDB_NAMESPACE::Status status =
      rdma_->SubmitDelete(ROCKSDB_NAMESPACE::Slice(key), &ticket);
  if (!status.ok()) {
    return StatusToYcsbCode(status);
  }
  return WaitRdmaTicket(ticket, nullptr);
}

int FullNoFDB::Read(const std::string& table, const std::string& key,
                    const std::vector<std::string>* fields,
                    std::vector<KVPair>& result) {
  (void)table;
  (void)fields;
  Init();
  std::string value;
  const int code = transport_ == Transport::kTcpBaiduStd
                       ? TcpGet(key, &value)
                       : RdmaGet(key, &value);
  if (code == DB::kOK) {
    result.emplace_back(key, std::move(value));
  }
  return code;
}

int FullNoFDB::Scan(const std::string& table, const std::string& key,
                    int record_count, const std::vector<std::string>* fields,
                    std::vector<std::vector<KVPair>>& result) {
  (void)table;
  (void)key;
  (void)record_count;
  (void)fields;
  (void)result;
  return DB::kErrorNoData;
}

int FullNoFDB::Update(const std::string& table, const std::string& key,
                      std::vector<KVPair>& values) {
  return Insert(table, key, values);
}

int FullNoFDB::Insert(const std::string& table, const std::string& key,
                      std::vector<KVPair>& values) {
  (void)table;
  Init();
  for (const KVPair& pair : values) {
    const int code = transport_ == Transport::kTcpBaiduStd
                         ? TcpPut(key, pair.second)
                         : RdmaPut(key, pair.second);
    if (code != DB::kOK) {
      return code;
    }
  }
  return DB::kOK;
}

int FullNoFDB::Delete(const std::string& table, const std::string& key) {
  (void)table;
  Init();
  return transport_ == Transport::kTcpBaiduStd ? TcpDelete(key)
                                               : RdmaDelete(key);
}

int FullNoFDB::Special(const std::string& command) {
  (void)command;
  return DB::kOK;
}

}  // namespace ycsbc

#endif  // YCSB_NOFDB_BACKEND
