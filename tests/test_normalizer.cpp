#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "feed/normalizer.h"

using namespace pmdata;
using namespace pmdata::feed;

namespace {

// Frames recorded verbatim from a live Polymarket capture. Tests never touch
// the network.
std::vector<std::string> load_fixture_frames() {
  std::ifstream in(std::string(PMDATA_FIXTURE_DIR) + "/market_frames.json");
  BOOST_REQUIRE_MESSAGE(in.good(), "fixture file missing");
  std::stringstream buffer;
  buffer << in.rdbuf();

  boost::system::error_code ec;
  auto value = boost::json::parse(buffer.str(), ec);
  BOOST_REQUIRE(!ec);
  std::vector<std::string> frames;
  for (const auto& f : value.at("frames").as_array()) {
    frames.emplace_back(f.as_string());
  }
  return frames;
}

MarketIdentity identity() {
  MarketIdentity id;
  id.market_id = 3596010;
  id.condition_id = pmdf::id256_from_hex("0xabc123");
  id.slug = "sol-updown-5m-1786852500";
  return id;
}

RawFrame frame_of(std::string payload, std::int64_t wall = 1786852500'000'000'000LL) {
  RawFrame f;
  f.payload = std::move(payload);
  f.receive_wall_ns = wall;
  f.receive_mono_ns = 42'000'000'000LL;
  f.connection_id = 1;
  return f;
}

std::size_t count_of(const std::vector<pmdf::Message>& messages, pmdf::MessageType type) {
  std::size_t n = 0;
  for (const auto& m : messages) {
    if (m.header.type == type) ++n;
  }
  return n;
}

}  // namespace

BOOST_AUTO_TEST_SUITE(normalizer_suite)

BOOST_AUTO_TEST_CASE(decodes_every_recorded_frame_type) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  for (const auto& payload : load_fixture_frames()) {
    n.decode(frame_of(payload), &messages);
  }

  BOOST_CHECK_GT(count_of(messages, pmdf::MessageType::kBookSnapshot), 0u);
  BOOST_CHECK_GT(count_of(messages, pmdf::MessageType::kBookUpdate), 0u);
  BOOST_CHECK_EQUAL(count_of(messages, pmdf::MessageType::kTrade), 1u);
  BOOST_CHECK_EQUAL(count_of(messages, pmdf::MessageType::kBbo), 1u);
  // Nothing recorded should fall through to UNKNOWN.
  BOOST_CHECK_EQUAL(count_of(messages, pmdf::MessageType::kUnknownRawEvent), 0u);
  BOOST_CHECK_EQUAL(n.stats().undecodable_frames, 0u);

  // market_sequence is dense and strictly increasing.
  for (std::size_t i = 0; i < messages.size(); ++i) {
    BOOST_CHECK_EQUAL(messages[i].header.market_sequence, i + 1);
  }
}

BOOST_AUTO_TEST_CASE(preserves_source_timestamp_precision_and_price_text) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  n.decode(frame_of(R"({"event_type":"last_trade_price","market":"0xabc",)"
                    R"("asset_id":"1234","price":"0.43","size":"4.651161",)"
                    R"("fee_rate_bps":"0","side":"BUY","timestamp":"1786849307558",)"
                    R"("transaction_hash":"0xdead"})"),
           &messages);

  BOOST_REQUIRE_EQUAL(messages.size(), 1u);
  const auto& m = messages[0];
  BOOST_CHECK(m.header.type == pmdf::MessageType::kTrade);
  BOOST_CHECK(m.header.source_precision == TsPrecision::kMilliseconds);
  BOOST_CHECK_EQUAL(m.header.source_timestamp_ns, 1786849307558LL * 1'000'000LL);
  BOOST_CHECK_EQUAL(m.header.receive_wall_ns, 1786852500'000'000'000LL);
  BOOST_CHECK_EQUAL(pmdf::id256_to_decimal(m.header.asset_id), "1234");

  pmdf::TradePayload p;
  BOOST_REQUIRE(pmdf::decode(m, &p));
  BOOST_CHECK_EQUAL(p.price, "0.43");       // exact upstream text, not a float
  BOOST_CHECK_EQUAL(p.size, "4.651161");
  BOOST_CHECK(p.side == pmdf::Side::kBuy);
}

BOOST_AUTO_TEST_CASE(unknown_event_types_are_preserved_not_dropped) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  const std::string payload =
      R"({"event_type":"some_future_event","market":"0xabc","timestamp":"1786849307558",)"
      R"("novel_field":{"a":1,"b":[2,3]}})";
  n.decode(frame_of(payload), &messages);

  BOOST_REQUIRE_EQUAL(messages.size(), 1u);
  BOOST_CHECK(messages[0].header.type == pmdf::MessageType::kUnknownRawEvent);
  pmdf::UnknownRawPayload p;
  BOOST_REQUIRE(pmdf::decode(messages[0], &p));
  BOOST_CHECK_EQUAL(p.event_type, "some_future_event");
  BOOST_CHECK(p.raw.find("novel_field") != std::string::npos);
  BOOST_CHECK_EQUAL(n.stats().unknown_event_types.at("some_future_event"), 1u);
}

