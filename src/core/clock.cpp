#include "core/clock.h"

#include <sys/timex.h>
#include <time.h>

#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>

namespace pmdata {
namespace {

constexpr std::int64_t kNsPerSec = 1'000'000'000LL;

std::int64_t clock_ns(clockid_t id) {
  ::timespec ts{};
  if (::clock_gettime(id, &ts) != 0) return kNoTimestamp;
  return static_cast<std::int64_t>(ts.tv_sec) * kNsPerSec + ts.tv_nsec;
}

std::int64_t clock_res_ns(clockid_t id) {
  ::timespec ts{};
  if (::clock_getres(id, &ts) != 0) return 0;
  return static_cast<std::int64_t>(ts.tv_sec) * kNsPerSec + ts.tv_nsec;
}

#ifdef CLOCK_MONOTONIC_RAW
constexpr clockid_t kMonoClock = CLOCK_MONOTONIC_RAW;
constexpr bool kMonoRaw = true;
#else
constexpr clockid_t kMonoClock = CLOCK_MONOTONIC;
constexpr bool kMonoRaw = false;
#endif

std::int64_t pow10i(int n) {
  static constexpr std::int64_t kPow[] = {1LL,
                                          10LL,
                                          100LL,
                                          1'000LL,
                                          10'000LL,
                                          100'000LL,
                                          1'000'000LL,
                                          10'000'000LL,
                                          100'000'000LL,
                                          1'000'000'000LL};
  return (n >= 0 && n <= 9) ? kPow[n] : 1;
}

}  // namespace

const char* to_string(TsPrecision p) {
  switch (p) {
    case TsPrecision::kNone: return "none";
    case TsPrecision::kSeconds: return "seconds";
    case TsPrecision::kMilliseconds: return "milliseconds";
    case TsPrecision::kMicroseconds: return "microseconds";
    case TsPrecision::kNanoseconds: return "nanoseconds";
  }
  return "unknown";
}

SourceTimestamp parse_epoch_timestamp(std::string_view digits) {
  while (!digits.empty() && (digits.front() == ' ' || digits.front() == '"')) digits.remove_prefix(1);
  while (!digits.empty() && (digits.back() == ' ' || digits.back() == '"')) digits.remove_suffix(1);
  if (digits.empty()) return {};
  for (char c : digits) {
    if (c < '0' || c > '9') return {};
  }

  std::int64_t value = 0;
  auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
  if (ec != std::errc{} || ptr != digits.data() + digits.size()) return {};

  switch (digits.size()) {
    case 10: return {value * kNsPerSec, TsPrecision::kSeconds};
    case 13: return {value * 1'000'000LL, TsPrecision::kMilliseconds};
    case 16: return {value * 1'000LL, TsPrecision::kMicroseconds};
    case 19: return {value, TsPrecision::kNanoseconds};
    default: return {};  // never guess a unit we cannot justify
  }
}

SourceTimestamp parse_iso8601(std::string_view text) {
  if (text.size() < 20) return {};
  ::tm tm{};
  int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
  if (std::sscanf(text.data(), "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &s) != 6) return {};
  tm.tm_year = y - 1900;
  tm.tm_mon = mo - 1;
  tm.tm_mday = d;
  tm.tm_hour = h;
  tm.tm_min = mi;
  tm.tm_sec = s;
  const std::int64_t secs = static_cast<std::int64_t>(::timegm(&tm));

  std::int64_t frac_ns = 0;
  auto precision = TsPrecision::kSeconds;
  const auto dot = text.find('.', 19);
  if (dot != std::string_view::npos) {
    std::size_t i = dot + 1;
    int digits = 0;
    std::int64_t frac = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9' && digits < 9) {
      frac = frac * 10 + (text[i] - '0');
      ++digits;
      ++i;
    }
    frac_ns = frac * pow10i(9 - digits);
    if (digits <= 3) {
      precision = TsPrecision::kMilliseconds;
    } else if (digits <= 6) {
      precision = TsPrecision::kMicroseconds;
    } else {
      precision = TsPrecision::kNanoseconds;
    }
  }
  return {secs * kNsPerSec + frac_ns, precision};
}

std::int64_t wall_now_ns() { return clock_ns(CLOCK_REALTIME); }

std::int64_t mono_now_ns() { return clock_ns(kMonoClock); }

ClockDiagnostics probe_clocks() {
  ClockDiagnostics d;
  d.monotonic_raw_available = kMonoRaw && clock_ns(kMonoClock) != kNoTimestamp;
  d.realtime_resolution_ns = clock_res_ns(CLOCK_REALTIME);
  d.monotonic_resolution_ns = clock_res_ns(kMonoClock);

  constexpr int kIterations = 2000;
  const std::int64_t t0 = mono_now_ns();
  for (int i = 0; i < kIterations; ++i) (void)wall_now_ns();
  const std::int64_t t1 = mono_now_ns();
  d.wall_call_cost_ns = (t1 - t0) / kIterations;

  ::timex tx{};
  const int state = ::ntp_adjtime(&tx);
  if (state < 0) {
    d.ntp_status = "unavailable";
  } else {
    d.ntp_synchronised = (state != TIME_ERROR);
    d.ntp_max_error_us = tx.maxerror;
    d.ntp_status = d.ntp_synchronised ? "synchronised" : "unsynchronised";
  }
  return d;
}

std::string format_iso8601(std::int64_t ns, TsPrecision precision) {
  if (ns == kNoTimestamp || precision == TsPrecision::kNone) return "-";
  const std::int64_t secs = ns / kNsPerSec - (ns % kNsPerSec < 0 ? 1 : 0);
  const std::int64_t frac = ns - secs * kNsPerSec;

  ::time_t t = static_cast<::time_t>(secs);
  ::tm tm{};
  ::gmtime_r(&t, &tm);

  std::array<char, 64> buf{};
  int n = std::snprintf(buf.data(), buf.size(), "%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900,
                        tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
  const int digits = static_cast<int>(precision);
  if (digits > 1) {
    n += std::snprintf(buf.data() + n, buf.size() - n, ".%0*lld", digits,
                       static_cast<long long>(frac / pow10i(9 - digits)));
  }
  std::snprintf(buf.data() + n, buf.size() - n, "Z");
  return std::string(buf.data());
}

std::string format_hms(std::int64_t ns) {
  if (ns == kNoTimestamp) return "--:--:--";
  ::time_t t = static_cast<::time_t>(ns / kNsPerSec);
  ::tm tm{};
  ::gmtime_r(&t, &tm);
  std::array<char, 16> buf{};
  std::snprintf(buf.data(), buf.size(), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
  return std::string(buf.data());
}

bool parse_duration(std::string_view text, std::int64_t* out_ns) {
  if (text.empty() || out_ns == nullptr) return false;
  std::int64_t total = 0;
  std::size_t i = 0;
  bool any = false;
  while (i < text.size()) {
    std::int64_t value = 0;
    const std::size_t start = i;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
      value = value * 10 + (text[i] - '0');
      ++i;
    }
    if (i == start) return false;

    std::size_t unit_end = i;
    while (unit_end < text.size() && (text[unit_end] < '0' || text[unit_end] > '9')) ++unit_end;
    const std::string_view unit = text.substr(i, unit_end - i);
    i = unit_end;

    std::int64_t mult = 0;
    if (unit.empty() || unit == "s") {
      mult = kNsPerSec;
    } else if (unit == "ms") {
      mult = 1'000'000LL;
    } else if (unit == "us") {
      mult = 1'000LL;
    } else if (unit == "ns") {
      mult = 1LL;
    } else if (unit == "m") {
      mult = 60LL * kNsPerSec;
    } else if (unit == "h") {
      mult = 3600LL * kNsPerSec;
    } else if (unit == "d") {
      mult = 86400LL * kNsPerSec;
    } else {
      return false;
    }
    total += value * mult;
    any = true;
  }
  if (!any) return false;
  *out_ns = total;
  return true;
}

std::string format_duration(std::int64_t ns) {
  if (ns == kNoTimestamp) return "-";
  const std::int64_t total_s = ns / kNsPerSec;
  std::array<char, 32> buf{};
  std::snprintf(buf.data(), buf.size(), "%02lld:%02lld:%02lld",
                static_cast<long long>(total_s / 3600), static_cast<long long>((total_s / 60) % 60),
                static_cast<long long>(total_s % 60));
  return std::string(buf.data());
}

}  // namespace pmdata
