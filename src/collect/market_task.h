#pragma once

#include <atomic>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

#include "feed/normalizer.h"
#include "market/types.h"
#include "net/polymarket.h"
#include "net/ws.h"
#include "store/capture.h"

namespace boost::asio {
class io_context;
class thread_pool;
namespace ssl {
class context;
}
}  // namespace boost::asio

namespace pmdata::collect {

struct MarketTaskConfig {
  std::filesystem::path output_root = "./data";
  bool store_raw = true;
  std::int64_t snapshot_interval_ns = 30'000'000'000LL;
  // How long to keep collecting after the market's advertised end time. The
  // venue does not stop exactly on the theoretical boundary.
  std::int64_t linger_after_end_ns = 30'000'000'000LL;
  std::size_t queue_capacity = 65536;
  std::string ws_url = net::kMarketWsUrl;
};

enum class TaskState {
  kInitialising,
  kPrewarming,  // subscribed before the market window opens
  kCollecting,
  kFinalizing,
  kComplete,
  kFailed,
};
const char* to_string(TaskState s);

struct TaskSnapshot {
  std::string symbol;
  std::uint64_t market_id = 0;
  std::string slug;
  TaskState state = TaskState::kInitialising;
  std::uint64_t events = 0;
  std::uint64_t trades = 0;
  std::uint64_t book_updates = 0;
  std::uint64_t snapshots = 0;
  std::uint64_t gaps = 0;
  std::uint64_t reconnects = 0;
  std::uint64_t queue_depth = 0;
  std::uint64_t backpressure_waits = 0;
  std::uint64_t first_sequence = 0;
  std::uint64_t last_sequence = 0;
  std::int64_t last_source_ns = kNoTimestamp;
  std::int64_t last_receive_ns = kNoTimestamp;
  std::int64_t mean_latency_ns = 0;
  std::int64_t end_ns = kNoTimestamp;
  double events_per_second = 0.0;
  std::string capture_dir;
};

// One market = one independent state machine: its own WebSocket connection,
// its own book, its own capture directory. Tasks for the same family overlap
// deliberately during rollover.
class MarketTask : public std::enable_shared_from_this<MarketTask> {
 public:
  static std::shared_ptr<MarketTask> create(boost::asio::io_context& io,
                                            boost::asio::ssl::context& ssl,
                                            boost::asio::thread_pool& workers,
                                            boost::asio::thread_pool& rest_pool,
                                            market::MarketInfo market, std::string symbol,
                                            MarketTaskConfig config);
  ~MarketTask();

  bool start();

  // Stop accepting new data and finalise. `graceful` waits for the in-flight
  // queue to drain first.
  void stop(bool graceful);

  bool finished() const;
  TaskSnapshot snapshot() const;
  const market::MarketInfo& market() const { return market_; }
  std::int64_t end_ns() const { return market_.end_ns; }

  // True once the advertised window plus linger has elapsed.
  bool window_elapsed(std::int64_t now_ns) const;

 private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
  market::MarketInfo market_;

  explicit MarketTask(std::shared_ptr<Impl> impl, market::MarketInfo market);
};

}  // namespace pmdata::collect
