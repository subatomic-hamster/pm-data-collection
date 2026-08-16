#include "net/ws.h"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/json.hpp>
#include <random>

#include "core/clock.h"
#include "core/log.h"

namespace pmdata::net {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
namespace json = boost::json;
using tcp = boost::asio::ip::tcp;

using Stream = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;

std::atomic<std::uint32_t> g_connection_counter{0};

std::chrono::milliseconds jittered(std::chrono::milliseconds base) {
  static thread_local std::mt19937 rng{std::random_device{}()};
  std::uniform_int_distribution<std::int64_t> dist(0, base.count() / 2);
  return base + std::chrono::milliseconds(dist(rng));
}

}  // namespace

bool parse_ws_url(const std::string& url, std::string* host, std::string* port,
                  std::string* target) {
  std::string_view v(url);
  bool secure = true;
  if (v.starts_with("wss://")) {
    v.remove_prefix(6);
  } else if (v.starts_with("ws://")) {
    v.remove_prefix(5);
    secure = false;
  } else {
    return false;
  }

  const auto slash = v.find('/');
  std::string_view authority = slash == std::string_view::npos ? v : v.substr(0, slash);
  *target = slash == std::string_view::npos ? "/" : std::string(v.substr(slash));

  const auto colon = authority.find(':');
  if (colon == std::string_view::npos) {
    *host = std::string(authority);
    *port = secure ? "443" : "80";
  } else {
    *host = std::string(authority.substr(0, colon));
    *port = std::string(authority.substr(colon + 1));
  }
  return !host->empty();
}

struct WsSession::Impl : std::enable_shared_from_this<WsSession::Impl> {
  Impl(asio::io_context& io, asio::ssl::context& ssl, WsConfig cfg, WsCallbacks cb)
      : io_(io),
        ssl_(ssl),
        strand_(asio::make_strand(io)),
        config_(std::move(cfg)),
        callbacks_(std::move(cb)) {}

  asio::io_context& io_;
  asio::ssl::context& ssl_;
  asio::strand<asio::io_context::executor_type> strand_;
  WsConfig config_;
  WsCallbacks callbacks_;

  std::shared_ptr<Stream> stream_;
  std::atomic<std::uint32_t> connection_id_{0};
  std::atomic<std::uint64_t> reconnects_{0};
  std::atomic<std::uint64_t> messages_{0};
  std::atomic<bool> connected_{false};
  std::atomic<bool> stopping_{false};
  std::int64_t last_frame_mono_ns_ = 0;

  void start() {
    auto self = shared_from_this();
    asio::co_spawn(strand_, [self] { return self->run(); }, asio::detached);
  }

  void stop() {
    stopping_.store(true);
    auto self = shared_from_this();
    asio::post(strand_, [self] {
      if (self->stream_) {
        beast::error_code ec;
        self->stream_->next_layer().next_layer().socket().shutdown(tcp::socket::shutdown_both, ec);
        self->stream_->next_layer().next_layer().close();
      }
    });
  }

  std::string subscribe_frame() const {
    json::array assets;
    for (const auto& a : config_.asset_ids) assets.push_back(json::string(a));
    json::object o;
    o["assets_ids"] = assets;
    o["type"] = "market";
    if (config_.custom_features) o["custom_feature_enabled"] = true;
    return json::serialize(o);
  }

  asio::awaitable<void> run() {
    auto backoff = config_.min_backoff;
    std::uint32_t attempt = 0;

    while (!stopping_.load()) {
      const bool ok = co_await connect_once(attempt);
      connected_.store(false);
      if (stopping_.load()) break;

      if (ok) {
        backoff = config_.min_backoff;  // a working connection resets the ladder
        ++reconnects_;
      }
      ++attempt;

      asio::steady_timer timer(strand_);
      timer.expires_after(jittered(backoff));
      auto [ec] = co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
      (void)ec;
      backoff = std::min(backoff * 2, config_.max_backoff);
    }
    co_return;
  }

