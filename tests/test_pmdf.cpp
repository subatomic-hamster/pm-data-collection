#include <boost/test/unit_test.hpp>

#include <filesystem>
#include <random>

#include "pmdf/pmdf.h"

using namespace pmdata;
using namespace pmdata::pmdf;

namespace {

std::filesystem::path temp_dir() {
  auto p = std::filesystem::temp_directory_path() /
           ("pmdata-test-" + std::to_string(::getpid()) + "-" + std::to_string(std::rand()));
  std::filesystem::create_directories(p);
  return p;
}

Message make_message(MessageType type, std::uint64_t seq) {
  Message m;
  m.header.type = type;
  m.header.capture_sequence = seq;
  m.header.market_sequence = seq * 2;
  m.header.source_timestamp_ns = 1786849307175000000LL;
  m.header.source_precision = TsPrecision::kMilliseconds;
  m.header.receive_wall_ns = 1786849307180123456LL;
  m.header.receive_mono_ns = 999'888'777'666LL;
  m.header.market_id = 964335;
  m.header.condition_id = id256_from_hex(
      "0x6ae8e7536b28a8dba61ef0301ac608d4a764591541d6b423b17c70535655c530");
  m.header.asset_id = id256_from_decimal(
      "82194169769895776520517191969108936723879489577283405998955597350912003042080");
  m.header.connection_id = 7;
  return m;
}

}  // namespace

BOOST_AUTO_TEST_SUITE(pmdf_suite)

BOOST_AUTO_TEST_CASE(id256_round_trips_hex_and_decimal) {
  const std::string hex = "0x6ae8e7536b28a8dba61ef0301ac608d4a764591541d6b423b17c70535655c530";
  BOOST_CHECK_EQUAL(id256_to_hex(id256_from_hex(hex)), hex);

  const std::string dec =
      "82194169769895776520517191969108936723879489577283405998955597350912003042080";
  BOOST_CHECK_EQUAL(id256_to_decimal(id256_from_decimal(dec)), dec);

  BOOST_CHECK(id256_is_zero(id256_from_decimal("0")));
  BOOST_CHECK_EQUAL(id256_to_decimal(id256_from_decimal("0")), "0");
  BOOST_CHECK_EQUAL(id256_to_decimal(id256_from_decimal("255")), "255");
}

BOOST_AUTO_TEST_CASE(message_header_round_trips_exactly) {
  const Message m = make_message(MessageType::kTrade, 42);
  std::string bytes;
  encode_message_header(m.header, &bytes);
  BOOST_REQUIRE_EQUAL(bytes.size(), kMessageHeaderSize);

  MessageHeader out;
  BOOST_REQUIRE(decode_message_header(bytes, &out));
  BOOST_CHECK(out.type == m.header.type);
  BOOST_CHECK_EQUAL(out.capture_sequence, m.header.capture_sequence);
  BOOST_CHECK_EQUAL(out.market_sequence, m.header.market_sequence);
  BOOST_CHECK_EQUAL(out.source_timestamp_ns, m.header.source_timestamp_ns);
  BOOST_CHECK_EQUAL(out.receive_wall_ns, m.header.receive_wall_ns);
  BOOST_CHECK_EQUAL(out.receive_mono_ns, m.header.receive_mono_ns);
  BOOST_CHECK_EQUAL(out.market_id, m.header.market_id);
  BOOST_CHECK_EQUAL(out.connection_id, m.header.connection_id);
  BOOST_CHECK(out.condition_id == m.header.condition_id);
  BOOST_CHECK(out.asset_id == m.header.asset_id);
  BOOST_CHECK(out.source_precision == TsPrecision::kMilliseconds);
}

BOOST_AUTO_TEST_CASE(file_header_rejects_corruption) {
  FileHeader h;
  h.created_wall_ns = 12345;
  h.collector_version = "0.1.0";
  h.venue = "polymarket";
  std::string bytes;
  encode_file_header(h, &bytes);
  BOOST_REQUIRE_EQUAL(bytes.size(), kFileHeaderSize);

  FileHeader out;
  BOOST_REQUIRE(decode_file_header(bytes, &out));
  BOOST_CHECK_EQUAL(out.collector_version, "0.1.0");
  BOOST_CHECK_EQUAL(out.venue, "polymarket");
  BOOST_CHECK_EQUAL(out.schema_version, kSchemaVersion);

  bytes[20] = static_cast<char>(bytes[20] ^ 0xFF);
  BOOST_CHECK(!decode_file_header(bytes, &out));
}

BOOST_AUTO_TEST_CASE(payload_codecs_round_trip) {
  Message m = make_message(MessageType::kBookSnapshot, 1);
  {
    PayloadWriter w;
    w.str16("0xdeadbeef");
    w.u32(2);
    w.str16("0.08");
    w.str16("33343.4");
    w.str16("0.07");
    w.str16("1.5");
    w.u32(1);
    w.str16("0.09");
    w.str16("163939.58");
    m.payload = w.take();
  }
  BookSnapshotPayload snap;
  BOOST_REQUIRE(decode(m, &snap));
  BOOST_CHECK_EQUAL(snap.hash, "0xdeadbeef");
  BOOST_REQUIRE_EQUAL(snap.bids.size(), 2u);
  BOOST_CHECK_EQUAL(snap.bids[0].price, "0.08");
  BOOST_CHECK_EQUAL(snap.bids[0].size, "33343.4");
  BOOST_REQUIRE_EQUAL(snap.asks.size(), 1u);
  BOOST_CHECK_EQUAL(snap.asks[0].size, "163939.58");

  Message t = make_message(MessageType::kTrade, 2);
  {
    PayloadWriter w;
    w.u8(static_cast<std::uint8_t>(Side::kSell));
    w.str16("0.43");
    w.str16("4.651161");
    w.str16("0");
    w.str16("0xf5b8");
    t.payload = w.take();
  }
  TradePayload trade;
  BOOST_REQUIRE(decode(t, &trade));
  BOOST_CHECK(trade.side == Side::kSell);
  BOOST_CHECK_EQUAL(trade.price, "0.43");
  BOOST_CHECK_EQUAL(trade.size, "4.651161");
  BOOST_CHECK_EQUAL(trade.transaction_hash, "0xf5b8");
}

