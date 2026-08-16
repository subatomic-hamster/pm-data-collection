#include <boost/test/unit_test.hpp>

#include "core/config.h"
#include "market/resolver.h"

using namespace pmdata;
using namespace pmdata::market;

namespace {

constexpr std::int64_t kSec = 1'000'000'000LL;

MarketInfo market_at(std::uint64_t id, std::int64_t start_ns, std::int64_t end_ns) {
  MarketInfo m;
  m.market_id = id;
  m.slug = "btc-updown-5m-" + std::to_string(start_ns / kSec);
  m.start_ns = start_ns;
  m.end_ns = end_ns;
  m.start_iso = format_iso8601(start_ns, TsPrecision::kSeconds);
  m.end_iso = format_iso8601(end_ns, TsPrecision::kSeconds);
  m.token_ids = {"1", "2"};
  m.active = true;
  return m;
}

}  // namespace

BOOST_AUTO_TEST_SUITE(resolver_suite)

BOOST_AUTO_TEST_CASE(symbol_grammar_maps_onto_series_slugs) {
  const auto btc5m = derive_family("BTC5M");
  BOOST_REQUIRE(btc5m.has_value());
  BOOST_CHECK_EQUAL(btc5m->series_slug, "btc-up-or-down-5m");
  BOOST_CHECK_EQUAL(btc5m->period_ns, 300 * kSec);

  BOOST_CHECK_EQUAL(derive_family("eth15m")->series_slug, "eth-up-or-down-15m");
  BOOST_CHECK_EQUAL(derive_family("SOL1H")->series_slug, "sol-up-or-down-hourly");
  BOOST_CHECK_EQUAL(derive_family("BTC1D")->series_slug, "btc-up-or-down-daily");
  // Symbols the collector has never seen still resolve, which is the point.
  BOOST_CHECK_EQUAL(derive_family("ADA5M")->series_slug, "ada-up-or-down-5m");
  BOOST_CHECK_EQUAL(derive_family("DOGE15M")->series_slug, "doge-up-or-down-15m");
}

BOOST_AUTO_TEST_CASE(rejects_symbols_with_no_known_cadence) {
  BOOST_CHECK(!derive_family("BTC").has_value());
  BOOST_CHECK(!derive_family("BTC7M").has_value());  // no such series
  BOOST_CHECK(!derive_family("5M").has_value());
  BOOST_CHECK(!derive_family("").has_value());
  BOOST_CHECK(!derive_family("BTC5X").has_value());
}

BOOST_AUTO_TEST_CASE(registry_prefers_registered_specs_then_derives) {
  auto registry = FamilyRegistry::with_defaults();
  BOOST_CHECK_GT(registry.registered().size(), 10u);
  BOOST_CHECK_EQUAL(registry.find("btc5m")->symbol, "BTC5M");

  FamilySpec custom;
  custom.symbol = "MYPAIR";
  custom.series_slug = "my-custom-series";
  registry.add(custom);
  BOOST_CHECK_EQUAL(registry.find("mypair")->series_slug, "my-custom-series");

  // Overriding a built-in replaces it rather than duplicating.
  FamilySpec override_btc;
  override_btc.symbol = "BTC5M";
  override_btc.series_slug = "elsewhere";
  const std::size_t before = registry.registered().size();
  registry.add(override_btc);
  BOOST_CHECK_EQUAL(registry.registered().size(), before);
  BOOST_CHECK_EQUAL(registry.find("BTC5M")->series_slug, "elsewhere");
}

BOOST_AUTO_TEST_CASE(schedule_picks_current_next_and_subsequent) {
  const std::int64_t now = 1'000'000 * kSec;
  const auto spec = *derive_family("BTC5M");

  std::vector<MarketInfo> markets = {
      market_at(3, now + 600 * kSec, now + 900 * kSec),  // deliberately unsorted
      market_at(1, now - 100 * kSec, now + 200 * kSec),
      market_at(9, now - 700 * kSec, now - 400 * kSec),  // already finished
      market_at(2, now + 200 * kSec, now + 600 * kSec),
  };

  const auto schedule = build_schedule(spec, markets, now);
  BOOST_REQUIRE(schedule.current.has_value());
  BOOST_CHECK_EQUAL(schedule.current->market_id, 1u);
  BOOST_CHECK_EQUAL(schedule.current->status, "OPEN");
  BOOST_REQUIRE(schedule.next.has_value());
  BOOST_CHECK_EQUAL(schedule.next->market_id, 2u);
  BOOST_CHECK_EQUAL(schedule.next->status, "UPCOMING");
  BOOST_REQUIRE(schedule.subsequent.has_value());
  BOOST_CHECK_EQUAL(schedule.subsequent->market_id, 3u);

  // The finished market is dropped, and every survivor is tagged.
  BOOST_CHECK_EQUAL(schedule.upcoming.size(), 3u);
  for (const auto& m : schedule.upcoming) {
    BOOST_CHECK_EQUAL(m.symbol, "BTC5M");
    BOOST_CHECK_EQUAL(m.series_slug, "btc-up-or-down-5m");
  }
}

