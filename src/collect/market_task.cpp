#include "collect/market_task.h"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/json.hpp>
#include <condition_variable>

#include "core/log.h"
#include "pmdata/version.h"

namespace pmdata::collect {
namespace {

namespace asio = boost::asio;
namespace json = boost::json;

constexpr std::int64_t kNsPerSec = 1'000'000'000LL;

}  // namespace

const char* to_string(TaskState s) {
  switch (s) {
    case TaskState::kInitialising: return "INITIALISING";
    case TaskState::kPrewarming: return "PREWARMING";
    case TaskState::kCollecting: return "COLLECTING";
    case TaskState::kFinalizing: return "FINALIZING";
    case TaskState::kComplete: return "COMPLETE";
    case TaskState::kFailed: return "FAILED";
  }
  return "UNKNOWN";
}

struct MarketTask::Impl : std::enable_shared_from_this<MarketTask::Impl> {
  Impl(asio::io_context& io, asio::ssl::context& ssl, asio::thread_pool& workers,
       asio::thread_pool& rest_pool, market::MarketInfo market, std::string symbol,
       MarketTaskConfig config)
      : io_(io),
        ssl_(ssl),
        rest_pool_(rest_pool),
        strand_(asio::make_strand(workers)),
        market_(std::move(market)),
        symbol_(std::move(symbol)),
        config_(std::move(config)),
        http_("pmdata/" + std::string(kCollectorVersion)),
        api_(http_),
        normalizer_(make_identity()),
        snapshot_timer_(io),
        lifecycle_timer_(io) {}

  feed::MarketIdentity make_identity() const {
    feed::MarketIdentity id;
    id.market_id = market_.market_id;
    id.condition_id = pmdf::id256_from_hex(market_.condition_id);
    for (const auto& t : market_.token_ids) id.asset_ids.push_back(pmdf::id256_from_decimal(t));
    id.slug = market_.slug;
    return id;
  }

  asio::io_context& io_;
  asio::ssl::context& ssl_;
  asio::thread_pool& rest_pool_;
  asio::strand<asio::thread_pool::executor_type> strand_;

  market::MarketInfo market_;
  std::string symbol_;
  MarketTaskConfig config_;

  net::HttpClient http_;
  net::PolymarketApi api_;
  store::Capture capture_;
  feed::Normalizer normalizer_;
  std::shared_ptr<net::WsSession> ws_;

  asio::steady_timer snapshot_timer_;
  asio::steady_timer lifecycle_timer_;

  // Ingest queue. The WebSocket read path only appends here; decoding,
  // book-keeping and disk writes all happen on strand_.
  std::mutex queue_mutex_;
  std::condition_variable queue_space_;
  std::deque<feed::RawFrame> queue_;

  std::atomic<TaskState> state_{TaskState::kInitialising};
  std::atomic<bool> stopping_{false};
  std::atomic<bool> finished_{false};
  std::atomic<bool> recovery_in_flight_{false};
  // Set once the capture is finalised; every write path checks it so a late
  // callback can never write to a closed file.
  bool closed_ = false;
  std::atomic<std::uint64_t> backpressure_waits_{0};
  std::atomic<std::uint64_t> queue_depth_{0};
  std::atomic<std::int64_t> last_source_ns_{kNoTimestamp};
  std::atomic<std::int64_t> last_receive_ns_{kNoTimestamp};
  std::atomic<std::uint32_t> current_connection_{0};
  std::int64_t started_mono_ns_ = 0;

  // capture_.stats() is only safe to touch on strand_, but the status display
  // reads from the scheduler thread. Publish a copy instead of racing.
  mutable std::mutex stats_mutex_;
  store::CaptureStats published_stats_;

  void publish_stats() {
    std::lock_guard lock(stats_mutex_);
    published_stats_ = capture_.stats();
  }

  // ---------------------------------------------------------------- lifecycle

