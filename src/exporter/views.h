#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/clock.h"
#include "exporter/table.h"

namespace pmdata::exporter {

// Logical views over a capture. Every one of these is *derived*: the PMDF file
// remains the authoritative record, and nothing here writes back to it.
enum class View {
  kEvents,     // every normalized event
  kTrades,     // TRADE messages
  kBbo,        // best bid/ask with sizes, midpoint and spread, from the rebuilt book
  kBook,       // all price levels of every book snapshot in the event stream
  kSnapshots,  // all price levels of the periodic reconstructed snapshots
  kCandles,    // OHLCV over a fixed interval, built from trades
  kAnalytics,  // per-interval microstructure statistics
  kGaps,       // gap and recovery diagnostics
  kRaw,        // the verbatim upstream frames from the raw archive
};

std::optional<View> view_from_string(std::string_view name);
const char* to_string(View v);

struct ViewOptions {
  std::int64_t candle_interval_ns = 60'000'000'000LL;
  std::size_t book_depth = 0;  // 0 = all levels
  std::int64_t from_ns = kNoTimestamp;
  std::int64_t to_ns = kNoTimestamp;
  std::uint64_t from_sequence = 0;
  std::uint64_t to_sequence = 0;
};

// `input` may be a capture directory or a .pmdf file. Directories resolve to
// events.pmdf / snapshots.pmdf / raw/raw.rawlog as the view requires.
std::optional<Table> build_view(View view, const std::filesystem::path& input,
                                const ViewOptions& options, std::string* error);

// Resolves the events file for a capture directory or file path.
std::filesystem::path resolve_events_path(const std::filesystem::path& input);

}  // namespace pmdata::exporter