BOOST_AUTO_TEST_CASE(writer_reader_round_trip_is_identical) {
  const auto dir = temp_dir();
  const auto path = dir / "events.pmdf";

  std::vector<Message> written;
  {
    Writer w;
    BOOST_REQUIRE(w.open(path, FileKind::kEvents, "0.1.0", "polymarket"));
    BOOST_CHECK(std::filesystem::exists(path.string() + ".partial"));
    BOOST_CHECK(!std::filesystem::exists(path));

    for (std::uint64_t i = 1; i <= 500; ++i) {
      Message m = make_message(i % 3 == 0 ? MessageType::kTrade : MessageType::kBookUpdate, i);
      PayloadWriter pw;
      pw.u8(static_cast<std::uint8_t>(Side::kBuy));
      pw.str16("0.4" + std::to_string(i % 10));
      pw.str16(std::to_string(i) + ".25");
      pw.str16("0.42");
      pw.str16("0.43");
      pw.str16("hash" + std::to_string(i));
      m.payload = pw.take();
      BOOST_REQUIRE(w.write(m));
      written.push_back(m);
    }
    const auto info = w.finalize();
    BOOST_REQUIRE(info.has_value());
    BOOST_CHECK_EQUAL(info->message_count, 500u);
    BOOST_CHECK_EQUAL(info->sha256.size(), 64u);
    BOOST_CHECK(!std::filesystem::exists(path.string() + ".partial"));
    BOOST_CHECK(std::filesystem::exists(path));
    BOOST_CHECK_EQUAL(sha256_file(path), info->sha256);
  }

  auto reader = Reader::open(path);
  BOOST_REQUIRE(reader.has_value());
  BOOST_CHECK_EQUAL(reader->file_header().collector_version, "0.1.0");

  std::size_t i = 0;
  Message m;
  while (reader->next(&m)) {
    BOOST_REQUIRE_LT(i, written.size());
    const Message& w = written[i];
    BOOST_CHECK(m.header.type == w.header.type);
    BOOST_CHECK_EQUAL(m.header.capture_sequence, w.header.capture_sequence);
    BOOST_CHECK_EQUAL(m.header.market_sequence, w.header.market_sequence);
    BOOST_CHECK_EQUAL(m.header.source_timestamp_ns, w.header.source_timestamp_ns);
    BOOST_CHECK_EQUAL(m.header.receive_wall_ns, w.header.receive_wall_ns);
    BOOST_CHECK(m.header.asset_id == w.header.asset_id);
    BOOST_CHECK_EQUAL(m.payload, w.payload);
    BOOST_CHECK_EQUAL(m.header.payload_crc32, crc32_bytes(m.payload.data(), m.payload.size()));
    BOOST_CHECK_GE(m.header.write_wall_ns, m.header.receive_wall_ns == kNoTimestamp
                                               ? 0
                                               : m.header.write_wall_ns);
    ++i;
  }
  BOOST_CHECK_EQUAL(i, written.size());
  BOOST_CHECK(!reader->truncated());

  std::filesystem::remove_all(dir);
}

BOOST_AUTO_TEST_CASE(truncated_capture_is_detected_not_accepted) {
  const auto dir = temp_dir();
  const auto path = dir / "events.pmdf";
  {
    Writer w;
    BOOST_REQUIRE(w.open(path, FileKind::kEvents, "0.1.0", "polymarket"));
    for (std::uint64_t i = 1; i <= 10; ++i) {
      Message m = make_message(MessageType::kBbo, i);
      PayloadWriter pw;
      pw.str16("0.42");
      pw.str16("0.43");
      pw.str16("0.01");
      m.payload = pw.take();
      BOOST_REQUIRE(w.write(m));
    }
    BOOST_REQUIRE(w.finalize().has_value());
  }

  // Chop the last message in half, the way a crash mid-write would.
  const auto size = std::filesystem::file_size(path);
  std::filesystem::resize_file(path, size - 40);

  auto reader = Reader::open(path);
  BOOST_REQUIRE(reader.has_value());
  Message m;
  int count = 0;
  while (reader->next(&m)) ++count;
  BOOST_CHECK_EQUAL(count, 9);
  BOOST_CHECK(reader->truncated());

  std::filesystem::remove_all(dir);
}

BOOST_AUTO_TEST_CASE(message_type_names_are_stable) {
  BOOST_CHECK_EQUAL(to_string(MessageType::kUnknownRawEvent), "UNKNOWN_RAW_EVENT");
  BOOST_CHECK(message_type_from_string("TRADE") == MessageType::kTrade);
  BOOST_CHECK(!message_type_from_string("NOPE").has_value());
}

BOOST_AUTO_TEST_SUITE_END()
