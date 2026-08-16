#include "core/log.h"

#include <unistd.h>

#include <cstdio>
#include <mutex>

#include "core/clock.h"

namespace pmdata {
namespace {

LogOptions g_options;
std::mutex g_mutex;

const char* level_name(LogLevel l) {
  switch (l) {
    case LogLevel::kTrace: return "TRACE";
    case LogLevel::kDebug: return "DEBUG";
    case LogLevel::kInfo: return "INFO";
    case LogLevel::kWarn: return "WARN";
    case LogLevel::kError: return "ERROR";
    case LogLevel::kOff: return "OFF";
  }
  return "?";
}

const char* level_colour(LogLevel l) {
  switch (l) {
    case LogLevel::kTrace: return "\033[90m";
    case LogLevel::kDebug: return "\033[36m";
    case LogLevel::kInfo: return "\033[32m";
    case LogLevel::kWarn: return "\033[33m";
    case LogLevel::kError: return "\033[31m";
    default: return "";
  }
}

std::string scalar_to_text(const boost::json::value& v) {
  if (v.is_string()) return std::string(v.get_string());
  return boost::json::serialize(v);
}

}  // namespace

void log_init(const LogOptions& options) {
  std::lock_guard lock(g_mutex);
  g_options = options;
  if (g_options.colour && ::isatty(STDERR_FILENO) != 1) g_options.colour = false;
}

LogLevel log_level() { return g_options.level; }

void log_event(LogLevel level, std::string_view event, boost::json::object fields) {
  if (level < g_options.level || g_options.level == LogLevel::kOff) return;

  const std::int64_t now = wall_now_ns();
  std::string line;
  if (g_options.json) {
    boost::json::object obj;
    obj["ts"] = format_iso8601(now, TsPrecision::kNanoseconds);
    obj["level"] = level_name(level);
    obj["event"] = std::string(event);
    for (auto& [k, v] : fields) obj[k] = v;
    line = boost::json::serialize(obj);
  } else {
    line.reserve(128);
    if (g_options.colour) line += level_colour(level);
    line += format_hms(now);
    line += ' ';
    line += level_name(level);
    if (g_options.colour) line += "\033[0m";
    line += ' ';
    line += event;
    for (auto& [k, v] : fields) {
      line += ' ';
      line += std::string(k);
      line += '=';
      line += scalar_to_text(v);
    }
  }
  line += '\n';

  std::lock_guard lock(g_mutex);
  std::fwrite(line.data(), 1, line.size(), stderr);
  std::fflush(stderr);
}

}  // namespace pmdata
