#include <boost/test/unit_test.hpp>

#include "book/book.h"

using namespace pmdata;
using namespace pmdata::book;
using pmdf::Side;

namespace {

std::vector<pmdf::BookLevel> levels(std::initializer_list<std::pair<const char*, const char*>> in) {
  std::vector<pmdf::BookLevel> out;
  for (auto [p, s] : in) out.push_back({p, s});
  return out;
}

}  // namespace

BOOST_AUTO_TEST_SUITE(book_suite)

BOOST_AUTO_TEST_CASE(snapshot_orders_levels_and_derives_bbo) {
  OrderBook b;
  b.apply_snapshot(levels({{"0.40", "100"}, {"0.42", "50"}, {"0.41", "75"}}),
                   levels({{"0.45", "200"}, {"0.43", "10"}, {"0.44", "20"}}));

  BOOST_REQUIRE(b.best_bid().has_value());
  BOOST_CHECK_EQUAL(b.best_bid()->str(), "0.42");
  BOOST_CHECK_EQUAL(b.best_bid_size()->str(), "50");
  BOOST_CHECK_EQUAL(b.best_ask()->str(), "0.43");
  BOOST_CHECK_EQUAL(b.best_ask_size()->str(), "10");
  BOOST_CHECK_EQUAL(b.spread()->str(), "0.01");
  BOOST_CHECK_EQUAL(b.midpoint()->str(), "0.425");
  BOOST_CHECK_EQUAL(b.level_count(), 6u);
}

BOOST_AUTO_TEST_CASE(zero_size_removes_a_level) {
  OrderBook b;
  b.apply_snapshot(levels({{"0.40", "100"}, {"0.42", "50"}}), levels({{"0.43", "10"}}));
  BOOST_CHECK(b.apply_level(Side::kBuy, "0.42", "0"));
  BOOST_CHECK_EQUAL(b.best_bid()->str(), "0.40");
  BOOST_CHECK(b.apply_level(Side::kSell, "0.43", "0"));
  BOOST_CHECK(!b.best_ask().has_value());
  BOOST_CHECK(!b.midpoint().has_value());
  BOOST_CHECK(!b.spread().has_value());
}

BOOST_AUTO_TEST_CASE(update_sets_absolute_level_size) {
  OrderBook b;
  b.apply_level(Side::kBuy, "0.40", "100");
  b.apply_level(Side::kBuy, "0.40", "250.5");
  BOOST_CHECK_EQUAL(b.best_bid_size()->str(), "250.5");
  BOOST_CHECK_EQUAL(b.level_count(), 1u);
}

BOOST_AUTO_TEST_CASE(rejects_inexact_values_without_corrupting_book) {
  OrderBook b;
  b.apply_level(Side::kBuy, "0.40", "100");
  BOOST_CHECK(!b.apply_level(Side::kBuy, "1e-2", "5"));
  BOOST_CHECK(!b.apply_level(Side::kBuy, "0.41", "abc"));
  BOOST_CHECK_EQUAL(b.level_count(), 1u);
  BOOST_CHECK_EQUAL(b.best_bid()->str(), "0.40");
}

BOOST_AUTO_TEST_CASE(depth_and_imbalance_are_exact) {
  OrderBook b;
  b.apply_snapshot(levels({{"0.40", "100"}, {"0.39", "50"}, {"0.38", "25"}}),
                   levels({{"0.41", "100"}, {"0.42", "75"}}));
  BOOST_CHECK_EQUAL(b.depth(Side::kBuy).str(), "175.000000");
  BOOST_CHECK_EQUAL(b.depth(Side::kSell).str(), "175.000000");
  BOOST_CHECK_EQUAL(b.depth(Side::kBuy, 2).str(), "150.000000");
  BOOST_REQUIRE(b.imbalance().has_value());
  BOOST_CHECK_EQUAL(b.imbalance()->str(), "0.000000");
  BOOST_CHECK_EQUAL(b.imbalance(1)->str(), "0.000000");

  OrderBook lopsided;
  lopsided.apply_snapshot(levels({{"0.40", "300"}}), levels({{"0.41", "100"}}));
  BOOST_CHECK_EQUAL(lopsided.imbalance()->str(), "0.500000");
}

BOOST_AUTO_TEST_CASE(state_digest_reflects_content_not_insertion_order) {
  OrderBook a;
  a.apply_level(Side::kBuy, "0.40", "100");
  a.apply_level(Side::kBuy, "0.41", "50");
  a.apply_level(Side::kSell, "0.42", "10");

  OrderBook b;
  b.apply_level(Side::kSell, "0.42", "10");
  b.apply_level(Side::kBuy, "0.41", "50");
  b.apply_level(Side::kBuy, "0.40", "100");

  BOOST_CHECK_EQUAL(a.state_digest(), b.state_digest());

  b.apply_level(Side::kBuy, "0.40", "101");
  BOOST_CHECK_NE(a.state_digest(), b.state_digest());
}

BOOST_AUTO_TEST_CASE(market_book_keeps_both_tokens_independent) {
  MarketBook mb;
  const auto yes = pmdf::id256_from_decimal("1234");
  const auto no = pmdf::id256_from_decimal("5678");
  mb.book_for(yes).apply_level(Side::kBuy, "0.40", "100");
  mb.book_for(no).apply_level(Side::kBuy, "0.59", "80");

  BOOST_REQUIRE(mb.find(yes) != nullptr);
  BOOST_REQUIRE(mb.find(no) != nullptr);
  BOOST_CHECK_EQUAL(mb.find(yes)->best_bid()->str(), "0.40");
  BOOST_CHECK_EQUAL(mb.find(no)->best_bid()->str(), "0.59");
  BOOST_CHECK(mb.find(pmdf::id256_from_decimal("999")) == nullptr);
}

BOOST_AUTO_TEST_SUITE_END()