  bool start() {
    started_mono_ns_ = mono_now_ns();
    if (!capture_.open(config_.output_root, market_, symbol_, config_.store_raw)) {
      state_.store(TaskState::kFailed);
      finished_.store(true);
      return false;
    }

    {
      json::object detail;
      detail["symbol"] = symbol_;
      detail["slug"] = market_.slug;
      detail["question"] = market_.question;
      detail["start_time"] = market_.start_iso;
      detail["end_time"] = market_.end_iso;
      detail["tick_size"] = market_.tick_size;
      auto meta = normalizer_.make_metadata(market_.raw_json.empty() ? json::serialize(detail)
                                                                     : market_.raw_json);
      capture_.write(meta);
      auto start_msg = normalizer_.make_status(pmdf::MessageType::kMarketStart, "MARKET_START",
                                               json::serialize(detail));
      capture_.write(start_msg);
    }

    const std::int64_t now = wall_now_ns();
    state_.store(market_.start_ns != kNoTimestamp && now < market_.start_ns ? TaskState::kPrewarming
                                                                           : TaskState::kCollecting);

    start_websocket();
    schedule_initial_snapshots();
    arm_snapshot_timer();
    arm_lifecycle_timer();

    log_info("market_activated", {{"market_id", market_.market_id},
                                  {"symbol", symbol_},
                                  {"slug", market_.slug},
                                  {"state", to_string(state_.load())},
                                  {"end", market_.end_iso}});
    return true;
  }

  void start_websocket() {
    net::WsConfig cfg;
    cfg.url = config_.ws_url;
    cfg.asset_ids = market_.token_ids;
    cfg.label = symbol_.empty() ? market_.slug : symbol_;

    auto self = shared_from_this();
    net::WsCallbacks cb;
    cb.on_message = [self](std::string&& payload, std::int64_t wall, std::int64_t mono,
                           std::uint32_t conn) { self->on_frame(std::move(payload), wall, mono, conn); };
    cb.on_connected = [self](std::uint32_t conn, std::uint32_t attempt) {
      self->on_connected(conn, attempt);
    };
    cb.on_disconnected = [self](std::uint32_t conn, const std::string& reason) {
      self->on_disconnected(conn, reason);
    };
    cb.on_subscribed = [self](std::uint32_t conn, bool ok, const std::string& detail) {
      self->on_subscribed(conn, ok, detail);
    };
    cb.on_heartbeat = [self](std::uint32_t conn, const std::string& text, bool inbound) {
      self->on_heartbeat(conn, text, inbound);
    };

    ws_ = net::WsSession::create(io_, ssl_, std::move(cfg), std::move(cb));
    ws_->start();
  }

  // ------------------------------------------------------------- ingest path

  void on_frame(std::string&& payload, std::int64_t wall_ns, std::int64_t mono_ns,
                std::uint32_t connection_id) {
    if (stopping_.load()) return;

    feed::RawFrame frame;
    frame.payload = std::move(payload);
    frame.receive_wall_ns = wall_ns;
    frame.receive_mono_ns = mono_ns;
    frame.connection_id = connection_id;

    {
      std::unique_lock lock(queue_mutex_);
      if (queue_.size() >= config_.queue_capacity) {
        // ponytail: bounded queue with a blocking producer. Never drops an
        // event; the cost is that a sustained overload back-pressures this
        // connection's reads (and, via TCP, the venue). Swap for a spillover
        // file if a single market ever outruns the writer for long.
        backpressure_waits_.fetch_add(1);
        log_warn("ingest_backpressure",
                 {{"market_id", market_.market_id}, {"queue", queue_.size()}});
        queue_space_.wait(lock, [this] {
          return queue_.size() < config_.queue_capacity || stopping_.load();
        });
      }
      queue_.push_back(std::move(frame));
      queue_depth_.store(queue_.size());
    }
    schedule_drain();
  }

  void schedule_drain() {
    auto self = shared_from_this();
    asio::post(strand_, [self] { self->drain(); });
  }

  void drain() {
    if (closed_) return;
    std::deque<feed::RawFrame> batch;
    {
      std::lock_guard lock(queue_mutex_);
      batch.swap(queue_);
      queue_depth_.store(0);
    }
    queue_space_.notify_all();
    if (batch.empty()) return;

    std::vector<pmdf::Message> messages;
    for (auto& frame : batch) {
      if (config_.store_raw) {
        store::RawRecord record;
        record.capture_sequence = capture_.next_sequence();
        record.receive_wall_ns = frame.receive_wall_ns;
        record.receive_mono_ns = frame.receive_mono_ns;
        record.connection_id = frame.connection_id;
        record.direction = 0;
        record.payload = frame.payload;
        capture_.write_raw(record);
      }

      messages.clear();
      normalizer_.decode(frame, &messages);
      for (auto& m : messages) {
        capture_.write(m);
        if (m.header.source_timestamp_ns != kNoTimestamp) {
          last_source_ns_.store(m.header.source_timestamp_ns);
        }
        if (m.header.receive_wall_ns != kNoTimestamp) {
          last_receive_ns_.store(m.header.receive_wall_ns);
        }
      }

      for (const auto& gap : normalizer_.take_pending_gaps()) {
        record_gap(gap.reason, gap.expected, gap.received, gap.detail_json, frame.connection_id);
      }
    }
    publish_stats();
  }

