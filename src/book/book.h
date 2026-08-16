#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/decimal.h"
#include "pmdf/pmdf.h"

namespace pmdata::book {

// Full price-level book for a single asset (token). Polymarket publishes
// absolute level sizes, so an update sets a level rather than deltas it; a size
// of zero removes the level.
//
// This is reconstructed state. It is never written back into the event stream:
// the capture records what arrived, and the book is derived from it.
class OrderBook {
 public:
  void clear();

  // Replaces the entire book. Used for the initial snapshot, periodic
  // snapshots, and post-gap reconciliation.
  void apply_snapshot(const std::vector<pmdf::BookLevel>& bids,
                      const std::vector<pmdf::BookLevel>& asks);

  // Returns false when price/size are not exact decimals (the event is still
  // captured; only the derived book skips it).
  bool apply_level(pmdf::Side side, std::string_view price, std::string_view size);

  std::optional<Decimal> best_bid() const;
  std::optional<Decimal> best_bid_size() const;
  std::optional<Decimal> best_ask() const;
  std::optional<Decimal> best_ask_size() const;

  // Exact: (bid + ask) / 2 carried at one extra decimal place, so no rounding.
  std::optional<Decimal> midpoint() const;
  std::optional<Decimal> spread() const;

  // Sum of sizes over the top `levels` (0 = all levels).
  Decimal depth(pmdf::Side side, std::size_t levels = 0) const;
  // (bid_depth - ask_depth) / (bid_depth + ask_depth), scaled to 6 dp.
  std::optional<Decimal> imbalance(std::size_t levels = 0) const;

  std::size_t level_count() const { return bids_.size() + asks_.size(); }
  bool empty() const { return bids_.empty() && asks_.empty(); }

  // Order-independent digest of the book state, for snapshot verification.
  std::string state_digest() const;

  std::vector<pmdf::BookLevel> bid_levels() const;
  std::vector<pmdf::BookLevel> ask_levels() const;

 private:
  struct Descending {
    bool operator()(const Decimal& a, const Decimal& b) const { return (a <=> b) > 0; }
  };
  struct Ascending {
    bool operator()(const Decimal& a, const Decimal& b) const { return (a <=> b) < 0; }
  };

  std::map<Decimal, Decimal, Descending> bids_;
  std::map<Decimal, Decimal, Ascending> asks_;

 public:
  using BidLadder = std::map<Decimal, Decimal, Descending>;
  using AskLadder = std::map<Decimal, Decimal, Ascending>;
  const BidLadder& bid_ladder() const { return bids_; }
  const AskLadder& ask_ladder() const { return asks_; }
};

// All books belonging to one market, keyed by asset (token) id. A binary
// Polymarket market has two: the "Yes"/"Up" token and the "No"/"Down" token,
// each with its own bid and ask ladders.
class MarketBook {
 public:
  OrderBook& book_for(const pmdf::Id256& asset_id);
  const OrderBook* find(const pmdf::Id256& asset_id) const;
  const std::map<pmdf::Id256, OrderBook>& books() const { return books_; }
  void clear() { books_.clear(); }

 private:
  std::map<pmdf::Id256, OrderBook> books_;
};

}  // namespace pmdata::book
