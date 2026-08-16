#include <boost/test/unit_test.hpp>

#include "core/clock.h"
#include "core/decimal.h"
#include "core/hash.h"

using namespace pmdata;

BOOST_AUTO_TEST_SUITE(decimal_suite)

BOOST_AUTO_TEST_CASE(parses_and_round_trips_exactly) {
  for (const char* text : {"0.08", "33343.4", "0", "1", "0.001", "-0.5", "219.217767", "1000000"}) {
    const auto d = Decimal::parse(text);
    BOOST_REQUIRE_MESSAGE(d.has_value(), text);
    BOOST_CHECK_EQUAL(d->str(), text);
  }
}

BOOST_AUTO_TEST_CASE(rejects_non_exact_forms) {
  for (const char* text : {"", "1e5", "1.2.3", "abc", " 1", "0x10", "1,5"}) {
    BOOST_CHECK_MESSAGE(!Decimal::parse(text).has_value(), text);
  }
}

BOOST_AUTO_TEST_CASE(compares_across_scales) {
  const auto a = *Decimal::parse("0.10");
  const auto b = *Decimal::parse("0.1");
  const auto c = *Decimal::parse("0.09");
  BOOST_CHECK(a == b);
  BOOST_CHECK(c < b);
  BOOST_CHECK(b > c);
  BOOST_CHECK_EQUAL((a + c).str(), "0.19");
  BOOST_CHECK_EQUAL((b - c).str(), "0.01");
}

BOOST_AUTO_TEST_CASE(no_binary_float_drift) {
  // 0.1 + 0.2 == 0.3 exactly, which binary floating point cannot promise.
  const auto sum = *Decimal::parse("0.1") + *Decimal::parse("0.2");
  BOOST_CHECK_EQUAL(sum.str(), "0.3");
  BOOST_CHECK(sum == *Decimal::parse("0.30"));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(clock_suite)

BOOST_AUTO_TEST_CASE(infers_epoch_precision_from_digit_count) {
  const auto ms = parse_epoch_timestamp("1786849307175");
  BOOST_REQUIRE(ms.present());
  BOOST_CHECK(ms.precision == TsPrecision::kMilliseconds);
  BOOST_CHECK_EQUAL(ms.ns, 1786849307175LL * 1'000'000LL);

  const auto s = parse_epoch_timestamp("1786849307");
  BOOST_CHECK(s.precision == TsPrecision::kSeconds);

  const auto us = parse_epoch_timestamp("1786849307175123");
  BOOST_CHECK(us.precision == TsPrecision::kMicroseconds);
  BOOST_CHECK_EQUAL(us.ns, 1786849307175123LL * 1'000LL);

  const auto ns = parse_epoch_timestamp("1786849307175123456");
  BOOST_CHECK(ns.precision == TsPrecision::kNanoseconds);
  BOOST_CHECK_EQUAL(ns.ns, 1786849307175123456LL);
}

BOOST_AUTO_TEST_CASE(refuses_to_guess_unknown_units) {
  BOOST_CHECK(!parse_epoch_timestamp("12345").present());
  BOOST_CHECK(!parse_epoch_timestamp("").present());
  BOOST_CHECK(!parse_epoch_timestamp("17868493071x5").present());
}

BOOST_AUTO_TEST_CASE(formats_at_declared_precision_only) {
  const std::int64_t ns = 1786849307175000000LL;
  BOOST_CHECK_EQUAL(format_iso8601(ns, TsPrecision::kMilliseconds), "2026-08-16T03:01:47.175Z");
  BOOST_CHECK_EQUAL(format_iso8601(ns, TsPrecision::kSeconds), "2026-08-16T03:01:47Z");
  BOOST_CHECK_EQUAL(format_iso8601(ns, TsPrecision::kNanoseconds), "2026-08-16T03:01:47.175000000Z");
  BOOST_CHECK_EQUAL(format_iso8601(kNoTimestamp, TsPrecision::kNanoseconds), "-");
}

BOOST_AUTO_TEST_CASE(parses_iso8601_with_native_precision) {
  const auto t = parse_iso8601("2026-08-15T22:00:01.123Z");
  BOOST_REQUIRE(t.present());
  BOOST_CHECK(t.precision == TsPrecision::kMilliseconds);
  BOOST_CHECK_EQUAL(format_iso8601(t.ns, TsPrecision::kMilliseconds), "2026-08-15T22:00:01.123Z");
}

BOOST_AUTO_TEST_CASE(monotonic_clock_never_goes_backwards) {
  std::int64_t prev = mono_now_ns();
  for (int i = 0; i < 1000; ++i) {
    const std::int64_t now = mono_now_ns();
    BOOST_REQUIRE_GE(now, prev);
    prev = now;
  }
  const auto diag = probe_clocks();
  BOOST_CHECK_GT(diag.realtime_resolution_ns, 0);
  BOOST_CHECK_LT(diag.wall_call_cost_ns, 10'000);  // vDSO path, not a syscall
}

BOOST_AUTO_TEST_CASE(parses_durations) {
  std::int64_t ns = 0;
  BOOST_CHECK(parse_duration("15s", &ns));
  BOOST_CHECK_EQUAL(ns, 15'000'000'000LL);
  BOOST_CHECK(parse_duration("1h30m", &ns));
  BOOST_CHECK_EQUAL(ns, 5400LL * 1'000'000'000LL);
  BOOST_CHECK(parse_duration("500ms", &ns));
  BOOST_CHECK_EQUAL(ns, 500'000'000LL);
  BOOST_CHECK(parse_duration("30", &ns));
  BOOST_CHECK_EQUAL(ns, 30'000'000'000LL);
  BOOST_CHECK(!parse_duration("abc", &ns));
  BOOST_CHECK(!parse_duration("10x", &ns));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(hash_suite)

BOOST_AUTO_TEST_CASE(sha256_matches_known_vector) {
  Sha256 h;
  h.update("abc");
  BOOST_CHECK_EQUAL(h.hex(), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

BOOST_AUTO_TEST_SUITE_END()
