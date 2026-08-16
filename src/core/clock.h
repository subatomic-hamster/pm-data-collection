#pragma once

#include <cstdint>
#include <string>
#include <string_view>

// Timestamp semantics for the whole collector.
//
// There are two families of timestamps and they must never be conflated:
//
//   source_*   -- values produced upstream (Polymarket). Preserved at the
//                 precision Polymarket actually sends, no more. Today that is
//                 millisecond epoch integers; the representation below is
//                 nanosecond-wide so a future upstream upgrade to micro- or
//                 nanoseconds is preserved automatically.
//   receive_*  -- values produced by *this host's* clock when the collector
//                 observed the message. Nanosecond resolution where the OS
//                 provides it. This says nothing about the precision of the
//                 upstream event.
namespace pmdata {

// Declared precision of a source timestamp, in decimal digits after seconds.
enum class TsPrecision : std::uint8_t {
  kNone = 0,
  kSeconds = 1,
  kMilliseconds = 3,
  kMicroseconds = 6,
  kNanoseconds = 9,
};

const char* to_string(TsPrecision p);

// Sentinel for "upstream did not provide a timestamp". Never fabricated.
inline constexpr std::int64_t kNoTimestamp = INT64_MIN;

struct SourceTimestamp {
  std::int64_t ns = kNoTimestamp;         // scaled up to nanoseconds
  TsPrecision precision = TsPrecision::kNone;  // precision actually supplied

  bool present() const { return ns != kNoTimestamp; }
};

// Parses an epoch integer whose unit is inferred from its digit count:
// 10 digits = seconds, 13 = milliseconds, 16 = microseconds, 19 = nanoseconds.
// Anything else is rejected rather than guessed at.
SourceTimestamp parse_epoch_timestamp(std::string_view digits);

// Parses an ISO-8601 instant ("2026-08-15T22:00:01.123Z"), preserving the
// fractional precision that was written.
SourceTimestamp parse_iso8601(std::string_view text);

// CLOCK_REALTIME in nanoseconds. Comparable with upstream timestamps, subject
// to host clock synchronisation quality (see ClockDiagnostics).
std::int64_t wall_now_ns();

// CLOCK_MONOTONIC_RAW where available, otherwise CLOCK_MONOTONIC. Never steps;
// use for interval/latency measurement, never for absolute time.
std::int64_t mono_now_ns();

struct ClockDiagnostics {
  bool monotonic_raw_available = false;
  std::int64_t realtime_resolution_ns = 0;
  std::int64_t monotonic_resolution_ns = 0;
  // Cost of one wall_now_ns() call, measured. High values mean the vDSO is not
  // being used and receive timestamps carry meaningful overhead.
  std::int64_t wall_call_cost_ns = 0;
  bool ntp_synchronised = false;
  std::int64_t ntp_max_error_us = 0;
  std::string ntp_status;
};

ClockDiagnostics probe_clocks();

// ISO-8601 UTC rendering at the given precision. kNone renders as "-".
std::string format_iso8601(std::int64_t ns, TsPrecision precision = TsPrecision::kNanoseconds);

// Compact "HH:MM:SS" for status displays.
std::string format_hms(std::int64_t ns);

// "1h30m", "45s", "500ms" -> nanoseconds. Returns false on malformed input.
bool parse_duration(std::string_view text, std::int64_t* out_ns);
std::string format_duration(std::int64_t ns);

}  // namespace pmdata
