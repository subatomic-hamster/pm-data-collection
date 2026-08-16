#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pmdata {

// Minimal YAML reader for configuration files.
//
// ponytail: deliberately a subset -- nested maps, scalars, and lists of
// scalars, with `#` comments. That covers every documented pmdata config key
// and keeps the build free of another dependency. Swap in yaml-cpp if anchors,
// flow style or multi-line scalars are ever needed.
class ConfigFile {
 public:
  static std::optional<ConfigFile> load(const std::string& path, std::string* error);
  static std::optional<ConfigFile> parse(const std::string& text, std::string* error);

  // Dotted lookup: get_string("collector.output_directory").
  std::optional<std::string> get_string(const std::string& key) const;
  std::optional<bool> get_bool(const std::string& key) const;
  std::optional<std::int64_t> get_int(const std::string& key) const;
  // Accepts "15s", "1h30m", "500ms"; returns nanoseconds.
  std::optional<std::int64_t> get_duration_ns(const std::string& key) const;
  std::vector<std::string> get_list(const std::string& key) const;

  // Keys directly under `prefix`, for open-ended sections such as custom
  // market families.
  std::vector<std::string> child_keys(const std::string& prefix) const;

  bool empty() const { return scalars_.empty() && lists_.empty(); }
  const std::string& path() const { return path_; }

 private:
  std::string path_;
  std::map<std::string, std::string> scalars_;
  std::map<std::string, std::vector<std::string>> lists_;
};

}  // namespace pmdata