  // ------------------------------------------------------------------- gaps

  void record_gap(feed::GapReason reason, const std::string& expected, const std::string& received,
                  const std::string& detail_json, std::uint32_t connection_id) {
    if (closed_) return;
    auto gap = normalizer_.make_gap(reason, expected, received, detail_json, connection_id);
    capture_.write(gap);

    json::object note;
    note["reason"] = feed::to_string(reason);
    note["expected"] = expected;
    note["received"] = received;
    note["at"] = format_iso8601(wall_now_ns());
    capture_.note_gap(note);

    normalizer_.set_book_suspect(true);
    log_warn("sequence_gap", {{"market_id", market_.market_id},
                              {"reason", feed::to_string(reason)},
                              {"expected", expected},
                              {"received", received}});
    request_recovery(feed::to_string(reason));
  }

  void request_recovery(const std::string& cause) {
    if (closed_) return;
    bool expected = false;
    if (!recovery_in_flight_.compare_exchange_strong(expected, true)) return;

    auto recovery_started = normalizer_.make_recovery(feed::RecoveryKind::kStarted, cause,
                                                      current_connection_.load());
    capture_.write(recovery_started);
    // Buffer incoming deltas so the out-of-band snapshot does not rewind the
    // book when it lands.
    normalizer_.begin_reconciliation();
    log_info("recovery_started", {{"market_id", market_.market_id}, {"cause", cause}});

    auto self = shared_from_this();
    asio::post(rest_pool_, [self, cause] {
      std::vector<std::pair<std::string, net::RestBookSnapshot>> snapshots;
      for (const auto& token : self->market_.token_ids) {
        auto snap = self->api_.book(token);
        if (snap) snapshots.emplace_back(token, std::move(*snap));
      }
      asio::post(self->strand_, [self, cause, snapshots = std::move(snapshots)]() mutable {
        self->apply_recovery(cause, std::move(snapshots));
      });
    });
  }

  void apply_recovery(const std::string& cause,
                      std::vector<std::pair<std::string, net::RestBookSnapshot>> snapshots) {
    if (closed_) return;
    const bool ok = !snapshots.empty();
    for (auto& [token, snap] : snapshots) {
      const auto asset = pmdf::id256_from_decimal(token);
      auto message = normalizer_.make_rest_snapshot(asset, snap.bids, snap.asks, snap.hash,
                                                    snap.timestamp, current_connection_.load(),
                                                    /*apply_to_book=*/true);
      capture_.write(message);
    }

    json::object detail;
    detail["cause"] = cause;
    detail["snapshots"] = snapshots.size();
    detail["source"] = "clob REST /book";
    detail["replayed_updates"] = normalizer_.last_replayed_updates();
    normalizer_.end_reconciliation();
    auto done = normalizer_.make_recovery(ok ? feed::RecoveryKind::kCompleted
                                             : feed::RecoveryKind::kFailed,
                                          json::serialize(detail), current_connection_.load());
    capture_.write(done);

    if (ok) normalizer_.set_book_suspect(false);
    recovery_in_flight_.store(false);
    log_info(ok ? "recovery_completed" : "recovery_failed",
             {{"market_id", market_.market_id}, {"cause", cause}, {"snapshots", snapshots.size()}});
  }

  // ----------------------------------------------------- connection callbacks

  void on_connected(std::uint32_t connection_id, std::uint32_t attempt) {
    current_connection_.store(connection_id);
    auto self = shared_from_this();
    asio::post(strand_, [self, connection_id, attempt] {
      if (self->closed_) return;
      auto m = self->normalizer_.make_connection(feed::ConnectionEventKind::kConnected,
                                                 connection_id, attempt, "connected");
      self->capture_.write(m);
      if (attempt > 0) {
        self->capture_.note_reconnect();
        // A reconnect is never assumed to be a seamless continuation.
        self->record_gap(feed::GapReason::kConnectionLost, "continuous stream",
                         "reconnected connection " + std::to_string(connection_id), "{}",
                         connection_id);
      }
    });
  }

