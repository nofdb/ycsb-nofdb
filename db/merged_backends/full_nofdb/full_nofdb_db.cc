#ifdef YCSB_NOFDB_BACKEND

#include "db/merged_backends/full_nofdb/full_nofdb_db.h"

#include <brpc/channel.h>
#include <brpc/controller.h>

#include <cctype>
#include <chrono>
#include <ctime>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <time.h>
#include <utility>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#include "db.pb.h"
#include "nofdb_owner_routing.h"
#include "rocksdb/slice.h"
#include "rocksdb/status.h"

namespace ycsbc {

struct FullNoFDBThreadContext {
  const FullNoFDB* owner = nullptr;
  std::unique_ptr<NoFDBConnection> legacy_tcp;
  std::unique_ptr<nofdb_rpc::NoFDBHighPerformanceClient> native_client;
  bool connect_ok = false;
  std::string connect_error;
  uint64_t endpoint_generation = 0;
  std::vector<std::string> endpoint_strings;
};

namespace {

constexpr uint32_t kMaxEval11BackendEvents = 65536;

thread_local std::unique_ptr<FullNoFDBThreadContext> g_thread_context;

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

std::string PropertyOrAlias(const utils::Properties& props,
                            const std::string& key,
                            const std::string& alias = std::string()) {
  std::string value = props.GetProperty(key);
  if (value.empty() && !alias.empty()) {
    value = props.GetProperty(alias);
  }
  return value;
}

std::string HostFromEndpoint(const std::string& endpoint) {
  const size_t colon = endpoint.rfind(':');
  if (colon == std::string::npos) {
    return endpoint;
  }
  return endpoint.substr(0, colon);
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
  fail_fast_ = ParseBool(props_, "nofdb_full_fail_fast", true);
  native_rpc_wait_timeout_ms_ =
      ParseUint32(props_, "nofdb_full_native_rpc_wait_timeout_ms", 0);
  native_rpc_fail_endpoint_on_timeout_ = ParseBool(
      props_, "nofdb_full_native_rpc_fail_endpoint_on_timeout", true);
  native_rpc_auto_reconnect_failed_endpoint_ = ParseBool(
      props_, "nofdb_full_native_rpc_auto_reconnect_failed_endpoint", true);
  native_options_ = BuildNativeClientOptions(props_);
  InitLatencyBreakdown(props_);
  InitEval11Monitor(props_);
  if (native_rpc_wait_timeout_ms_ == 0 && eval11_monitor_enabled_) {
    native_rpc_wait_timeout_ms_ = eval11_recovery_timeout_ms_ + 10000;
  }
  Eval11RecordEvent(
      "native_rpc_config",
      "wait_timeout_ms=" + std::to_string(native_rpc_wait_timeout_ms_) +
          " fail_endpoint_on_timeout=" +
          std::to_string(native_rpc_fail_endpoint_on_timeout_ ? 1 : 0) +
          " auto_reconnect_failed_endpoint=" +
          std::to_string(native_rpc_auto_reconnect_failed_endpoint_ ? 1 : 0));
}

FullNoFDB::~FullNoFDB() { Close(); }

FullNoFDB::Transport FullNoFDB::ParseTransport(
    const utils::Properties& props) const {
  std::string transport = props.GetProperty("nofdb_full_transport");
  if (transport.empty()) {
    const std::string dbname = props.GetProperty("dbname");
    if (dbname == "nofdb_full_rdma") {
      transport = "rdma";
    } else if (dbname == "nofdb_full_tcp_legacy") {
      transport = "tcp_baidu_std";
    } else {
      transport = "tcp_native";
    }
  }
  for (char& ch : transport) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  if (transport == "rdma" || transport == "native_rdma") {
    return Transport::kNativeRdma;
  }
  if (transport == "tcp" || transport == "tcp_native" ||
      transport == "native_tcp") {
    return Transport::kNativeTcp;
  }
  if (transport == "tcp_baidu_std" ||
      transport == "tcp_baidu_std_legacy" ||
      transport == "baidu_std") {
    return Transport::kTcpBaiduStdLegacy;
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

nofdb_rpc::NoFDBHighPerformanceClientOptions
FullNoFDB::BuildNativeClientOptions(
    const utils::Properties& props) const {
  nofdb_rpc::NoFDBHighPerformanceClientOptions options;
  for (const ParsedEndpoint& endpoint : endpoints_) {
    nofdb_rpc::NoFDBHighPerformanceClientEndpoint rdma_endpoint;
    rdma_endpoint.host = endpoint.host;
    rdma_endpoint.port = endpoint.port;
    options.owners.push_back(rdma_endpoint);
  }

  options.transport = transport_ == Transport::kNativeRdma
                          ? nofdb_rpc::NoFDBHighPerformanceClientTransport::
                                kNativeRdma
                          : nofdb_rpc::NoFDBHighPerformanceClientTransport::
                                kNativeTcp;
  options.tcp.socket_rcvbuf_bytes =
      ParseInt(props, "nofdb_tcp_rcvbuf_bytes", 0);
  options.tcp.socket_sndbuf_bytes =
      ParseInt(props, "nofdb_tcp_sndbuf_bytes", 0);
  options.tcp.socket_priority =
      ParseInt(props, "nofdb_tcp_socket_priority", -1);
  if (options.tcp.socket_priority < -1 ||
      options.tcp.socket_priority > 255) {
    throw std::invalid_argument(
        "nofdb_tcp_socket_priority must be -1 or in [0, 255]");
  }
  options.tcp.tcp_nodelay = ParseBool(props, "nofdb_tcp_nodelay", true);
  options.tcp.tcp_quickack = ParseBool(props, "nofdb_tcp_quickack", true);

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
  const int rdma_traffic_class =
      ParseInt(props, "nofdb_rdma_traffic_class", -1);
  if (rdma_traffic_class < -1 || rdma_traffic_class > 255) {
    throw std::invalid_argument(
        "nofdb_rdma_traffic_class must be -1 or in [0, 255]");
  }
  if (rdma_traffic_class >= 0) {
    options.rdma.traffic_class_set = true;
    options.rdma.traffic_class = static_cast<uint8_t>(rdma_traffic_class);
  }
  options.max_response_size =
      ParseSizeT(props, "max_response_size", 64ULL * 1024ULL * 1024ULL);
  options.eval11_event_file =
      props.GetProperty("nofdb_full_eval11_event_file");
  options.auto_reconnect_failed_endpoint =
      native_rpc_auto_reconnect_failed_endpoint_;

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
  FullNoFDBThreadContext* ctx = GetThreadContext();
  if (ctx == nullptr || !ctx->connect_ok) {
    std::cerr << "NoFDB full backend failed to connect: "
              << (ctx == nullptr ? "missing thread context"
                                  : ctx->connect_error)
              << std::endl;
    std::exit(EXIT_FAILURE);
  }
}

void FullNoFDB::ConnectThreadContext(FullNoFDBThreadContext* ctx) const {
  if (ctx == nullptr) {
    return;
  }
  ctx->connect_ok = false;
  ctx->connect_error.clear();
  try {
    if (transport_ == Transport::kTcpBaiduStdLegacy) {
      ctx->legacy_tcp.reset(new NoFDBConnection(endpoint_strings_));
      ctx->endpoint_generation =
          endpoint_generation_.load(std::memory_order_acquire);
      ctx->endpoint_strings = endpoint_strings_;
      ctx->connect_ok = true;
      return;
    }

    nofdb_rpc::NoFDBHighPerformanceClientOptions options_copy;
    std::vector<std::string> endpoint_strings_copy;
    {
      std::lock_guard<std::mutex> lock(endpoint_mu_);
      options_copy = native_options_;
      endpoint_strings_copy = endpoint_strings_;
    }
    ctx->native_client.reset(
        new nofdb_rpc::NoFDBHighPerformanceClient(options_copy));
    const ROCKSDB_NAMESPACE::Status status = ctx->native_client->Connect();
    if (!status.ok()) {
      ctx->connect_error = status.ToString();
      ctx->native_client.reset();
      ctx->connect_ok = false;
      return;
    }
    ctx->endpoint_generation =
        endpoint_generation_.load(std::memory_order_acquire);
    ctx->endpoint_strings = std::move(endpoint_strings_copy);
    ctx->connect_ok = true;
  } catch (const std::exception& e) {
    ctx->connect_error = e.what();
    ctx->connect_ok = false;
  }
}

void FullNoFDB::RefreshThreadEndpointTable(
    FullNoFDBThreadContext* ctx) const {
  if (ctx == nullptr || !ctx->native_client ||
      transport_ == Transport::kTcpBaiduStdLegacy) {
    return;
  }
  const uint64_t generation =
      endpoint_generation_.load(std::memory_order_acquire);
  if (ctx->endpoint_generation == generation) {
    return;
  }
  std::vector<ParsedEndpoint> endpoints;
  {
    std::lock_guard<std::mutex> lock(endpoint_mu_);
    endpoints = endpoints_;
  }
  bool any_replaced = false;
  for (size_t i = 0; i < endpoints.size(); ++i) {
    if (i < ctx->endpoint_strings.size() &&
        ctx->endpoint_strings[i] == endpoints[i].printable) {
      continue;
    }
    nofdb_rpc::NoFDBHighPerformanceClientEndpoint endpoint;
    endpoint.host = endpoints[i].host;
    endpoint.port = endpoints[i].port;
    const ROCKSDB_NAMESPACE::Status status =
        ctx->native_client->ReplaceEndpoint(i, endpoint);
    if (!status.ok()) {
      ctx->connect_ok = false;
      ctx->connect_error = status.ToString();
      return;
    }
    if (ctx->endpoint_strings.size() < endpoints.size()) {
      ctx->endpoint_strings.resize(endpoints.size());
    }
    ctx->endpoint_strings[i] = endpoints[i].printable;
    any_replaced = true;
  }
  ctx->endpoint_generation = generation;
  if (any_replaced && eval11_monitor_enabled_) {
    Eval11RecordEvent("thread_endpoint_refreshed",
                      "generation=" + std::to_string(generation));
  }
}

FullNoFDBThreadContext* FullNoFDB::GetThreadContext() {
  if (!g_thread_context || g_thread_context->owner != this) {
    g_thread_context.reset(new FullNoFDBThreadContext);
    g_thread_context->owner = this;
    ConnectThreadContext(g_thread_context.get());
  }
  return g_thread_context.get();
}

void FullNoFDB::ResetThreadContext() {
  if (g_thread_context && g_thread_context->owner == this) {
    if (g_thread_context->native_client) {
      g_thread_context->native_client->Close();
    }
    g_thread_context.reset();
  }
}

void FullNoFDB::Close() {
  StopEval11Monitor();
  ResetThreadContext();
  WriteLatencyBreakdownFile();
}

void FullNoFDB::InitEval11Monitor(const utils::Properties& props) {
  eval11_monitor_enabled_ =
      ParseBool(props, "nofdb_full_eval11_monitor_enabled", false);
  if (!eval11_monitor_enabled_) {
    return;
  }
  if (transport_ == Transport::kTcpBaiduStdLegacy) {
    throw std::invalid_argument(
        "Eval11 full NoFDB monitor requires native TCP/RDMA transport");
  }

  eval11_control_addrs_ =
      SplitList(props.GetProperty("nofdb_full_eval11_control_addrs"));
  if (eval11_control_addrs_.empty()) {
    throw std::invalid_argument(
        "nofdb_full_eval11_monitor_enabled requires "
        "nofdb_full_eval11_control_addrs");
  }
  eval11_heartbeat_period_ms_ =
      ParseUint32(props, "nofdb_full_eval11_heartbeat_period_ms", 50);
  eval11_heartbeat_timeout_ms_ =
      ParseUint32(props, "nofdb_full_eval11_heartbeat_timeout_ms", 50);
  eval11_recovery_timeout_ms_ =
      ParseUint32(props, "nofdb_full_eval11_recovery_timeout_ms", 60000);
  eval11_failure_threshold_ =
      ParseUint32(props, "nofdb_full_eval11_failure_threshold", 2);
  eval11_fault_node_index_ =
      ParseUint32(props, "nofdb_full_eval11_fault_node_index", 0);
  if (eval11_heartbeat_period_ms_ == 0 ||
      eval11_heartbeat_timeout_ms_ == 0 ||
      eval11_recovery_timeout_ms_ == 0 ||
      eval11_failure_threshold_ == 0) {
    throw std::invalid_argument(
        "Eval11 monitor heartbeat/recovery timeouts and threshold must be > 0");
  }
  eval11_recovery_node_index_ =
      ParseInt(props, "nofdb_full_eval11_recovery_node_index", -1);
  if (eval11_recovery_node_index_ >= 0 &&
      static_cast<size_t>(eval11_recovery_node_index_) >=
          eval11_control_addrs_.size()) {
    throw std::invalid_argument(
        "nofdb_full_eval11_recovery_node_index is out of range");
  }
  eval11_owner_thread_num_ =
      ParseUint32(props, "nofdb_full_eval11_owner_thread_num", 1);
  if (eval11_owner_thread_num_ == 0) {
    throw std::invalid_argument(
        "nofdb_full_eval11_owner_thread_num must be > 0");
  }

  eval11_replacement_ports_ =
      props.GetProperty("nofdb_full_eval11_replacement_ports");
  eval11_replacement_core_ids_ =
      props.GetProperty("nofdb_full_eval11_replacement_core_ids");
  eval11_replacement_background_core_ids_ =
      props.GetProperty("nofdb_full_eval11_replacement_background_core_ids");
  eval11_replacement_db_path_ =
      props.GetProperty("nofdb_full_eval11_replacement_db_path");
  eval11_replacement_node_ip_ =
      props.GetProperty("nofdb_full_eval11_replacement_node_ip");
  eval11_nof_server_addrs_ =
      props.GetProperty("nofdb_full_eval11_nof_server_addrs");
  eval11_owner_data_transport_ =
      PropertyOrAlias(props, "nofdb_full_eval11_owner_data_transport",
                      "nofdb_full_owner_data_transport");
  eval11_replication_mode_ =
      PropertyOrAlias(props, "nofdb_full_eval11_replication_mode",
                      "nofdb_full_replication_mode");
  eval11_storage_replica_mode_ =
      PropertyOrAlias(props, "nofdb_full_eval11_storage_replica_mode",
                      "nofdb_full_storage_replica_mode");
  eval11_event_file_ =
      props.GetProperty("nofdb_full_eval11_event_file");

  if (eval11_replacement_ports_.empty() ||
      eval11_replacement_core_ids_.empty() ||
      eval11_replacement_background_core_ids_.empty() ||
      eval11_replacement_db_path_.empty()) {
    throw std::invalid_argument(
        "Eval11 monitor requires replacement ports, owner/background core ids and db path");
  }

  eval11_monitor_stop_.store(false, std::memory_order_release);
  Eval11RecordEvent("monitor_start",
                    "control_addrs=" +
                        props.GetProperty("nofdb_full_eval11_control_addrs"));
  eval11_monitor_thread_ = std::thread(&FullNoFDB::Eval11MonitorLoop, this);
}

void FullNoFDB::StopEval11Monitor() {
  if (!eval11_monitor_enabled_) {
    return;
  }
  eval11_monitor_stop_.store(true, std::memory_order_release);
  if (eval11_monitor_thread_.joinable()) {
    eval11_monitor_thread_.join();
  }
}

void FullNoFDB::Eval11RecordEvent(const std::string& event,
                                  const std::string& detail) const {
  if (eval11_event_file_.empty()) {
    return;
  }
  if (eval11_event_count_.fetch_add(1, std::memory_order_relaxed) >=
      kMaxEval11BackendEvents) {
    return;
  }
  std::ofstream out(eval11_event_file_,
                    std::ios::out | std::ios::app);
  if (!out.is_open()) {
    return;
  }
  out << NowNs() << '\t' << event << '\t' << detail << '\n';
}

bool FullNoFDB::Eval11CheckNode(size_t node) {
  if (node >= eval11_control_addrs_.size()) {
    return false;
  }

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.connection_type = "single";
  options.timeout_ms = static_cast<int>(eval11_heartbeat_timeout_ms_);
  options.max_retry = 0;
  if (channel.Init(eval11_control_addrs_[node].c_str(), "", &options) != 0) {
    return false;
  }

  nofdb::DBMaintainService_Stub stub(&channel);
  nofdb::DBMaintainRequest request;
  nofdb::DBMaintainReply reply;
  brpc::Controller cntl;
  request.set_type(nofdb::CHECK);
  stub.SendMaintainMsg(&cntl, &request, &reply, nullptr);
  return !cntl.Failed() && reply.ok();
}

bool FullNoFDB::Eval11ResolveRecoveryNode(size_t failed_node,
                                          size_t* recovery_node_out) const {
  if (recovery_node_out == nullptr ||
      failed_node >= eval11_control_addrs_.size()) {
    return false;
  }
  size_t recovery_node = eval11_control_addrs_.size();
  if (eval11_recovery_node_index_ >= 0) {
    recovery_node = static_cast<size_t>(eval11_recovery_node_index_);
  } else {
    for (size_t i = 0; i < eval11_control_addrs_.size(); ++i) {
      if (i != failed_node) {
        recovery_node = i;
        break;
      }
    }
  }
  if (recovery_node >= eval11_control_addrs_.size() ||
      recovery_node == failed_node) {
    return false;
  }
  *recovery_node_out = recovery_node;
  return true;
}

bool FullNoFDB::Eval11BuildRecoveryCommand(
    size_t failed_node, size_t recovery_node,
    nofdb::DBFullOwnerRecoveryCommand* command) const {
  if (command == nullptr || failed_node >= eval11_control_addrs_.size() ||
      recovery_node >= eval11_control_addrs_.size()) {
    return false;
  }
  command->Clear();
  command->set_failed_node_id(static_cast<uint32_t>(failed_node));
  command->set_failed_global_owner_base(
      static_cast<uint32_t>(failed_node) * eval11_owner_thread_num_);
  command->set_failed_global_owner_count(
      static_cast<uint32_t>(eval11_control_addrs_.size()) *
      eval11_owner_thread_num_);
  command->set_owner_thread_num(eval11_owner_thread_num_);
  if (!eval11_replacement_node_ip_.empty()) {
    command->set_replacement_node_ip(eval11_replacement_node_ip_);
  } else {
    command->set_replacement_node_ip(
        HostFromEndpoint(eval11_control_addrs_[recovery_node]));
  }
  command->set_replacement_ports(eval11_replacement_ports_);
  command->set_replacement_core_ids(eval11_replacement_core_ids_);
  command->set_replacement_background_core_ids(
      eval11_replacement_background_core_ids_);
  command->set_db_path(eval11_replacement_db_path_);
  if (!eval11_nof_server_addrs_.empty()) {
    command->set_nof_server_addrs(eval11_nof_server_addrs_);
  }
  if (!eval11_owner_data_transport_.empty()) {
    command->set_owner_data_transport(eval11_owner_data_transport_);
  }
  if (!eval11_replication_mode_.empty()) {
    command->set_replication_mode(eval11_replication_mode_);
  }
  if (!eval11_storage_replica_mode_.empty()) {
    command->set_storage_replica_mode(eval11_storage_replica_mode_);
  }
  return true;
}

bool FullNoFDB::Eval11SendRecoveryCommand(
    size_t failed_node, size_t recovery_node, int maintain_op_type,
    const std::string& request_event, const std::string& failed_event,
    nofdb::DBFullOwnerRecoveryReply* recovery_reply) {
  if (recovery_reply == nullptr) {
    return false;
  }
  recovery_reply->Clear();
  if (failed_node >= eval11_control_addrs_.size()) {
    return false;
  }
  if (recovery_node >= eval11_control_addrs_.size() ||
      recovery_node == failed_node) {
    Eval11RecordEvent(failed_event,
                      "failed_node=" + std::to_string(failed_node) +
                          " reason=no_recovery_node");
    return false;
  }

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.connection_type = "single";
  options.timeout_ms = static_cast<int>(eval11_recovery_timeout_ms_);
  options.max_retry = 0;
  if (channel.Init(eval11_control_addrs_[recovery_node].c_str(), "", &options) !=
      0) {
    Eval11RecordEvent(failed_event,
                      "failed_node=" + std::to_string(failed_node) +
                          " recovery_node=" +
                          std::to_string(recovery_node) +
                          " reason=channel_init");
    return false;
  }

  nofdb::DBFullOwnerRecoveryCommand command;
  if (!Eval11BuildRecoveryCommand(failed_node, recovery_node, &command)) {
    Eval11RecordEvent(failed_event,
                      "failed_node=" + std::to_string(failed_node) +
                          " recovery_node=" +
                          std::to_string(recovery_node) +
                          " reason=build_command");
    return false;
  }

  nofdb::DBMaintainRequest request;
  nofdb::DBMaintainReply reply;
  std::string payload;
  command.SerializeToString(&payload);
  request.set_type(static_cast<nofdb::MaintainOpType>(maintain_op_type));
  request.set_data(payload);

  brpc::Controller cntl;
  nofdb::DBMaintainService_Stub stub(&channel);
  Eval11RecordEvent(request_event,
                    "failed_node=" + std::to_string(failed_node) +
                        " recovery_node=" + std::to_string(recovery_node));
  stub.SendMaintainMsg(&cntl, &request, &reply, nullptr);
  if (cntl.Failed() || !reply.ok()) {
    Eval11RecordEvent(failed_event,
                      "failed_node=" + std::to_string(failed_node) +
                          " recovery_node=" +
                          std::to_string(recovery_node) +
                          " reason=" +
                          (cntl.Failed() ? cntl.ErrorText()
                                         : "recovery_reply_not_ok"));
    return false;
  }

  if (!recovery_reply->ParseFromString(reply.data()) ||
      !recovery_reply->ok()) {
    Eval11RecordEvent(failed_event,
                      "failed_node=" + std::to_string(failed_node) +
                          " recovery_node=" +
                          std::to_string(recovery_node) +
                          " reason=" +
                          (recovery_reply->status().empty()
                               ? "invalid_recovery_payload"
                               : recovery_reply->status()));
    return false;
  }
  return true;
}

bool FullNoFDB::Eval11PrepareReplacement() {
  if (!eval11_monitor_enabled_) {
    Eval11RecordEvent("prepare_failed", "reason=monitor_disabled");
    return false;
  }
  const size_t failed_node = eval11_fault_node_index_;
  size_t recovery_node = 0;
  if (!Eval11ResolveRecoveryNode(failed_node, &recovery_node)) {
    Eval11RecordEvent("prepare_failed",
                      "failed_node=" + std::to_string(failed_node) +
                          " reason=no_recovery_node");
    return false;
  }

  nofdb::DBFullOwnerRecoveryReply recovery_reply;
  if (!Eval11SendRecoveryCommand(
          failed_node, recovery_node, nofdb::PREPARE_FULL_OWNER,
          "prepare_request", "prepare_failed", &recovery_reply)) {
    return false;
  }
  Eval11RecordEvent("prepare_done",
                    "failed_node=" + std::to_string(failed_node) +
                        " recovery_node=" + std::to_string(recovery_node) +
                        " endpoints=" +
                        std::to_string(recovery_reply.endpoints_size()) +
                        " replacement_instance_id=" +
                        std::to_string(
                            recovery_reply.replacement_instance_id()) +
                        " ready_time_ns=" +
                        std::to_string(recovery_reply.ready_time_ns()) +
                        " status=" + recovery_reply.status());
  return true;
}

bool FullNoFDB::Eval11RecoverNode(size_t failed_node) {
  size_t recovery_node = 0;
  if (!Eval11ResolveRecoveryNode(failed_node, &recovery_node)) {
    Eval11RecordEvent("recover_failed",
                      "failed_node=" + std::to_string(failed_node) +
                          " reason=no_recovery_node");
    return false;
  }

  nofdb::DBFullOwnerRecoveryReply recovery_reply;
  if (!Eval11SendRecoveryCommand(
          failed_node, recovery_node, nofdb::RECOVER_FULL_OWNER,
          "recover_request", "recover_failed", &recovery_reply)) {
    return false;
  }

  Eval11RecordEvent("owner_replacement_ready",
                    "failed_node=" + std::to_string(failed_node) +
                        " recovery_node=" + std::to_string(recovery_node) +
                        " endpoints=" +
                        std::to_string(recovery_reply.endpoints_size()) +
                        " replacement_instance_id=" +
                        std::to_string(
                            recovery_reply.replacement_instance_id()) +
                        " ready_time_ns=" +
                        std::to_string(recovery_reply.ready_time_ns()) +
                        " status=" + recovery_reply.status());

  for (int i = 0; i < recovery_reply.endpoints_size(); ++i) {
    const nofdb::DBFullOwnerEndpoint& endpoint =
        recovery_reply.endpoints(i);
    const std::string update =
        "REPLACE_ENDPOINT " + std::to_string(endpoint.route_owner_id()) + " " +
        endpoint.host() + ":" + std::to_string(endpoint.port());
    if (ReplaceEndpointFromCommand(update) != DB::kOK) {
      Eval11RecordEvent("client_update_failed", update);
      return false;
    }
    Eval11RecordEvent("client_endpoint_replaced", update);
  }

  Eval11RecordEvent("recover_done",
                    "failed_node=" + std::to_string(failed_node) +
                        " recovery_node=" + std::to_string(recovery_node) +
                        " endpoints=" +
                        std::to_string(recovery_reply.endpoints_size()) +
                        " ready_time_ns=" +
                        std::to_string(recovery_reply.ready_time_ns()));
  return true;
}

void FullNoFDB::Eval11MonitorLoop() {
  std::vector<uint32_t> failure_counts(eval11_control_addrs_.size(), 0);
  std::vector<bool> recovered(eval11_control_addrs_.size(), false);
  while (!eval11_monitor_stop_.load(std::memory_order_acquire)) {
    for (size_t node = 0; node < eval11_control_addrs_.size(); ++node) {
      if (recovered[node]) {
        continue;
      }
      if (Eval11CheckNode(node)) {
        failure_counts[node] = 0;
        continue;
      }
      ++failure_counts[node];
      Eval11RecordEvent("heartbeat_failed",
                        "node=" + std::to_string(node) +
                            " count=" +
                            std::to_string(failure_counts[node]));
      if (failure_counts[node] >= eval11_failure_threshold_) {
        const bool ok = Eval11RecoverNode(node);
        recovered[node] = ok;
        if (ok) {
          return;
        }
        failure_counts[node] = 0;
      }
    }
    std::this_thread::sleep_for(
        std::chrono::milliseconds(eval11_heartbeat_period_ms_));
  }
  Eval11RecordEvent("monitor_stop", "requested=true");
}

void FullNoFDB::InitLatencyBreakdown(const utils::Properties& props) {
  latency_breakdown_enabled_ =
      ParseBool(props, "nofdb_full_latency_breakdown", false);
  latency_breakdown_file_ =
      props.GetProperty("nofdb_full_latency_breakdown_file");
  latency_sample_start_op_ =
      static_cast<uint64_t>(ParseSizeT(
          props, "nofdb_full_latency_sample_start_op", 5001));
  latency_sample_count_ =
      static_cast<uint64_t>(ParseSizeT(
          props, "nofdb_full_latency_sample_count", 2000));
  latency_sample_rate_ =
      static_cast<uint64_t>(ParseSizeT(
          props, "nofdb_full_latency_sample_rate", 1));
  if (latency_breakdown_file_.empty() || latency_sample_count_ == 0 ||
      latency_sample_rate_ == 0) {
    latency_breakdown_enabled_ = false;
  }
}

uint64_t FullNoFDB::NowNs() {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
  }
  return 0;
}

uint64_t FullNoFDB::StableKeyHash(const std::string& key) {
  uint64_t hash = 1469598103934665603ull;
  for (unsigned char ch : key) {
    hash ^= static_cast<uint64_t>(ch);
    hash *= 1099511628211ull;
  }
  return hash;
}

void FullNoFDB::WriteLatencyBreakdownFile() {
  if (!latency_breakdown_enabled_) {
    return;
  }
  std::vector<std::string> rows;
  {
    std::lock_guard<std::mutex> lock(latency_mu_);
    if (latency_rows_.empty()) {
      return;
    }
    rows.swap(latency_rows_);
  }
  std::ofstream out(latency_breakdown_file_, std::ios::out | std::ios::trunc);
  if (!out.is_open()) {
    std::lock_guard<std::mutex> lock(latency_mu_);
    latency_rows_.insert(latency_rows_.end(), rows.begin(), rows.end());
    return;
  }
  out << "sample_seq\ttrace_id\tcorrelation_id\ttransport\top\tkey_hash"
      << "\tkey_bytes\tvalue_bytes\tstatus\tclient_send_ns\tserver_receive_ns"
      << "\tserver_reply_ns\tclient_done_ns\trpc_request_us"
      << "\trpc_response_us\tclient_total_us\tclock_domain\n";
  for (const std::string& row : rows) {
    out << row << '\n';
  }
  out.flush();
}

bool FullNoFDB::BeginClientLatencySample(const std::string& key,
                                         uint64_t* sample_seq,
                                         uint64_t* key_hash,
                                         uint64_t* start_ns) {
  if (!latency_breakdown_enabled_ || sample_seq == nullptr ||
      key_hash == nullptr || start_ns == nullptr) {
    return false;
  }
  const uint64_t op_seq =
      latency_op_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
  if (op_seq < latency_sample_start_op_ ||
      latency_samples_taken_.load(std::memory_order_relaxed) >=
          latency_sample_count_) {
    return false;
  }
  const uint64_t sample_window_seq = op_seq - latency_sample_start_op_;
  if ((sample_window_seq % latency_sample_rate_) != 0) {
    return false;
  }
  const uint64_t taken =
      latency_samples_taken_.fetch_add(1, std::memory_order_relaxed);
  if (taken >= latency_sample_count_) {
    return false;
  }
  *sample_seq = op_seq;
  *key_hash = StableKeyHash(key);
  *start_ns = NowNs();
  return true;
}

void FullNoFDB::EndClientLatencySample(const char* op, bool sampled,
                                       uint64_t sample_seq, uint64_t key_hash,
                                       size_t key_bytes, size_t value_bytes,
                                       uint64_t start_ns,
                                       const NoFDBRpcTiming& timing,
                                       int status_code) {
  if (!sampled || !latency_breakdown_enabled_) {
    return;
  }
  const uint64_t client_send_ns =
      timing.client_send_ns == 0 ? start_ns : timing.client_send_ns;
  const uint64_t client_done_ns =
      timing.client_done_ns == 0 ? NowNs() : timing.client_done_ns;
  const uint64_t rpc_request_us =
      timing.server_receive_ns > client_send_ns
          ? (timing.server_receive_ns - client_send_ns) / 1000
          : 0;
  const uint64_t rpc_response_us =
      client_done_ns > timing.server_reply_ns && timing.server_reply_ns != 0
          ? (client_done_ns - timing.server_reply_ns) / 1000
          : 0;
  const uint64_t total_us =
      client_done_ns > client_send_ns ? (client_done_ns - client_send_ns) / 1000
                                      : 0;
  const uint64_t trace_id = timing.trace_id == 0 ? sample_seq : timing.trace_id;
  std::ostringstream row;
  row << sample_seq << '\t' << trace_id << '\t' << timing.correlation_id
      << '\t' << TransportLabel() << '\t'
      << op << '\t' << key_hash << '\t' << key_bytes << '\t' << value_bytes
      << '\t' << status_code << '\t' << client_send_ns << '\t'
      << timing.server_receive_ns << '\t' << timing.server_reply_ns << '\t'
      << client_done_ns << '\t' << rpc_request_us << '\t'
      << rpc_response_us << '\t' << total_us << '\t'
      << "ptp_realtime:nofdb_client";
  std::lock_guard<std::mutex> lock(latency_mu_);
  latency_rows_.push_back(row.str());
}

int FullNoFDB::HandleStatus(const char* op, int code) const {
  if (code == DB::kOK || code == DB::kErrorNoData || !fail_fast_) {
    return code;
  }
  std::cerr << "NoFDB full backend " << op
            << " failed, fail-fast enabled, status=" << code << std::endl;
  std::exit(EXIT_FAILURE);
}

const char* FullNoFDB::TransportLabel() const {
  switch (transport_) {
    case Transport::kNativeTcp:
      return "tcp_native";
    case Transport::kTcpBaiduStdLegacy:
      return "tcp_baidu_std_legacy";
    case Transport::kNativeRdma:
      return "rdma";
  }
  return "unknown";
}

int FullNoFDB::LegacyTcpPut(FullNoFDBThreadContext* ctx,
                            const std::string& key,
                            const std::string& value, uint64_t trace_id,
                            NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->legacy_tcp) {
    return DB::kErrorConflict;
  }
  DBRequest request;
  DBReply reply;
  request.set_key(key);
  request.set_value(value);
  request.set_type(nofdb::PUT);
  if (trace_id != 0) {
    request.set_nofdb_trace_id(trace_id);
  }
  if (timing != nullptr) {
    timing->trace_id = trace_id;
    timing->correlation_id = trace_id;
  }
  const size_t owner = ctx->legacy_tcp->SelectConnection(key);
  if (!ctx->legacy_tcp->SendRequest(static_cast<int>(owner), request, &reply,
                                    timing)) {
    return DB::kErrorConflict;
  }
  return reply.ok() ? DB::kOK : DB::kErrorConflict;
}

int FullNoFDB::LegacyTcpGet(FullNoFDBThreadContext* ctx,
                            const std::string& key, std::string* value,
                            uint64_t trace_id, NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->legacy_tcp) {
    return DB::kErrorConflict;
  }
  DBRequest request;
  DBReply reply;
  request.set_key(key);
  request.set_type(nofdb::GET);
  if (trace_id != 0) {
    request.set_nofdb_trace_id(trace_id);
  }
  if (timing != nullptr) {
    timing->trace_id = trace_id;
    timing->correlation_id = trace_id;
  }
  const size_t owner = ctx->legacy_tcp->SelectConnection(key);
  if (!ctx->legacy_tcp->SendRequest(static_cast<int>(owner), request, &reply,
                                    timing)) {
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

int FullNoFDB::LegacyTcpDelete(FullNoFDBThreadContext* ctx,
                               const std::string& key, uint64_t trace_id,
                               NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->legacy_tcp) {
    return DB::kErrorConflict;
  }
  DBRequest request;
  DBReply reply;
  request.set_key(key);
  request.set_type(nofdb::DELETE);
  if (trace_id != 0) {
    request.set_nofdb_trace_id(trace_id);
  }
  if (timing != nullptr) {
    timing->trace_id = trace_id;
    timing->correlation_id = trace_id;
  }
  const size_t owner = ctx->legacy_tcp->SelectConnection(key);
  if (!ctx->legacy_tcp->SendRequest(static_cast<int>(owner), request, &reply,
                                    timing)) {
    return DB::kErrorConflict;
  }
  return reply.ok() ? DB::kOK : DB::kErrorConflict;
}

int FullNoFDB::WaitNativeTicket(
    FullNoFDBThreadContext* ctx,
    nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket, std::string* value,
    NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->native_client || ticket == nullptr) {
    return DB::kErrorConflict;
  }
  const uint64_t wait_start_ns = NowNs();
  const uint64_t timeout_ns =
      native_rpc_wait_timeout_ms_ == 0
          ? 0
          : static_cast<uint64_t>(native_rpc_wait_timeout_ms_) * 1000000ULL;
  const size_t ticket_owner = ticket->owner_index();
  uint64_t spins = 0;
  while (!ticket->completed()) {
    const uint64_t observed_generation =
        endpoint_generation_.load(std::memory_order_acquire);
    if (observed_generation != ctx->endpoint_generation) {
      bool ticket_owner_replaced = false;
      std::string replacement_endpoint;
      {
        std::lock_guard<std::mutex> lock(endpoint_mu_);
        if (ticket_owner < endpoints_.size()) {
          replacement_endpoint = endpoints_[ticket_owner].printable;
          ticket_owner_replaced =
              ticket_owner >= ctx->endpoint_strings.size() ||
              ctx->endpoint_strings[ticket_owner] != replacement_endpoint;
        }
      }
      if (ticket_owner_replaced) {
        Eval11RecordEvent(
            "native_ticket_endpoint_replaced",
            "owner=" + std::to_string(ticket_owner) +
                " endpoint=" + replacement_endpoint);
        ctx->native_client->FailEndpoint(
            ticket_owner, ROCKSDB_NAMESPACE::Status::IOError(
                              "NoFDB native RPC endpoint replaced"));
      }
      RefreshThreadEndpointTable(ctx);
      if (!ctx->connect_ok) {
        return DB::kErrorConflict;
      }
    }
    ctx->native_client->Poll(0);
    ++spins;
    if ((spins & 0x3ffULL) == 0) {
      RefreshThreadEndpointTable(ctx);
      if (!ctx->connect_ok) {
        return DB::kErrorConflict;
      }
      if (timeout_ns != 0 && NowNs() - wait_start_ns >= timeout_ns &&
          !ticket->completed()) {
        const size_t owner = ticket->owner_index();
        Eval11RecordEvent("native_ticket_timeout",
                          "owner=" + std::to_string(owner));
        ROCKSDB_NAMESPACE::Status timeout_status =
            ROCKSDB_NAMESPACE::Status::TimedOut(
                "NoFDB native RPC wait timed out");
        if (native_rpc_fail_endpoint_on_timeout_) {
          ctx->native_client->FailEndpoint(owner, timeout_status);
        } else {
          ctx->native_client->CompleteTicketWithStatus(ticket, timeout_status);
        }
      }
    }
    CpuRelax();
  }
  const ROCKSDB_NAMESPACE::Status status = ticket->status();
  if (timing != nullptr) {
    timing->correlation_id = ticket->correlation_id();
    if (timing->trace_id == 0) {
      timing->trace_id = ticket->correlation_id();
    }
    timing->server_receive_ns = ticket->server_receive_ns();
    timing->server_reply_ns = ticket->server_reply_ns();
    timing->client_done_ns = NowNs();
  }
  if (status.ok() && value != nullptr) {
    *value = ticket->value();
  }
  if (!status.ok() && fail_fast_) {
    std::cerr << "NoFDB full backend native RPC failed: "
              << status.ToString() << std::endl;
  }
  int code = StatusToYcsbCode(status);
  while (!ticket->reapable()) {
    ctx->native_client->Poll(0);
    CpuRelax();
  }
  ctx->native_client->Reap(ticket);
  return code;
}

int FullNoFDB::NativePut(FullNoFDBThreadContext* ctx, const std::string& key,
                         const std::string& value, uint64_t trace_id,
                         NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->native_client) {
    return DB::kErrorConflict;
  }
  RefreshThreadEndpointTable(ctx);
  if (!ctx->connect_ok) {
    return DB::kErrorConflict;
  }
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  if (timing != nullptr && timing->client_send_ns == 0) {
    timing->client_send_ns = NowNs();
  }
  if (timing != nullptr) {
    timing->trace_id = trace_id;
  }
  ROCKSDB_NAMESPACE::Status status = ctx->native_client->SubmitPut(
      ROCKSDB_NAMESPACE::Slice(key), ROCKSDB_NAMESPACE::Slice(value), &ticket,
      trace_id);
  if (!status.ok()) {
    if (fail_fast_) {
      std::cerr << "NoFDB full backend submit put failed: "
                << status.ToString() << std::endl;
    }
    return StatusToYcsbCode(status);
  }
  return WaitNativeTicket(ctx, ticket, nullptr, timing);
}

