#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "store/capture.h"
#include "store/index.h"
#include "store/raw_archive.h"

using namespace pmdata;
using namespace pmdata::store;

namespace {

std::filesystem::path scratch(const char* name) {
  auto p = std::filesystem::temp_directory_path() /
           ("pmdata-" + std::string(name) + "-" + std::to_string(::getpid()));
  std::filesystem::remove_all(p);
  std::filesystem::create_directories(p);
  return p;
}

market::MarketInfo test_market() {
  market::MarketInfo m;
  m.market_id = 3596010;
  m.condition_id = "0x6ae8e7536b28a8dba61ef0301ac608d4a764591541d6b423b17c70535655c530";
  m.slug = "sol-updown-5m-1786852500";
  m.question = "Solana Up or Down";
  m.token_ids = {"1234", "5678"};
  m.outcomes = {"Up", "Down"};
  m.start_iso = "2026-08-16T03:55:00Z";
  m.end_iso = "2026-08-16T04:00:00Z";
  m.start_ns = parse_iso8601(m.start_iso).ns;
  m.end_ns = parse_iso8601(m.end_iso).ns;
  m.tick_size = "0.01";
  m.active = true;
  return m;
}

boost::json::object read_metadata(const std::filesystem::path& dir) {
  std::ifstream in(dir / "metadata.json");
  std::stringstream buffer;
  buffer << in.rdbuf();
  boost::system::error_code ec;
  auto value = boost::json::parse(buffer.str(), ec);
  BOOST_REQUIRE(!ec);
  return value.as_object();
}

}  // namespace

BOOST_AUTO_TEST_SUITE(store_suite)

BOOST_AUTO_TEST_CASE(raw_archive_round_trips_bytes_exactly) {
  const auto dir = scratch("raw");
  const auto path = dir / "raw.rawlog";

  // Payloads with newlines and non-ASCII, because the venue really does send
  // pretty-printed frames.
  const std::vector<std::string> payloads = {
      "{\"event_type\":\"book\"}", "line one\nline two\n", std::string("\x00\x01\xff binary", 12),
      ""};

  {
    RawWriter w;
    BOOST_REQUIRE(w.open(path));
    BOOST_CHECK(std::filesystem::exists(path.string() + ".partial"));
    for (std::size_t i = 0; i < payloads.size(); ++i) {
      RawRecord r;
      r.capture_sequence = i + 1;
      r.receive_wall_ns = 1786852500'000'000'000LL + static_cast<std::int64_t>(i);
      r.receive_mono_ns = 42 + static_cast<std::int64_t>(i);
      r.connection_id = 7;
      r.payload = payloads[i];
      BOOST_REQUIRE(w.write(r));
    }
    BOOST_REQUIRE(w.finalize().has_value());
  }

  auto reader = RawReader::open(path);
  BOOST_REQUIRE(reader.has_value());
  RawRecord r;
  std::size_t i = 0;
  while (reader->next(&r)) {
    BOOST_REQUIRE_LT(i, payloads.size());
    BOOST_CHECK_EQUAL(r.capture_sequence, i + 1);
    BOOST_CHECK_EQUAL(r.connection_id, 7u);
    BOOST_CHECK(r.payload == payloads[i]);
    ++i;
  }
  BOOST_CHECK_EQUAL(i, payloads.size());
  BOOST_CHECK(!reader->truncated());

  std::filesystem::remove_all(dir);
}

BOOST_AUTO_TEST_CASE(truncated_raw_archive_is_detected) {
  const auto dir = scratch("raw-trunc");
  const auto path = dir / "raw.rawlog";
  {
    RawWriter w;
    BOOST_REQUIRE(w.open(path));
    for (int i = 0; i < 5; ++i) {
      RawRecord r;
      r.capture_sequence = i + 1;
      r.payload = "0123456789";
      BOOST_REQUIRE(w.write(r));
    }
    BOOST_REQUIRE(w.finalize().has_value());
  }
  std::filesystem::resize_file(path, std::filesystem::file_size(path) - 5);

  auto reader = RawReader::open(path);
  BOOST_REQUIRE(reader.has_value());
  RawRecord r;
  int count = 0;
  while (reader->next(&r)) ++count;
  BOOST_CHECK_EQUAL(count, 4);
  BOOST_CHECK(reader->truncated());

  std::filesystem::remove_all(dir);
}

