#include "pmdf/pmdf.h"

#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <system_error>

namespace pmdata::pmdf {
namespace {

template <typename T>
void put_le(std::string* out, T v) {
  static_assert(std::is_trivially_copyable_v<T>);
  char buf[sizeof(T)];
  std::memcpy(buf, &v, sizeof(T));  // x86-64/aarch64 are little-endian
  out->append(buf, sizeof(T));
}

template <typename T>
T get_le(std::string_view bytes, std::size_t offset) {
  T v{};
  std::memcpy(&v, bytes.data() + offset, sizeof(T));
  return v;
}

void put_fixed(std::string* out, std::string_view s, std::size_t width) {
  const std::size_t n = std::min(s.size(), width);
  out->append(s.data(), n);
  out->append(width - n, '\0');
}

std::string get_fixed(std::string_view bytes, std::size_t offset, std::size_t width) {
  std::string_view v = bytes.substr(offset, width);
  const auto z = v.find('\0');
  if (z != std::string_view::npos) v = v.substr(0, z);
  return std::string(v);
}

int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

const char* to_string(MessageType t) {
  switch (t) {
    case MessageType::kMarketStart: return "MARKET_START";
    case MessageType::kMarketEnd: return "MARKET_END";
    case MessageType::kMarketStatus: return "MARKET_STATUS";
    case MessageType::kBookSnapshot: return "BOOK_SNAPSHOT";
    case MessageType::kBookUpdate: return "BOOK_UPDATE";
    case MessageType::kAdd: return "ADD";
    case MessageType::kModify: return "MODIFY";
    case MessageType::kDelete: return "DELETE";
    case MessageType::kTrade: return "TRADE";
    case MessageType::kBbo: return "BBO";
    case MessageType::kTickSizeChange: return "TICK_SIZE_CHANGE";
    case MessageType::kHeartbeat: return "HEARTBEAT";
    case MessageType::kConnection: return "CONNECTION";
    case MessageType::kGap: return "GAP";
    case MessageType::kRecovery: return "RECOVERY";
    case MessageType::kMetadata: return "METADATA";
    case MessageType::kUnknownRawEvent: return "UNKNOWN_RAW_EVENT";
  }
  return "UNRECOGNISED";
}

std::optional<MessageType> message_type_from_string(std::string_view name) {
  static constexpr MessageType kAll[] = {
      MessageType::kMarketStart, MessageType::kMarketEnd,   MessageType::kMarketStatus,
      MessageType::kBookSnapshot, MessageType::kBookUpdate, MessageType::kAdd,
      MessageType::kModify,       MessageType::kDelete,     MessageType::kTrade,
      MessageType::kBbo,          MessageType::kTickSizeChange, MessageType::kHeartbeat,
      MessageType::kConnection,   MessageType::kGap,        MessageType::kRecovery,
      MessageType::kMetadata,     MessageType::kUnknownRawEvent};
  for (MessageType t : kAll) {
    if (name == to_string(t)) return t;
  }
  return std::nullopt;
}

const char* to_string(Side s) {
  switch (s) {
    case Side::kBuy: return "BUY";
    case Side::kSell: return "SELL";
    case Side::kUnknown: return "UNKNOWN";
  }
  return "UNKNOWN";
}

Id256 id256_from_hex(std::string_view hex) {
  Id256 out{};
  if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex.remove_prefix(2);
  if (hex.size() > 64) hex = hex.substr(hex.size() - 64);
  // Right-align: the last hex digit is the least significant byte.
  int byte_index = 31;
  int i = static_cast<int>(hex.size()) - 1;
  while (i >= 0 && byte_index >= 0) {
    const int lo = hex_val(hex[i]);
    const int hi = (i - 1 >= 0) ? hex_val(hex[i - 1]) : 0;
    if (lo < 0 || hi < 0) return Id256{};
    out[byte_index] = static_cast<std::uint8_t>((hi << 4) | lo);
    --byte_index;
    i -= 2;
  }
  return out;
}

Id256 id256_from_decimal(std::string_view text) {
  Id256 out{};
  for (char c : text) {
    if (c < '0' || c > '9') {
      if (c == ' ' || c == '"') continue;
      return Id256{};
    }
    unsigned carry = static_cast<unsigned>(c - '0');
    for (int i = 31; i >= 0; --i) {
      const unsigned v = static_cast<unsigned>(out[i]) * 10u + carry;
      out[i] = static_cast<std::uint8_t>(v & 0xFFu);
      carry = v >> 8;
    }
  }
  return out;
}

std::string id256_to_hex(const Id256& id) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string s = "0x";
  s.reserve(66);
  for (std::uint8_t b : id) {
    s.push_back(kDigits[b >> 4]);
    s.push_back(kDigits[b & 0x0F]);
  }
  return s;
}

std::string id256_to_decimal(const Id256& id) {
  Id256 work = id;
  std::string digits;
  while (true) {
    unsigned remainder = 0;
    bool nonzero = false;
    for (int i = 0; i < 32; ++i) {
      const unsigned cur = (remainder << 8) | work[i];
      work[i] = static_cast<std::uint8_t>(cur / 10);
      remainder = cur % 10;
      if (work[i] != 0) nonzero = true;
    }
    digits.push_back(static_cast<char>('0' + static_cast<int>(remainder)));
    if (!nonzero) break;
  }
  std::reverse(digits.begin(), digits.end());
  const auto first = digits.find_first_not_of('0');
  if (first == std::string::npos) return "0";
  return digits.substr(first);
}

bool id256_is_zero(const Id256& id) {
  return std::all_of(id.begin(), id.end(), [](std::uint8_t b) { return b == 0; });
}

// --------------------------------------------------------------------------
// Payload codecs
// --------------------------------------------------------------------------

void PayloadWriter::u8(std::uint8_t v) { buf_.push_back(static_cast<char>(v)); }
void PayloadWriter::u16(std::uint16_t v) { put_le(&buf_, v); }
void PayloadWriter::u32(std::uint32_t v) { put_le(&buf_, v); }
void PayloadWriter::u64(std::uint64_t v) { put_le(&buf_, v); }
void PayloadWriter::i64(std::int64_t v) { put_le(&buf_, v); }

void PayloadWriter::str16(std::string_view s) {
  const std::uint16_t n = static_cast<std::uint16_t>(std::min<std::size_t>(s.size(), 0xFFFF));
  put_le(&buf_, n);
  buf_.append(s.data(), n);
}

void PayloadWriter::str32(std::string_view s) {
  const std::uint32_t n = static_cast<std::uint32_t>(s.size());
  put_le(&buf_, n);
  buf_.append(s.data(), n);
}

std::uint8_t PayloadReader::u8() {
  if (pos_ + 1 > data_.size()) { ok_ = false; return 0; }
  return static_cast<std::uint8_t>(data_[pos_++]);
}

std::uint16_t PayloadReader::u16() {
  if (pos_ + 2 > data_.size()) { ok_ = false; return 0; }
  const auto v = get_le<std::uint16_t>(data_, pos_);
  pos_ += 2;
  return v;
}

std::uint32_t PayloadReader::u32() {
  if (pos_ + 4 > data_.size()) { ok_ = false; return 0; }
  const auto v = get_le<std::uint32_t>(data_, pos_);
  pos_ += 4;
  return v;
}

std::uint64_t PayloadReader::u64() {
  if (pos_ + 8 > data_.size()) { ok_ = false; return 0; }
  const auto v = get_le<std::uint64_t>(data_, pos_);
  pos_ += 8;
  return v;
}

std::int64_t PayloadReader::i64() {
  if (pos_ + 8 > data_.size()) { ok_ = false; return 0; }
  const auto v = get_le<std::int64_t>(data_, pos_);
  pos_ += 8;
  return v;
}

std::string_view PayloadReader::str16() {
  const std::uint16_t n = u16();
  if (!ok_ || pos_ + n > data_.size()) { ok_ = false; return {}; }
  auto v = data_.substr(pos_, n);
  pos_ += n;
  return v;
}

std::string_view PayloadReader::str32() {
  const std::uint32_t n = u32();
  if (!ok_ || pos_ + n > data_.size()) { ok_ = false; return {}; }
  auto v = data_.substr(pos_, n);
  pos_ += n;
  return v;
}

bool decode(const Message& m, BookSnapshotPayload* out) {
  PayloadReader r(m.payload);
  out->hash = std::string(r.str16());
  const std::uint32_t nb = r.u32();
  if (!r.ok()) return false;
  out->bids.clear();
  out->bids.reserve(nb);
  for (std::uint32_t i = 0; i < nb && r.ok(); ++i) {
    BookLevel l;
    l.price = std::string(r.str16());
    l.size = std::string(r.str16());
    out->bids.push_back(std::move(l));
  }
  const std::uint32_t na = r.u32();
  if (!r.ok()) return false;
  out->asks.clear();
  out->asks.reserve(na);
  for (std::uint32_t i = 0; i < na && r.ok(); ++i) {
    BookLevel l;
    l.price = std::string(r.str16());
    l.size = std::string(r.str16());
    out->asks.push_back(std::move(l));
  }
  return r.ok();
}

bool decode(const Message& m, BookUpdatePayload* out) {
  PayloadReader r(m.payload);
  out->side = static_cast<Side>(r.u8());
  out->price = std::string(r.str16());
  out->size = std::string(r.str16());
  out->best_bid = std::string(r.str16());
  out->best_ask = std::string(r.str16());
  out->hash = std::string(r.str16());
  return r.ok();
}

bool decode(const Message& m, TradePayload* out) {
  PayloadReader r(m.payload);
  out->side = static_cast<Side>(r.u8());
  out->price = std::string(r.str16());
  out->size = std::string(r.str16());
  out->fee_rate_bps = std::string(r.str16());
  out->transaction_hash = std::string(r.str16());
  return r.ok();
}

bool decode(const Message& m, BboPayload* out) {
  PayloadReader r(m.payload);
  out->best_bid = std::string(r.str16());
  out->best_ask = std::string(r.str16());
  out->spread = std::string(r.str16());
  return r.ok();
}

bool decode(const Message& m, TickSizeChangePayload* out) {
  PayloadReader r(m.payload);
  out->old_tick_size = std::string(r.str16());
  out->new_tick_size = std::string(r.str16());
  return r.ok();
}

bool decode(const Message& m, StatusPayload* out) {
  PayloadReader r(m.payload);
  out->status = std::string(r.str16());
  out->detail_json = std::string(r.str32());
  return r.ok();
}

bool decode(const Message& m, GapPayload* out) {
  PayloadReader r(m.payload);
  out->reason = r.u8();
  out->expected = std::string(r.str16());
  out->received = std::string(r.str16());
  out->detail_json = std::string(r.str32());
  return r.ok();
}

bool decode(const Message& m, ConnectionPayload* out) {
  PayloadReader r(m.payload);
  out->kind = r.u8();
  out->attempt = r.u32();
  out->detail = std::string(r.str32());
  return r.ok();
}

bool decode(const Message& m, UnknownRawPayload* out) {
  PayloadReader r(m.payload);
  out->event_type = std::string(r.str16());
  out->raw = std::string(r.str32());
  return r.ok();
}

// --------------------------------------------------------------------------
// Header (de)serialisation
// --------------------------------------------------------------------------

void encode_file_header(const FileHeader& h, std::string* out) {
  const std::size_t start = out->size();
  out->append(kMagic.data(), kMagic.size());
  put_le(out, h.schema_version);
  put_le(out, h.header_size);
  put_le(out, static_cast<std::uint32_t>(h.kind));
  put_le(out, h.flags);
  put_le(out, h.created_wall_ns);
  put_fixed(out, h.collector_version, 16);
  put_fixed(out, h.venue, 16);
  put_le(out, std::uint32_t{0});  // reserved
  const std::uint32_t crc = crc32_bytes(out->data() + start, out->size() - start);
  put_le(out, crc);
}

bool decode_file_header(std::string_view bytes, FileHeader* out) {
  if (bytes.size() < kFileHeaderSize) return false;
  if (std::memcmp(bytes.data(), kMagic.data(), kMagic.size()) != 0) return false;
  const std::uint32_t stored_crc = get_le<std::uint32_t>(bytes, 60);
  if (crc32_bytes(bytes.data(), 60) != stored_crc) return false;

  out->schema_version = get_le<std::uint16_t>(bytes, 4);
  out->header_size = get_le<std::uint16_t>(bytes, 6);
  out->kind = static_cast<FileKind>(get_le<std::uint32_t>(bytes, 8));
  out->flags = get_le<std::uint32_t>(bytes, 12);
  out->created_wall_ns = get_le<std::int64_t>(bytes, 16);
  out->collector_version = get_fixed(bytes, 24, 16);
  out->venue = get_fixed(bytes, 40, 16);
  return true;
}

void encode_message_header(const MessageHeader& h, std::string* out) {
  put_le(out, h.message_length);
  put_le(out, h.schema_version);
  put_le(out, static_cast<std::uint16_t>(h.type));
  put_le(out, h.flags);
  put_le(out, h.connection_id);
  put_le(out, h.capture_sequence);
  put_le(out, h.market_sequence);
  put_le(out, h.source_sequence);
  put_le(out, h.source_timestamp_ns);
  put_le(out, h.receive_wall_ns);
  put_le(out, h.receive_mono_ns);
  put_le(out, h.write_wall_ns);
  put_le(out, h.market_id);
  out->append(reinterpret_cast<const char*>(h.condition_id.data()), h.condition_id.size());
  out->append(reinterpret_cast<const char*>(h.asset_id.data()), h.asset_id.size());
  put_le(out, static_cast<std::uint8_t>(h.source_precision));
  put_le(out, static_cast<std::uint8_t>(h.receive_precision));
  put_le(out, std::uint16_t{0});  // reserved
  put_le(out, h.payload_crc32);
  put_le(out, std::uint64_t{0});  // reserved
}

bool decode_message_header(std::string_view bytes, MessageHeader* out) {
  if (bytes.size() < kMessageHeaderSize) return false;
  out->message_length = get_le<std::uint32_t>(bytes, 0);
  out->schema_version = get_le<std::uint16_t>(bytes, 4);
  out->type = static_cast<MessageType>(get_le<std::uint16_t>(bytes, 6));
  out->flags = get_le<std::uint32_t>(bytes, 8);
  out->connection_id = get_le<std::uint32_t>(bytes, 12);
  out->capture_sequence = get_le<std::uint64_t>(bytes, 16);
  out->market_sequence = get_le<std::uint64_t>(bytes, 24);
  out->source_sequence = get_le<std::uint64_t>(bytes, 32);
  out->source_timestamp_ns = get_le<std::int64_t>(bytes, 40);
  out->receive_wall_ns = get_le<std::int64_t>(bytes, 48);
  out->receive_mono_ns = get_le<std::int64_t>(bytes, 56);
  out->write_wall_ns = get_le<std::int64_t>(bytes, 64);
  out->market_id = get_le<std::uint64_t>(bytes, 72);
  std::memcpy(out->condition_id.data(), bytes.data() + 80, 32);
  std::memcpy(out->asset_id.data(), bytes.data() + 112, 32);
  out->source_precision = static_cast<TsPrecision>(static_cast<std::uint8_t>(bytes[144]));
  out->receive_precision = static_cast<TsPrecision>(static_cast<std::uint8_t>(bytes[145]));
  out->payload_crc32 = get_le<std::uint32_t>(bytes, 148);
  return true;
}

// --------------------------------------------------------------------------
// Writer
// --------------------------------------------------------------------------

Writer::~Writer() { close_file(); }

Writer::Writer(Writer&& o) noexcept
    : file_(o.file_),
      final_path_(std::move(o.final_path_)),
      partial_path_(std::move(o.partial_path_)),
      message_count_(o.message_count_),
      byte_count_(o.byte_count_),
      digest_(std::move(o.digest_)),
      scratch_(std::move(o.scratch_)) {
  o.file_ = nullptr;
}

Writer& Writer::operator=(Writer&& o) noexcept {
  if (this != &o) {
    close_file();
    file_ = o.file_;
    final_path_ = std::move(o.final_path_);
    partial_path_ = std::move(o.partial_path_);
    message_count_ = o.message_count_;
    byte_count_ = o.byte_count_;
    digest_ = std::move(o.digest_);
    scratch_ = std::move(o.scratch_);
    o.file_ = nullptr;
  }
  return *this;
}

void Writer::close_file() {
  if (file_ != nullptr) {
    std::fclose(file_);
    file_ = nullptr;
  }
}

bool Writer::open(const std::filesystem::path& final_path, FileKind kind,
                  std::string_view collector_version, std::string_view venue) {
  close_file();
  final_path_ = final_path;
  partial_path_ = final_path;
  partial_path_ += ".partial";

  std::error_code ec;
  std::filesystem::create_directories(final_path.parent_path(), ec);

  file_ = std::fopen(partial_path_.c_str(), "wb");
  if (file_ == nullptr) return false;
  std::setvbuf(file_, nullptr, _IOFBF, 1 << 20);

  message_count_ = 0;
  byte_count_ = 0;
  digest_ = Sha256();

  FileHeader h;
  h.kind = kind;
  h.created_wall_ns = wall_now_ns();
  h.collector_version = std::string(collector_version);
  h.venue = std::string(venue);
  std::string bytes;
  encode_file_header(h, &bytes);
  if (std::fwrite(bytes.data(), 1, bytes.size(), file_) != bytes.size()) return false;
  digest_.update(bytes);
  byte_count_ += bytes.size();
  return true;
}

bool Writer::write(Message& m) {
  if (file_ == nullptr) return false;
  m.header.schema_version = kSchemaVersion;
  m.header.write_wall_ns = wall_now_ns();
  m.header.message_length = static_cast<std::uint32_t>(kMessageHeaderSize + m.payload.size());
  m.header.payload_crc32 =
      m.payload.empty() ? 0u : crc32_bytes(m.payload.data(), m.payload.size());
  if (m.header.source_timestamp_ns == kNoTimestamp) {
    m.header.flags |= flags::kSourceTimestampAbsent;
  }

  scratch_.clear();
  scratch_.reserve(m.header.message_length);
  encode_message_header(m.header, &scratch_);
  scratch_ += m.payload;

  if (std::fwrite(scratch_.data(), 1, scratch_.size(), file_) != scratch_.size()) return false;
  digest_.update(scratch_);
  byte_count_ += scratch_.size();
  ++message_count_;
  return true;
}

bool Writer::flush() { return file_ != nullptr && std::fflush(file_) == 0; }

bool Writer::sync() {
  if (!flush()) return false;
  return ::fdatasync(::fileno(file_)) == 0;
}

std::optional<Writer::FinalizeInfo> Writer::finalize() {
  if (file_ == nullptr) return std::nullopt;
  if (!sync()) return std::nullopt;
  close_file();

  std::error_code ec;
  std::filesystem::rename(partial_path_, final_path_, ec);
  if (ec) return std::nullopt;

  FinalizeInfo info;
  info.message_count = message_count_;
  info.byte_count = byte_count_;
  info.sha256 = digest_.hex();
  info.path = final_path_;
  return info;
}

// --------------------------------------------------------------------------
// Reader
// --------------------------------------------------------------------------

std::optional<Reader> Reader::open(const std::filesystem::path& path) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) return std::nullopt;

  Reader r;
  r.path_ = path;
  // ponytail: whole-file read. A 5-minute capture is tens of MB; switch to mmap
  // or a streaming buffer if multi-GB single captures become normal.
  std::string data;
  std::vector<char> buf(1 << 20);
  while (true) {
    const std::size_t n = std::fread(buf.data(), 1, buf.size(), f);
    if (n == 0) break;
    data.append(buf.data(), n);
  }
  std::fclose(f);

  if (!decode_file_header(data, &r.file_header_)) return std::nullopt;
  r.data_ = std::move(data);
  r.offset_ = r.file_header_.header_size;
  return r;
}

bool Reader::next(Message* out) {
  if (offset_ >= data_.size()) return false;
  if (offset_ + kMessageHeaderSize > data_.size()) {
    truncated_ = true;
    return false;
  }
  std::string_view view(data_);
  MessageHeader h;
  if (!decode_message_header(view.substr(offset_, kMessageHeaderSize), &h)) return false;
  if (h.message_length < kMessageHeaderSize || offset_ + h.message_length > data_.size()) {
    truncated_ = true;
    return false;
  }
  out->header = h;
  out->payload.assign(view.substr(offset_ + kMessageHeaderSize, h.message_length - kMessageHeaderSize));
  last_offset_ = offset_;
  offset_ += h.message_length;
  return true;
}

bool Reader::seek(std::uint64_t offset) {
  if (offset < file_header_.header_size || offset > data_.size()) return false;
  offset_ = offset;
  return true;
}

}  // namespace pmdata::pmdf
