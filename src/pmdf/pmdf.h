#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/clock.h"
#include "core/hash.h"

// PMDF -- Polymarket Market Data Format.
//
// A project-specific canonical binary capture format. It is inspired by the
// shape of professional exchange feeds (fixed header, typed messages, explicit
// sequencing) but it is NOT any exchange's format and does not claim to be.
//
// Layout: a 64-byte file header, then a stream of messages. Every message is a
// fixed 160-byte header followed by a type-specific payload. All integers are
// little-endian. The fixed header makes forward scanning and random access
// possible without parsing payloads.
namespace pmdata::pmdf {

inline constexpr std::uint16_t kSchemaVersion = 1;
inline constexpr std::uint32_t kFileHeaderSize = 64;
inline constexpr std::uint32_t kMessageHeaderSize = 160;
inline constexpr std::array<char, 4> kMagic = {'P', 'M', 'D', 'F'};

enum class FileKind : std::uint32_t {
  kEvents = 0,
  kSnapshots = 1,
};

enum class MessageType : std::uint16_t {
  kMarketStart = 1,
  kMarketEnd = 2,
  kMarketStatus = 3,

  kBookSnapshot = 10,
  kBookUpdate = 11,
  kAdd = 12,     // reserved: venues that expose order-level adds
  kModify = 13,  // reserved: venues that expose order-level modifies
  kDelete = 14,

  kTrade = 20,
  kBbo = 21,
  kTickSizeChange = 22,

  kHeartbeat = 30,
  kConnection = 31,
  kGap = 32,
  kRecovery = 33,

  kMetadata = 40,

  kUnknownRawEvent = 99,
};

const char* to_string(MessageType t);
std::optional<MessageType> message_type_from_string(std::string_view name);

namespace flags {
inline constexpr std::uint32_t kSourceSequencePresent = 1u << 0;
inline constexpr std::uint32_t kLevelRemoved = 1u << 1;   // book update with size 0
inline constexpr std::uint32_t kBookSuspect = 1u << 2;    // emitted while book authority is in doubt
inline constexpr std::uint32_t kSynthetic = 1u << 3;      // produced by the collector, not upstream
inline constexpr std::uint32_t kRawArchived = 1u << 4;    // raw payload also stored in the raw archive
inline constexpr std::uint32_t kSourceTimestampAbsent = 1u << 5;
}  // namespace flags

enum class Side : std::uint8_t { kBuy = 0, kSell = 1, kUnknown = 2 };
const char* to_string(Side s);

// 256-bit identifiers (condition_id, ERC-1155 asset/token id) stored raw.
using Id256 = std::array<std::uint8_t, 32>;

Id256 id256_from_hex(std::string_view hex);       // "0x..." condition ids
Id256 id256_from_decimal(std::string_view text);  // decimal token ids (uint256)
std::string id256_to_hex(const Id256& id);        // "0x" + 64 hex chars
std::string id256_to_decimal(const Id256& id);
bool id256_is_zero(const Id256& id);

struct FileHeader {
  std::uint16_t schema_version = kSchemaVersion;
  std::uint16_t header_size = static_cast<std::uint16_t>(kFileHeaderSize);
  FileKind kind = FileKind::kEvents;
  std::uint32_t flags = 0;
  std::int64_t created_wall_ns = 0;
  std::string collector_version;  // truncated to 16 bytes
  std::string venue;              // truncated to 16 bytes
};

struct MessageHeader {
  std::uint32_t message_length = 0;  // header + payload
  std::uint16_t schema_version = kSchemaVersion;
  MessageType type = MessageType::kMetadata;
  std::uint32_t flags = 0;
  std::uint32_t connection_id = 0;

  std::uint64_t capture_sequence = 0;  // monotonic per capture file
  std::uint64_t market_sequence = 0;   // monotonic per market
  std::uint64_t source_sequence = 0;   // upstream sequence, if the venue has one

  std::int64_t source_timestamp_ns = kNoTimestamp;
  std::int64_t receive_wall_ns = kNoTimestamp;
  std::int64_t receive_mono_ns = kNoTimestamp;
  std::int64_t write_wall_ns = kNoTimestamp;

  std::uint64_t market_id = 0;
  Id256 condition_id{};
  Id256 asset_id{};

  TsPrecision source_precision = TsPrecision::kNone;
  TsPrecision receive_precision = TsPrecision::kNanoseconds;
  std::uint32_t payload_crc32 = 0;
};

struct Message {
  MessageHeader header;
  std::string payload;
};

// ---------------------------------------------------------------------------
// Payload encoding helpers. Strings are length-prefixed; prices and sizes are
// carried as the exact decimal text the venue sent, never as binary floats.
// ---------------------------------------------------------------------------

class PayloadWriter {
 public:
  void u8(std::uint8_t v);
  void u16(std::uint16_t v);
  void u32(std::uint32_t v);
  void u64(std::uint64_t v);
  void i64(std::int64_t v);
  void str16(std::string_view s);  // up to 65535 bytes
  void str32(std::string_view s);  // up to 4 GiB
  const std::string& data() const { return buf_; }
  std::string take() { return std::move(buf_); }

