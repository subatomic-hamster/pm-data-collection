#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "book/book.h"
#include "replay/feed.h"

namespace pmdata::replay {

struct Options {
  // Wall-clock multiplier. 0 means "as fast as possible".
  double speed = 1.0;
  std::int64_t from_ns = kNoTimestamp;
  std::int64_t to_ns = kNoTimestamp;
  std::uint64_t from_sequence = 0;
  std::uint64_t to_sequence = 0;
  bool maintain_book = true;
};

struct Stats {
  std::uint64_t messages = 0;
  std::uint64_t trades = 0;
  std::uint64_t book_updates = 0;
  std::uint64_t snapshots = 0;
  std::uint64_t gaps = 0;
  std::int64_t first_ns = kNoTimestamp;
  std::int64_t last_ns = kNoTimestamp;
};

// Deterministic replay of a capture.
//
// Ordering: by source timestamp where present, falling back to the local
// receive timestamp, with capture_sequence as the tie-breaker. Two replays of
// the same file therefore emit the same events in the same order, regardless
// of speed.
class ReplayFeed : public MarketDataFeed {
 public:
  static std::optional<ReplayFeed> open(const std::filesystem::path& input, Options options,
                                        std::string* error);

  bool next(pmdf::Message* out) override;
  const char* mode() const override { return "REPLAY"; }

  const book::MarketBook& books() const { return books_; }
  const Stats& stats() const { return stats_; }
  std::size_t size() const { return messages_.size(); }
  void reset();

 private:
  std::vector<pmdf::Message> messages_;
  Options options_;
  book::MarketBook books_;
  Stats stats_;
  std::size_t cursor_ = 0;
  std::int64_t previous_event_ns_ = kNoTimestamp;
  std::int64_t replay_start_mono_ns_ = 0;
  std::int64_t first_event_ns_ = kNoTimestamp;
};

// Effective ordering timestamp for a message.
std::int64_t event_time_ns(const pmdf::MessageHeader& header);

// Parses "1x", "10x", "100", "max" into a speed multiplier (0 == max).
bool parse_speed(std::string_view text, double* out);

}  // namespace pmdata::replay
