// Throughput measurements for the paths that matter under load.
//
// These are coarse regression guards, not a benchmark harness: they print real
// numbers and assert only that performance has not collapsed by an order of
// magnitude. Thresholds are deliberately loose so a loaded CI machine does not
// produce false failures.
#include <boost/test/unit_test.hpp>

#include <filesystem>

#include "book/book.h"
#include "feed/normalizer.h"
#include "pmdf/pmdf.h"
#include "replay/replay.h"

using namespace pmdata;

namespace {

double per_second(std::uint64_t count, std::int64_t elapsed_ns) {
  if (elapsed_ns <= 0) return 0.0;
  return static_cast<double>(count) * 1e9 / static_cast<double>(elapsed_ns);
}

void report(const char* what, std::uint64_t count, std::int64_t elapsed_ns) {
  BOOST_TEST_MESSAGE("  " << what << ": " << static_cast<std::uint64_t>(per_second(count, elapsed_ns))
                          << "/s (" << count << " in " << elapsed_ns / 1'000'000 << " ms)");
}

std::filesystem::path scratch() {
  auto p = std::filesystem::temp_directory_path() /
           ("pmdata-bench-" + std::to_string(::getpid()));
  std::filesystem::remove_all(p);
  std::filesystem::create_directories(p);
  return p;
}

}  // namespace

BOOST_AUTO_TEST_SUITE(bench_suite)

BOOST_AUTO_TEST_CASE(pmdf_serialisation_throughput) {
  const auto dir = scratch();
  const auto path = dir / "bench.pmdf";
  constexpr std::uint64_t kMessages = 200000;

  pmdf::Writer writer;
  BOOST_REQUIRE(writer.open(path, pmdf::FileKind::kEvents, "bench", "polymarket"));

  pmdf::Message m;
  m.header.type = pmdf::MessageType::kBookUpdate;
  m.header.market_id = 1;
  m.header.asset_id = pmdf::id256_from_decimal("12345678901234567890");
  m.header.source_timestamp_ns = 1786852500'000'000'000LL;
  m.header.source_precision = TsPrecision::kMilliseconds;
  {
    pmdf::PayloadWriter w;
    w.u8(0);
    w.str16("0.42");
    w.str16("1234.5");
    w.str16("0.42");
    w.str16("0.43");
    w.str16("0123456789abcdef0123456789abcdef");
    m.payload = w.take();
  }

  const std::int64_t write_start = mono_now_ns();
  for (std::uint64_t i = 0; i < kMessages; ++i) {
    m.header.capture_sequence = i + 1;
    m.header.market_sequence = i + 1;
    m.header.receive_wall_ns = m.header.source_timestamp_ns + 40'000'000LL;
    BOOST_REQUIRE(writer.write(m));
  }
  const auto info = writer.finalize();
  const std::int64_t write_ns = mono_now_ns() - write_start;
  BOOST_REQUIRE(info.has_value());
  report("pmdf write", kMessages, write_ns);
  BOOST_TEST_MESSAGE("  pmdf bytes/message: " << info->byte_count / kMessages);
  BOOST_CHECK_GT(per_second(kMessages, write_ns), 50000.0);

  const std::int64_t read_start = mono_now_ns();
  auto reader = pmdf::Reader::open(path);
  BOOST_REQUIRE(reader.has_value());
  std::uint64_t read = 0;
  pmdf::Message out;
  while (reader->next(&out)) ++read;
  const std::int64_t read_ns = mono_now_ns() - read_start;
  report("pmdf read", read, read_ns);
  BOOST_CHECK_EQUAL(read, kMessages);
  BOOST_CHECK_GT(per_second(read, read_ns), 100000.0);

  std::filesystem::remove_all(dir);
}

BOOST_AUTO_TEST_CASE(order_book_update_throughput) {
  book::OrderBook b;
  constexpr std::uint64_t kUpdates = 500000;

  // A realistic 100-level ladder churning on both sides.
  std::vector<std::string> prices;
  for (int i = 1; i <= 100; ++i) {
    prices.push_back("0." + std::string(i < 10 ? "0" : "") + std::to_string(i));
  }

  const std::int64_t start = mono_now_ns();
  for (std::uint64_t i = 0; i < kUpdates; ++i) {
    const auto& price = prices[i % prices.size()];
    const auto side = (i % 2 == 0) ? pmdf::Side::kBuy : pmdf::Side::kSell;
    b.apply_level(side, price, std::to_string(i % 997) + ".5");
  }
  const std::int64_t elapsed = mono_now_ns() - start;
  report("book updates", kUpdates, elapsed);
  BOOST_CHECK_GT(per_second(kUpdates, elapsed), 200000.0);

  // Derived state stays cheap to query.
  const std::int64_t bbo_start = mono_now_ns();
  constexpr std::uint64_t kQueries = 200000;
  for (std::uint64_t i = 0; i < kQueries; ++i) {
    (void)b.best_bid();
    (void)b.best_ask();
    (void)b.midpoint();
  }
  const std::int64_t bbo_elapsed = mono_now_ns() - bbo_start;
  report("bbo+midpoint queries", kQueries, bbo_elapsed);
  BOOST_CHECK_GT(per_second(kQueries, bbo_elapsed), 200000.0);
}

