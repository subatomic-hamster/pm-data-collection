#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace boost::asio {
class io_context;
namespace ssl {
class context;
}
}  // namespace boost::asio

namespace pmdata::net {

struct WsConfig {
  std::string url;
  std::vector<std::string> asset_ids;
  // Polymarket gates best_bid_ask / new_market / market_resolved behind this
  // flag; enabling it strictly increases what the feed delivers.
  bool custom_features = true;
  std::chrono::milliseconds ping_interval{10'000};
  // No frame at all for this long means the connection is dead even if TCP has
  // not noticed yet.
  std::chrono::milliseconds idle_timeout{45'000};
  std::chrono::milliseconds min_backoff{500};
  std::chrono::milliseconds max_backoff{30'000};
  std::string label;  // for logs
};

// Callbacks run on the session's io_context strand. Everything here is on the
// ingest hot path: stamp, enqueue, return. No parsing, no I/O, no locks held
// across calls.
struct WsCallbacks {
  // payload is moved in; wall/mono are taken the instant the frame completed.
  std::function<void(std::string&& payload, std::int64_t wall_ns, std::int64_t mono_ns,
                     std::uint32_t connection_id)>
      on_message;
  std::function<void(std::uint32_t connection_id, std::uint32_t attempt)> on_connected;
  std::function<void(std::uint32_t connection_id, const std::string& reason)> on_disconnected;
  std::function<void(std::uint32_t connection_id, bool ok, const std::string& detail)> on_subscribed;
  std::function<void(std::uint32_t connection_id, const std::string& text, bool inbound)>
      on_heartbeat;
};

// A single auto-reconnecting market-data WebSocket connection.
//
// Every successful connection gets a new connection_id. A reconnect is never
// treated as a continuation of the previous stream: the owner is told, and is
// expected to reconcile via a REST snapshot.
class WsSession {
 public:
  static std::shared_ptr<WsSession> create(boost::asio::io_context& io,
                                           boost::asio::ssl::context& ssl, WsConfig config,
                                           WsCallbacks callbacks);
  ~WsSession();

  void start();
  void stop();  // idempotent; closes gracefully if possible

  std::uint32_t connection_id() const;
  std::uint64_t reconnect_count() const;
  std::uint64_t message_count() const;
  bool connected() const;

 private:
  struct Impl;
  explicit WsSession(std::shared_ptr<Impl> impl);
  std::shared_ptr<Impl> impl_;
};

// Splits "wss://host[:port]/path" into its parts. Exposed for tests.
bool parse_ws_url(const std::string& url, std::string* host, std::string* port, std::string* target);

}  // namespace pmdata::net