int FullNoFDB::NativeGet(FullNoFDBThreadContext* ctx, const std::string& key,
                         std::string* value, uint64_t trace_id,
                         NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->native_client) {
    return DB::kErrorConflict;
  }
  RefreshThreadEndpointTable(ctx);
  if (!ctx->connect_ok) {
    return DB::kErrorConflict;
  }
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  if (timing != nullptr && timing->client_send_ns == 0) {
    timing->client_send_ns = NowNs();
  }
  if (timing != nullptr) {
    timing->trace_id = trace_id;
  }
  ROCKSDB_NAMESPACE::Status status =
      ctx->native_client->SubmitGet(ROCKSDB_NAMESPACE::Slice(key), &ticket,
                                    trace_id);
  if (!status.ok()) {
    if (fail_fast_) {
      std::cerr << "NoFDB full backend submit get failed: "
                << status.ToString() << std::endl;
    }
    return StatusToYcsbCode(status);
  }
  const int code = WaitNativeTicket(ctx, ticket, value, timing);
  if (code != DB::kOK && fail_fast_) {
    const uint64_t key_hash = StableKeyHash(key);
    const size_t owner =
        endpoints_.empty() ? 0 : static_cast<size_t>(key_hash % endpoints_.size());
    std::cerr << "NoFDB full backend native get detail: key=" << key
              << " key_hash=" << key_hash << " owner=" << owner
              << " endpoint_count=" << endpoints_.size() << std::endl;
  }
  return code;
}

