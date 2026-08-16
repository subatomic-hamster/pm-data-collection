#include "net/polymarket.h"

#include <algorithm>

#include "core/log.h"

namespace pmdata::net {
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
  if (v->is_double()) {
    // Gamma sends tick sizes as JSON doubles; the default serialiser renders
    // 0.01 as "1E-2", which is not what belongs in a decimal metadata field.
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.10g", v->get_double());
    return std::string(buf);
  }
  return {};
}

bool get_bool(const json::object& o, std::string_view key, bool fallback = false) {
  const auto* v = find(o, key);
  if (v == nullptr || !v->is_bool()) return fallback;
  return v->get_bool();
}

std::uint64_t get_u64(const json::object& o, std::string_view key) {
  const auto* v = find(o, key);
  if (v == nullptr) return 0;
  if (v->is_uint64()) return v->get_uint64();
  if (v->is_int64() && v->get_int64() >= 0) return static_cast<std::uint64_t>(v->get_int64());
  if (v->is_string()) {
    try {
      return std::stoull(std::string(v->get_string()));
    } catch (...) {
      return 0;
    }
  }
  return 0;
}

// Gamma encodes some array fields as JSON *strings* ("[\"Up\", \"Down\"]").
std::vector<std::string> get_string_array(const json::object& o, std::string_view key) {
  std::vector<std::string> out;
  const auto* v = find(o, key);
  if (v == nullptr) return out;

  const json::value* array = v;
  json::value parsed;
  if (v->is_string()) {
    boost::system::error_code ec;
    parsed = json::parse(v->get_string(), ec);
    if (ec) return out;
    array = &parsed;
  }
  if (!array->is_array()) return out;
  for (const auto& item : array->get_array()) {
    if (item.is_string()) {
      out.emplace_back(item.get_string());
    } else {
      out.push_back(json::serialize(item));
    }
  }
  return out;
}

std::vector<pmdf::BookLevel> parse_levels(const json::value* v) {
  std::vector<pmdf::BookLevel> out;
  if (v == nullptr || !v->is_array()) return out;
  for (const auto& item : v->get_array()) {
    if (!item.is_object()) continue;
    const auto& o = item.get_object();
    out.push_back({get_string(o, "price"), get_string(o, "size")});
  }
  return out;
}

}  // namespace

std::optional<market::MarketInfo> parse_gamma_market(const json::value& market_value,
                                                     const json::value* event_value) {
  if (!market_value.is_object()) return std::nullopt;
  const auto& m = market_value.get_object();

  market::MarketInfo info;
  info.market_id = get_u64(m, "id");
  info.condition_id = get_string(m, "conditionId");
  info.question_id = get_string(m, "questionID");
  info.slug = get_string(m, "slug");
  info.question = get_string(m, "question");
  info.token_ids = get_string_array(m, "clobTokenIds");
  info.outcomes = get_string_array(m, "outcomes");
  info.active = get_bool(m, "active");
  info.closed = get_bool(m, "closed");
  info.archived = get_bool(m, "archived");
  info.accepting_orders = get_bool(m, "acceptingOrders");
  info.enable_order_book = get_bool(m, "enableOrderBook");
  info.tick_size = get_string(m, "orderPriceMinTickSize");
  info.min_order_size = get_string(m, "orderMinSize");

  // Recurring series markets carry the real trading window in eventStartTime;
  // startDate is when the market object was created.
  info.start_iso = get_string(m, "eventStartTime");
  if (info.start_iso.empty()) info.start_iso = get_string(m, "gameStartTime");
  if (info.start_iso.empty()) info.start_iso = get_string(m, "startDate");
  info.end_iso = get_string(m, "endDate");
  info.start_ns = parse_iso8601(info.start_iso).ns;
  info.end_ns = parse_iso8601(info.end_iso).ns;

  if (event_value != nullptr && event_value->is_object()) {
    const auto& e = event_value->get_object();
    info.event_slug = get_string(e, "slug");
    const auto* series = find(e, "series");
    if (series != nullptr && series->is_array() && !series->get_array().empty()) {
      const auto& s = series->get_array().front();
      if (s.is_object()) info.series_slug = get_string(s.get_object(), "slug");
    }
    if (info.start_iso.empty()) {
      info.start_iso = get_string(e, "startDate");
      info.start_ns = parse_iso8601(info.start_iso).ns;
    }
  }

  info.raw_json = json::serialize(market_value);
  info.status = market::derive_status(info, wall_now_ns());
  if (info.market_id == 0) return std::nullopt;
  return info;
}

namespace {

// Gamma returns either a bare array or {"data": [...]}.
const json::array* as_array(const json::value& v) {
  if (v.is_array()) return &v.get_array();
  if (v.is_object()) {
    const auto* data = find(v.get_object(), "data");
    if (data != nullptr && data->is_array()) return &data->get_array();
  }
  return nullptr;
}

std::vector<market::MarketInfo> markets_from_events(const json::value& value) {
  std::vector<market::MarketInfo> out;
  const auto* events = as_array(value);
  if (events == nullptr) return out;
  for (const auto& event : *events) {
    if (!event.is_object()) continue;
    const auto* markets = find(event.get_object(), "markets");
    if (markets == nullptr || !markets->is_array()) continue;
    for (const auto& m : markets->get_array()) {
      auto info = parse_gamma_market(m, &event);
      if (info) out.push_back(std::move(*info));
    }
  }
  return out;
}

std::vector<market::MarketInfo> markets_from_markets(const json::value& value) {
  std::vector<market::MarketInfo> out;
  const auto* markets = as_array(value);
  if (markets == nullptr) return out;
  for (const auto& m : *markets) {
    auto info = parse_gamma_market(m, nullptr);
    if (info) out.push_back(std::move(*info));
  }
  return out;
}

}  // namespace

