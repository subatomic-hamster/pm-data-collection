#include "core/config.h"

#include <cstdio>
#include <vector>

#include "core/clock.h"

namespace pmdata {
namespace {

std::string trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
    s.remove_suffix(1);
  }
  return std::string(s);
}

std::string strip_quotes(std::string s) {
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                        (s.front() == '\'' && s.back() == '\''))) {
    return s.substr(1, s.size() - 2);
  }
  return s;
}

// Strips a trailing comment that is not inside quotes.
std::string strip_comment(const std::string& line) {
  bool in_single = false;
  bool in_double = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (c == '\'' && !in_double) in_single = !in_single;
    if (c == '"' && !in_single) in_double = !in_double;
    if (c == '#' && !in_single && !in_double) {
      return line.substr(0, i);
    }
  }
  return line;
}

int indent_of(const std::string& line) {
  int n = 0;
  for (char c : line) {
    if (c == ' ') {
      ++n;
    } else if (c == '\t') {
      n += 2;
    } else {
      break;
    }
  }
  return n;
}

}  // namespace

std::optional<ConfigFile> ConfigFile::parse(const std::string& text, std::string* error) {
  ConfigFile config;
  std::vector<std::pair<int, std::string>> stack;  // (indent, key)
  std::string list_key;
  int list_indent = -1;
  int line_number = 0;

  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t eol = text.find('\n', pos);
    const std::string raw = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
    pos = (eol == std::string::npos) ? text.size() + 1 : eol + 1;
    ++line_number;

    const std::string line = strip_comment(raw);
    const std::string content = trim(line);
    if (content.empty()) continue;

    const int indent = indent_of(line);

    if (content.front() == '-') {
      if (list_key.empty() || indent < list_indent) {
        if (error != nullptr) {
          *error = "line " + std::to_string(line_number) + ": list item outside a list";
        }
        return std::nullopt;
      }
      config.lists_[list_key].push_back(strip_quotes(trim(content.substr(1))));
      continue;
    }

    const auto colon = content.find(':');
    if (colon == std::string::npos) {
      if (error != nullptr) {
        *error = "line " + std::to_string(line_number) + ": expected 'key: value'";
      }
      return std::nullopt;
    }

    while (!stack.empty() && stack.back().first >= indent) stack.pop_back();

    const std::string key = trim(content.substr(0, colon));
    const std::string value = strip_quotes(trim(content.substr(colon + 1)));

    std::string full;
    for (const auto& [level, name] : stack) full += name + ".";
    full += key;

    if (value.empty()) {
      // Either a nested map or the header of a list.
      stack.emplace_back(indent, key);
      list_key = full;
      list_indent = indent;
    } else {
      config.scalars_[full] = value;
      list_key.clear();
      list_indent = -1;
    }
  }
  return config;
}

std::optional<ConfigFile> ConfigFile::load(const std::string& path, std::string* error) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    if (error != nullptr) *error = "cannot open " + path;
    return std::nullopt;
  }
  std::string text;
  std::vector<char> buf(1 << 16);
  while (true) {
    const std::size_t n = std::fread(buf.data(), 1, buf.size(), f);
    if (n == 0) break;
    text.append(buf.data(), n);
  }
  std::fclose(f);

  auto config = parse(text, error);
  if (config) config->path_ = path;
  return config;
}

std::optional<std::string> ConfigFile::get_string(const std::string& key) const {
  const auto it = scalars_.find(key);
  if (it == scalars_.end()) return std::nullopt;
  return it->second;
}

std::optional<bool> ConfigFile::get_bool(const std::string& key) const {
  const auto value = get_string(key);
  if (!value) return std::nullopt;
  if (*value == "true" || *value == "yes" || *value == "on" || *value == "1") return true;
  if (*value == "false" || *value == "no" || *value == "off" || *value == "0") return false;
  return std::nullopt;
}

std::optional<std::int64_t> ConfigFile::get_int(const std::string& key) const {
  const auto value = get_string(key);
  if (!value) return std::nullopt;
  try {
    return std::stoll(*value);
  } catch (...) {
    return std::nullopt;
  }
}

std::optional<std::int64_t> ConfigFile::get_duration_ns(const std::string& key) const {
  const auto value = get_string(key);
  if (!value) return std::nullopt;
  std::int64_t ns = 0;
  if (!parse_duration(*value, &ns)) return std::nullopt;
  return ns;
}

std::vector<std::string> ConfigFile::get_list(const std::string& key) const {
  const auto it = lists_.find(key);
  if (it == lists_.end()) return {};
  return it->second;
}

std::vector<std::string> ConfigFile::child_keys(const std::string& prefix) const {
  std::vector<std::string> out;
  const std::string needle = prefix + ".";
  for (const auto& [key, value] : scalars_) {
    if (!key.starts_with(needle)) continue;
    const std::string rest = key.substr(needle.size());
    if (rest.find('.') == std::string::npos) out.push_back(rest);
  }
  return out;
}

}  // namespace pmdata
