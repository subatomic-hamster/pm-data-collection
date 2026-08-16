#include <boost/json.hpp>
#include <cstdio>

#include "cli/commands.h"
#include "cli/common.h"
#include "market/resolver.h"
#include "net/http.h"
#include "net/polymarket.h"
#include "pmdata/version.h"

namespace pmdata::cli {
namespace {

namespace json = boost::json;

json::object market_json(const market::MarketInfo& m) {
  json::object o;
  o["market_id"] = m.market_id;
  o["condition_id"] = m.condition_id;
  o["slug"] = m.slug;
  o["question"] = m.question;
  o["symbol"] = m.symbol;
  o["series_slug"] = m.series_slug;
  o["start_time"] = m.start_iso;
  o["end_time"] = m.end_iso;
  o["status"] = m.status;
  o["tick_size"] = m.tick_size;
  o["accepting_orders"] = m.accepting_orders;
  o["enable_order_book"] = m.enable_order_book;
  json::array tokens;
  for (const auto& t : m.token_ids) tokens.push_back(json::string(t));
  o["token_ids"] = tokens;
  json::array outcomes;
  for (const auto& t : m.outcomes) outcomes.push_back(json::string(t));
  o["outcomes"] = outcomes;
  return o;
}

void print_market(const market::MarketInfo& m, const char* label) {
  std::printf("%s\n", label);
  std::printf("  Market ID:  %llu\n", static_cast<unsigned long long>(m.market_id));
  std::printf("  Slug:       %s\n", m.slug.c_str());
  std::printf("  Question:   %s\n", m.question.c_str());
  std::printf("  Condition:  %s\n", m.condition_id.c_str());
  for (std::size_t i = 0; i < m.token_ids.size(); ++i) {
    std::printf("  Token[%zu]:   %s%s\n", i, m.token_ids[i].c_str(),
                i < m.outcomes.size() ? ("  (" + m.outcomes[i] + ")").c_str() : "");
  }
  std::printf("  Start:      %s\n", m.start_iso.c_str());
  std::printf("  End:        %s\n", m.end_iso.c_str());
  std::printf("  Status:     %s\n", m.status.c_str());
  std::printf("  Tick size:  %s\n", m.tick_size.c_str());
  std::printf("\n");
}

}  // namespace

int cmd_markets(const Args& args) {
  po::options_description options("markets options");
  options.add_options()
      ("query", po::value<std::vector<std::string>>(), "subcommand: 'search <text>'")
      ("market,m", po::value<std::vector<std::string>>()->composing(),
       "show the schedule for a market family symbol")
      ("limit", po::value<int>()->default_value(20), "maximum markets to list")
      ("json", po::bool_switch(), "machine-readable output");
  options.add(common_options());

  po::positional_options_description positional;
  positional.add("query", -1);

  po::variables_map vm;
  int exit_code = 0;
  if (!parse_args(args, options, positional,
                  "Usage: pmdata markets [--market SYMBOL] | pmdata markets search <text>", &vm,
                  &exit_code)) {
    return exit_code;
  }
  std::optional<ConfigFile> config;
  if (!apply_common(vm, &config)) return 2;

  net::HttpClient http("pmdata/" + std::string(kCollectorVersion));
  net::PolymarketApi api(http);
  market::Resolver resolver(api, market::FamilyRegistry::with_defaults());
  const bool as_json = vm["json"].as<bool>();
  const int limit = vm["limit"].as<int>();

  std::vector<std::string> query;
  if (vm.count("query") != 0) query = vm["query"].as<std::vector<std::string>>();

  // pmdata markets search <text>
  if (!query.empty() && query[0] == "search") {
    std::string text;
    for (std::size_t i = 1; i < query.size(); ++i) {
      if (i > 1) text += " ";
      text += query[i];
    }
    const auto markets = api.search_markets(text, limit);
    if (as_json) {
      json::array out;
      for (const auto& m : markets) out.push_back(market_json(m));
      std::printf("%s\n", json::serialize(out).c_str());
      return markets.empty() ? 1 : 0;
    }
    if (markets.empty()) {
      std::printf("No markets matched '%s'.\n", text.c_str());
      return 1;
    }
    for (const auto& m : markets) print_market(m, "Market");
    return 0;
  }

  const std::int64_t now = wall_now_ns();

  std::vector<std::string> symbols;
  if (vm.count("market") != 0) symbols = vm["market"].as<std::vector<std::string>>();

  if (!symbols.empty()) {
    json::array out;
    int failures = 0;
    for (const auto& symbol : symbols) {
      auto schedule = resolver.resolve_family(symbol, now);
      if (!schedule) {
        ++failures;
        if (!as_json) std::printf("%s: could not resolve\n\n", symbol.c_str());
        continue;
      }
      if (as_json) {
        json::object o;
        o["symbol"] = schedule->spec.symbol;
        o["series_slug"] = schedule->spec.series_slug;
        json::array upcoming;
        for (const auto& m : schedule->upcoming) upcoming.push_back(market_json(m));
        o["upcoming"] = upcoming;
        out.push_back(o);
        continue;
      }
      std::printf("%s  (series %s)\n\n", schedule->spec.symbol.c_str(),
                  schedule->spec.series_slug.c_str());
      if (schedule->current) print_market(*schedule->current, "Current market");
      if (schedule->next) print_market(*schedule->next, "Next market");
      if (schedule->subsequent) print_market(*schedule->subsequent, "Subsequent market");
    }
    if (as_json) std::printf("%s\n", json::serialize(out).c_str());
    return failures == static_cast<int>(symbols.size()) ? 1 : 0;
  }

  // Default: the registered families and their current market.
  if (as_json) {
    json::array out;
    for (const auto& spec : resolver.registry().registered()) {
      json::object o;
      o["symbol"] = spec.symbol;
      o["series_slug"] = spec.series_slug;
      o["period_ns"] = spec.period_ns;
      o["description"] = spec.description;
      out.push_back(o);
    }
    std::printf("%s\n", json::serialize(out).c_str());
    return 0;
  }

  std::printf("Known market families\n---------------------\n");
  for (const auto& spec : resolver.registry().registered()) {
    std::printf("  %-8s %-26s %s\n", spec.symbol.c_str(), spec.series_slug.c_str(),
                spec.description.c_str());
  }
  std::printf(
      "\nAny <ASSET><N><M|H|D> symbol resolves dynamically, e.g. ADA5M -> "
      "ada-up-or-down-5m.\nUse 'pmdata markets --market BTC5M' for the live schedule.\n");
  return 0;
}

}  // namespace pmdata::cli