std::vector<market::MarketInfo> PolymarketApi::series_markets(const std::string& series_slug,
                                                              std::int64_t not_ended_before_ns,
                                                              int limit) {
  QueryParams params{{"series_slug", series_slug},
                     {"closed", "false"},
                     {"order", "endDate"},
                     {"ascending", "true"},
                     {"limit", std::to_string(limit)}};
  if (not_ended_before_ns != kNoTimestamp) {
    params.emplace_back("end_date_min", format_iso8601(not_ended_before_ns, TsPrecision::kSeconds));
  }

  const auto value = http_.get_json(std::string(kGammaBase) + "/events", params);
  if (!value) return {};

  auto markets = markets_from_events(*value);
  for (auto& m : markets) {
    if (m.series_slug.empty()) m.series_slug = series_slug;
  }
  std::stable_sort(markets.begin(), markets.end(),
                   [](const market::MarketInfo& a, const market::MarketInfo& b) {
                     return a.end_ns < b.end_ns;
                   });
  return markets;
}

std::optional<market::MarketInfo> PolymarketApi::market_by_id(std::uint64_t market_id) {
  const auto value =
      http_.get_json(std::string(kGammaBase) + "/markets/" + std::to_string(market_id));
  if (!value) return std::nullopt;
  return parse_gamma_market(*value, nullptr);
}

std::optional<market::MarketInfo> PolymarketApi::market_by_slug(const std::string& slug) {
  const auto value = http_.get_json(std::string(kGammaBase) + "/markets", {{"slug", slug}});
  if (!value) return std::nullopt;
  auto markets = markets_from_markets(*value);
  if (markets.empty()) return std::nullopt;
  return markets.front();
}

std::optional<market::MarketInfo> PolymarketApi::market_by_condition_id(
    const std::string& condition_id) {
  const auto value =
      http_.get_json(std::string(kGammaBase) + "/markets", {{"condition_ids", condition_id}});
  if (!value) return std::nullopt;
  auto markets = markets_from_markets(*value);
  if (markets.empty()) return std::nullopt;
  return markets.front();
}

std::vector<market::MarketInfo> PolymarketApi::search_markets(const std::string& query, int limit) {
  // Gamma has no substring filter on /markets, so pull a page of live markets
  // and filter locally on question/slug.
  auto markets = active_markets(std::max(limit * 25, 250));
  std::string needle = query;
  std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);

  std::vector<market::MarketInfo> out;
  for (auto& m : markets) {
    std::string haystack = m.question + " " + m.slug;
    std::transform(haystack.begin(), haystack.end(), haystack.begin(), ::tolower);
    if (needle.empty() || haystack.find(needle) != std::string::npos) {
      out.push_back(std::move(m));
      if (static_cast<int>(out.size()) >= limit) break;
    }
  }
  return out;
}

std::vector<market::MarketInfo> PolymarketApi::active_markets(int limit) {
  const QueryParams params{{"active", "true"},
                           {"closed", "false"},
                           {"order", "volume24hr"},
                           {"ascending", "false"},
                           {"limit", std::to_string(limit)}};
  const auto value = http_.get_json(std::string(kGammaBase) + "/markets", params);
  if (!value) return {};
  return markets_from_markets(*value);
}

std::optional<RestBookSnapshot> PolymarketApi::book(const std::string& token_id) {
  const auto value = http_.get_json(std::string(kClobBase) + "/book", {{"token_id", token_id}});
  if (!value || !value->is_object()) return std::nullopt;
  const auto& o = value->get_object();

  RestBookSnapshot snap;
  snap.market = get_string(o, "market");
  snap.asset_id = get_string(o, "asset_id");
  snap.hash = get_string(o, "hash");
  snap.timestamp = parse_epoch_timestamp(get_string(o, "timestamp"));
  snap.bids = parse_levels(find(o, "bids"));
  snap.asks = parse_levels(find(o, "asks"));
  snap.raw_json = json::serialize(*value);
  return snap;
}

std::optional<std::string> PolymarketApi::tick_size(const std::string& token_id) {
  const auto value =
      http_.get_json(std::string(kClobBase) + "/tick-size", {{"token_id", token_id}});
  if (!value || !value->is_object()) return std::nullopt;
  auto s = get_string(value->get_object(), "minimum_tick_size");
  if (s.empty()) return std::nullopt;
  return s;
}

bool PolymarketApi::reachable(std::string* detail) {
  const auto response = http_.get(std::string(kClobBase) + "/", {}, 1);
  if (!response) {
    if (detail != nullptr) *detail = http_.last_error();
    return false;
  }
  if (detail != nullptr) *detail = "http " + std::to_string(response->status);
  return response->status < 500;
}

}  // namespace pmdata::net
