#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "collect/market_task.h"
#include "market/resolver.h"

namespace pmdata::collect {

enum class DurationMode { kGraceful, kImmediate };

struct CollectorConfig {
  std::vector<std::string> symbols;       // rolling families, e.g. BTC5M
  std::vector<std::uint64_t> market_ids;  // explicit Gamma market ids
  std::vector<std::string> slugs;         // explicit market slugs

  std::filesystem::path output_root = "./data";
  std::filesystem::path index_path;  // defaults to <output_root>/index.sqlite

  std::int64_t prewarm_ns = 15'000'000'000LL;
  std::int64_t snapshot_interval_ns = 30'000'000'000LL;
  std::int64_t duration_ns = 0;  // 0 = indefinite
  DurationMode duration_mode = DurationMode::kGraceful;
  std::int64_t discovery_interval_ns = 5'000'000'000LL;
  std::int64_t linger_after_end_ns = 30'000'000'000LL;

  bool store_raw = true;
  bool force = false;         // skip graceful shutdown entirely
  bool status_display = true;
  bool json_status = false;
  std::size_t queue_capacity = 65536;
  // Collection refuses to start below this, and shuts down gracefully if it
  // drops below during a long run.
  std::uint64_t min_free_bytes = 512ull * 1024 * 1024;

  int io_threads = 2;
  int worker_threads = 2;
  int rest_threads = 2;

  market::FamilyRegistry families = market::FamilyRegistry::with_defaults();
};

// Owns the whole live collection run: discovery, rollover, pre-warming,
// overlapping market tasks, signal handling and finalisation.
class Collector {
 public:
  explicit Collector(CollectorConfig config);
  ~Collector();

  // Blocks until the run finishes. Returns a process exit code.
  int run();

  // Safe to call from a signal context or another thread.
  void request_graceful_shutdown();
  void request_force_shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pmdata::collect
