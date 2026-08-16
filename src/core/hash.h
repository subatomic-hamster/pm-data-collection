#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace pmdata {

// Incremental SHA-256 (OpenSSL EVP under the hood).
class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(Sha256&&) noexcept;
  Sha256& operator=(Sha256&&) noexcept;

  void update(const void* data, std::size_t len);
  void update(std::string_view s) { update(s.data(), s.size()); }
  std::string hex();  // finalises; further updates are undefined

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Returns lowercase hex digest, or an empty string if the file is unreadable.
std::string sha256_file(const std::filesystem::path& path);

std::uint32_t crc32_bytes(const void* data, std::size_t len);

}  // namespace pmdata