BOOST_AUTO_TEST_CASE(normalisation_throughput) {
  feed::MarketIdentity identity;
  identity.market_id = 1;
  feed::Normalizer n(identity);

  const std::string payload =
      R"({"event_type":"price_change","market":"0xabc","timestamp":"1786849307175",)"
      R"("price_changes":[{"asset_id":"12345678901234567890","price":"0.39","size":"146.43",)"
      R"("side":"BUY","hash":"b443fd81","best_bid":"0.39","best_ask":"0.40"},)"
      R"({"asset_id":"98765432109876543210","price":"0.61","size":"146.43","side":"SELL",)"
      R"("hash":"3903fb66","best_bid":"0.60","best_ask":"0.61"}]})";

  constexpr std::uint64_t kFrames = 100000;
  std::vector<pmdf::Message> messages;
  messages.reserve(4);

  feed::RawFrame frame;
  frame.payload = payload;
  frame.receive_wall_ns = 1786849307275'000'000LL;
  frame.receive_mono_ns = 1;
  frame.connection_id = 1;

  const std::int64_t start = mono_now_ns();
  for (std::uint64_t i = 0; i < kFrames; ++i) {
    messages.clear();
    n.decode(frame, &messages);
  }
  const std::int64_t elapsed = mono_now_ns() - start;
  report("frames decoded", kFrames, elapsed);
  report("events produced", n.stats().messages, elapsed);
  BOOST_CHECK_EQUAL(n.stats().messages, kFrames * 2);
  // A busy Polymarket market runs a few hundred frames a second; anything above
  // a few thousand leaves ample headroom.
  BOOST_CHECK_GT(per_second(kFrames, elapsed), 5000.0);
}

BOOST_AUTO_TEST_CASE(replay_throughput) {
  const auto dir = scratch();
  const auto path = dir / "replay.pmdf";
  constexpr std::uint64_t kMessages = 100000;

  {
    pmdf::Writer writer;
    BOOST_REQUIRE(writer.open(path, pmdf::FileKind::kEvents, "bench", "polymarket"));
    for (std::uint64_t i = 0; i < kMessages; ++i) {
      pmdf::Message m;
      m.header.type = pmdf::MessageType::kBookUpdate;
      m.header.capture_sequence = i + 1;
      m.header.market_sequence = i + 1;
      m.header.source_timestamp_ns = 1786852500'000'000'000LL + static_cast<std::int64_t>(i);
      m.header.source_precision = TsPrecision::kMilliseconds;
      m.header.receive_wall_ns = m.header.source_timestamp_ns;
      m.header.asset_id = pmdf::id256_from_decimal("77");
      pmdf::PayloadWriter w;
      w.u8(0);
      w.str16("0.42");
      w.str16("10");
      w.str16("0.42");
      w.str16("0.43");
      w.str16("h");
      m.payload = w.take();
      BOOST_REQUIRE(writer.write(m));
    }
    BOOST_REQUIRE(writer.finalize().has_value());
  }

  std::string error;
  replay::Options options;
  options.speed = 0.0;  // max
  const std::int64_t start = mono_now_ns();
  auto feed = replay::ReplayFeed::open(path, options, &error);
  BOOST_REQUIRE_MESSAGE(feed.has_value(), error);
  pmdf::Message m;
  std::uint64_t seen = 0;
  while (feed->next(&m)) ++seen;
  const std::int64_t elapsed = mono_now_ns() - start;

  report("replay (with book)", seen, elapsed);
  BOOST_CHECK_EQUAL(seen, kMessages);
  BOOST_CHECK_GT(per_second(seen, elapsed), 50000.0);

  std::filesystem::remove_all(dir);
}

BOOST_AUTO_TEST_CASE(receive_timestamp_cost) {
  // The ingest path takes two clock readings per frame; they must be vDSO
  // cheap, not syscalls.
  constexpr std::uint64_t kReads = 200000;
  const std::int64_t start = mono_now_ns();
  std::int64_t sink = 0;
  for (std::uint64_t i = 0; i < kReads; ++i) {
    sink += wall_now_ns();
    sink += mono_now_ns();
  }
  const std::int64_t elapsed = mono_now_ns() - start;
  BOOST_CHECK_NE(sink, 0);
  const std::int64_t per_pair_ns = elapsed / static_cast<std::int64_t>(kReads);
  BOOST_TEST_MESSAGE("  timestamp pair cost: " << per_pair_ns << " ns");
  BOOST_CHECK_LT(per_pair_ns, 2000);
}

BOOST_AUTO_TEST_SUITE_END()