  void on_disconnected(std::uint32_t connection_id, const std::string& reason) {
    auto self = shared_from_this();
    const std::string reason_copy = reason;
    asio::post(strand_, [self, connection_id, reason_copy] {
      if (self->closed_) return;
      auto m = self->normalizer_.make_connection(feed::ConnectionEventKind::kDisconnected,
                                                 connection_id, 0, reason_copy);
      self->capture_.write(m);
      self->normalizer_.set_book_suspect(true);
    });
  }

  void on_subscribed(std::uint32_t connection_id, bool ok, const std::string& detail) {
    auto self = shared_from_this();
    const std::string detail_copy = detail;
    asio::post(strand_, [self, connection_id, ok, detail_copy] {
      if (self->closed_) return;
      auto m = self->normalizer_.make_connection(ok ? feed::ConnectionEventKind::kSubscribed
                                                    : feed::ConnectionEventKind::kSubscribeFailed,
                                                 connection_id, 0, detail_copy);
      self->capture_.write(m);
      if (!ok) {
        self->record_gap(feed::GapReason::kSubscriptionFailed, "subscription", detail_copy, "{}",
                         connection_id);
      }
    });
  }

  void on_heartbeat(std::uint32_t connection_id, const std::string& text, bool inbound) {
    if (log_level() > LogLevel::kDebug) return;  // heartbeats are diagnostics only
    auto self = shared_from_this();
    const std::string text_copy = text;
    asio::post(strand_, [self, connection_id, text_copy, inbound] {
      if (self->closed_) return;
      auto m = self->normalizer_.make_heartbeat(connection_id, text_copy, inbound);
      self->capture_.write(m);
    });
  }

  // --------------------------------------------------------------- snapshots

  void schedule_initial_snapshots() {
    auto self = shared_from_this();
    asio::post(strand_, [self] { self->normalizer_.begin_reconciliation(); });
    asio::post(rest_pool_, [self] {
      std::vector<std::pair<std::string, net::RestBookSnapshot>> snapshots;
      for (const auto& token : self->market_.token_ids) {
        auto snap = self->api_.book(token);
        if (snap) snapshots.emplace_back(token, std::move(*snap));
      }
      asio::post(self->strand_, [self, snapshots = std::move(snapshots)]() mutable {
        if (self->closed_) return;
        for (auto& [token, snap] : snapshots) {
          const auto asset = pmdf::id256_from_decimal(token);
          auto message = self->normalizer_.make_rest_snapshot(asset, snap.bids, snap.asks,
                                                              snap.hash, snap.timestamp, 0,
                                                              /*apply_to_book=*/true);
          self->capture_.write(message);
        }
        log_info("initial_snapshot",
                 {{"market_id", self->market_.market_id},
                  {"books", snapshots.size()},
                  {"replayed_updates", self->normalizer_.last_replayed_updates()}});
        self->normalizer_.end_reconciliation();
      });
    });
  }

  void arm_snapshot_timer() {
    if (config_.snapshot_interval_ns <= 0) return;
    snapshot_timer_.expires_after(std::chrono::nanoseconds(config_.snapshot_interval_ns));
    auto self = shared_from_this();
    snapshot_timer_.async_wait([self](const boost::system::error_code& ec) {
      if (ec || self->stopping_.load()) return;
      asio::post(self->strand_, [self] { self->write_periodic_snapshot(); });
      self->arm_snapshot_timer();
    });
  }

  void write_periodic_snapshot() {
    if (closed_) return;
    const SourceTimestamp ts{};  // reconstructed state has no upstream timestamp
    for (const auto& [asset_id, b] : normalizer_.books().books()) {
      if (b.empty()) continue;
      auto message = normalizer_.make_book_snapshot(asset_id, b, b.state_digest(), ts,
                                                    current_connection_.load());
      capture_.write_snapshot(message);
    }
  }

  // --------------------------------------------------------------- lifecycle

  bool window_elapsed(std::int64_t now_ns) const {
    if (market_.end_ns == kNoTimestamp) return false;
    return now_ns > market_.end_ns + config_.linger_after_end_ns;
  }

  void arm_lifecycle_timer() {
    lifecycle_timer_.expires_after(std::chrono::seconds(1));
    auto self = shared_from_this();
    lifecycle_timer_.async_wait([self](const boost::system::error_code& ec) {
      if (ec || self->stopping_.load()) return;
      const std::int64_t now = wall_now_ns();
      if (self->state_.load() == TaskState::kPrewarming && self->market_.start_ns != kNoTimestamp &&
          now >= self->market_.start_ns) {
        self->state_.store(TaskState::kCollecting);
      }
      if (self->window_elapsed(now)) {
        log_info("market_ended", {{"market_id", self->market_.market_id},
                                  {"end", self->market_.end_iso}});
        self->stop(true);
        return;
      }
      self->arm_lifecycle_timer();
    });
  }

