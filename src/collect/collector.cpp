#include "collect/collector.h"

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/thread_pool.hpp>
#include <cstdio>
#include <map>
#include <set>
#include <thread>

#include "collect/health.h"
#include "core/log.h"
#include "net/http.h"
#include "net/polymarket.h"
#include "pmdata/version.h"
#include "store/index.h"

namespace pmdata::collect {
namespace {

namespace asio = boost::asio;

constexpr std::int64_t kNsPerSec = 1'000'000'000LL;

}  // namespace

struct Collector::Impl {
  explicit Impl(CollectorConfig config)
      : config_(std::move(config)),
        ssl_(asio::ssl::context::tlsv12_client),
        workers_(static_cast<std::size_t>(std::max(1, config_.worker_threads))),
        rest_pool_(static_cast<std::size_t>(std::max(1, config_.rest_threads))),
        http_("pmdata/" + std::string(kCollectorVersion)),
        api_(http_),
        resolver_(api_, config_.families),
        display_(config_.status_display) {
    ssl_.set_default_verify_paths();
    ssl_.set_verify_mode(asio::ssl::verify_peer);
    if (config_.index_path.empty()) config_.index_path = config_.output_root / "index.sqlite";
  }

  CollectorConfig config_;
  asio::io_context io_;
  asio::ssl::context ssl_;
  asio::thread_pool workers_;
  asio::thread_pool rest_pool_;
  net::HttpClient http_;
  net::PolymarketApi api_;
  market::Resolver resolver_;
  StatusDisplay display_;

  std::unique_ptr<asio::signal_set> signals_;
  std::vector<std::shared_ptr<MarketTask>> tasks_;
  std::vector<std::shared_ptr<MarketTask>> completed_;
  std::set<std::uint64_t> started_market_ids_;
  std::map<std::string, std::string> family_state_;  // symbol -> last note

  std::atomic<bool> graceful_shutdown_{false};
  std::atomic<bool> force_shutdown_{false};
  std::int64_t started_wall_ns_ = 0;
  std::int64_t started_mono_ns_ = 0;
  std::int64_t deadline_mono_ns_ = 0;
  bool duration_expired_ = false;

  MarketTaskConfig task_config() const {
    MarketTaskConfig c;
    c.output_root = config_.output_root;
    c.store_raw = config_.store_raw;
    c.snapshot_interval_ns = config_.snapshot_interval_ns;
    c.linger_after_end_ns = config_.linger_after_end_ns;
    c.queue_capacity = config_.queue_capacity;
    return c;
  }

  bool start_market(market::MarketInfo market, const std::string& symbol) {
    if (market.market_id == 0 || market.token_ids.empty()) {
      log_warn("market_unusable", {{"slug", market.slug}, {"symbol", symbol}});
      return false;
    }
    if (!started_market_ids_.insert(market.market_id).second) return false;

    auto task = MarketTask::create(io_, ssl_, workers_, rest_pool_, market, symbol, task_config());
    if (!task->start()) {
      log_error("market_task_start_failed", {{"market_id", market.market_id}});
      return false;
    }
    tasks_.push_back(std::move(task));
    return true;
  }

  // Discovery + pre-warm. Any market whose window opens within the pre-warm
  // horizon is started now, alongside the one already running.
  void discover_and_prewarm() {
    if (graceful_shutdown_.load() || duration_expired_) return;
    const std::int64_t now = wall_now_ns();

    for (const auto& symbol : config_.symbols) {
      auto schedule = resolver_.resolve_family(symbol, now);
      if (!schedule) {
        family_state_[symbol] = "unresolved";
        continue;
      }
      family_state_[symbol] = schedule->current ? "resolved" : "waiting";

      for (const auto& market : schedule->upcoming) {
        if (started_market_ids_.contains(market.market_id)) continue;
        if (market.end_ns != kNoTimestamp && market.end_ns <= now) continue;

        const bool open_now = market.start_ns == kNoTimestamp || now >= market.start_ns;
        const bool within_prewarm =
            market.start_ns != kNoTimestamp && market.start_ns - now <= config_.prewarm_ns;
        if (!open_now && !within_prewarm) continue;

        log_info("market_discovered", {{"symbol", symbol},
                                       {"market_id", market.market_id},
                                       {"slug", market.slug},
                                       {"start", market.start_iso},
                                       {"end", market.end_iso},
                                       {"prewarm", !open_now}});
        if (!open_now) {
          log_info("market_prewarmed",
                   {{"symbol", symbol},
                    {"market_id", market.market_id},
                    {"seconds_until_start", (market.start_ns - now) / kNsPerSec}});
        }
        start_market(market, symbol);
      }
    }
  }

