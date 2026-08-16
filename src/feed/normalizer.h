#pragma once

#include <boost/json/fwd.hpp>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "book/book.h"
#include "core/clock.h"
#include "pmdf/pmdf.h"

namespace pmdata::feed {

// One WebSocket frame exactly as it arrived, plus the local timing taken at the
// moment of arrival. Nothing here is parsed yet.
struct RawFrame {
  std::string payload;
  std::int64_t receive_wall_ns = kNoTimestamp;
  std::int64_t receive_mono_ns = kNoTimestamp;
  std::uint32_t connection_id = 0;
};

struct MarketIdentity {
  std::uint64_t market_id = 0;
  pmdf::Id256 condition_id{};
  std::vector<pmdf::Id256> asset_ids;
  std::string slug;
};

// Why the collector believes it may have missed data. Polymarket's market
// channel carries no upstream sequence number, so gaps cannot be found by
// arithmetic on a sequence field; they are inferred from connection events and
// from the book diverging from the best bid/ask the venue reports alongside
// each change. Both are recorded explicitly rather than assumed away.
enum class GapReason : std::uint8_t {
  kNone = 0,
  kConnectionLost = 1,
  kBboDivergence = 2,
  kTimestampRegression = 3,
  kSubscriptionFailed = 4,
  kSnapshotMismatch = 5,
  kSourceSequenceGap = 6,  // used if a venue ever provides a sequence number
};
const char* to_string(GapReason r);

enum class ConnectionEventKind : std::uint8_t {
  kConnected = 0,
  kDisconnected = 1,
  kSubscribed = 2,
  kSubscribeFailed = 3,
};

enum class RecoveryKind : std::uint8_t {
  kStarted = 0,
  kCompleted = 1,
  kFailed = 2,
};

struct NormalizerStats {
  std::uint64_t frames = 0;
  std::uint64_t messages = 0;
  std::uint64_t trades = 0;
  std::uint64_t book_updates = 0;
  std::uint64_t book_snapshots = 0;
  std::uint64_t bbo = 0;
  std::uint64_t unknown_events = 0;
  std::uint64_t undecodable_frames = 0;
  std::uint64_t gaps = 0;
  std::uint64_t timestamp_regressions = 0;

  // source -> receive latency, only accumulated when the source timestamp is
  // present. Nanoseconds.
  std::uint64_t latency_samples = 0;
  std::int64_t latency_sum_ns = 0;
  std::int64_t latency_max_ns = 0;
  std::int64_t latency_min_ns = 0;

  std::map<std::string, std::uint64_t> unknown_event_types;

  std::int64_t mean_latency_ns() const {
    return latency_samples == 0 ? 0 : latency_sum_ns / static_cast<std::int64_t>(latency_samples);
  }
};

// Turns raw Polymarket frames into canonical PMDF messages.
//
// Rules it will not break:
//   * every frame produces at least one message; nothing is silently dropped
//   * anything it cannot interpret becomes UNKNOWN_RAW_EVENT carrying the
//     original payload verbatim
//   * prices/sizes are copied as the exact text the venue sent
//   * reconstructed book state never edits the emitted event stream
class Normalizer {
 public:
  explicit Normalizer(MarketIdentity identity);

  // Appends the messages decoded from `frame`. market_sequence is assigned
  // here; capture_sequence is assigned by the capture writer.
  void decode(const RawFrame& frame, std::vector<pmdf::Message>* out);

  // Synthetic (collector-generated) messages. All carry the kSynthetic flag so
  // they can never be mistaken for upstream events.
  pmdf::Message make_connection(ConnectionEventKind kind, std::uint32_t connection_id,
                                std::uint32_t attempt, const std::string& detail);
  pmdf::Message make_gap(GapReason reason, const std::string& expected, const std::string& received,
                         const std::string& detail_json, std::uint32_t connection_id);
  pmdf::Message make_recovery(RecoveryKind kind, const std::string& detail,
                              std::uint32_t connection_id);
  pmdf::Message make_status(pmdf::MessageType type, const std::string& status,
                            const std::string& detail_json);
  pmdf::Message make_metadata(const std::string& json_text);
  pmdf::Message make_heartbeat(std::uint32_t connection_id, const std::string& text, bool inbound);