BOOST_AUTO_TEST_CASE(capture_writes_metadata_checksums_and_finalises_atomically) {
  const auto root = scratch("capture");
  Capture capture;
  const auto market = test_market();
  BOOST_REQUIRE(capture.open(root, market, "SOL5M", /*store_raw=*/true));

  const auto dir = capture.directory();
  BOOST_CHECK(std::filesystem::exists(dir / "metadata.json"));
  BOOST_CHECK(std::filesystem::exists(dir / "events.pmdf.partial"));
  BOOST_CHECK(!std::filesystem::exists(dir / "events.pmdf"));
  BOOST_CHECK_EQUAL(read_metadata(dir).at("status").as_string(), "COLLECTING");

  for (std::uint64_t i = 1; i <= 50; ++i) {
    pmdf::Message m;
    m.header.type = i % 10 == 0 ? pmdf::MessageType::kTrade : pmdf::MessageType::kBookUpdate;
    m.header.market_id = market.market_id;
    m.header.source_timestamp_ns = 1786852500'000'000'000LL + static_cast<std::int64_t>(i);
    m.header.source_precision = TsPrecision::kMilliseconds;
    m.header.receive_wall_ns = m.header.source_timestamp_ns + 50'000'000LL;
    pmdf::PayloadWriter w;
    w.u8(0);
    w.str16("0.42");
    w.str16("10");
    w.str16("0.42");
    w.str16("0.43");
    w.str16("h");
    m.payload = w.take();
    // Capture assigns capture_sequence itself, densely from 1.
    const std::uint64_t sequence = capture.write(m);
    BOOST_CHECK_EQUAL(sequence, i);

    RawRecord r;
    r.capture_sequence = sequence;
    r.payload = "{\"frame\":" + std::to_string(i) + "}";
    BOOST_CHECK(capture.write_raw(r));
  }

  BOOST_CHECK_EQUAL(capture.stats().event_count, 50u);
  BOOST_CHECK_EQUAL(capture.stats().trade_count, 5u);
  BOOST_CHECK_EQUAL(capture.stats().book_event_count, 45u);
  BOOST_CHECK_EQUAL(capture.stats().latency_samples, 50u);

  BOOST_REQUIRE(capture.finalize(CaptureStatus::kComplete, nullptr));

  BOOST_CHECK(std::filesystem::exists(dir / "events.pmdf"));
  BOOST_CHECK(!std::filesystem::exists(dir / "events.pmdf.partial"));
  BOOST_CHECK(std::filesystem::exists(dir / "checksums.sha256"));
  BOOST_CHECK(std::filesystem::exists(dir / "raw" / "raw.rawlog"));

  const auto metadata = read_metadata(dir);
  BOOST_CHECK_EQUAL(metadata.at("status").as_string(), "COMPLETE");
  BOOST_CHECK_EQUAL(metadata.at("market").as_object().at("symbol").as_string(), "SOL5M");
  BOOST_CHECK_EQUAL(metadata.at("capture").as_object().at("event_count").to_number<std::uint64_t>(),
                    50u);
  BOOST_CHECK(metadata.contains("timestamps"));
  BOOST_CHECK(metadata.contains("sequencing"));
  BOOST_CHECK(metadata.contains("clock_diagnostics"));

  // Checksums in metadata match the files on disk.
  for (const auto& file : metadata.at("files").as_array()) {
    const auto& o = file.as_object();
    const std::string name(o.at("name").as_string());
    const std::string expected(o.at("sha256").as_string());
    BOOST_CHECK_EQUAL(sha256_file(dir / name), expected);
  }

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(capture_directory_layout_is_time_and_market_addressed) {
  const auto root = std::filesystem::path("/data");
  const auto market = test_market();
  const std::int64_t at = parse_iso8601("2026-08-16T03:58:57Z").ns;
  const auto dir = Capture::capture_directory(root, "SOL5M", market, at);
  BOOST_CHECK_EQUAL(dir.string(), "/data/sol5m/2026/08/16/03-58-57-3596010");

  // No symbol (explicit market id) falls back to the slug.
  const auto anonymous = Capture::capture_directory(root, "", market, at);
  BOOST_CHECK(anonymous.string().find("sol-updown-5m-1786852500") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(unfinalised_capture_is_marked_incomplete_on_destruction) {
  const auto root = scratch("capture-crash");
  std::filesystem::path dir;
  {
    Capture capture;
    BOOST_REQUIRE(capture.open(root, test_market(), "SOL5M", false));
    dir = capture.directory();
    pmdf::Message m;
    m.header.type = pmdf::MessageType::kTrade;
    capture.write(m);
  }  // destructor runs without an explicit finalize
  BOOST_CHECK_EQUAL(read_metadata(dir).at("status").as_string(), "INCOMPLETE");
  BOOST_CHECK(std::filesystem::exists(dir / "events.pmdf"));
  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(index_round_trips_and_filters) {
  const auto root = scratch("index");
  Index index;
  BOOST_REQUIRE(index.open(root / "index.sqlite"));
  BOOST_CHECK_EQUAL(index.count(), 0u);

  IndexRecord a;
  a.capture_dir = "/data/btc5m/2026/08/16/03-50-00-1";
  a.market_id = 1;
  a.symbol = "BTC5M";
  a.slug = "btc-updown-5m-1";
  a.question = "Bitcoin Up or Down";
  a.capture_start = "2026-08-16T03:50:00Z";
  a.event_count = 100;
  a.trade_count = 5;
  a.gap_count = 0;
  a.status = "COMPLETE";
  a.checksum = "abc";
  BOOST_REQUIRE(index.upsert(a));

  IndexRecord b = a;
  b.capture_dir = "/data/eth5m/2026/08/15/12-00-00-2";
  b.market_id = 2;
  b.symbol = "ETH5M";
  b.slug = "eth-updown-5m-2";
  b.question = "Ethereum Up or Down";
  b.capture_start = "2026-08-15T12:00:00Z";
  b.status = "INCOMPLETE";
  BOOST_REQUIRE(index.upsert(b));
  BOOST_CHECK_EQUAL(index.count(), 2u);

  // Upsert is idempotent on capture_dir.
  a.event_count = 200;
  BOOST_REQUIRE(index.upsert(a));
  BOOST_CHECK_EQUAL(index.count(), 2u);

  SearchQuery by_symbol;
  by_symbol.symbol = "btc5m";  // case-insensitive
  auto rows = index.search(by_symbol);
  BOOST_REQUIRE_EQUAL(rows.size(), 1u);
  BOOST_CHECK_EQUAL(rows[0].event_count, 200u);

  SearchQuery by_date;
  by_date.date = "2026-08-15";
  BOOST_CHECK_EQUAL(index.search(by_date).size(), 1u);

  SearchQuery by_market;
  by_market.market_id = 2;
  BOOST_CHECK_EQUAL(index.search(by_market).size(), 1u);

  SearchQuery by_status;
  by_status.status = "COMPLETE";
  BOOST_CHECK_EQUAL(index.search(by_status).size(), 1u);

  SearchQuery by_text;
  by_text.text = "Ethereum";
  BOOST_CHECK_EQUAL(index.search(by_text).size(), 1u);

  SearchQuery all;
  rows = index.search(all);
  BOOST_REQUIRE_EQUAL(rows.size(), 2u);
  BOOST_CHECK_EQUAL(rows[0].symbol, "BTC5M");  // newest capture first

  BOOST_CHECK(index.remove(b.capture_dir));
  BOOST_CHECK_EQUAL(index.count(), 1u);

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_CASE(index_records_can_be_rebuilt_from_capture_metadata) {
  const auto root = scratch("reindex");
  std::filesystem::path dir;
  {
    Capture capture;
    BOOST_REQUIRE(capture.open(root, test_market(), "SOL5M", false));
    dir = capture.directory();
    pmdf::Message m;
    m.header.type = pmdf::MessageType::kTrade;
    m.header.market_id = 3596010;
    capture.write(m);
    BOOST_REQUIRE(capture.finalize(CaptureStatus::kComplete, nullptr));
  }

  const auto found = find_captures(root);
  BOOST_REQUIRE_EQUAL(found.size(), 1u);

  const auto record = record_from_metadata(found[0]);
  BOOST_REQUIRE(record.has_value());
  BOOST_CHECK_EQUAL(record->market_id, 3596010u);
  BOOST_CHECK_EQUAL(record->symbol, "SOL5M");
  BOOST_CHECK_EQUAL(record->status, "COMPLETE");
  BOOST_CHECK_EQUAL(record->event_count, 1u);
  BOOST_CHECK_EQUAL(record->checksum.size(), 64u);

  std::filesystem::remove_all(root);
}

BOOST_AUTO_TEST_SUITE_END()