int FullNoFDB::NativeDelete(FullNoFDBThreadContext* ctx,
                            const std::string& key, uint64_t trace_id,
                            NoFDBRpcTiming* timing) {
  if (ctx == nullptr || !ctx->native_client) {
    return DB::kErrorConflict;
  }
  RefreshThreadEndpointTable(ctx);
  if (!ctx->connect_ok) {
    return DB::kErrorConflict;
  }
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  if (timing != nullptr && timing->client_send_ns == 0) {
    timing->client_send_ns = NowNs();
  }
  if (timing != nullptr) {
    timing->trace_id = trace_id;
  }
  ROCKSDB_NAMESPACE::Status status =
      ctx->native_client->SubmitDelete(ROCKSDB_NAMESPACE::Slice(key), &ticket,
                                       trace_id);
  if (!status.ok()) {
    if (fail_fast_) {
      std::cerr << "NoFDB full backend submit delete failed: "
                << status.ToString() << std::endl;
    }
    return StatusToYcsbCode(status);
  }
  return WaitNativeTicket(ctx, ticket, nullptr, timing);
}

int FullNoFDB::Read(const std::string& table, const std::string& key,
                    const std::vector<std::string>* fields,
                    std::vector<KVPair>& result) {
  (void)table;
  (void)fields;
  Init();
  FullNoFDBThreadContext* ctx = GetThreadContext();
  std::string value;
  uint64_t sample_seq = 0;
  uint64_t key_hash = 0;
  uint64_t start_ns = 0;
  const bool sampled =
      BeginClientLatencySample(key, &sample_seq, &key_hash, &start_ns);
  NoFDBRpcTiming timing;
  timing.client_send_ns = start_ns;
  timing.trace_id = sampled ? sample_seq : 0;
  const int code =
      transport_ == Transport::kTcpBaiduStdLegacy
          ? LegacyTcpGet(ctx, key, &value, timing.trace_id, &timing)
          : NativeGet(ctx, key, &value, timing.trace_id, &timing);
  EndClientLatencySample("get", sampled, sample_seq, key_hash, key.size(),
                         value.size(), start_ns, timing, code);
  const int checked_code = HandleStatus("get", code);
  if (checked_code == DB::kOK) {
    result.emplace_back(key, std::move(value));
  }
  return checked_code;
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
  FullNoFDBThreadContext* ctx = GetThreadContext();
  for (const KVPair& pair : values) {
    uint64_t sample_seq = 0;
    uint64_t key_hash = 0;
    uint64_t start_ns = 0;
    const bool sampled =
        BeginClientLatencySample(key, &sample_seq, &key_hash, &start_ns);
    NoFDBRpcTiming timing;
    timing.client_send_ns = start_ns;
    timing.trace_id = sampled ? sample_seq : 0;
    const int code =
        transport_ == Transport::kTcpBaiduStdLegacy
            ? LegacyTcpPut(ctx, key, pair.second, timing.trace_id, &timing)
            : NativePut(ctx, key, pair.second, timing.trace_id, &timing);
    EndClientLatencySample("put", sampled, sample_seq, key_hash, key.size(),
                           pair.second.size(), start_ns, timing, code);
    const int checked_code = HandleStatus("put", code);
    if (checked_code != DB::kOK) {
      return checked_code;
    }
  }
  return DB::kOK;
}