  void reap_finished() {
    store::Index index;
    bool index_open = false;

    for (auto it = tasks_.begin(); it != tasks_.end();) {
      if (!(*it)->finished()) {
        ++it;
        continue;
      }
      const auto snapshot = (*it)->snapshot();
      if (!index_open) {
        index_open = index.open(config_.index_path);
        if (!index_open) {
          log_warn("index_open_failed",
                   {{"path", config_.index_path.string()}, {"error", index.last_error()}});
        }
      }
      if (index_open && !snapshot.capture_dir.empty()) {
        auto record = store::record_from_metadata(snapshot.capture_dir);
        if (record && !index.upsert(*record)) {
          log_warn("index_upsert_failed", {{"error", index.last_error()}});
        }
      }
      completed_.push_back(*it);
      it = tasks_.erase(it);
    }
  }

  std::uint64_t disk_free_bytes() const {
    std::error_code ec;
    const auto space = std::filesystem::space(
        std::filesystem::exists(config_.output_root) ? config_.output_root
                                                     : config_.output_root.parent_path(),
        ec);
    return ec ? 0 : space.available;
  }

  HealthSummary summarise() const {
    HealthSummary s;
    for (const auto& t : tasks_) s.tasks.push_back(t->snapshot());
    for (const auto& [symbol, state] : family_state_) {
      const bool active = std::any_of(s.tasks.begin(), s.tasks.end(),
                                      [&](const TaskSnapshot& t) { return t.symbol == symbol; });
      if (!active) s.waiting.push_back(symbol);
    }
    s.runtime_ns = mono_now_ns() - started_mono_ns_;
    s.disk_free_bytes = disk_free_bytes();
    s.shutting_down = graceful_shutdown_.load();
    return s;
  }

  bool resolve_explicit_markets() {
    bool any = false;
    for (std::uint64_t id : config_.market_ids) {
      auto market = resolver_.resolve_market_id(id);
      if (!market) {
        log_error("market_resolve_failed", {{"market_id", id}, {"error", api_.last_error()}});
        continue;
      }
      log_info("market_discovered", {{"market_id", market->market_id},
                                     {"slug", market->slug},
                                     {"question", market->question}});
      any = start_market(*market, "") || any;
    }
    for (const auto& slug : config_.slugs) {
      auto market = resolver_.resolve_slug(slug);
      if (!market) {
        log_error("market_resolve_failed", {{"slug", slug}, {"error", api_.last_error()}});
        continue;
      }
      log_info("market_discovered",
               {{"market_id", market->market_id}, {"slug", market->slug}});
      any = start_market(*market, "") || any;
    }
    return any;
  }

  void stop_all(bool graceful) {
    for (auto& t : tasks_) t->stop(graceful);
  }

