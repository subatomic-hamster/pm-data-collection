#include "store/raw_archive.h"

#include <unistd.h>

#include <cstring>
#include <vector>

#include "core/hash.h"

namespace pmdata::store {
namespace {

template <typename T>
void put_le(std::string* out, T v) {
  char buf[sizeof(T)];
  std::memcpy(buf, &v, sizeof(T));
  out->append(buf, sizeof(T));
}

template <typename T>
T get_le(const std::string& bytes, std::size_t offset) {
  T v{};
  std::memcpy(&v, bytes.data() + offset, sizeof(T));
  return v;
}

}  // namespace

RawWriter::~RawWriter() {
  if (file_ != nullptr) std::fclose(file_);
}

bool RawWriter::open(const std::filesystem::path& path) {
  final_path_ = path;
  partial_path_ = path;
  partial_path_ += ".partial";

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);

  file_ = std::fopen(partial_path_.c_str(), "wb");
  if (file_ == nullptr) return false;
  std::setvbuf(file_, nullptr, _IOFBF, 1 << 20);
  if (std::fwrite(kRawMagic, 1, sizeof(kRawMagic), file_) != sizeof(kRawMagic)) return false;
  bytes_ = sizeof(kRawMagic);
  count_ = 0;
  return true;
}

bool RawWriter::write(const RawRecord& record) {
  if (file_ == nullptr) return false;
  std::string header;
  header.reserve(kRawRecordHeaderSize);
  put_le(&header, static_cast<std::uint32_t>(record.payload.size()));
  put_le(&header, record.capture_sequence);
  put_le(&header, record.receive_wall_ns);
  put_le(&header, record.receive_mono_ns);
  put_le(&header, record.connection_id);
  header.push_back(static_cast<char>(record.direction));

  if (std::fwrite(header.data(), 1, header.size(), file_) != header.size()) return false;
  if (!record.payload.empty() &&
      std::fwrite(record.payload.data(), 1, record.payload.size(), file_) != record.payload.size()) {
    return false;
  }
  bytes_ += header.size() + record.payload.size();
  ++count_;
  return true;
}

bool RawWriter::flush() { return file_ != nullptr && std::fflush(file_) == 0; }

std::optional<std::string> RawWriter::finalize() {
  if (file_ == nullptr) return std::nullopt;
  if (std::fflush(file_) != 0) return std::nullopt;
  ::fdatasync(::fileno(file_));
  std::fclose(file_);
  file_ = nullptr;

  std::error_code ec;
  std::filesystem::rename(partial_path_, final_path_, ec);
  if (ec) return std::nullopt;
  return sha256_file(final_path_);
}

std::optional<RawReader> RawReader::open(const std::filesystem::path& path) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) return std::nullopt;

  RawReader r;
  std::vector<char> buf(1 << 20);
  while (true) {
    const std::size_t n = std::fread(buf.data(), 1, buf.size(), f);
    if (n == 0) break;
    r.data_.append(buf.data(), n);
  }
  std::fclose(f);

  if (r.data_.size() < sizeof(kRawMagic) ||
      std::memcmp(r.data_.data(), kRawMagic, sizeof(kRawMagic)) != 0) {
    return std::nullopt;
  }
  r.offset_ = sizeof(kRawMagic);
  return r;
}

bool RawReader::next(RawRecord* out) {
  if (offset_ >= data_.size()) return false;
  if (offset_ + kRawRecordHeaderSize > data_.size()) {
    truncated_ = true;
    return false;
  }
  const auto len = get_le<std::uint32_t>(data_, offset_);
  if (offset_ + kRawRecordHeaderSize + len > data_.size()) {
    truncated_ = true;
    return false;
  }
  out->capture_sequence = get_le<std::uint64_t>(data_, offset_ + 4);
  out->receive_wall_ns = get_le<std::int64_t>(data_, offset_ + 12);
  out->receive_mono_ns = get_le<std::int64_t>(data_, offset_ + 20);
  out->connection_id = get_le<std::uint32_t>(data_, offset_ + 28);
  out->direction = static_cast<std::uint8_t>(data_[offset_ + 32]);
  out->payload.assign(data_, offset_ + kRawRecordHeaderSize, len);
  offset_ += kRawRecordHeaderSize + len;
  return true;
}

}  // namespace pmdata::store