BOOST_AUTO_TEST_CASE(prewarm_window_selects_the_next_market_early) {
  const std::int64_t now = 1'000'000 * kSec;
  const auto spec = *derive_family("BTC5M");
  const std::int64_t prewarm = 15 * kSec;

  // Current market ends in 10s; the next opens then.
  auto schedule = build_schedule(spec,
                                 {market_at(1, now - 290 * kSec, now + 10 * kSec),
                                  market_at(2, now + 10 * kSec, now + 310 * kSec)},
                                 now);

  const auto within_prewarm = [&](const MarketInfo& m) {
    return m.start_ns != kNoTimestamp && m.start_ns - now <= prewarm;
  };
  BOOST_CHECK(within_prewarm(*schedule.current));
  BOOST_CHECK_MESSAGE(within_prewarm(*schedule.next),
                      "next market must be startable before the current one ends");

  // With a 5s pre-warm it is still too early for the next market.
  BOOST_CHECK(schedule.next->start_ns - now > 5 * kSec);
}

BOOST_AUTO_TEST_CASE(status_derivation_follows_upstream_flags) {
  const std::int64_t now = 1'000'000 * kSec;
  auto m = market_at(1, now + 10 * kSec, now + 310 * kSec);
  BOOST_CHECK_EQUAL(derive_status(m, now), "UPCOMING");
  BOOST_CHECK_EQUAL(derive_status(m, now + 20 * kSec), "OPEN");
  BOOST_CHECK_EQUAL(derive_status(m, now + 400 * kSec), "ENDED");
  m.closed = true;
  BOOST_CHECK_EQUAL(derive_status(m, now + 20 * kSec), "CLOSED");
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(config_suite)

BOOST_AUTO_TEST_CASE(parses_the_documented_configuration_shape) {
  const std::string text = R"(# pmdata configuration
collector:
  output_directory: ./data
  prewarm: 15s
  snapshot_interval: 30s
  graceful_shutdown: true
  store_raw: false

markets:
  - BTC5M
  - ETH5M   # inline comment
  - SOL15M

storage:
  canonical: pmdf
  index: sqlite

market_families:
  XRP5M: xrp-up-or-down-5m
)";

  std::string error;
  auto config = ConfigFile::parse(text, &error);
  BOOST_REQUIRE_MESSAGE(config.has_value(), error);

  BOOST_CHECK_EQUAL(*config->get_string("collector.output_directory"), "./data");
  BOOST_CHECK_EQUAL(*config->get_duration_ns("collector.prewarm"), 15 * kSec);
  BOOST_CHECK_EQUAL(*config->get_duration_ns("collector.snapshot_interval"), 30 * kSec);
  BOOST_CHECK_EQUAL(*config->get_bool("collector.graceful_shutdown"), true);
  BOOST_CHECK_EQUAL(*config->get_bool("collector.store_raw"), false);
  BOOST_CHECK_EQUAL(*config->get_string("storage.index"), "sqlite");

  const auto markets = config->get_list("markets");
  BOOST_REQUIRE_EQUAL(markets.size(), 3u);
  BOOST_CHECK_EQUAL(markets[0], "BTC5M");
  BOOST_CHECK_EQUAL(markets[1], "ETH5M");
  BOOST_CHECK_EQUAL(markets[2], "SOL15M");

  const auto families = config->child_keys("market_families");
  BOOST_REQUIRE_EQUAL(families.size(), 1u);
  BOOST_CHECK_EQUAL(families[0], "XRP5M");
  BOOST_CHECK_EQUAL(*config->get_string("market_families.XRP5M"), "xrp-up-or-down-5m");
}

BOOST_AUTO_TEST_CASE(missing_keys_are_absent_not_defaulted) {
  auto config = ConfigFile::parse("collector:\n  prewarm: 5s\n", nullptr);
  BOOST_REQUIRE(config.has_value());
  BOOST_CHECK(!config->get_string("collector.output_directory").has_value());
  BOOST_CHECK(!config->get_bool("collector.store_raw").has_value());
  BOOST_CHECK(config->get_list("markets").empty());
}

BOOST_AUTO_TEST_CASE(rejects_malformed_input) {
  std::string error;
  BOOST_CHECK(!ConfigFile::parse("collector\n  prewarm: 5s\n", &error).has_value());
  BOOST_CHECK(!error.empty());
  BOOST_CHECK(!ConfigFile::parse("- orphaned list item\n", &error).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