BOOST_AUTO_TEST_CASE(undecodable_frames_are_preserved_verbatim) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  n.decode(frame_of("this is not json at all"), &messages);

  BOOST_REQUIRE_EQUAL(messages.size(), 1u);
  BOOST_CHECK(messages[0].header.type == pmdf::MessageType::kUnknownRawEvent);
  pmdf::UnknownRawPayload p;
  BOOST_REQUIRE(pmdf::decode(messages[0], &p));
  BOOST_CHECK_EQUAL(p.raw, "this is not json at all");
  BOOST_CHECK_EQUAL(n.stats().undecodable_frames, 1u);
}

BOOST_AUTO_TEST_CASE(book_is_rebuilt_from_snapshot_and_updates) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  n.decode(frame_of(R"({"event_type":"book","market":"0xabc","asset_id":"77",)"
                    R"("timestamp":"1786849307175","hash":"h1",)"
                    R"("bids":[{"price":"0.40","size":"100"},{"price":"0.41","size":"50"}],)"
                    R"("asks":[{"price":"0.43","size":"10"}]})"),
           &messages);

  const auto asset = pmdf::id256_from_decimal("77");
  const auto* b = n.books().find(asset);
  BOOST_REQUIRE(b != nullptr);
  BOOST_CHECK_EQUAL(b->best_bid()->str(), "0.41");
  BOOST_CHECK_EQUAL(b->best_ask()->str(), "0.43");

  // Absolute level set, then removal.
  n.decode(frame_of(R"({"event_type":"price_change","market":"0xabc","timestamp":"1786849307200",)"
                    R"("price_changes":[{"asset_id":"77","price":"0.42","size":"25","side":"BUY",)"
                    R"("hash":"h2","best_bid":"0.42","best_ask":"0.43"}]})"),
           &messages);
  BOOST_CHECK_EQUAL(b->best_bid()->str(), "0.42");
  BOOST_CHECK_EQUAL(b->midpoint()->str(), "0.425");

  n.decode(frame_of(R"({"event_type":"price_change","market":"0xabc","timestamp":"1786849307300",)"
                    R"("price_changes":[{"asset_id":"77","price":"0.42","size":"0","side":"BUY",)"
                    R"("hash":"h3","best_bid":"0.41","best_ask":"0.43"}]})"),
           &messages);
  BOOST_CHECK_EQUAL(b->best_bid()->str(), "0.41");

  // The removal is flagged in the event stream, not inferred by the reader.
  const auto& last = messages.back();
  BOOST_CHECK(last.header.flags & pmdf::flags::kLevelRemoved);
}

BOOST_AUTO_TEST_CASE(sustained_bbo_divergence_raises_a_gap) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  n.decode(frame_of(R"({"event_type":"book","market":"0xabc","asset_id":"77",)"
                    R"("timestamp":"1786849307175","hash":"h1",)"
                    R"("bids":[{"price":"0.40","size":"100"}],)"
                    R"("asks":[{"price":"0.43","size":"10"}]})"),
           &messages);
  BOOST_CHECK(n.take_pending_gaps().empty());

  // The venue insists the best bid is 0.45 while our book says 0.40.
  const std::string diverging =
      R"({"event_type":"price_change","market":"0xabc","timestamp":"1786849307200",)"
      R"("price_changes":[{"asset_id":"77","price":"0.39","size":"5","side":"BUY",)"
      R"("hash":"h2","best_bid":"0.45","best_ask":"0.43"}]})";

  n.decode(frame_of(diverging), &messages);
  BOOST_CHECK_MESSAGE(n.take_pending_gaps().empty(), "one disagreement is not a gap");
  n.decode(frame_of(diverging), &messages);
  BOOST_CHECK(n.take_pending_gaps().empty());

  n.decode(frame_of(diverging), &messages);
  const auto gaps = n.take_pending_gaps();
  BOOST_REQUIRE_EQUAL(gaps.size(), 1u);
  BOOST_CHECK(gaps[0].reason == GapReason::kBboDivergence);
  BOOST_CHECK(gaps[0].detail_json.find("0.45") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(reconciliation_replays_deltas_over_a_stale_snapshot) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  const auto asset = pmdf::id256_from_decimal("77");

  n.decode(frame_of(R"({"event_type":"book","market":"0xabc","asset_id":"77",)"
                    R"("timestamp":"1786849307000","hash":"h1",)"
                    R"("bids":[{"price":"0.40","size":"100"}],)"
                    R"("asks":[{"price":"0.43","size":"10"}]})"),
           &messages);

  // A snapshot is requested; the stream keeps moving while it is in flight.
  n.begin_reconciliation();
  n.decode(frame_of(R"({"event_type":"price_change","market":"0xabc","timestamp":"1786849308000",)"
                    R"("price_changes":[{"asset_id":"77","price":"0.42","size":"77","side":"BUY",)"
                    R"("hash":"h2","best_bid":"0.42","best_ask":"0.43"}]})"),
           &messages);

  // The snapshot that arrives is older than that update.
  std::vector<pmdf::BookLevel> bids{{"0.40", "100"}};
  std::vector<pmdf::BookLevel> asks{{"0.43", "10"}};
  auto snapshot = n.make_rest_snapshot(asset, bids, asks, "rest",
                                       parse_epoch_timestamp("1786849307500"), 0,
                                       /*apply_to_book=*/true);
  BOOST_CHECK(snapshot.header.flags & pmdf::flags::kSynthetic);
  BOOST_CHECK_EQUAL(n.last_replayed_updates(), 1u);
  n.end_reconciliation();

  // Without the replay the book would have rewound to 0.40.
  const auto* b = n.books().find(asset);
  BOOST_REQUIRE(b != nullptr);
  BOOST_CHECK_EQUAL(b->best_bid()->str(), "0.42");
  BOOST_CHECK_EQUAL(b->best_bid_size()->str(), "77");
}

