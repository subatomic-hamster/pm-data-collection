#include "core/decimal.h"

#include <algorithm>
#include <array>

namespace pmdata {
namespace {

__int128 pow10_128(int n) {
  __int128 r = 1;
  for (int i = 0; i < n; ++i) r *= 10;
  return r;
}

std::string i128_to_string(__int128 v) {
  if (v == 0) return "0";
  const bool neg = v < 0;
  unsigned __int128 u = neg ? static_cast<unsigned __int128>(-(v + 1)) + 1
                            : static_cast<unsigned __int128>(v);
  std::array<char, 48> buf{};
  int i = static_cast<int>(buf.size());
  while (u != 0) {
    buf[--i] = static_cast<char>('0' + static_cast<int>(u % 10));
    u /= 10;
  }
  std::string s(buf.data() + i, buf.size() - i);
  return neg ? "-" + s : s;
}

}  // namespace

std::optional<Decimal> Decimal::parse(std::string_view text) {
  if (text.empty()) return std::nullopt;

  bool neg = false;
  std::size_t i = 0;
  if (text[i] == '+' || text[i] == '-') {
    neg = (text[i] == '-');
    ++i;
  }

  std::int64_t unscaled = 0;
  int scale = 0;
  bool seen_digit = false;
  bool in_fraction = false;

  for (; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '.') {
      if (in_fraction) return std::nullopt;
      in_fraction = true;
      continue;
    }
    if (c < '0' || c > '9') return std::nullopt;  // exponents/spaces rejected
    if (unscaled > (INT64_MAX - 9) / 10) return std::nullopt;
    unscaled = unscaled * 10 + (c - '0');
    seen_digit = true;
    if (in_fraction) {
      if (++scale > kMaxScale) return std::nullopt;
    }
  }
  if (!seen_digit) return std::nullopt;
  return Decimal(neg ? -unscaled : unscaled, static_cast<std::uint8_t>(scale));
}

std::string Decimal::str() const { return scaled_to_string(unscaled_, scale_); }

__int128 Decimal::as_scaled(std::uint8_t target_scale) const {
  if (target_scale >= scale_) return static_cast<__int128>(unscaled_) * pow10_128(target_scale - scale_);
  return static_cast<__int128>(unscaled_) / pow10_128(scale_ - target_scale);
}

double Decimal::to_double() const {
  double d = static_cast<double>(unscaled_);
  for (int i = 0; i < scale_; ++i) d /= 10.0;
  return d;
}

std::strong_ordering Decimal::operator<=>(const Decimal& other) const {
  const std::uint8_t s = std::max(scale_, other.scale_);
  const __int128 a = as_scaled(s);
  const __int128 b = other.as_scaled(s);
  if (a < b) return std::strong_ordering::less;
  if (a > b) return std::strong_ordering::greater;
  return std::strong_ordering::equal;
}

Decimal Decimal::operator+(const Decimal& other) const {
  const std::uint8_t s = std::max(scale_, other.scale_);
  return Decimal(static_cast<std::int64_t>(as_scaled(s) + other.as_scaled(s)), s);
}

Decimal Decimal::operator-(const Decimal& other) const {
  const std::uint8_t s = std::max(scale_, other.scale_);
  return Decimal(static_cast<std::int64_t>(as_scaled(s) - other.as_scaled(s)), s);
}

std::string scaled_to_string(__int128 value, std::uint8_t scale) {
  if (scale == 0) return i128_to_string(value);

  const bool neg = value < 0;
  const __int128 abs_v = neg ? -value : value;
  const __int128 div = pow10_128(scale);
  std::string int_part = i128_to_string(abs_v / div);
  std::string frac_part = i128_to_string(abs_v % div);
  if (frac_part.size() < scale) frac_part.insert(0, scale - frac_part.size(), '0');

  std::string out;
  out.reserve(int_part.size() + frac_part.size() + 2);
  if (neg) out.push_back('-');
  out += int_part;
  out.push_back('.');
  out += frac_part;
  return out;
}

}  // namespace pmdata