 private:
  std::string buf_;
};

class PayloadReader {
 public:
  explicit PayloadReader(std::string_view data) : data_(data) {}
  bool ok() const { return ok_; }
  bool exhausted() const { return pos_ >= data_.size(); }
  std::uint8_t u8();
  std::uint16_t u16();
  std::uint32_t u32();
  std::uint64_t u64();
  std::int64_t i64();
  std::string_view str16();
  std::string_view str32();

 private:
  std::string_view data_;
  std::size_t pos_ = 0;
  bool ok_ = true;
};

// Decoded payload views (borrowed from the message payload buffer).
struct BookLevel {
  std::string price;  // exact upstream text
  std::string size;
};

struct BookSnapshotPayload {
  std::string hash;
  std::vector<BookLevel> bids;
  std::vector<BookLevel> asks;
};

struct BookUpdatePayload {
  Side side = Side::kUnknown;
  std::string price;
  std::string size;
  std::string best_bid;
  std::string best_ask;
  std::string hash;
};

struct TradePayload {
  Side side = Side::kUnknown;
  std::string price;
  std::string size;
  std::string fee_rate_bps;
  std::string transaction_hash;
};

struct BboPayload {
  std::string best_bid;
  std::string best_ask;
  std::string spread;
};

struct TickSizeChangePayload {
  std::string old_tick_size;
  std::string new_tick_size;
};

struct StatusPayload {
  std::string status;
  std::string detail_json;
};

struct GapPayload {
  std::uint8_t reason = 0;  // GapReason
  std::string expected;
  std::string received;
  std::string detail_json;
};

struct ConnectionPayload {
  std::uint8_t kind = 0;  // ConnectionEventKind
  std::uint32_t attempt = 0;
  std::string detail;
};

struct UnknownRawPayload {
  std::string event_type;
  std::string raw;
};

bool decode(const Message& m, BookSnapshotPayload* out);
bool decode(const Message& m, BookUpdatePayload* out);
bool decode(const Message& m, TradePayload* out);
bool decode(const Message& m, BboPayload* out);
bool decode(const Message& m, TickSizeChangePayload* out);
bool decode(const Message& m, StatusPayload* out);
bool decode(const Message& m, GapPayload* out);
bool decode(const Message& m, ConnectionPayload* out);
bool decode(const Message& m, UnknownRawPayload* out);

// ---------------------------------------------------------------------------
// Writer / Reader
// ---------------------------------------------------------------------------

// Appends to `<path>.partial` and renames to `<path>` on finalize, so a
// half-written file never looks like a valid capture.
class Writer {
 public:
  Writer() = default;
  ~Writer();
  Writer(Writer&&) noexcept;
  Writer& operator=(Writer&&) noexcept;
  Writer(const Writer&) = delete;

  bool open(const std::filesystem::path& final_path, FileKind kind,
            std::string_view collector_version, std::string_view venue);

  // Stamps write_wall_ns, message_length and payload_crc32 before writing.
  bool write(Message& m);

  bool flush();
  bool sync();  // flush + fdatasync

  struct FinalizeInfo {
    std::uint64_t message_count = 0;
    std::uint64_t byte_count = 0;
    std::string sha256;
    std::filesystem::path path;
  };
  // Flushes, syncs, renames .partial -> final, returns the running checksum.
  std::optional<FinalizeInfo> finalize();

  bool is_open() const { return file_ != nullptr; }
  std::uint64_t message_count() const { return message_count_; }
  std::uint64_t byte_count() const { return byte_count_; }
  const std::filesystem::path& partial_path() const { return partial_path_; }

 private:
  void close_file();

  std::FILE* file_ = nullptr;
  std::filesystem::path final_path_;
  std::filesystem::path partial_path_;
  std::uint64_t message_count_ = 0;
  std::uint64_t byte_count_ = 0;
  Sha256 digest_;
  std::string scratch_;
};

class Reader {
 public:
  static std::optional<Reader> open(const std::filesystem::path& path);

  const FileHeader& file_header() const { return file_header_; }
  // Returns false at clean EOF. `truncated()` distinguishes EOF from a partial
  // trailing message (i.e. a crashed capture).
  bool next(Message* out);
  bool truncated() const { return truncated_; }
  std::uint64_t bytes_consumed() const { return offset_; }
  const std::filesystem::path& path() const { return path_; }

  // Byte offset of the message returned by the most recent next().
  std::uint64_t last_offset() const { return last_offset_; }
  bool seek(std::uint64_t offset);

 private:
  std::filesystem::path path_;
  std::string data_;
  FileHeader file_header_;
  std::uint64_t offset_ = 0;
  std::uint64_t last_offset_ = 0;
  bool truncated_ = false;
};

// Low-level (de)serialisation, exposed for tests and tooling.
void encode_file_header(const FileHeader& h, std::string* out);
bool decode_file_header(std::string_view bytes, FileHeader* out);
void encode_message_header(const MessageHeader& h, std::string* out);
bool decode_message_header(std::string_view bytes, MessageHeader* out);

}  // namespace pmdata::pmdf
