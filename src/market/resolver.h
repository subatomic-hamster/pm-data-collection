#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "market/types.h"
#include "net/polymarket.h"

namespace pmdata::market {

// A rolling market family: a symbolic name that maps onto a Polymarket
// recurring series. There is deliberately no per-family subclass -- every known
// family is the same generic rule with different parameters, and unknown but
// well-formed symbols (XRP5M, ADA15M, ...) are derived at runtime.
struct FamilySpec {
  std::string symbol;       // canonical upper-case, e.g. "BTC5M"
  std::string series_slug;  // e.g. "btc-up-or-down-5m"
  std::int64_t period_ns = 0;  // nominal cadence; scheduling still uses upstream end times
  std::string description;
};

class FamilyRegistry {
 public:
  // Built-in families verified against the live Gamma series catalogue.
  static FamilyRegistry with_defaults();

  void add(FamilySpec spec);

  // Registered family, or one derived from the symbol grammar
  // <ASSET><COUNT><M|H|D> (e.g. "SOL15M" -> "sol-up-or-down-15m").
  std::optional<FamilySpec> find(std::string_view symbol) const;

  const std::vector<FamilySpec>& registered() const { return specs_; }

 private:
  std::vector<FamilySpec> specs_;
};

// Symbol grammar helper, exposed for tests.
std::optional<FamilySpec> derive_family(std::string_view symbol);

struct FamilySchedule {
  FamilySpec spec;
  std::optional<MarketInfo> current;     // window contains now, or the next to open
  std::optional<MarketInfo> next;        // the one after `current`
  std::optional<MarketInfo> subsequent;  // the one after `next`
  std::vector<MarketInfo> upcoming;      // everything discovered, ordered by end time
};

// Turns symbols and explicit identifiers into concrete markets. All values come
// from Polymarket metadata; nothing about market ids or timing is hard-coded.
class Resolver {
 public:
  Resolver(net::PolymarketApi& api, FamilyRegistry registry)
      : api_(api), registry_(std::move(registry)) {}

  std::optional<FamilySchedule> resolve_family(std::string_view symbol, std::int64_t now_ns);
  std::optional<MarketInfo> resolve_market_id(std::uint64_t market_id);
  std::optional<MarketInfo> resolve_slug(const std::string& slug);
  std::optional<MarketInfo> resolve_condition_id(const std::string& condition_id);

  const FamilyRegistry& registry() const { return registry_; }

 private:
  net::PolymarketApi& api_;
  FamilyRegistry registry_;
};

// Picks current/next/subsequent out of a series listing ordered by end time.
// Split out from the network call so it can be tested against fixtures.
FamilySchedule build_schedule(const FamilySpec& spec, std::vector<MarketInfo> markets,
                              std::int64_t now_ns);

}  // namespace pmdata::market