  // Book snapshot taken from reconstructed state (periodic snapshots, or the
  // reconciled book after a recovery). Marked synthetic.
  pmdf::Message make_book_snapshot(const pmdf::Id256& asset_id, const book::OrderBook& b,
                                   const std::string& hash, SourceTimestamp source_ts,
                                   std::uint32_t connection_id);

  // Snapshot obtained from REST during initialisation or recovery.
  pmdf::Message make_rest_snapshot(const pmdf::Id256& asset_id,
                                   const std::vector<pmdf::BookLevel>& bids,
                                   const std::vector<pmdf::BookLevel>& asks,
                                   const std::string& hash, SourceTimestamp source_ts,
                                   std::uint32_t connection_id, bool apply_to_book);

  book::MarketBook& books() { return books_; }
  const book::MarketBook& books() const { return books_; }

  const NormalizerStats& stats() const { return stats_; }
  const MarketIdentity& identity() const { return identity_; }

  // Set while the local book is not trusted (after a gap, before recovery).
  void set_book_suspect(bool suspect) { book_suspect_ = suspect; }
  bool book_suspect() const { return book_suspect_; }

  // Snapshot-plus-buffered-deltas reconciliation.
  //
  // A REST snapshot is fetched out of band, so by the time it arrives the
  // WebSocket has already moved the book on. Applying it raw would rewind the
  // book and can even leave it crossed. Instead: buffer every level update
  // while a snapshot is in flight, apply the snapshot, then replay the buffered
  // updates that are newer than the snapshot's own timestamp.
  void begin_reconciliation();
  void end_reconciliation();
  bool reconciling() const { return reconciling_; }
  // Number of buffered updates replayed by the last reconciliation.
  std::uint64_t last_replayed_updates() const { return last_replayed_updates_; }

  std::uint64_t market_sequence() const { return market_sequence_; }

  // Cap on buffered updates during reconciliation. Beyond this the snapshot is
  // considered unusable rather than silently applied over newer state.
  static constexpr std::size_t kMaxReconcileBuffer = 200000;

  // Divergences found while applying the last frame, for the caller to act on.
  struct PendingGap {
    GapReason reason = GapReason::kNone;
    std::string expected;
    std::string received;
    std::string detail_json;
  };
  std::vector<PendingGap> take_pending_gaps();

 private:
  pmdf::Message base_message(pmdf::MessageType type, const pmdf::Id256& asset_id,
                             SourceTimestamp source_ts, std::uint32_t connection_id,
                             std::uint32_t extra_flags);
  void decode_event(const boost::json::value& event, const RawFrame& frame,
                    std::vector<pmdf::Message>* out);
  void emit_unknown(const RawFrame& frame, std::string_view event_type, std::string_view raw,
                    std::vector<pmdf::Message>* out);
  void check_bbo_divergence(const pmdf::Id256& asset_id, const std::string& best_bid,
                            const std::string& best_ask);
  void apply_reconciled_snapshot(const pmdf::Id256& asset_id,
                                 const std::vector<pmdf::BookLevel>& bids,
                                 const std::vector<pmdf::BookLevel>& asks,
                                 SourceTimestamp snapshot_ts);

  struct BufferedUpdate {
    pmdf::Id256 asset_id;
    pmdf::Side side = pmdf::Side::kUnknown;
    std::string price;
    std::string size;
    std::int64_t source_ns = kNoTimestamp;
  };
  std::vector<BufferedUpdate> reconcile_buffer_;
  bool reconciling_ = false;
  bool reconcile_overflow_ = false;
  std::uint64_t last_replayed_updates_ = 0;

  // Consecutive frames on which the reconstructed BBO disagreed with the
  // venue's, per asset. See check_bbo_divergence.
  static constexpr int kDivergenceStreakThreshold = 3;
  std::map<pmdf::Id256, int> divergence_streak_;

  MarketIdentity identity_;
  book::MarketBook books_;
  NormalizerStats stats_;
  std::uint64_t market_sequence_ = 0;
  std::int64_t last_source_ts_ns_ = kNoTimestamp;
  bool book_suspect_ = false;
  std::vector<PendingGap> pending_gaps_;
};

}  // namespace pmdata::feed
