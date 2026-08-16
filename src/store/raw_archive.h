#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

namespace pmdata::store {

// Byte-for-byte archive of everything the WebSocket delivered.
//
// Record layout (little-endian), appended in arrival order:
//   u32 payload_len | u64 capture_sequence | i64 receive_wall_ns
//   i64 receive_mono_ns | u32 connection_id | u8 direction | payload bytes
//
// The normalized PMDF stream is derived from this; this file is what makes the
// derivation checkable and re-runnable.
inline constexpr char kRawMagic[8] = {'P', 'M', 'R', 'A', 'W', '1', '\0', '\0'};
inline constexpr std::size_t kRawRecordHeaderSize = 33;

struct RawRecord {
  std::uint64_t capture_sequence = 0;
  std::int64_t receive_wall_ns = 0;
  std::int64_t receive_mono_ns = 0;
  std::uint32_t connection_id = 0;
  std::uint8_t direction = 0;  // 0 inbound, 1 outbound
  std::string payload;
};

class RawWriter {
 public:
  ~RawWriter();
  bool open(const std::filesystem::path& path);
  bool write(const RawRecord& record);
  bool flush();
  std::optional<std::string> finalize();  // returns sha256 of the file
  bool is_open() const { return file_ != nullptr; }
  std::uint64_t record_count() const { return count_; }
  std::uint64_t byte_count() const { return bytes_; }

 private:
  std::FILE* file_ = nullptr;
  std::filesystem::path final_path_;
  std::filesystem::path partial_path_;
  std::uint64_t count_ = 0;
  std::uint64_t bytes_ = 0;
};

class RawReader {
 public:
  static std::optional<RawReader> open(const std::filesystem::path& path);
  bool next(RawRecord* out);
  bool truncated() const { return truncated_; }

 private:
  std::string data_;
  std::size_t offset_ = 0;
  bool truncated_ = false;
};

}  // namespace pmdata::store