int FullNoFDB::Delete(const std::string& table, const std::string& key) {
  (void)table;
  Init();
  FullNoFDBThreadContext* ctx = GetThreadContext();
  uint64_t sample_seq = 0;
  uint64_t key_hash = 0;
  uint64_t start_ns = 0;
  const bool sampled =
      BeginClientLatencySample(key, &sample_seq, &key_hash, &start_ns);
  NoFDBRpcTiming timing;
  timing.client_send_ns = start_ns;
  timing.trace_id = sampled ? sample_seq : 0;
  const int code =
      transport_ == Transport::kTcpBaiduStdLegacy
          ? LegacyTcpDelete(ctx, key, timing.trace_id, &timing)
          : NativeDelete(ctx, key, timing.trace_id, &timing);
  EndClientLatencySample("delete", sampled, sample_seq, key_hash, key.size(),
                         0, start_ns, timing, code);
  return HandleStatus("delete", code);
}

int FullNoFDB::ReplaceEndpointFromCommand(const std::string& command) {
  if (transport_ == Transport::kTcpBaiduStdLegacy) {
    return DB::kErrorConflict;
  }
  std::stringstream ss(command);
  std::string op;
  ss >> op;
  if (op != "REPLACE_ENDPOINT") {
    return DB::kErrorConflict;
  }

  std::string owner_token;
  std::string endpoint_token;
  ss >> owner_token >> endpoint_token;
  if (owner_token.empty()) {
    return DB::kErrorConflict;
  }
  if (owner_token.rfind("owner=", 0) == 0) {
    owner_token = owner_token.substr(6);
  }
  if (endpoint_token.rfind("endpoint=", 0) == 0) {
    endpoint_token = endpoint_token.substr(9);
  }
  if (endpoint_token.empty()) {
    return DB::kErrorConflict;
  }

  size_t owner = 0;
  try {
    owner = static_cast<size_t>(std::stoull(owner_token));
  } catch (const std::exception&) {
    return DB::kErrorConflict;
  }
  const size_t colon = endpoint_token.rfind(':');
  if (colon == std::string::npos || colon == 0 ||
      colon + 1 >= endpoint_token.size()) {
    return DB::kErrorConflict;
  }
  ParsedEndpoint endpoint;
  endpoint.host = endpoint_token.substr(0, colon);
  try {
    endpoint.port =
        ParseUint16(endpoint_token.substr(colon + 1), "replacement owner port");
  } catch (const std::exception&) {
    return DB::kErrorConflict;
  }
  endpoint.printable = endpoint.host + ":" + std::to_string(endpoint.port);

  {
    std::lock_guard<std::mutex> lock(endpoint_mu_);
    if (owner >= endpoints_.size() || owner >= native_options_.owners.size()) {
      return DB::kErrorConflict;
    }
    endpoints_[owner] = endpoint;
    endpoint_strings_[owner] = endpoint.printable;
    native_options_.owners[owner].host = endpoint.host;
    native_options_.owners[owner].port = endpoint.port;
    endpoint_generation_.fetch_add(1, std::memory_order_acq_rel);
  }
  return DB::kOK;
}