BOOST_AUTO_TEST_CASE(synthetic_messages_are_flagged_and_counted) {
  Normalizer n(identity());
  auto connection = n.make_connection(ConnectionEventKind::kConnected, 3, 0, "connected");
  auto gap = n.make_gap(GapReason::kConnectionLost, "continuous", "reconnected", "{}", 3);
  auto recovery = n.make_recovery(RecoveryKind::kCompleted, "done", 3);

  for (const auto* m : {&connection, &gap, &recovery}) {
    BOOST_CHECK(m->header.flags & pmdf::flags::kSynthetic);
    BOOST_CHECK_EQUAL(m->header.source_timestamp_ns, kNoTimestamp);
    BOOST_CHECK(m->header.flags & pmdf::flags::kSourceTimestampAbsent ||
                m->header.source_timestamp_ns == kNoTimestamp);
  }
  BOOST_CHECK_EQUAL(n.stats().gaps, 1u);

  pmdf::GapPayload p;
  BOOST_REQUIRE(pmdf::decode(gap, &p));
  BOOST_CHECK_EQUAL(p.expected, "continuous");
  BOOST_CHECK(static_cast<GapReason>(p.reason) == GapReason::kConnectionLost);
}

BOOST_AUTO_TEST_CASE(batched_frames_decode_every_event) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  n.decode(frame_of(R"([{"event_type":"best_bid_ask","market":"0xabc","asset_id":"1",)"
                    R"("best_bid":"0.4","best_ask":"0.5","spread":"0.1","timestamp":"1786849307175"},)"
                    R"({"event_type":"best_bid_ask","market":"0xabc","asset_id":"2",)"
                    R"("best_bid":"0.5","best_ask":"0.6","spread":"0.1","timestamp":"1786849307175"}])"),
           &messages);
  BOOST_CHECK_EQUAL(messages.size(), 2u);
  BOOST_CHECK_EQUAL(pmdf::id256_to_decimal(messages[0].header.asset_id), "1");
  BOOST_CHECK_EQUAL(pmdf::id256_to_decimal(messages[1].header.asset_id), "2");
  BOOST_CHECK_EQUAL(n.stats().frames, 1u);
}

BOOST_AUTO_TEST_CASE(latency_is_only_measured_when_both_clocks_exist) {
  Normalizer n(identity());
  std::vector<pmdf::Message> messages;
  n.decode(frame_of(R"({"event_type":"best_bid_ask","market":"0xabc","asset_id":"1",)"
                    R"("best_bid":"0.4","best_ask":"0.5","spread":"0.1","timestamp":"1786849307175"})",
                    1786849307275'000'000LL),
           &messages);
  BOOST_CHECK_EQUAL(n.stats().latency_samples, 1u);
  BOOST_CHECK_EQUAL(n.stats().latency_sum_ns, 100'000'000LL);

  // No upstream timestamp -> no latency sample invented.
  n.decode(frame_of(R"({"event_type":"best_bid_ask","market":"0xabc","asset_id":"1",)"
                    R"("best_bid":"0.4","best_ask":"0.5","spread":"0.1"})"),
           &messages);
  BOOST_CHECK_EQUAL(n.stats().latency_samples, 1u);
}

BOOST_AUTO_TEST_SUITE_END()