  void stop(bool graceful) {
    bool expected = false;
    if (!stopping_.compare_exchange_strong(expected, true)) return;

    state_.store(TaskState::kFinalizing);
    snapshot_timer_.cancel();
    lifecycle_timer_.cancel();
    if (ws_) ws_->stop();
    queue_space_.notify_all();

    auto self = shared_from_this();
    asio::post(strand_, [self, graceful] {
      if (graceful) self->drain();
      self->finish();
    });
  }

  void finish() {
    // A capture only claims COMPLETE when it actually covered the market's
    // whole advertised window. Stopping early (force, --duration immediate,
    // operator shutdown) leaves a valid file that is nonetheless a partial
    // record of the market, and it says so.
    const bool covered_window = window_elapsed(wall_now_ns());

    json::object detail;
    detail["reason"] = covered_window ? "market window elapsed" : "collection stopped early";
    detail["end_time"] = market_.end_iso;
    detail["covered_full_window"] = covered_window;
    auto end_msg = normalizer_.make_status(pmdf::MessageType::kMarketEnd, "MARKET_END",
                                           json::serialize(detail));
    capture_.write(end_msg);
    write_periodic_snapshot();

    closed_ = true;
    const auto status = covered_window ? store::CaptureStatus::kComplete
                                       : store::CaptureStatus::kIncomplete;
    const bool ok = capture_.finalize(status, &normalizer_.stats());
    publish_stats();
    state_.store(ok ? TaskState::kComplete : TaskState::kFailed);
    finished_.store(true);
  }

  TaskSnapshot snapshot() const {
    TaskSnapshot s;
    s.symbol = symbol_;
    s.market_id = market_.market_id;
    s.slug = market_.slug;
    s.state = state_.load();
    store::CaptureStats stats;
    {
      std::lock_guard lock(stats_mutex_);
      stats = published_stats_;
    }
    s.events = stats.event_count;
    s.trades = stats.trade_count;
    s.book_updates = stats.book_event_count;
    s.snapshots = stats.snapshot_count;
    s.gaps = stats.gap_count;
    s.reconnects = stats.reconnect_count;
    s.first_sequence = stats.first_sequence;
    s.last_sequence = stats.last_sequence;
    s.queue_depth = queue_depth_.load();
    s.backpressure_waits = backpressure_waits_.load();
    s.last_source_ns = last_source_ns_.load();
    s.last_receive_ns = last_receive_ns_.load();
    s.mean_latency_ns =
        stats.latency_samples == 0
            ? 0
            : stats.latency_sum_ns / static_cast<std::int64_t>(stats.latency_samples);
    s.end_ns = market_.end_ns;
    s.capture_dir = capture_.directory().string();
    const std::int64_t elapsed = mono_now_ns() - started_mono_ns_;
    s.events_per_second =
        elapsed > 0 ? static_cast<double>(stats.event_count) * kNsPerSec / static_cast<double>(elapsed)
                    : 0.0;
    return s;
  }
};

std::shared_ptr<MarketTask> MarketTask::create(asio::io_context& io, asio::ssl::context& ssl,
                                               asio::thread_pool& workers,
                                               asio::thread_pool& rest_pool,
                                               market::MarketInfo market, std::string symbol,
                                               MarketTaskConfig config) {
  auto impl = std::make_shared<Impl>(io, ssl, workers, rest_pool, market, std::move(symbol),
                                     std::move(config));
  return std::shared_ptr<MarketTask>(new MarketTask(std::move(impl), std::move(market)));
}

MarketTask::MarketTask(std::shared_ptr<Impl> impl, market::MarketInfo market)
    : impl_(std::move(impl)), market_(std::move(market)) {}

MarketTask::~MarketTask() = default;

bool MarketTask::start() { return impl_->start(); }

bool MarketTask::finished() const { return impl_->finished_.load(); }

void MarketTask::stop(bool graceful) { impl_->stop(graceful); }

bool MarketTask::window_elapsed(std::int64_t now_ns) const { return impl_->window_elapsed(now_ns); }

TaskSnapshot MarketTask::snapshot() const { return impl_->snapshot(); }

}  // namespace pmdata::collect