  asio::awaitable<bool> connect_once(std::uint32_t attempt) {
    std::string host, port, target;
    if (!parse_ws_url(config_.url, &host, &port, &target)) {
      log_error("websocket_bad_url", {{"url", config_.url}});
      co_return false;
    }

    const std::uint32_t conn_id = ++g_connection_counter;
    connection_id_.store(conn_id);

    auto stream = std::make_shared<Stream>(strand_, ssl_);
    bool established = false;

    try {
      tcp::resolver resolver(strand_);
      auto endpoints = co_await resolver.async_resolve(host, port, asio::use_awaitable);

      beast::get_lowest_layer(*stream).expires_after(std::chrono::seconds(15));
      co_await beast::get_lowest_layer(*stream).async_connect(endpoints, asio::use_awaitable);

      if (::SSL_set_tlsext_host_name(stream->next_layer().native_handle(), host.c_str()) != 1) {
        throw beast::system_error(
            beast::error_code(static_cast<int>(::ERR_get_error()), asio::error::get_ssl_category()));
      }
      co_await stream->next_layer().async_handshake(asio::ssl::stream_base::client,
                                                    asio::use_awaitable);

      beast::get_lowest_layer(*stream).expires_never();
      stream->set_option(websocket::stream_base::timeout::suggested(beast::role_type::client));
      stream->set_option(websocket::stream_base::decorator([](websocket::request_type& req) {
        req.set(beast::http::field::user_agent, "pmdata/0.1 (+market-data-collector)");
      }));
      stream->read_message_max(64 * 1024 * 1024);

      co_await stream->async_handshake(host, target, asio::use_awaitable);
      established = true;
      connected_.store(true);
      stream_ = stream;

      log_info("websocket_connected", {{"connection_id", conn_id},
                                       {"attempt", attempt},
                                       {"host", host},
                                       {"label", config_.label}});
      if (callbacks_.on_connected) callbacks_.on_connected(conn_id, attempt);

      const std::string sub = subscribe_frame();
      co_await stream->async_write(asio::buffer(sub), asio::use_awaitable);
      log_info("subscription_created",
               {{"connection_id", conn_id}, {"assets", config_.asset_ids.size()},
                {"label", config_.label}});
      if (callbacks_.on_subscribed) callbacks_.on_subscribed(conn_id, true, sub);

      last_frame_mono_ns_ = mono_now_ns();
      auto self = shared_from_this();
      asio::co_spawn(strand_, [self, stream, conn_id] { return self->heartbeat_loop(stream, conn_id); },
                     asio::detached);

      co_await read_loop(stream, conn_id);
    } catch (const std::exception& e) {
      const std::string reason = e.what();
      if (!stopping_.load()) {
        log_warn(established ? "websocket_disconnected" : "websocket_connect_failed",
                 {{"connection_id", conn_id}, {"reason", reason}, {"label", config_.label}});
      }
      if (established && callbacks_.on_disconnected) callbacks_.on_disconnected(conn_id, reason);
      connected_.store(false);
      stream_.reset();
      if (!established && callbacks_.on_subscribed) {
        callbacks_.on_subscribed(conn_id, false, reason);
      }
      co_return established;
    }

    connected_.store(false);
    stream_.reset();
    if (callbacks_.on_disconnected) callbacks_.on_disconnected(conn_id, "closed");
    co_return established;
  }

  asio::awaitable<void> read_loop(std::shared_ptr<Stream> stream, std::uint32_t conn_id) {
    beast::flat_buffer buffer;
    while (!stopping_.load()) {
      const std::size_t n = co_await stream->async_read(buffer, asio::use_awaitable);

      // Timestamp first, everything else after. This is the measurement point
      // for "when did this host observe the message".
      const std::int64_t wall_ns = wall_now_ns();
      const std::int64_t mono_ns = mono_now_ns();
      last_frame_mono_ns_ = mono_ns;
      ++messages_;

      std::string payload = beast::buffers_to_string(buffer.data());
      buffer.consume(n);

      if (payload == "PONG" || payload == "PING") {
        if (callbacks_.on_heartbeat) callbacks_.on_heartbeat(conn_id, payload, true);
        continue;
      }
      if (callbacks_.on_message) {
        callbacks_.on_message(std::move(payload), wall_ns, mono_ns, conn_id);
      }
    }
    co_return;
  }

  asio::awaitable<void> heartbeat_loop(std::shared_ptr<Stream> stream, std::uint32_t conn_id) {
    asio::steady_timer timer(strand_);
    while (!stopping_.load() && connected_.load() && connection_id_.load() == conn_id) {
      timer.expires_after(config_.ping_interval);
      auto [ec] = co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
      if (ec || stopping_.load() || !connected_.load()) break;

      const std::int64_t idle_ns = mono_now_ns() - last_frame_mono_ns_;
      if (idle_ns > config_.idle_timeout.count() * 1'000'000LL) {
        log_warn("websocket_idle_timeout",
                 {{"connection_id", conn_id}, {"idle_ms", idle_ns / 1'000'000}});
        beast::error_code close_ec;
        beast::get_lowest_layer(*stream).socket().close(close_ec);
        break;
      }

      auto [wec, bytes] =
          co_await stream->async_write(asio::buffer(std::string("PING")),
                                       asio::as_tuple(asio::use_awaitable));
      (void)bytes;
      if (wec) break;
      if (callbacks_.on_heartbeat) callbacks_.on_heartbeat(conn_id, "PING", false);
    }
    co_return;
  }
};

std::shared_ptr<WsSession> WsSession::create(asio::io_context& io, asio::ssl::context& ssl,
                                             WsConfig config, WsCallbacks callbacks) {
  auto impl = std::make_shared<Impl>(io, ssl, std::move(config), std::move(callbacks));
  return std::shared_ptr<WsSession>(new WsSession(std::move(impl)));
}

WsSession::WsSession(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
WsSession::~WsSession() { stop(); }

void WsSession::start() { impl_->start(); }
void WsSession::stop() { impl_->stop(); }
std::uint32_t WsSession::connection_id() const { return impl_->connection_id_.load(); }
std::uint64_t WsSession::reconnect_count() const { return impl_->reconnects_.load(); }
std::uint64_t WsSession::message_count() const { return impl_->messages_.load(); }
bool WsSession::connected() const { return impl_->connected_.load(); }

}  // namespace pmdata::net
