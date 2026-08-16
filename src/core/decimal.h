#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pmdata {

// Exact base-10 decimal: value = unscaled * 10^-scale.
//
// Prices and sizes are never held as binary floating point in the canonical
// path. The *original upstream text* is what gets written to PMDF; this type
// exists so the book engine and analytics can do exact arithmetic and ordering
// on those values. to_double() is provided only for derived/export artefacts
// and is deliberately not used anywhere in the capture path.
class Decimal {
 public:
  Decimal() = default;
  Decimal(std::int64_t unscaled, std::uint8_t scale) : unscaled_(unscaled), scale_(scale) {}

  // Accepts optional sign, digits, optional fraction. Rejects exponents,
  // whitespace, and anything that would not round-trip exactly.
  static std::optional<Decimal> parse(std::string_view text);

  std::int64_t unscaled() const { return unscaled_; }
  std::uint8_t scale() const { return scale_; }
  bool is_zero() const { return unscaled_ == 0; }
  bool is_negative() const { return unscaled_ < 0; }

  // Canonical text: no trailing fractional zeros beyond the stored scale, no
  // exponent. parse(x).str() == x for any canonically formatted x.
  std::string str() const;

  // Widest exact form; used for cross-scale comparison and accumulation.
  __int128 as_scaled(std::uint8_t target_scale) const;

  // Lossy on purpose. Exports and analytics only.
  double to_double() const;

  std::strong_ordering operator<=>(const Decimal& other) const;
  bool operator==(const Decimal& other) const { return (*this <=> other) == std::strong_ordering::equal; }

  Decimal operator+(const Decimal& other) const;
  Decimal operator-(const Decimal& other) const;

  static constexpr std::uint8_t kMaxScale = 18;

 private:
  std::int64_t unscaled_ = 0;
  std::uint8_t scale_ = 0;
};

// Renders a __int128 accumulated at `scale` back to exact decimal text.
std::string scaled_to_string(__int128 value, std::uint8_t scale);

}  // namespace pmdata
