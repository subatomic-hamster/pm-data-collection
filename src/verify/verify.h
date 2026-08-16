#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "core/clock.h"

namespace pmdata::verify {

enum class Severity { kInfo, kWarning, kError };
const char* to_string(Severity s);

struct Issue {
  Severity severity = Severity::kInfo;
  std::string check;
  std::string detail;
};

struct Report {
  bool ok = false;  // false when any Error was raised
  std::vector<Issue> issues;

  std::string capture_dir;
  std::string events_path;
  std::string status;              // metadata status
  std::string collector_version;
  int schema_version = 0;

  std::uint64_t message_count = 0;
  std::uint64_t snapshot_message_count = 0;
  std::uint64_t trade_count = 0;
  std::uint64_t book_update_count = 0;
  std::uint64_t book_snapshot_count = 0;
  std::uint64_t gap_count = 0;
  std::uint64_t unknown_count = 0;
  std::uint64_t raw_record_count = 0;

  std::uint64_t first_sequence = 0;
  std::uint64_t last_sequence = 0;
  std::int64_t first_event_ns = kNoTimestamp;
  std::int64_t last_event_ns = kNoTimestamp;

  std::uint64_t latency_samples = 0;
  std::int64_t latency_sum_ns = 0;
  std::int64_t latency_max_ns = 0;
  std::int64_t latency_min_ns = 0;

  std::string events_checksum;
  std::uint64_t book_apply_failures = 0;
  std::uint64_t snapshot_divergences = 0;

  std::int64_t mean_latency_ns() const {
    return latency_samples == 0 ? 0 : latency_sum_ns / static_cast<std::int64_t>(latency_samples);
  }
  std::uint64_t error_count() const;
  std::uint64_t warning_count() const;
};

struct Options {
  bool check_checksums = true;
  bool check_book = true;
  bool check_raw = true;
};

// Accepts a capture directory or a bare .pmdf file (fewer checks apply to the
// latter, since there is no metadata or manifest to compare against).
Report verify_capture(const std::filesystem::path& input, const Options& options);

}  // namespace pmdata::verify