int FullNoFDB::Special(const std::string& command) {
  if (command.rfind("REPLACE_ENDPOINT", 0) == 0) {
    return ReplaceEndpointFromCommand(command);
  }
  if (command == "EVAL11_PREPARE_REPLACEMENT") {
    return Eval11PrepareReplacement() ? DB::kOK : DB::kErrorConflict;
  }
  if (command == "PAUSE") {
    const std::string read_cache_stats_file =
        props_.GetProperty("nofdb_full_read_cache_stats_file");
    if (!read_cache_stats_file.empty()) {
      std::vector<std::string> responses;
      const int rc = NativeControlAll("SNAPSHOT_READ_CACHE_STATS", &responses);
      if (rc != DB::kOK) {
        return rc;
      }
      const int write_rc =
          WriteReadCacheStats(read_cache_stats_file, responses);
      if (write_rc != DB::kOK) {
        return write_rc;
      }
    }
    const std::string wal_buffer_stats_file =
        props_.GetProperty("nofdb_full_wal_buffer_stats_file");
    if (!wal_buffer_stats_file.empty()) {
      std::vector<std::string> responses;
      const int rc = NativeControlAll("SNAPSHOT_WAL_BUFFER_STATS", &responses);
      if (rc != DB::kOK) {
        return rc;
      }
      const int write_rc =
          WriteWALBufferStats(wal_buffer_stats_file, responses);
      if (write_rc != DB::kOK) {
        return write_rc;
      }
    }
    return DB::kOK;
  }
  if (command == "STOP" || command == "CHECK") {
    return DB::kOK;
  }
  if (command.empty()) {
    return DB::kOK;
  }
  size_t start = 0;
  while (start <= command.size()) {
    const size_t end = command.find(';', start);
    const std::string item =
        TrimCopy(command.substr(start, end == std::string::npos
                                         ? std::string::npos
                                         : end - start));
    if (!item.empty()) {
      std::vector<std::string> responses;
      const int rc = NativeControlAll(item, &responses);
      if (rc != DB::kOK) {
        return rc;
      }
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  return DB::kOK;
}

bool FullNoFDB::RouteKeyToHandler(const std::string& table,
                                  const std::string& key,
                                  size_t* handler_id) const {
  (void)table;
  if (handler_id == nullptr || endpoints_.empty()) {
    return false;
  }
  *handler_id = static_cast<size_t>(
      nofdb_rpc::StableNoFDBOwnerHashBytes(key.data(), key.size()) %
      endpoints_.size());
  return true;
}

size_t FullNoFDB::HandlerCount() const { return endpoints_.size(); }

int FullNoFDB::NativeControlToEndpoint(FullNoFDBThreadContext* ctx,
                                       size_t endpoint,
                                       const std::string& command,
                                       std::string* response) {
  if (ctx == nullptr) {
    return DB::kErrorConflict;
  }
  ConnectThreadContext(ctx);
  if (!ctx->connect_ok || ctx->native_client == nullptr) {
    return DB::kErrorConflict;
  }
  RefreshThreadEndpointTable(ctx);
  if (!ctx->connect_ok) {
    return DB::kErrorConflict;
  }
  nofdb_rpc::NoFDBHighPerformanceClientTicket* ticket = nullptr;
  ROCKSDB_NAMESPACE::Status status = ctx->native_client->SubmitControlToEndpoint(
      endpoint, ROCKSDB_NAMESPACE::Slice(command), &ticket);
  if (!status.ok()) {
    return StatusToYcsbCode(status);
  }
  NoFDBRpcTiming timing;
  const int rc = WaitNativeTicket(ctx, ticket, response, &timing);
  return rc;
}

int FullNoFDB::NativeControlAll(const std::string& command,
                                std::vector<std::string>* responses) {
  if (transport_ == Transport::kTcpBaiduStdLegacy) {
    return DB::kOK;
  }
  Init();
  FullNoFDBThreadContext* ctx = GetThreadContext();
  if (responses != nullptr) {
    responses->clear();
    responses->reserve(endpoints_.size());
  }
  for (size_t endpoint = 0; endpoint < endpoints_.size(); ++endpoint) {
    std::string response;
    const int rc = NativeControlToEndpoint(ctx, endpoint, command, &response);
    if (rc != DB::kOK) {
      return rc;
    }
    if (responses != nullptr) {
      responses->push_back(std::move(response));
    }
  }
  return DB::kOK;
}

int FullNoFDB::WriteReadCacheStats(
    const std::string& path, const std::vector<std::string>& responses) const {
  std::ofstream out(path);
  if (!out) {
    std::cerr << "Cannot open NoFDB read cache stats file: " << path
              << std::endl;
    return DB::kErrorConflict;
  }
  out << "handler_id\tlookup\thit\tmiss\tread_insert\tput_update_hit\t"
         "put_update_miss_noop\trecent_write_insert\trecent_write_hit\t"
         "recent_write_promote\tput_stale_ignored\tinvalidate\tevict\t"
         "read_partition_evict\trecent_write_partition_evict\tentries\t"
         "read_partition_entries\trecent_write_partition_entries\n";
  for (size_t i = 0; i < responses.size(); ++i) {
    if (responses[i].empty()) {
      continue;
    }
    out << responses[i];
    if (responses[i].back() != '\n') {
      out << '\n';
    }
  }
  return DB::kOK;
}

int FullNoFDB::WriteWALBufferStats(
    const std::string& path, const std::vector<std::string>& responses) const {
  std::ofstream out(path);
  if (!out) {
    std::cerr << "Cannot open NoFDB WAL buffer stats file: " << path
              << std::endl;
    return DB::kErrorConflict;
  }
  out << "handler_id\tenabled\trecords_buffered\tclient_payload_bytes\t"
         "pages_sealed\tpages_submitted\tpages_completed\tpages_failed\n";
  for (const std::string& response : responses) {
    if (response.empty()) {
      continue;
    }
    out << response;
    if (response.back() != '\n') {
      out << '\n';
    }
  }
  return DB::kOK;
}

}  // namespace ycsbc

#endif  // YCSB_NOFDB_BACKEND
