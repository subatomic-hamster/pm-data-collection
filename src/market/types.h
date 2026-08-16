#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/clock.h"

namespace pmdata::market {

// Everything the collector needs to know about one tradable market, plus the
// untouched upstream JSON so nothing discovery returned is lost.
struct MarketInfo {
  std::uint64_t market_id = 0;   // Gamma numeric market id
  std::string condition_id;      // 0x-prefixed 32-byte id
  std::string question_id;
  std::string slug;
  std::string question;
  std::string event_slug;
  std::string series_slug;
  std::string symbol;  // resolved family symbol (BTC5M, ...) when known

  std::vector<std::string> token_ids;  // decimal uint256 asset ids
  std::vector<std::string> outcomes;

  // Trading window. end_ns is authoritative for rollover scheduling; both are
  // upstream values, never invented.
  std::int64_t start_ns = kNoTimestamp;
  std::int64_t end_ns = kNoTimestamp;
  std::string start_iso;
  std::string end_iso;

  bool active = false;
  bool closed = false;
  bool archived = false;
  bool accepting_orders = false;
  bool enable_order_book = false;

  std::string tick_size;       // exact decimal text
  std::string min_order_size;  // exact decimal text
  std::string status;          // derived label: UPCOMING/OPEN/ENDED/CLOSED

  std::string raw_json;  // verbatim Gamma market object

  bool valid() const { return market_id != 0 && !token_ids.empty(); }
};

// UPCOMING / OPEN / ENDED / CLOSED, from upstream flags and the window.
std::string derive_status(const MarketInfo& m, std::int64_t now_ns);

}  // namespace pmdata::market
