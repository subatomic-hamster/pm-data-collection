#include "book/book.h"

#include <algorithm>

#include "core/hash.h"

namespace pmdata::book {
namespace {

constexpr std::uint8_t kDepthScale = 6;
constexpr std::uint8_t kImbalanceScale = 6;

__int128 pow10_128(int n) {
  __int128 r = 1;
  for (int i = 0; i < n; ++i) r *= 10;
  return r;
}

}  // namespace

void OrderBook::clear() {
  bids_.clear();
  asks_.clear();
}

void OrderBook::apply_snapshot(const std::vector<pmdf::BookLevel>& bids,
                               const std::vector<pmdf::BookLevel>& asks) {
  bids_.clear();
  asks_.clear();
  for (const auto& l : bids) apply_level(pmdf::Side::kBuy, l.price, l.size);
  for (const auto& l : asks) apply_level(pmdf::Side::kSell, l.price, l.size);
}

bool OrderBook::apply_level(pmdf::Side side, std::string_view price, std::string_view size) {
  const auto p = Decimal::parse(price);
  const auto s = Decimal::parse(size);
  if (!p || !s) return false;

  if (side == pmdf::Side::kBuy) {
    if (s->is_zero()) {
      bids_.erase(*p);
    } else {
      bids_[*p] = *s;
    }
    return true;
  }
  if (side == pmdf::Side::kSell) {
    if (s->is_zero()) {
      asks_.erase(*p);
    } else {
      asks_[*p] = *s;
    }
    return true;
  }
  return false;
}

std::optional<Decimal> OrderBook::best_bid() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.begin()->first;
}

std::optional<Decimal> OrderBook::best_bid_size() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.begin()->second;
}

std::optional<Decimal> OrderBook::best_ask() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.begin()->first;
}

std::optional<Decimal> OrderBook::best_ask_size() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.begin()->second;
}

std::optional<Decimal> OrderBook::midpoint() const {
  const auto b = best_bid();
  const auto a = best_ask();
  if (!b || !a) return std::nullopt;
  // One extra decimal place makes the halving exact for any decimal input.
  const std::uint8_t scale = static_cast<std::uint8_t>(std::max(b->scale(), a->scale()) + 1);
  const __int128 sum = b->as_scaled(scale) + a->as_scaled(scale);
  return Decimal(static_cast<std::int64_t>(sum / 2), scale);
}

std::optional<Decimal> OrderBook::spread() const {
  const auto b = best_bid();
  const auto a = best_ask();
  if (!b || !a) return std::nullopt;
  return *a - *b;
}

Decimal OrderBook::depth(pmdf::Side side, std::size_t levels) const {
  __int128 total = 0;
  std::size_t n = 0;
  if (side == pmdf::Side::kBuy) {
    for (const auto& [price, size] : bids_) {
      if (levels != 0 && n++ >= levels) break;
      total += size.as_scaled(kDepthScale);
    }
  } else {
    for (const auto& [price, size] : asks_) {
      if (levels != 0 && n++ >= levels) break;
      total += size.as_scaled(kDepthScale);
    }
  }
  return Decimal(static_cast<std::int64_t>(total), kDepthScale);
}

std::optional<Decimal> OrderBook::imbalance(std::size_t levels) const {
  const __int128 b = depth(pmdf::Side::kBuy, levels).as_scaled(kDepthScale);
  const __int128 a = depth(pmdf::Side::kSell, levels).as_scaled(kDepthScale);
  const __int128 total = b + a;
  if (total == 0) return std::nullopt;
  const __int128 scaled = ((b - a) * pow10_128(kImbalanceScale)) / total;
  return Decimal(static_cast<std::int64_t>(scaled), kImbalanceScale);
}

std::string OrderBook::state_digest() const {
  Sha256 h;
  for (const auto& [price, size] : bids_) {
    h.update("B");
    h.update(price.str());
    h.update(":");
    h.update(size.str());
    h.update(";");
  }
  for (const auto& [price, size] : asks_) {
    h.update("A");
    h.update(price.str());
    h.update(":");
    h.update(size.str());
    h.update(";");
  }
  return h.hex();
}

std::vector<pmdf::BookLevel> OrderBook::bid_levels() const {
  std::vector<pmdf::BookLevel> out;
  out.reserve(bids_.size());
  for (const auto& [price, size] : bids_) out.push_back({price.str(), size.str()});
  return out;
}

std::vector<pmdf::BookLevel> OrderBook::ask_levels() const {
  std::vector<pmdf::BookLevel> out;
  out.reserve(asks_.size());
  for (const auto& [price, size] : asks_) out.push_back({price.str(), size.str()});
  return out;
}

OrderBook& MarketBook::book_for(const pmdf::Id256& asset_id) { return books_[asset_id]; }

const OrderBook* MarketBook::find(const pmdf::Id256& asset_id) const {
  const auto it = books_.find(asset_id);
  return it == books_.end() ? nullptr : &it->second;
}

}  // namespace pmdata::book
