#include "feed/normalizer.h"

#include <boost/json.hpp>

#include "core/log.h"

namespace pmdata::feed {
namespace {

namespace json = boost::json;

const json::value* find(const json::object& o, std::string_view key) {
  const auto it = o.find(key);
  return it == o.end() ? nullptr : &it->value();
}

std::string get_string(const json::object& o, std::string_view key) {
  const auto* v = find(o, key);
  if (v == nullptr) return {};
  if (v->is_string()) return std::string(v->get_string());
  if (v->is_int64()) return std::to_string(v->get_int64());
  if (v->is_uint64()) return std::to_string(v->get_uint64());
  return json::serialize(*v);
}

pmdf::Side parse_side(std::string_view s) {
  if (s == "BUY" || s == "buy" || s == "bid") return pmdf::Side::kBuy;
  if (s == "SELL" || s == "sell" || s == "ask") return pmdf::Side::kSell;
  return pmdf::Side::kUnknown;
}

std::vector<pmdf::BookLevel> parse_levels(const json::value* v) {
  std::vector<pmdf::BookLevel> out;
  if (v == nullptr || !v->is_array()) return out;
  out.reserve(v->get_array().size());
  for (const auto& item : v->get_array()) {
    if (!item.is_object()) continue;
    const auto& o = item.get_object();
    out.push_back({get_string(o, "price"), get_string(o, "size")});
  }
  return out;
}

// Polymarket batches unrelated events per second; a small backwards step is
// normal jitter, a large one means frames were reordered or lost.
constexpr std::int64_t kTimestampRegressionToleranceNs = 2'000'000'000LL;

}  // namespace

const char* to_string(GapReason r) {
  switch (r) {
    case GapReason::kNone: return "NONE";
    case GapReason::kConnectionLost: return "CONNECTION_LOST";
    case GapReason::kBboDivergence: return "BBO_DIVERGENCE";
    case GapReason::kTimestampRegression: return "TIMESTAMP_REGRESSION";
    case GapReason::kSubscriptionFailed: return "SUBSCRIPTION_FAILED";
    case GapReason::kSnapshotMismatch: return "SNAPSHOT_MISMATCH";
    case GapReason::kSourceSequenceGap: return "SOURCE_SEQUENCE_GAP";
  }
  return "UNKNOWN";
}

Normalizer::Normalizer(MarketIdentity identity) : identity_(std::move(identity)) {}

pmdf::Message Normalizer::base_message(pmdf::MessageType type, const pmdf::Id256& asset_id,
                                       SourceTimestamp source_ts, std::uint32_t connection_id,
                                       std::uint32_t extra_flags) {
  pmdf::Message m;
  m.header.type = type;
  m.header.market_sequence = ++market_sequence_;
  m.header.market_id = identity_.market_id;
  m.header.condition_id = identity_.condition_id;
  m.header.asset_id = asset_id;
  m.header.connection_id = connection_id;
  m.header.source_timestamp_ns = source_ts.ns;
  m.header.source_precision = source_ts.precision;
  m.header.flags = extra_flags;
  if (book_suspect_) m.header.flags |= pmdf::flags::kBookSuspect;
  ++stats_.messages;
  return m;
}

void Normalizer::decode(const RawFrame& frame, std::vector<pmdf::Message>* out) {
  ++stats_.frames;

  boost::system::error_code ec;
  const json::value value = json::parse(frame.payload, ec);
  if (ec) {
    ++stats_.undecodable_frames;
    emit_unknown(frame, "", frame.payload, out);
    return;
  }

  const std::size_t before = out->size();
  if (value.is_array()) {
    for (const auto& event : value.get_array()) decode_event(event, frame, out);
  } else {
    decode_event(value, frame, out);
  }
  if (out->size() == before) {
    // A syntactically valid frame we produced nothing from is still data.
    emit_unknown(frame, "", frame.payload, out);
  }

  for (std::size_t i = before; i < out->size(); ++i) {
    (*out)[i].header.receive_wall_ns = frame.receive_wall_ns;
    (*out)[i].header.receive_mono_ns = frame.receive_mono_ns;
    if ((*out)[i].header.connection_id == 0) {
      (*out)[i].header.connection_id = frame.connection_id;
    }
    const auto& h = (*out)[i].header;
    if (h.source_timestamp_ns != kNoTimestamp && h.receive_wall_ns != kNoTimestamp) {
      const std::int64_t latency = h.receive_wall_ns - h.source_timestamp_ns;
      if (stats_.latency_samples == 0) {
        stats_.latency_min_ns = latency;
        stats_.latency_max_ns = latency;
      } else {
        stats_.latency_min_ns = std::min(stats_.latency_min_ns, latency);
        stats_.latency_max_ns = std::max(stats_.latency_max_ns, latency);
      }
      stats_.latency_sum_ns += latency;
      ++stats_.latency_samples;
    }
  }
}

void Normalizer::emit_unknown(const RawFrame& frame, std::string_view event_type,
                              std::string_view raw, std::vector<pmdf::Message>* out) {
  ++stats_.unknown_events;
  if (!event_type.empty()) ++stats_.unknown_event_types[std::string(event_type)];

  pmdf::Message m =
      base_message(pmdf::MessageType::kUnknownRawEvent, pmdf::Id256{}, SourceTimestamp{},
                   frame.connection_id, 0);
  pmdf::PayloadWriter w;
  w.str16(event_type);
  w.str32(raw);
  m.payload = w.take();
  out->push_back(std::move(m));
}

void Normalizer::decode_event(const json::value& value, const RawFrame& frame,
                              std::vector<pmdf::Message>* out) {
  if (!value.is_object()) {
    emit_unknown(frame, "", json::serialize(value), out);
    return;
  }
  const auto& o = value.get_object();
  const std::string event_type = get_string(o, "event_type");
  const SourceTimestamp source_ts = parse_epoch_timestamp(get_string(o, "timestamp"));

  if (source_ts.present()) {
    if (last_source_ts_ns_ != kNoTimestamp &&
        source_ts.ns < last_source_ts_ns_ - kTimestampRegressionToleranceNs) {
      ++stats_.timestamp_regressions;
      json::object detail;
      detail["previous"] = format_iso8601(last_source_ts_ns_, TsPrecision::kMilliseconds);
      detail["current"] = format_iso8601(source_ts.ns, TsPrecision::kMilliseconds);
      detail["event_type"] = event_type;
      pending_gaps_.push_back({GapReason::kTimestampRegression,
                               format_iso8601(last_source_ts_ns_, TsPrecision::kMilliseconds),
                               format_iso8601(source_ts.ns, TsPrecision::kMilliseconds),
                               json::serialize(detail)});
    }
    last_source_ts_ns_ = std::max(last_source_ts_ns_, source_ts.ns);
  }

  if (event_type == "book") {
    const auto asset = pmdf::id256_from_decimal(get_string(o, "asset_id"));
    const auto bids = parse_levels(find(o, "bids"));
    const auto asks = parse_levels(find(o, "asks"));

    pmdf::Message m = base_message(pmdf::MessageType::kBookSnapshot, asset, source_ts,
                                   frame.connection_id, 0);
    pmdf::PayloadWriter w;
    w.str16(get_string(o, "hash"));
    w.u32(static_cast<std::uint32_t>(bids.size()));
    for (const auto& l : bids) {
      w.str16(l.price);
      w.str16(l.size);
    }
    w.u32(static_cast<std::uint32_t>(asks.size()));
    for (const auto& l : asks) {
      w.str16(l.price);
      w.str16(l.size);
    }
    m.payload = w.take();
    out->push_back(std::move(m));
    ++stats_.book_snapshots;

    books_.book_for(asset).apply_snapshot(bids, asks);
    return;
  }

  if (event_type == "price_change") {
    const auto* changes = find(o, "price_changes");
    if (changes == nullptr || !changes->is_array()) {
      emit_unknown(frame, event_type, json::serialize(value), out);
      return;
    }
    // The venue reports best_bid/best_ask as they stand *after* the whole
    // batch, so divergence can only be judged once every entry is applied.
    std::map<pmdf::Id256, std::pair<std::string, std::string>> reported_bbo;

    for (const auto& change : changes->get_array()) {
      if (!change.is_object()) continue;
      const auto& c = change.get_object();
      const auto asset = pmdf::id256_from_decimal(get_string(c, "asset_id"));
      const std::string price = get_string(c, "price");
      const std::string size = get_string(c, "size");
      const pmdf::Side side = parse_side(get_string(c, "side"));
      const std::string best_bid = get_string(c, "best_bid");
      const std::string best_ask = get_string(c, "best_ask");

      std::uint32_t extra = 0;
      const auto size_decimal = Decimal::parse(size);
      if (size_decimal && size_decimal->is_zero()) extra |= pmdf::flags::kLevelRemoved;

      pmdf::Message m = base_message(pmdf::MessageType::kBookUpdate, asset, source_ts,
                                     frame.connection_id, extra);
      pmdf::PayloadWriter w;
      w.u8(static_cast<std::uint8_t>(side));
      w.str16(price);
      w.str16(size);
      w.str16(best_bid);
      w.str16(best_ask);
      w.str16(get_string(c, "hash"));
      m.payload = w.take();
      out->push_back(std::move(m));
      ++stats_.book_updates;

      books_.book_for(asset).apply_level(side, price, size);
      if (reconciling_) {
        if (reconcile_buffer_.size() >= kMaxReconcileBuffer) {
          reconcile_overflow_ = true;
        } else {
          reconcile_buffer_.push_back({asset, side, price, size, source_ts.ns});
        }
      }
      if (!best_bid.empty() || !best_ask.empty()) reported_bbo[asset] = {best_bid, best_ask};
    }
    for (const auto& [asset, bbo] : reported_bbo) {
      check_bbo_divergence(asset, bbo.first, bbo.second);
    }
    return;
  }

  if (event_type == "last_trade_price") {
    const auto asset = pmdf::id256_from_decimal(get_string(o, "asset_id"));
    pmdf::Message m =
        base_message(pmdf::MessageType::kTrade, asset, source_ts, frame.connection_id, 0);
    pmdf::PayloadWriter w;
    w.u8(static_cast<std::uint8_t>(parse_side(get_string(o, "side"))));
    w.str16(get_string(o, "price"));
    w.str16(get_string(o, "size"));
    w.str16(get_string(o, "fee_rate_bps"));
    w.str16(get_string(o, "transaction_hash"));
    m.payload = w.take();
    out->push_back(std::move(m));
    ++stats_.trades;
    return;
  }

  if (event_type == "best_bid_ask") {
    const auto asset = pmdf::id256_from_decimal(get_string(o, "asset_id"));
    pmdf::Message m =
        base_message(pmdf::MessageType::kBbo, asset, source_ts, frame.connection_id, 0);
    pmdf::PayloadWriter w;
    w.str16(get_string(o, "best_bid"));
    w.str16(get_string(o, "best_ask"));
    w.str16(get_string(o, "spread"));
    m.payload = w.take();
    out->push_back(std::move(m));
    ++stats_.bbo;
    return;
  }

  if (event_type == "tick_size_change") {
    const auto asset = pmdf::id256_from_decimal(get_string(o, "asset_id"));
    pmdf::Message m = base_message(pmdf::MessageType::kTickSizeChange, asset, source_ts,
                                   frame.connection_id, 0);
    pmdf::PayloadWriter w;
    w.str16(get_string(o, "old_tick_size"));
    w.str16(get_string(o, "new_tick_size"));
    m.payload = w.take();
    out->push_back(std::move(m));
    return;
  }

  if (event_type == "new_market" || event_type == "market_resolved") {
    const auto type = event_type == "market_resolved" ? pmdf::MessageType::kMarketEnd
                                                      : pmdf::MessageType::kMarketStatus;
    pmdf::Message m = base_message(type, pmdf::Id256{}, source_ts, frame.connection_id, 0);
    pmdf::PayloadWriter w;
    w.str16(event_type);
    w.str32(json::serialize(value));
    m.payload = w.take();
    out->push_back(std::move(m));
    return;
  }

  // Unrecognised but well-formed: preserved whole, never discarded.
  emit_unknown(frame, event_type, json::serialize(value), out);
}

void Normalizer::check_bbo_divergence(const pmdf::Id256& asset_id, const std::string& best_bid,
                                      const std::string& best_ask) {
  // While a snapshot is in flight the book is knowingly behind; judging it then
  // would just re-report the gap that triggered the recovery.
  if (reconciling_) return;
  if (best_bid.empty() && best_ask.empty()) return;
  const auto* b = books_.find(asset_id);
  if (b == nullptr) return;

  const auto local_bid = b->best_bid();
  const auto local_ask = b->best_ask();
  const auto upstream_bid = Decimal::parse(best_bid);
  const auto upstream_ask = Decimal::parse(best_ask);

  const bool bid_mismatch = upstream_bid && local_bid && !(*local_bid == *upstream_bid);
  const bool ask_mismatch = upstream_ask && local_ask && !(*local_ask == *upstream_ask);
  if (!bid_mismatch && !ask_mismatch) {
    divergence_streak_.erase(asset_id);
    return;
  }

  // A single disagreement is usually a batch boundary, not lost data. Only a
  // divergence that survives several consecutive frames is treated as a gap --
  // it is still recorded either way, never silently dropped.
  auto& streak = divergence_streak_[asset_id];
  if (++streak < kDivergenceStreakThreshold) return;
  streak = 0;

  json::object detail;
  detail["asset_id"] = pmdf::id256_to_decimal(asset_id);
  detail["local_best_bid"] = local_bid ? local_bid->str() : "";
  detail["local_best_ask"] = local_ask ? local_ask->str() : "";
  detail["upstream_best_bid"] = best_bid;
  detail["upstream_best_ask"] = best_ask;

  pending_gaps_.push_back({GapReason::kBboDivergence,
                           best_bid + "/" + best_ask,
                           (local_bid ? local_bid->str() : "-") + "/" +
                               (local_ask ? local_ask->str() : "-"),
                           json::serialize(detail)});
}

std::vector<Normalizer::PendingGap> Normalizer::take_pending_gaps() {
  auto out = std::move(pending_gaps_);
  pending_gaps_.clear();
  return out;
}

pmdf::Message Normalizer::make_connection(ConnectionEventKind kind, std::uint32_t connection_id,
                                          std::uint32_t attempt, const std::string& detail) {
  pmdf::Message m = base_message(pmdf::MessageType::kConnection, pmdf::Id256{}, SourceTimestamp{},
                                 connection_id, pmdf::flags::kSynthetic);
  pmdf::PayloadWriter w;
  w.u8(static_cast<std::uint8_t>(kind));
  w.u32(attempt);
  w.str32(detail);
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  return m;
}

pmdf::Message Normalizer::make_gap(GapReason reason, const std::string& expected,
                                   const std::string& received, const std::string& detail_json,
                                   std::uint32_t connection_id) {
  ++stats_.gaps;
  pmdf::Message m = base_message(pmdf::MessageType::kGap, pmdf::Id256{}, SourceTimestamp{},
                                 connection_id, pmdf::flags::kSynthetic);
  pmdf::PayloadWriter w;
  w.u8(static_cast<std::uint8_t>(reason));
  w.str16(expected);
  w.str16(received);
  w.str32(detail_json);
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  return m;
}

pmdf::Message Normalizer::make_recovery(RecoveryKind kind, const std::string& detail,
                                        std::uint32_t connection_id) {
  pmdf::Message m = base_message(pmdf::MessageType::kRecovery, pmdf::Id256{}, SourceTimestamp{},
                                 connection_id, pmdf::flags::kSynthetic);
  pmdf::PayloadWriter w;
  w.u8(static_cast<std::uint8_t>(kind));
  w.u32(0);
  w.str32(detail);
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  return m;
}

pmdf::Message Normalizer::make_status(pmdf::MessageType type, const std::string& status,
                                      const std::string& detail_json) {
  pmdf::Message m =
      base_message(type, pmdf::Id256{}, SourceTimestamp{}, 0, pmdf::flags::kSynthetic);
  pmdf::PayloadWriter w;
  w.str16(status);
  w.str32(detail_json);
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  return m;
}

pmdf::Message Normalizer::make_metadata(const std::string& json_text) {
  return make_status(pmdf::MessageType::kMetadata, "metadata", json_text);
}

pmdf::Message Normalizer::make_heartbeat(std::uint32_t connection_id, const std::string& text,
                                         bool inbound) {
  pmdf::Message m = base_message(pmdf::MessageType::kHeartbeat, pmdf::Id256{}, SourceTimestamp{},
                                 connection_id, pmdf::flags::kSynthetic);
  pmdf::PayloadWriter w;
  w.u8(inbound ? 1 : 0);
  w.str16(text);
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  return m;
}

pmdf::Message Normalizer::make_book_snapshot(const pmdf::Id256& asset_id, const book::OrderBook& b,
                                             const std::string& hash, SourceTimestamp source_ts,
                                             std::uint32_t connection_id) {
  pmdf::Message m = base_message(pmdf::MessageType::kBookSnapshot, asset_id, source_ts,
                                 connection_id, pmdf::flags::kSynthetic);
  const auto bids = b.bid_levels();
  const auto asks = b.ask_levels();
  pmdf::PayloadWriter w;
  w.str16(hash);
  w.u32(static_cast<std::uint32_t>(bids.size()));
  for (const auto& l : bids) {
    w.str16(l.price);
    w.str16(l.size);
  }
  w.u32(static_cast<std::uint32_t>(asks.size()));
  for (const auto& l : asks) {
    w.str16(l.price);
    w.str16(l.size);
  }
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  ++stats_.book_snapshots;
  return m;
}

pmdf::Message Normalizer::make_rest_snapshot(const pmdf::Id256& asset_id,
                                             const std::vector<pmdf::BookLevel>& bids,
                                             const std::vector<pmdf::BookLevel>& asks,
                                             const std::string& hash, SourceTimestamp source_ts,
                                             std::uint32_t connection_id, bool apply_to_book) {
  pmdf::Message m = base_message(pmdf::MessageType::kBookSnapshot, asset_id, source_ts,
                                 connection_id, pmdf::flags::kSynthetic);
  pmdf::PayloadWriter w;
  w.str16(hash);
  w.u32(static_cast<std::uint32_t>(bids.size()));
  for (const auto& l : bids) {
    w.str16(l.price);
    w.str16(l.size);
  }
  w.u32(static_cast<std::uint32_t>(asks.size()));
  for (const auto& l : asks) {
    w.str16(l.price);
    w.str16(l.size);
  }
  m.payload = w.take();
  m.header.receive_wall_ns = wall_now_ns();
  m.header.receive_mono_ns = mono_now_ns();
  ++stats_.book_snapshots;
  if (apply_to_book) apply_reconciled_snapshot(asset_id, bids, asks, source_ts);
  return m;
}

void Normalizer::begin_reconciliation() {
  reconciling_ = true;
  reconcile_overflow_ = false;
  reconcile_buffer_.clear();
  last_replayed_updates_ = 0;
}

void Normalizer::end_reconciliation() {
  reconciling_ = false;
  reconcile_buffer_.clear();
  divergence_streak_.clear();
}

void Normalizer::apply_reconciled_snapshot(const pmdf::Id256& asset_id,
                                           const std::vector<pmdf::BookLevel>& bids,
                                           const std::vector<pmdf::BookLevel>& asks,
                                           SourceTimestamp snapshot_ts) {
  auto& b = books_.book_for(asset_id);
  if (!reconciling_ || reconcile_overflow_) {
    // No deltas were buffered (or too many were), so the snapshot is applied as
    // it stands. The book stays flagged suspect until the next clean snapshot.
    b.apply_snapshot(bids, asks);
    return;
  }

  b.apply_snapshot(bids, asks);

  // Re-apply everything the stream delivered while the snapshot was in flight.
  // Updates older than the snapshot are already reflected in it.
  for (const auto& update : reconcile_buffer_) {
    if (update.asset_id != asset_id) continue;
    if (snapshot_ts.present() && update.source_ns != kNoTimestamp &&
        update.source_ns < snapshot_ts.ns) {
      continue;
    }
    b.apply_level(update.side, update.price, update.size);
    ++last_replayed_updates_;
  }
}

}  // namespace pmdata::feed
