#include <boost/test/unit_test.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "exporter/exporter.h"
#include "exporter/parquet.h"
#include "exporter/xlsx.h"
#include "replay/replay.h"
#include "store/capture.h"
#include "verify/verify.h"

using namespace pmdata;

namespace {

// A small synthetic capture: two assets, a snapshot, level updates, trades, a
// gap and a recovery. Written through the real Capture writer so the tests
// exercise the same path collection does.
std::filesystem::path build_capture(const std::filesystem::path& root) {
  market::MarketInfo market;
  market.market_id = 42;
  market.condition_id = "0x1234";
  market.slug = "test-market";
  market.question = "Will the test pass?";
  market.token_ids = {"111", "222"};
  market.outcomes = {"Yes", "No"};
  market.start_iso = "2026-08-16T00:00:00Z";
  market.end_iso = "2026-08-16T00:05:00Z";
  market.start_ns = parse_iso8601(market.start_iso).ns;
  market.end_ns = parse_iso8601(market.end_iso).ns;

  store::Capture capture;
  BOOST_REQUIRE(capture.open(root, market, "TEST5M", false));

  const std::int64_t base = market.start_ns;
  const auto asset = pmdf::id256_from_decimal("111");

  const auto stamp = [&](pmdf::Message* m, std::int64_t offset_ms) {
    m->header.market_id = 42;
    m->header.asset_id = asset;
    m->header.source_timestamp_ns = base + offset_ms * 1'000'000LL;
    m->header.source_precision = TsPrecision::kMilliseconds;
    m->header.receive_wall_ns = m->header.source_timestamp_ns + 40'000'000LL;
    m->header.receive_mono_ns = offset_ms * 1'000'000LL;
    m->header.market_sequence = m->header.capture_sequence;
  };

  {  // opening snapshot
    pmdf::Message m;
    m.header.type = pmdf::MessageType::kBookSnapshot;
    pmdf::PayloadWriter w;
    w.str16("h0");
    w.u32(2);
    w.str16("0.40");
    w.str16("100");
    w.str16("0.39");
    w.str16("250");
    w.u32(2);
    w.str16("0.43");
    w.str16("10");
    w.str16("0.44");
    w.str16("60");
    m.payload = w.take();
    stamp(&m, 0);
    capture.write(m);
  }

  for (int i = 1; i <= 20; ++i) {  // level updates
    pmdf::Message m;
    m.header.type = pmdf::MessageType::kBookUpdate;
    pmdf::PayloadWriter w;
    w.u8(static_cast<std::uint8_t>(i % 2 == 0 ? pmdf::Side::kBuy : pmdf::Side::kSell));
    w.str16(i % 2 == 0 ? "0.41" : "0.42");
    w.str16(std::to_string(i) + ".5");
    w.str16("0.41");
    w.str16("0.42");
    w.str16("h" + std::to_string(i));
    m.payload = w.take();
    stamp(&m, i * 1000);
    capture.write(m);
  }

  for (int i = 0; i < 4; ++i) {  // trades
    pmdf::Message m;
    m.header.type = pmdf::MessageType::kTrade;
    pmdf::PayloadWriter w;
    w.u8(static_cast<std::uint8_t>(pmdf::Side::kBuy));
    w.str16(i == 0 ? "0.41" : (i == 1 ? "0.45" : "0.38"));
    w.str16("10.5");
    w.str16("0");
    w.str16("0xtx" + std::to_string(i));
    m.payload = w.take();
    stamp(&m, 5000 + i * 20000);
    capture.write(m);
  }

  {  // gap + recovery diagnostics
    pmdf::Message gap;
    gap.header.type = pmdf::MessageType::kGap;
    gap.header.flags = pmdf::flags::kSynthetic;
    pmdf::PayloadWriter w;
    w.u8(static_cast<std::uint8_t>(feed::GapReason::kConnectionLost));
    w.str16("continuous stream");
    w.str16("reconnected");
    w.str32("{}");
    gap.payload = w.take();
    stamp(&gap, 30000);
    capture.write(gap);

    pmdf::Message recovery;
    recovery.header.type = pmdf::MessageType::kRecovery;
    recovery.header.flags = pmdf::flags::kSynthetic;
    pmdf::PayloadWriter rw;
    rw.u8(1);
    rw.u32(0);
    rw.str32("{\"cause\":\"CONNECTION_LOST\"}");
    recovery.payload = rw.take();
    stamp(&recovery, 30500);
    capture.write(recovery);
  }

  BOOST_REQUIRE(capture.finalize(store::CaptureStatus::kComplete, nullptr));
  return capture.directory();
}

std::filesystem::path scratch(const char* name) {
  auto p = std::filesystem::temp_directory_path() /
           ("pmdata-" + std::string(name) + "-" + std::to_string(::getpid()));
  std::filesystem::remove_all(p);
  std::filesystem::create_directories(p);
  return p;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

}  // namespace

BOOST_AUTO_TEST_SUITE(export_replay_suite)

BOOST_AUTO_TEST_CASE(synthetic_capture_verifies_clean) {
  const auto root = scratch("export");
  const auto dir = build_capture(root);

  const auto report = verify::verify_capture(dir, {});
  for (const auto& issue : report.issues) {
    BOOST_CHECK_MESSAGE(issue.severity != verify::Severity::kError,
                        issue.check + ": " + issue.detail);
  }
  BOOST_CHECK(report.ok);
  BOOST_CHECK_EQUAL(report.message_count, 27u);
  BOOST_CHECK_EQUAL(report.trade_count, 4u);
  BOOST_CHECK_EQUAL(report.gap_count, 1u);
  BOOST_CHECK_EQUAL(report.book_update_count, 20u);
  BOOST_CHECK_EQUAL(report.latency_samples, 27u);
  BOOST_CHECK_EQUAL(report.latency_max_ns, 40'000'000LL);

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(views_expose_the_documented_columns) {
  const auto root = scratch("views");
  const auto dir = build_capture(root);
  std::string error;

  auto trades = exporter::build_view(exporter::View::kTrades, dir, {}, &error);
  BOOST_REQUIRE_MESSAGE(trades.has_value(), error);
  BOOST_CHECK_EQUAL(trades->row_count(), 4u);
  BOOST_CHECK_EQUAL(trades->columns()[9].name, "price");
  BOOST_CHECK_EQUAL(trades->columns()[9].strings[0], "0.41");  // exact text preserved

  auto bbo = exporter::build_view(exporter::View::kBbo, dir, {}, &error);
  BOOST_REQUIRE(bbo.has_value());
  BOOST_CHECK_GT(bbo->row_count(), 0u);
  const auto column_names = [&](const exporter::Table& t) {
    std::vector<std::string> names;
    for (const auto& c : t.columns()) names.push_back(c.name);
    return names;
  };
  const auto names = column_names(*bbo);
  for (const char* required : {"bid", "bid_size", "ask", "ask_size", "midpoint", "spread"}) {
    BOOST_CHECK_MESSAGE(std::find(names.begin(), names.end(), required) != names.end(), required);
  }

  auto book = exporter::build_view(exporter::View::kBook, dir, {}, &error);
  BOOST_REQUIRE(book.has_value());
  BOOST_CHECK_EQUAL(book->row_count(), 4u);  // 2 bids + 2 asks in the only snapshot

  exporter::ViewOptions options;
  options.candle_interval_ns = 30'000'000'000LL;
  auto candles = exporter::build_view(exporter::View::kCandles, dir, options, &error);
  BOOST_REQUIRE(candles.has_value());
  BOOST_CHECK_GT(candles->row_count(), 0u);
  // Trades land at +5s, +25s, +45s and +65s, so a 30s interval splits them
  // across three buckets.
  BOOST_REQUIRE_EQUAL(candles->row_count(), 3u);
  BOOST_CHECK_EQUAL(candles->columns()[3].strings[0], "0.41");  // open
  BOOST_CHECK_EQUAL(candles->columns()[4].strings[0], "0.45");  // high
  BOOST_CHECK_EQUAL(candles->columns()[5].strings[0], "0.41");  // low
  BOOST_CHECK_EQUAL(candles->columns()[6].strings[0], "0.45");  // close
  BOOST_CHECK_EQUAL(candles->columns()[9].ints[0], 2);          // trades
  BOOST_CHECK_EQUAL(candles->columns()[3].strings[1], "0.38");
  BOOST_CHECK_EQUAL(candles->columns()[7].strings[0], "21.000000");  // volume

  auto gaps = exporter::build_view(exporter::View::kGaps, dir, {}, &error);
  BOOST_REQUIRE(gaps.has_value());
  BOOST_CHECK_EQUAL(gaps->row_count(), 2u);  // the gap and its recovery

  auto analytics = exporter::build_view(exporter::View::kAnalytics, dir, options, &error);
  BOOST_REQUIRE(analytics.has_value());
  BOOST_CHECK_GT(analytics->row_count(), 0u);

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(sequence_and_time_filters_narrow_the_view) {
  const auto root = scratch("filters");
  const auto dir = build_capture(root);
  std::string error;

  exporter::ViewOptions options;
  options.from_sequence = 2;
  options.to_sequence = 6;
  auto events = exporter::build_view(exporter::View::kEvents, dir, options, &error);
  BOOST_REQUIRE(events.has_value());
  BOOST_CHECK_EQUAL(events->row_count(), 5u);

  exporter::ViewOptions by_time;
  by_time.from_ns = parse_iso8601("2026-08-16T00:00:05Z").ns;
  by_time.to_ns = parse_iso8601("2026-08-16T00:00:10Z").ns;
  auto window = exporter::build_view(exporter::View::kEvents, dir, by_time, &error);
  BOOST_REQUIRE(window.has_value());
  BOOST_CHECK_GT(window->row_count(), 0u);
  BOOST_CHECK_LT(window->row_count(), 27u);

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(text_formats_agree_with_each_other) {
  const auto root = scratch("formats");
  const auto dir = build_capture(root);
  std::string error;

  exporter::ExportRequest request;
  request.input = dir;
  request.views = {exporter::View::kTrades};
  request.output = root / "out";
  request.overwrite = true;

  for (auto format : {exporter::Format::kJson, exporter::Format::kJsonLines,
                      exporter::Format::kCsv, exporter::Format::kParquet}) {
    request.format = format;
    std::vector<std::filesystem::path> written;
    BOOST_REQUIRE_MESSAGE(exporter::run_export(request, &written, &error), error);
    BOOST_REQUIRE_EQUAL(written.size(), 1u);
    BOOST_CHECK(std::filesystem::exists(written[0]));
    BOOST_CHECK_GT(std::filesystem::file_size(written[0]), 0u);
  }

  const std::string csv = read_file(root / "out-trades.csv");
  BOOST_CHECK(csv.starts_with("source_timestamp,"));
  BOOST_CHECK_EQUAL(std::count(csv.begin(), csv.end(), '\n'), 5);  // header + 4 trades
  BOOST_CHECK(csv.find("0.41") != std::string::npos);

  const std::string jsonl = read_file(root / "out-trades.jsonl");
  BOOST_CHECK_EQUAL(std::count(jsonl.begin(), jsonl.end(), '\n'), 4);
  BOOST_CHECK(jsonl.find("\"price\":\"0.41\"") != std::string::npos);

  // Existing files are not clobbered unless asked.
  request.format = exporter::Format::kCsv;
  request.overwrite = false;
  std::vector<std::filesystem::path> written;
  BOOST_CHECK(!exporter::run_export(request, &written, &error));

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(binary_formats_are_written_for_external_validation) {
  // The bytes are checked by tests/check_exports.py (pyarrow + openpyxl); this
  // case produces them and asserts the container basics.
  const std::filesystem::path out = PMDATA_EXPORT_TEST_DIR;
  std::filesystem::create_directories(out);
  const auto root = scratch("binary");
  const auto dir = build_capture(root);
  std::string error;

  exporter::ExportRequest parquet;
  parquet.input = dir;
  parquet.views = {exporter::View::kTrades, exporter::View::kEvents, exporter::View::kBbo};
  parquet.format = exporter::Format::kParquet;
  parquet.output = out / "capture";
  parquet.overwrite = true;
  std::vector<std::filesystem::path> written;
  BOOST_REQUIRE_MESSAGE(exporter::run_export(parquet, &written, &error), error);
  BOOST_CHECK_EQUAL(written.size(), 3u);
  for (const auto& path : written) {
    const std::string bytes = read_file(path);
    BOOST_CHECK(bytes.starts_with("PAR1"));
    BOOST_CHECK(bytes.ends_with("PAR1"));
  }

  exporter::ExportRequest xlsx = parquet;
  xlsx.format = exporter::Format::kXlsx;
  xlsx.views = {exporter::View::kTrades, exporter::View::kCandles};
  written.clear();
  BOOST_REQUIRE_MESSAGE(exporter::run_export(xlsx, &written, &error), error);
  BOOST_REQUIRE_EQUAL(written.size(), 1u);
  BOOST_CHECK(read_file(written[0]).starts_with("PK\x03\x04"));

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(replay_is_deterministic_and_rebuilds_the_book) {
  const auto root = scratch("replay");
  const auto dir = build_capture(root);
  std::string error;

  const auto collect = [&](replay::Options options) {
    auto feed = replay::ReplayFeed::open(dir, options, &error);
    BOOST_REQUIRE_MESSAGE(feed.has_value(), error);
    std::vector<std::pair<std::int64_t, std::uint64_t>> order;
    pmdf::Message m;
    while (feed->next(&m)) {
      order.emplace_back(replay::event_time_ns(m.header), m.header.capture_sequence);
    }
    return std::make_pair(order, feed->stats());
  };

  replay::Options options;
  options.speed = 0.0;  // max
  const auto [first, stats] = collect(options);
  const auto [second, stats2] = collect(options);
  BOOST_CHECK(first == second);
  BOOST_CHECK_EQUAL(stats.messages, 27u);
  BOOST_CHECK_EQUAL(stats2.messages, 27u);
  BOOST_CHECK_EQUAL(stats.trades, 4u);
  BOOST_CHECK_EQUAL(stats.gaps, 1u);

  // Ordering is by source time, with capture sequence as the tie-breaker --
  // note this is NOT file order: the synthetic capture writes late-sequence
  // trades bearing earlier timestamps, and replay puts them back in time order.
  for (std::size_t i = 1; i < first.size(); ++i) {
    BOOST_CHECK_LE(first[i - 1].first, first[i].first);
    if (first[i - 1].first == first[i].first) {
      BOOST_CHECK_LT(first[i - 1].second, first[i].second);
    }
  }
  const bool reordered_vs_file_order =
      std::adjacent_find(first.begin(), first.end(),
                         [](const auto& a, const auto& b) { return a.second > b.second; }) !=
      first.end();
  BOOST_CHECK_MESSAGE(reordered_vs_file_order, "fixture should exercise time-based reordering");

  auto feed = replay::ReplayFeed::open(dir, options, &error);
  BOOST_REQUIRE(feed.has_value());
  pmdf::Message m;
  while (feed->next(&m)) {
  }
  const auto* book = feed->books().find(pmdf::id256_from_decimal("111"));
  BOOST_REQUIRE(book != nullptr);
  BOOST_CHECK_EQUAL(book->best_bid()->str(), "0.41");
  BOOST_CHECK_EQUAL(book->best_ask()->str(), "0.42");
  BOOST_CHECK_EQUAL(book->midpoint()->str(), "0.415");
  BOOST_CHECK_EQUAL(book->spread()->str(), "0.01");

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(replay_range_filters_and_speed_parsing) {
  const auto root = scratch("replay-range");
  const auto dir = build_capture(root);
  std::string error;

  replay::Options options;
  options.speed = 0.0;
  options.from_sequence = 5;
  options.to_sequence = 10;
  auto feed = replay::ReplayFeed::open(dir, options, &error);
  BOOST_REQUIRE(feed.has_value());
  BOOST_CHECK_EQUAL(feed->size(), 6u);

  double speed = -1.0;
  BOOST_CHECK(replay::parse_speed("1x", &speed));
  BOOST_CHECK_EQUAL(speed, 1.0);
  BOOST_CHECK(replay::parse_speed("100x", &speed));
  BOOST_CHECK_EQUAL(speed, 100.0);
  BOOST_CHECK(replay::parse_speed("2.5", &speed));
  BOOST_CHECK_EQUAL(speed, 2.5);
  BOOST_CHECK(replay::parse_speed("max", &speed));
  BOOST_CHECK_EQUAL(speed, 0.0);
  BOOST_CHECK(!replay::parse_speed("fast", &speed));
  BOOST_CHECK(!replay::parse_speed("-1x", &speed));

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(replay_paces_according_to_speed) {
  const auto root = scratch("replay-speed");
  const auto dir = build_capture(root);
  std::string error;

  // The capture spans ~30.5s of source time; at 100x that is ~305ms.
  replay::Options options;
  options.speed = 100.0;
  auto feed = replay::ReplayFeed::open(dir, options, &error);
  BOOST_REQUIRE(feed.has_value());

  const std::int64_t start = mono_now_ns();
  pmdf::Message m;
  while (feed->next(&m)) {
  }
  const std::int64_t elapsed_ms = (mono_now_ns() - start) / 1'000'000;
  BOOST_CHECK_GT(elapsed_ms, 200);
  BOOST_CHECK_LT(elapsed_ms, 1500);

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_SUITE_END()
