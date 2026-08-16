#include "replay/replay.h"

#include <algorithm>
#include <charconv>
#include <thread>

#include "exporter/views.h"

namespace pmdata::replay {

std::int64_t event_time_ns(const pmdf::MessageHeader& header) {
  return header.source_timestamp_ns != kNoTimestamp ? header.source_timestamp_ns
                                                    : header.receive_wall_ns;
}

bool parse_speed(std::string_view text, double* out) {
  if (out == nullptr || text.empty()) return false;
  if (text == "max" || text == "MAX") {
    *out = 0.0;
    return true;
  }
  if (text.back() == 'x' || text.back() == 'X') text.remove_suffix(1);
  double value = 0.0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr != text.data() + text.size() || value <= 0.0) return false;
  *out = value;
  return true;
}

std::optional<ReplayFeed> ReplayFeed::open(const std::filesystem::path& input, Options options,
                                           std::string* error) {
  const auto path = exporter::resolve_events_path(input);
  auto reader = pmdf::Reader::open(path);
  if (!reader) {
    if (error != nullptr) *error = "cannot read PMDF file: " + path.string();
    return std::nullopt;
  }

  ReplayFeed feed;
  feed.options_ = options;

  pmdf::Message m;
  while (reader->next(&m)) {
    const std::int64_t ts = event_time_ns(m.header);
    if (options.from_ns != kNoTimestamp && ts != kNoTimestamp && ts < options.from_ns) continue;
    if (options.to_ns != kNoTimestamp && ts != kNoTimestamp && ts > options.to_ns) continue;
    if (options.from_sequence != 0 && m.header.capture_sequence < options.from_sequence) continue;
    if (options.to_sequence != 0 && m.header.capture_sequence > options.to_sequence) continue;
    feed.messages_.push_back(m);
  }

  // Deterministic order: time first, capture sequence as tie-breaker.
  std::stable_sort(feed.messages_.begin(), feed.messages_.end(),
                   [](const pmdf::Message& a, const pmdf::Message& b) {
                     const std::int64_t ta = event_time_ns(a.header);
                     const std::int64_t tb = event_time_ns(b.header);
                     if (ta != tb) return ta < tb;
                     return a.header.capture_sequence < b.header.capture_sequence;
                   });

  if (!feed.messages_.empty()) {
    feed.stats_.first_ns = event_time_ns(feed.messages_.front().header);
    feed.stats_.last_ns = event_time_ns(feed.messages_.back().header);
    feed.first_event_ns_ = feed.stats_.first_ns;
  }
  return feed;
}

void ReplayFeed::reset() {
  cursor_ = 0;
  books_.clear();
  stats_.messages = 0;
  stats_.trades = 0;
  stats_.book_updates = 0;
  stats_.snapshots = 0;
  stats_.gaps = 0;
  previous_event_ns_ = kNoTimestamp;
  replay_start_mono_ns_ = 0;
}

bool ReplayFeed::next(pmdf::Message* out) {
  if (cursor_ >= messages_.size()) return false;
  const pmdf::Message& m = messages_[cursor_++];

  if (options_.speed > 0.0) {
    const std::int64_t ts = event_time_ns(m.header);
    if (replay_start_mono_ns_ == 0) {
      replay_start_mono_ns_ = mono_now_ns();
    } else if (ts != kNoTimestamp && first_event_ns_ != kNoTimestamp) {
      const std::int64_t target_offset =
          static_cast<std::int64_t>(static_cast<double>(ts - first_event_ns_) / options_.speed);
      const std::int64_t elapsed = mono_now_ns() - replay_start_mono_ns_;
      if (target_offset > elapsed) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(target_offset - elapsed));
      }
    }
    previous_event_ns_ = ts;
  }

  ++stats_.messages;
  switch (m.header.type) {
    case pmdf::MessageType::kTrade: ++stats_.trades; break;
    case pmdf::MessageType::kGap: ++stats_.gaps; break;
    case pmdf::MessageType::kBookUpdate: {
      ++stats_.book_updates;
      if (options_.maintain_book) {
        pmdf::BookUpdatePayload p;
        if (pmdf::decode(m, &p)) {
          books_.book_for(m.header.asset_id).apply_level(p.side, p.price, p.size);
        }
      }
      break;
    }
    case pmdf::MessageType::kBookSnapshot: {
      ++stats_.snapshots;
      if (options_.maintain_book) {
        pmdf::BookSnapshotPayload p;
        if (pmdf::decode(m, &p)) {
          books_.book_for(m.header.asset_id).apply_snapshot(p.bids, p.asks);
        }
      }
      break;
    }
    default: break;
  }

  *out = m;
  return true;
}

}  // namespace pmdata::replay