  int run() {
    started_wall_ns_ = wall_now_ns();
    started_mono_ns_ = mono_now_ns();
    deadline_mono_ns_ =
        config_.duration_ns > 0 ? started_mono_ns_ + config_.duration_ns : 0;

    std::error_code ec;
    std::filesystem::create_directories(config_.output_root, ec);

    const std::uint64_t free_bytes = disk_free_bytes();
    if (free_bytes < config_.min_free_bytes) {
      log_error("insufficient_disk_space",
                {{"free_bytes", free_bytes}, {"required", config_.min_free_bytes}});
      return 1;
    }

    signals_ = std::make_unique<asio::signal_set>(io_, SIGINT, SIGTERM);
    arm_signals();

    auto work = asio::make_work_guard(io_);
    std::vector<std::thread> io_threads;
    for (int i = 0; i < std::max(1, config_.io_threads); ++i) {
      io_threads.emplace_back([this] { io_.run(); });
    }

    const bool explicit_any = resolve_explicit_markets();
    discover_and_prewarm();
    if (tasks_.empty() && !explicit_any && config_.symbols.empty()) {
      log_error("nothing_to_collect", {});
      work.reset();
      io_.stop();
      for (auto& t : io_threads) t.join();
      return 2;
    }

    std::int64_t last_discovery_mono = mono_now_ns();
    while (true) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      const std::int64_t now_mono = mono_now_ns();

      if (force_shutdown_.load()) {
        stop_all(false);
        break;
      }

      if (deadline_mono_ns_ != 0 && !duration_expired_ && now_mono >= deadline_mono_ns_) {
        duration_expired_ = true;
        log_info("duration_reached",
                 {{"mode", config_.duration_mode == DurationMode::kImmediate ? "immediate"
                                                                             : "graceful"}});
        if (config_.duration_mode == DurationMode::kImmediate) {
          stop_all(true);
        }
      }

      if (now_mono - last_discovery_mono >= config_.discovery_interval_ns) {
        last_discovery_mono = now_mono;
        discover_and_prewarm();

        // A long run can fill the disk. Stop scheduling and finish cleanly
        // while there is still room to write metadata and checksums.
        const std::uint64_t free_bytes = disk_free_bytes();
        if (free_bytes < config_.min_free_bytes && !graceful_shutdown_.load()) {
          log_error("disk_space_low",
                    {{"free_bytes", free_bytes}, {"required", config_.min_free_bytes}});
          graceful_shutdown_.store(true);
        }
      }

      reap_finished();

      if (config_.json_status) {
        log_info("status", boost::json::parse(render_status_json(summarise())).as_object());
      } else {
        display_.update(summarise());
      }

      const bool stopping = graceful_shutdown_.load() || duration_expired_;
      if (stopping && tasks_.empty()) break;
      // Explicit-market-only runs end when their markets do.
      if (!stopping && tasks_.empty() && config_.symbols.empty()) break;
    }

    // Finalise anything still running.
    for (auto& t : tasks_) t->stop(!force_shutdown_.load());
    for (int i = 0; i < 200 && !tasks_.empty(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      reap_finished();
    }
    reap_finished();

    display_.clear();
    work.reset();
    io_.stop();
    for (auto& t : io_threads) t.join();
    workers_.join();
    rest_pool_.join();

    print_summary();
    return 0;
  }

  void arm_signals() {
    signals_->async_wait([this](const boost::system::error_code& ec, int) {
      if (ec) return;
      on_signal();
      arm_signals();  // the next Ctrl+C means "force"
    });
  }

  void on_signal() {
    if (graceful_shutdown_.load() || config_.force) {
      std::fprintf(stderr, "\nForce shutdown.\n");
      request_force();
      return;
    }
    graceful_shutdown_.store(true);
    display_.clear();
    std::fprintf(stderr,
                 "\nGraceful shutdown requested.\n"
                 "No new markets will be started.\n"
                 "Waiting for active market(s) to complete...\n"
                 "Press Ctrl+C again to force immediate shutdown.\n");
    log_info("graceful_shutdown_requested", {});
  }

  void request_force() {
    force_shutdown_.store(true);
    log_warn("force_shutdown_requested", {});
  }

  void print_summary() const {
    std::printf("\nCollection summary\n");
    std::printf("------------------\n");
    std::uint64_t events = 0;
    std::uint64_t gaps = 0;
    for (const auto& t : completed_) {
      const auto s = t->snapshot();
      events += s.events;
      gaps += s.gaps;
      std::printf("  %-10s %-12llu %-10s events=%s trades=%s gaps=%llu\n",
                  s.symbol.empty() ? "-" : s.symbol.c_str(),
                  static_cast<unsigned long long>(s.market_id), to_string(s.state),
                  format_count(s.events).c_str(), format_count(s.trades).c_str(),
                  static_cast<unsigned long long>(s.gaps));
      std::printf("             %s\n", s.capture_dir.c_str());
    }
    std::printf("\n  captures: %zu  events: %s  gaps: %llu  runtime: %s\n", completed_.size(),
                format_count(events).c_str(), static_cast<unsigned long long>(gaps),
                format_duration(mono_now_ns() - started_mono_ns_).c_str());
    std::printf("\nCollector stopped successfully.\n");
  }
};

Collector::Collector(CollectorConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}
Collector::~Collector() = default;

int Collector::run() { return impl_->run(); }
void Collector::request_graceful_shutdown() { impl_->graceful_shutdown_.store(true); }
void Collector::request_force_shutdown() { impl_->request_force(); }

}  // namespace pmdata::collect
