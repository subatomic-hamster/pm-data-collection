#pragma once

#include <optional>
#include <string>
#include <vector>

#include "market/types.h"
#include "net/http.h"
#include "pmdf/pmdf.h"

namespace pmdata::net {

// Public Polymarket REST surfaces. Read-only: discovery, metadata, order-book
// snapshots and reconciliation. No authentication is required or used.
//
// Endpoints (verified against the live service, CLOB V2 era):
//   Gamma  https://gamma-api.polymarket.com   markets/events/series discovery
//   CLOB   https://clob.polymarket.com        order books, prices, tick sizes
inline constexpr const char* kGammaBase = "https://gamma-api.polymarket.com";
inline constexpr const char* kClobBase = "https://clob.polymarket.com";
inline constexpr const char* kMarketWsUrl = "wss://ws-subscriptions-clob.polymarket.com/ws/market";

struct RestBookSnapshot {
  std::string market;    // condition id
  std::string asset_id;  // decimal token id
  std::string hash;
  SourceTimestamp timestamp;
  std::vector<pmdf::BookLevel> bids;
  std::vector<pmdf::BookLevel> asks;
  std::string raw_json;
};

class PolymarketApi {
 public:
  explicit PolymarketApi(HttpClient& http) : http_(http) {}

  // Markets in a recurring series (e.g. "btc-up-or-down-5m") whose window has
  // not yet ended, ordered by end time ascending.
  std::vector<market::MarketInfo> series_markets(const std::string& series_slug,
                                                 std::int64_t not_ended_before_ns, int limit = 6);

  std::optional<market::MarketInfo> market_by_id(std::uint64_t market_id);
  std::optional<market::MarketInfo> market_by_slug(const std::string& slug);
  std::optional<market::MarketInfo> market_by_condition_id(const std::string& condition_id);

  // Free-text search over active markets (Gamma), newest/most liquid first.
  std::vector<market::MarketInfo> search_markets(const std::string& query, int limit = 20);
  std::vector<market::MarketInfo> active_markets(int limit = 20);

  std::optional<RestBookSnapshot> book(const std::string& token_id);
  std::optional<std::string> tick_size(const std::string& token_id);

  bool reachable(std::string* detail);

  const std::string& last_error() const { return http_.last_error(); }

 private:
  HttpClient& http_;
};

// Exposed for tests: parses one Gamma market object (optionally with its parent
// event) into MarketInfo.
std::optional<market::MarketInfo> parse_gamma_market(const boost::json::value& market_value,
                                                     const boost::json::value* event_value);

}  // namespace pmdata::net
