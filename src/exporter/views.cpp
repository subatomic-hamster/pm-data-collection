#include "exporter/views.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "book/book.h"
#include "feed/normalizer.h"
#include "pmdf/pmdf.h"
#include "store/raw_archive.h"

namespace pmdata::exporter {
namespace {

using pmdf::Message;
using pmdf::MessageType;

constexpr std::uint8_t kVwapScale = 8;

std::int64_t effective_ns(const pmdf::MessageHeader& h) {
  return h.source_timestamp_ns != kNoTimestamp ? h.source_timestamp_ns : h.receive_wall_ns;
}

bool in_range(const pmdf::MessageHeader& h, const ViewOptions& o) {
  const std::int64_t ts = effective_ns(h);
  if (o.from_ns != kNoTimestamp && ts != kNoTimestamp && ts < o.from_ns) return false;
  if (o.to_ns != kNoTimestamp && ts != kNoTimestamp && ts > o.to_ns) return false;
  if (o.from_sequence != 0 && h.capture_sequence < o.from_sequence) return false;
  if (o.to_sequence != 0 && h.capture_sequence > o.to_sequence) return false;
  return true;
}

std::string flags_text(std::uint32_t flags) {
  std::string out;
  const auto add = [&](const char* name) {
    if (!out.empty()) out += "|";
    out += name;
  };
  if (flags & pmdf::flags::kSourceSequencePresent) add("SOURCE_SEQ");
  if (flags & pmdf::flags::kLevelRemoved) add("LEVEL_REMOVED");
  if (flags & pmdf::flags::kBookSuspect) add("BOOK_SUSPECT");
  if (flags & pmdf::flags::kSynthetic) add("SYNTHETIC");
  if (flags & pmdf::flags::kSourceTimestampAbsent) add("NO_SOURCE_TS");
  return out;
}

__int128 pow10_128(int n) {
  __int128 r = 1;
  for (int i = 0; i < n; ++i) r *= 10;
  return r;
}

void add_common_columns(Table* t) {
  t->add_column("source_timestamp", ColumnType::kString);
  t->add_column("source_precision", ColumnType::kString);
  t->add_column("receive_timestamp", ColumnType::kString);
  t->add_column("receive_timestamp_ns", ColumnType::kInt64);
  t->add_column("capture_sequence", ColumnType::kInt64);
  t->add_column("market_sequence", ColumnType::kInt64);
}

void push_common(Table* t, const pmdf::MessageHeader& h) {
  t->push(0, format_iso8601(h.source_timestamp_ns, h.source_precision));
  t->push(1, std::string(to_string(h.source_precision)));
  t->push(2, format_iso8601(h.receive_wall_ns, TsPrecision::kNanoseconds));
  t->push(3, h.receive_wall_ns);
  t->push(4, static_cast<std::int64_t>(h.capture_sequence));
  t->push(5, static_cast<std::int64_t>(h.market_sequence));
}

Table build_events(pmdf::Reader& reader, const ViewOptions& options) {
  Table t;
  t.set_name("events");
  add_common_columns(&t);
  t.add_column("write_timestamp_ns", ColumnType::kInt64);
  t.add_column("event_type", ColumnType::kString);
  t.add_column("market_id", ColumnType::kInt64);
  t.add_column("condition_id", ColumnType::kString);
  t.add_column("asset_id", ColumnType::kString);
  t.add_column("connection_id", ColumnType::kInt64);
  t.add_column("side", ColumnType::kString);
  t.add_column("price", ColumnType::kString);
  t.add_column("size", ColumnType::kString);
  t.add_column("flags", ColumnType::kString);
  t.add_column("detail", ColumnType::kString);

  Message m;
  while (reader.next(&m)) {
    if (!in_range(m.header, options)) continue;
    push_common(&t, m.header);
    t.push(6, m.header.write_wall_ns);
    t.push(7, std::string(pmdf::to_string(m.header.type)));
    t.push(8, static_cast<std::int64_t>(m.header.market_id));
    t.push(9, pmdf::id256_to_hex(m.header.condition_id));
    t.push(10, pmdf::id256_is_zero(m.header.asset_id) ? std::string()
                                                      : pmdf::id256_to_decimal(m.header.asset_id));
    t.push(11, static_cast<std::int64_t>(m.header.connection_id));

    std::string side, price, size, detail;
    switch (m.header.type) {
      case MessageType::kBookUpdate: {
        pmdf::BookUpdatePayload p;
        if (pmdf::decode(m, &p)) {
          side = pmdf::to_string(p.side);
          price = p.price;
          size = p.size;
          detail = "best_bid=" + p.best_bid + " best_ask=" + p.best_ask;
        }
        break;
      }
      case MessageType::kTrade: {
        pmdf::TradePayload p;
        if (pmdf::decode(m, &p)) {
          side = pmdf::to_string(p.side);
          price = p.price;
          size = p.size;
          detail = p.transaction_hash;
        }
        break;
      }
      case MessageType::kBbo: {
        pmdf::BboPayload p;
        if (pmdf::decode(m, &p)) {
          detail = "bid=" + p.best_bid + " ask=" + p.best_ask + " spread=" + p.spread;
        }
        break;
      }
      case MessageType::kBookSnapshot: {
        pmdf::BookSnapshotPayload p;
        if (pmdf::decode(m, &p)) {
          detail = "bids=" + std::to_string(p.bids.size()) + " asks=" + std::to_string(p.asks.size()) +
                   " hash=" + p.hash;
        }
        break;
      }
      case MessageType::kTickSizeChange: {
        pmdf::TickSizeChangePayload p;
        if (pmdf::decode(m, &p)) detail = p.old_tick_size + " -> " + p.new_tick_size;
        break;
      }
      case MessageType::kGap: {
        pmdf::GapPayload p;
        if (pmdf::decode(m, &p)) {
          detail = std::string(feed::to_string(static_cast<feed::GapReason>(p.reason))) +
                   " expected=" + p.expected + " received=" + p.received;
        }
        break;
      }
      case MessageType::kUnknownRawEvent: {
        pmdf::UnknownRawPayload p;
        if (pmdf::decode(m, &p)) detail = p.event_type.empty() ? p.raw : p.event_type;
        break;
      }
      default: {
        pmdf::StatusPayload p;
        if (pmdf::decode(m, &p)) detail = p.status;
        break;
      }
    }
    t.push(12, side);
    t.push(13, price);
    t.push(14, size);
    t.push(15, flags_text(m.header.flags));
    t.push(16, detail);
  }
  return t;
}

Table build_trades(pmdf::Reader& reader, const ViewOptions& options) {
  Table t;
  t.set_name("trades");
  add_common_columns(&t);
  t.add_column("market_id", ColumnType::kInt64);
  t.add_column("asset_id", ColumnType::kString);
  t.add_column("side", ColumnType::kString);
  t.add_column("price", ColumnType::kString);
  t.add_column("size", ColumnType::kString);
  t.add_column("fee_rate_bps", ColumnType::kString);
  t.add_column("transaction_hash", ColumnType::kString);

  Message m;
  while (reader.next(&m)) {
    if (m.header.type != MessageType::kTrade || !in_range(m.header, options)) continue;
    pmdf::TradePayload p;
    if (!pmdf::decode(m, &p)) continue;
    push_common(&t, m.header);
    t.push(6, static_cast<std::int64_t>(m.header.market_id));
    t.push(7, pmdf::id256_to_decimal(m.header.asset_id));
    t.push(8, std::string(pmdf::to_string(p.side)));
    t.push(9, p.price);
    t.push(10, p.size);
    t.push(11, p.fee_rate_bps);
    t.push(12, p.transaction_hash);
  }
  return t;
}

Table build_bbo(pmdf::Reader& reader, const ViewOptions& options) {
  Table t;
  t.set_name("bbo");
  add_common_columns(&t);
  t.add_column("asset_id", ColumnType::kString);
  t.add_column("bid", ColumnType::kString);
  t.add_column("bid_size", ColumnType::kString);
  t.add_column("ask", ColumnType::kString);
  t.add_column("ask_size", ColumnType::kString);
  t.add_column("midpoint", ColumnType::kString);
  t.add_column("spread", ColumnType::kString);
  t.add_column("source", ColumnType::kString);

  book::MarketBook books;
  std::map<pmdf::Id256, std::string> last_row;

  Message m;
  while (reader.next(&m)) {
    bool touched = false;
    if (m.header.type == MessageType::kBookSnapshot) {
      pmdf::BookSnapshotPayload p;
      if (pmdf::decode(m, &p)) {
        books.book_for(m.header.asset_id).apply_snapshot(p.bids, p.asks);
        touched = true;
      }
    } else if (m.header.type == MessageType::kBookUpdate) {
      pmdf::BookUpdatePayload p;
      if (pmdf::decode(m, &p)) {
        books.book_for(m.header.asset_id).apply_level(p.side, p.price, p.size);
        touched = true;
      }
    }
    if (!touched || !in_range(m.header, options)) continue;

    const auto* b = books.find(m.header.asset_id);
    if (b == nullptr) continue;
    const auto bid = b->best_bid();
    const auto ask = b->best_ask();
    const auto bid_size = b->best_bid_size();
    const auto ask_size = b->best_ask_size();
    const auto midpoint = b->midpoint();
    const auto spread = b->spread();

    const std::string key = (bid ? bid->str() : "-") + "/" + (bid_size ? bid_size->str() : "-") +
                            "/" + (ask ? ask->str() : "-") + "/" +
                            (ask_size ? ask_size->str() : "-");
    auto& previous = last_row[m.header.asset_id];
    if (previous == key) continue;  // only emit on change
    previous = key;

    push_common(&t, m.header);
    t.push(6, pmdf::id256_to_decimal(m.header.asset_id));
    t.push(7, bid ? bid->str() : std::string());
    t.push(8, bid_size ? bid_size->str() : std::string());
    t.push(9, ask ? ask->str() : std::string());
    t.push(10, ask_size ? ask_size->str() : std::string());
    t.push(11, midpoint ? midpoint->str() : std::string());
    t.push(12, spread ? spread->str() : std::string());
    t.push(13, std::string("reconstructed"));
  }
  return t;
}

Table build_levels(pmdf::Reader& reader, const ViewOptions& options, const char* name) {
  Table t;
  t.set_name(name);
  add_common_columns(&t);
  t.add_column("asset_id", ColumnType::kString);
  t.add_column("hash", ColumnType::kString);
  t.add_column("side", ColumnType::kString);
  t.add_column("level", ColumnType::kInt64);
  t.add_column("price", ColumnType::kString);
  t.add_column("size", ColumnType::kString);

  Message m;
  while (reader.next(&m)) {
    if (m.header.type != MessageType::kBookSnapshot || !in_range(m.header, options)) continue;
    pmdf::BookSnapshotPayload p;
    if (!pmdf::decode(m, &p)) continue;

    const auto emit = [&](const std::vector<pmdf::BookLevel>& levels, const char* side) {
      std::size_t index = 0;
      for (const auto& level : levels) {
        if (options.book_depth != 0 && index >= options.book_depth) break;
        push_common(&t, m.header);
        t.push(6, pmdf::id256_to_decimal(m.header.asset_id));
        t.push(7, p.hash);
        t.push(8, std::string(side));
        t.push(9, static_cast<std::int64_t>(index));
        t.push(10, level.price);
        t.push(11, level.size);
        ++index;
      }
    };
    emit(p.bids, "BID");
    emit(p.asks, "ASK");
  }
  return t;
}

struct Bucket {
  std::int64_t start_ns = 0;
  std::optional<Decimal> open, high, low, close;
  __int128 volume = 0;      // scale 6
  __int128 notional = 0;    // scale 12 (price scale 6 * size scale 6)
  std::uint64_t trades = 0;
  std::vector<double> prices;
  std::optional<Decimal> midpoint, spread, bid_depth, ask_depth, imbalance;
};

std::map<std::int64_t, Bucket> bucket_trades(pmdf::Reader& reader, const ViewOptions& options,
                                             bool track_book) {
  std::map<std::int64_t, Bucket> buckets;
  book::MarketBook books;
  const std::int64_t interval = std::max<std::int64_t>(options.candle_interval_ns, 1);

  Message m;
  while (reader.next(&m)) {
    if (track_book) {
      if (m.header.type == MessageType::kBookSnapshot) {
        pmdf::BookSnapshotPayload p;
        if (pmdf::decode(m, &p)) books.book_for(m.header.asset_id).apply_snapshot(p.bids, p.asks);
      } else if (m.header.type == MessageType::kBookUpdate) {
        pmdf::BookUpdatePayload p;
        if (pmdf::decode(m, &p)) books.book_for(m.header.asset_id).apply_level(p.side, p.price, p.size);
      }
    }
    if (!in_range(m.header, options)) continue;

    const std::int64_t ts = effective_ns(m.header);
    if (ts == kNoTimestamp) continue;
    const std::int64_t start = (ts / interval) * interval;
    auto& bucket = buckets[start];
    bucket.start_ns = start;

    if (m.header.type == MessageType::kTrade) {
      pmdf::TradePayload p;
      if (!pmdf::decode(m, &p)) continue;
      const auto price = Decimal::parse(p.price);
      const auto size = Decimal::parse(p.size);
      if (!price || !size) continue;

      if (!bucket.open) bucket.open = *price;
      bucket.close = *price;
      if (!bucket.high || *price > *bucket.high) bucket.high = *price;
      if (!bucket.low || *price < *bucket.low) bucket.low = *price;
      bucket.volume += size->as_scaled(6);
      bucket.notional += price->as_scaled(6) * size->as_scaled(6);
      bucket.prices.push_back(price->to_double());
      ++bucket.trades;
    }

    if (track_book && !books.books().empty()) {
      const auto& first = books.books().begin()->second;
      bucket.midpoint = first.midpoint();
      bucket.spread = first.spread();
      bucket.bid_depth = first.depth(pmdf::Side::kBuy);
      bucket.ask_depth = first.depth(pmdf::Side::kSell);
      bucket.imbalance = first.imbalance();
    }
  }
  return buckets;
}

std::string vwap_of(const Bucket& b) {
  if (b.volume == 0) return {};
  // notional is at scale 12, volume at scale 6 -> quotient at scale 6; scale up
  // to kVwapScale before dividing to keep the extra digits.
  const __int128 numerator = b.notional * pow10_128(kVwapScale - 6);
  return scaled_to_string(numerator / b.volume, kVwapScale);
}

double stddev(const std::vector<double>& values) {
  if (values.size() < 2) return 0.0;
  double sum = 0.0;
  for (double v : values) sum += v;
  const double mean = sum / static_cast<double>(values.size());
  double variance = 0.0;
  for (double v : values) variance += (v - mean) * (v - mean);
  return std::sqrt(variance / static_cast<double>(values.size() - 1));
}

Table build_candles(pmdf::Reader& reader, const ViewOptions& options) {
  Table t;
  t.set_name("candles");
  t.add_column("bucket_start", ColumnType::kString);
  t.add_column("bucket_start_ns", ColumnType::kInt64);
  t.add_column("interval_ns", ColumnType::kInt64);
  t.add_column("open", ColumnType::kString);
  t.add_column("high", ColumnType::kString);
  t.add_column("low", ColumnType::kString);
  t.add_column("close", ColumnType::kString);
  t.add_column("volume", ColumnType::kString);
  t.add_column("vwap", ColumnType::kString);
  t.add_column("trades", ColumnType::kInt64);

  for (const auto& [start, bucket] : bucket_trades(reader, options, false)) {
    if (bucket.trades == 0) continue;
    t.push(0, format_iso8601(start, TsPrecision::kMilliseconds));
    t.push(1, start);
    t.push(2, options.candle_interval_ns);
    t.push(3, bucket.open ? bucket.open->str() : std::string());
    t.push(4, bucket.high ? bucket.high->str() : std::string());
    t.push(5, bucket.low ? bucket.low->str() : std::string());
    t.push(6, bucket.close ? bucket.close->str() : std::string());
    t.push(7, scaled_to_string(bucket.volume, 6));
    t.push(8, vwap_of(bucket));
    t.push(9, static_cast<std::int64_t>(bucket.trades));
  }
  return t;
}

Table build_analytics(pmdf::Reader& reader, const ViewOptions& options) {
  Table t;
  t.set_name("analytics");
  t.add_column("bucket_start", ColumnType::kString);
  t.add_column("bucket_start_ns", ColumnType::kInt64);
  t.add_column("trades", ColumnType::kInt64);
  t.add_column("volume", ColumnType::kString);
  t.add_column("vwap", ColumnType::kString);
  t.add_column("open", ColumnType::kString);
  t.add_column("close", ColumnType::kString);
  t.add_column("price_change", ColumnType::kString);
  t.add_column("midpoint_close", ColumnType::kString);
  t.add_column("spread_close", ColumnType::kString);
  t.add_column("bid_depth_close", ColumnType::kString);
  t.add_column("ask_depth_close", ColumnType::kString);
  t.add_column("depth_imbalance_close", ColumnType::kString);
  t.add_column("trade_price_volatility", ColumnType::kDouble);
  t.add_column("trade_intensity_per_second", ColumnType::kDouble);

  const double interval_seconds =
      static_cast<double>(std::max<std::int64_t>(options.candle_interval_ns, 1)) / 1e9;

  for (const auto& [start, bucket] : bucket_trades(reader, options, true)) {
    t.push(0, format_iso8601(start, TsPrecision::kMilliseconds));
    t.push(1, start);
    t.push(2, static_cast<std::int64_t>(bucket.trades));
    t.push(3, scaled_to_string(bucket.volume, 6));
    t.push(4, vwap_of(bucket));
    t.push(5, bucket.open ? bucket.open->str() : std::string());
    t.push(6, bucket.close ? bucket.close->str() : std::string());
    t.push(7, (bucket.open && bucket.close) ? (*bucket.close - *bucket.open).str() : std::string());
    t.push(8, bucket.midpoint ? bucket.midpoint->str() : std::string());
    t.push(9, bucket.spread ? bucket.spread->str() : std::string());
    t.push(10, bucket.bid_depth ? bucket.bid_depth->str() : std::string());
    t.push(11, bucket.ask_depth ? bucket.ask_depth->str() : std::string());
    t.push(12, bucket.imbalance ? bucket.imbalance->str() : std::string());
    t.push(13, stddev(bucket.prices));
    t.push(14, static_cast<double>(bucket.trades) / interval_seconds);
  }
  return t;
}

Table build_gaps(pmdf::Reader& reader, const ViewOptions& options) {
  Table t;
  t.set_name("gaps");
  add_common_columns(&t);
  t.add_column("type", ColumnType::kString);
  t.add_column("reason", ColumnType::kString);
  t.add_column("expected", ColumnType::kString);
  t.add_column("received", ColumnType::kString);
  t.add_column("detail", ColumnType::kString);
  t.add_column("connection_id", ColumnType::kInt64);

  Message m;
  while (reader.next(&m)) {
    if (!in_range(m.header, options)) continue;
    if (m.header.type == MessageType::kGap) {
      pmdf::GapPayload p;
      if (!pmdf::decode(m, &p)) continue;
      push_common(&t, m.header);
      t.push(6, std::string("GAP"));
      t.push(7, std::string(feed::to_string(static_cast<feed::GapReason>(p.reason))));
      t.push(8, p.expected);
      t.push(9, p.received);
      t.push(10, p.detail_json);
      t.push(11, static_cast<std::int64_t>(m.header.connection_id));
    } else if (m.header.type == MessageType::kRecovery) {
      pmdf::ConnectionPayload p;
      if (!pmdf::decode(m, &p)) continue;
      static constexpr const char* kKinds[] = {"STARTED", "COMPLETED", "FAILED"};
      push_common(&t, m.header);
      t.push(6, std::string("RECOVERY"));
      t.push(7, std::string(p.kind < 3 ? kKinds[p.kind] : "UNKNOWN"));
      t.push(8, std::string());
      t.push(9, std::string());
      t.push(10, p.detail);
      t.push(11, static_cast<std::int64_t>(m.header.connection_id));
    }
  }
  return t;
}

Table build_raw(const std::filesystem::path& input, const ViewOptions& options,
                std::string* error) {
  Table t;
  t.set_name("raw");
  t.add_column("capture_sequence", ColumnType::kInt64);
  t.add_column("receive_timestamp", ColumnType::kString);
  t.add_column("receive_timestamp_ns", ColumnType::kInt64);
  t.add_column("receive_monotonic_ns", ColumnType::kInt64);
  t.add_column("connection_id", ColumnType::kInt64);
  t.add_column("direction", ColumnType::kString);
  t.add_column("payload", ColumnType::kString);

  auto path = input;
  if (std::filesystem::is_directory(path)) path = path / "raw" / "raw.rawlog";
  auto reader = store::RawReader::open(path);
  if (!reader) {
    if (error != nullptr) *error = "cannot read raw archive: " + path.string();
    return t;
  }

  store::RawRecord record;
  while (reader->next(&record)) {
    if (options.from_sequence != 0 && record.capture_sequence < options.from_sequence) continue;
    if (options.to_sequence != 0 && record.capture_sequence > options.to_sequence) continue;
    t.push(0, static_cast<std::int64_t>(record.capture_sequence));
    t.push(1, format_iso8601(record.receive_wall_ns, TsPrecision::kNanoseconds));
    t.push(2, record.receive_wall_ns);
    t.push(3, record.receive_mono_ns);
    t.push(4, static_cast<std::int64_t>(record.connection_id));
    t.push(5, std::string(record.direction == 0 ? "INBOUND" : "OUTBOUND"));
    t.push(6, record.payload);
  }
  return t;
}

}  // namespace

const char* to_string(View v) {
  switch (v) {
    case View::kEvents: return "events";
    case View::kTrades: return "trades";
    case View::kBbo: return "bbo";
    case View::kBook: return "book";
    case View::kSnapshots: return "snapshots";
    case View::kCandles: return "candles";
    case View::kAnalytics: return "analytics";
    case View::kGaps: return "gaps";
    case View::kRaw: return "raw";
  }
  return "events";
}

std::optional<View> view_from_string(std::string_view name) {
  for (View v : {View::kEvents, View::kTrades, View::kBbo, View::kBook, View::kSnapshots,
                 View::kCandles, View::kAnalytics, View::kGaps, View::kRaw}) {
    if (name == to_string(v)) return v;
  }
  return std::nullopt;
}

std::filesystem::path resolve_events_path(const std::filesystem::path& input) {
  if (std::filesystem::is_directory(input)) return input / "events.pmdf";
  return input;
}

std::optional<Table> build_view(View view, const std::filesystem::path& input,
                                const ViewOptions& options, std::string* error) {
  if (view == View::kRaw) return build_raw(input, options, error);

  std::filesystem::path path = resolve_events_path(input);
  if (view == View::kSnapshots && std::filesystem::is_directory(input)) {
    path = input / "snapshots.pmdf";
  }

  auto reader = pmdf::Reader::open(path);
  if (!reader) {
    if (error != nullptr) *error = "cannot read PMDF file: " + path.string();
    return std::nullopt;
  }

  switch (view) {
    case View::kEvents: return build_events(*reader, options);
    case View::kTrades: return build_trades(*reader, options);
    case View::kBbo: return build_bbo(*reader, options);
    case View::kBook: return build_levels(*reader, options, "book");
    case View::kSnapshots: return build_levels(*reader, options, "snapshots");
    case View::kCandles: return build_candles(*reader, options);
    case View::kAnalytics: return build_analytics(*reader, options);
    case View::kGaps: return build_gaps(*reader, options);
    case View::kRaw: break;
  }
  return std::nullopt;
}

}  // namespace pmdata::exporter
