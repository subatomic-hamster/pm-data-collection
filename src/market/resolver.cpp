#include "market/resolver.h"

#include <algorithm>
#include <cctype>

#include "core/log.h"

namespace pmdata::market {
namespace {

constexpr std::int64_t kNsPerSec = 1'000'000'000LL;

std::string to_upper(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::toupper(c); });
  return out;
}

std::string to_lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
  return out;
}

// Polymarket names its recurring series by cadence word, not by digits.
const char* recurrence_slug(long count, char unit) {
  if (unit == 'M') {
    if (count == 5) return "5m";
    if (count == 15) return "15m";
    if (count == 60) return "hourly";
    return nullptr;
  }
  if (unit == 'H') {
    if (count == 1) return "hourly";
    return nullptr;
  }
  if (unit == 'D') {
    if (count == 1) return "daily";
    return nullptr;
  }
  return nullptr;
}

std::int64_t period_ns_for(long count, char unit) {
  switch (unit) {
    case 'M': return count * 60 * kNsPerSec;
    case 'H': return count * 3600 * kNsPerSec;
    case 'D': return count * 86400 * kNsPerSec;
    default: return 0;
  }
}

}  // namespace

std::optional<FamilySpec> derive_family(std::string_view symbol) {
  const std::string s = to_upper(symbol);
  if (s.size() < 4) return std::nullopt;

  // Trailing unit letter.
  const char unit = s.back();
  if (unit != 'M' && unit != 'H' && unit != 'D') return std::nullopt;

  // Digits immediately before the unit.
  std::size_t i = s.size() - 1;
  std::size_t digits_end = i;
  while (i > 0 && std::isdigit(static_cast<unsigned char>(s[i - 1]))) --i;
  if (i == digits_end || i == 0) return std::nullopt;

  const std::string digits = s.substr(i, digits_end - i);
  const std::string asset = s.substr(0, i);
  if (asset.empty()) return std::nullopt;
  for (char c : asset) {
    if (!std::isalnum(static_cast<unsigned char>(c))) return std::nullopt;
  }

  const long count = std::stol(digits);
  const char* recurrence = recurrence_slug(count, unit);
  if (recurrence == nullptr) return std::nullopt;

  FamilySpec spec;
  spec.symbol = s;
  spec.series_slug = to_lower(asset) + "-up-or-down-" + recurrence;
  spec.period_ns = period_ns_for(count, unit);
  spec.description = asset + " up-or-down, " + digits + unit + " cadence";
  return spec;
}

FamilyRegistry FamilyRegistry::with_defaults() {
  FamilyRegistry r;
  for (const char* asset : {"BTC", "ETH", "SOL", "XRP", "DOGE"}) {
    for (const char* period : {"5M", "15M", "1H"}) {
      auto spec = derive_family(std::string(asset) + period);
      if (spec) r.add(*spec);
    }
  }
  return r;
}

void FamilyRegistry::add(FamilySpec spec) {
  spec.symbol = to_upper(spec.symbol);
  const auto it = std::find_if(specs_.begin(), specs_.end(),
                               [&](const FamilySpec& s) { return s.symbol == spec.symbol; });
  if (it != specs_.end()) {
    *it = std::move(spec);
    return;
  }
  specs_.push_back(std::move(spec));
}

std::optional<FamilySpec> FamilyRegistry::find(std::string_view symbol) const {
  const std::string upper = to_upper(symbol);
  for (const auto& s : specs_) {
    if (s.symbol == upper) return s;
  }
  return derive_family(upper);
}

FamilySchedule build_schedule(const FamilySpec& spec, std::vector<MarketInfo> markets,
                              std::int64_t now_ns) {
  FamilySchedule schedule;
  schedule.spec = spec;

  std::stable_sort(markets.begin(), markets.end(),
                   [](const MarketInfo& a, const MarketInfo& b) { return a.end_ns < b.end_ns; });

  // Drop anything already finished; the caller asks upstream for end_date_min
  // but a stale page can still contain them.
  std::erase_if(markets, [&](const MarketInfo& m) {
    return m.end_ns != kNoTimestamp && m.end_ns <= now_ns;
  });

  for (auto& m : markets) {
    m.symbol = spec.symbol;
    if (m.series_slug.empty()) m.series_slug = spec.series_slug;
    m.status = derive_status(m, now_ns);
  }

  schedule.upcoming = markets;
  if (!markets.empty()) schedule.current = markets[0];
  if (markets.size() > 1) schedule.next = markets[1];
  if (markets.size() > 2) schedule.subsequent = markets[2];
  return schedule;
}

std::optional<FamilySchedule> Resolver::resolve_family(std::string_view symbol, std::int64_t now_ns) {
  const auto spec = registry_.find(symbol);
  if (!spec) {
    log_warn("market_family_unknown", {{"symbol", std::string(symbol)}});
    return std::nullopt;
  }

  auto markets = api_.series_markets(spec->series_slug, now_ns, 8);
  if (markets.empty()) {
    log_warn("market_family_empty",
             {{"symbol", spec->symbol}, {"series_slug", spec->series_slug}});
    return std::nullopt;
  }
  return build_schedule(*spec, std::move(markets), now_ns);
}

std::optional<MarketInfo> Resolver::resolve_market_id(std::uint64_t market_id) {
  return api_.market_by_id(market_id);
}

std::optional<MarketInfo> Resolver::resolve_slug(const std::string& slug) {
  return api_.market_by_slug(slug);
}

std::optional<MarketInfo> Resolver::resolve_condition_id(const std::string& condition_id) {
  return api_.market_by_condition_id(condition_id);
}

}  // namespace pmdata::market
