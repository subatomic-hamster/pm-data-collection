#include "collect/health.h"

#include <unistd.h>

#include <array>
#include <boost/json.hpp>
#include <cstdio>
#include <sstream>

#include "core/clock.h"

namespace pmdata::collect {
namespace {

namespace json = boost::json;

}  // namespace

std::string format_bytes(std::uint64_t bytes) {
  static constexpr const char* kUnits[] = {"B", "KB", "MB", "GB", "TB", "PB"};
  double value = static_cast<double>(bytes);
  int unit = 0;
  while (value >= 1024.0 && unit < 5) {
    value /= 1024.0;
    ++unit;
  }
  std::array<char, 32> buf{};
  std::snprintf(buf.data(), buf.size(), value < 10.0 ? "%.1f %s" : "%.0f %s", value, kUnits[unit]);
  return std::string(buf.data());
}

std::string format_count(std::uint64_t value) {
  std::string digits = std::to_string(value);
  std::string out;
  int count = 0;
  for (int i = static_cast<int>(digits.size()) - 1; i >= 0; --i) {
    out.push_back(digits[i]);
    if (++count % 3 == 0 && i > 0) out.push_back(',');
  }
  return std::string(out.rbegin(), out.rend());
}

std::string render_status(const HealthSummary& summary) {
  std::ostringstream out;
  out << "Polymarket Data Collector\n";
  out << "--------------------------------------------------\n";

  for (const auto& t : summary.tasks) {
    out << (t.symbol.empty() ? t.slug : t.symbol) << "\n";
    out << "  Market:       " << t.market_id << "  " << t.slug << "\n";
    out << "  Status:       " << to_string(t.state) << "\n";
    out << "  Events:       " << format_count(t.events) << "\n";
    out << "  Trades:       " << format_count(t.trades) << "\n";
    out << "  Book Updates: " << format_count(t.book_updates) << "\n";
    out << "  Snapshots:    " << format_count(t.snapshots) << "\n";
    std::array<char, 32> rate{};
    std::snprintf(rate.data(), rate.size(), "%.1f/s", t.events_per_second);
    out << "  Rate:         " << rate.data() << "\n";
    out << "  Sequence:     " << t.first_sequence << " -> " << t.last_sequence << "\n";
    out << "  Gaps:         " << t.gaps << (t.reconnects > 0 ? "  (reconnects: " +
                                                                   std::to_string(t.reconnects) + ")"
                                                             : "")
        << "\n";
    out << "  Queue:        " << t.queue_depth
        << (t.backpressure_waits > 0 ? "  backpressure: " + std::to_string(t.backpressure_waits)
                                     : "")
        << "\n";
    out << "  Source Time:  " << format_iso8601(t.last_source_ns, TsPrecision::kMilliseconds)
        << "\n";
    out << "  Receive Time: " << format_iso8601(t.last_receive_ns, TsPrecision::kNanoseconds)
        << "\n";
    if (t.mean_latency_ns != 0) {
      std::array<char, 48> lat{};
      std::snprintf(lat.data(), lat.size(), "%.1f ms",
                    static_cast<double>(t.mean_latency_ns) / 1e6);
      out << "  Mean Latency: " << lat.data() << " (source -> receive)\n";
    }
    out << "  Market Ends:  " << format_iso8601(t.end_ns, TsPrecision::kSeconds) << "\n";
    out << "\n";
  }

  for (const auto& w : summary.waiting) {
    out << w << "\n  Status:       WAITING\n\n";
  }

  out << "Runtime:        " << format_duration(summary.runtime_ns) << "\n";
  out << "Disk Free:      " << format_bytes(summary.disk_free_bytes) << "\n";
  if (summary.shutting_down) {
    out << "Shutdown:       graceful, no new markets will be started\n";
  }
  return out.str();
}

std::string render_status_json(const HealthSummary& summary) {
  json::array tasks;
  for (const auto& t : summary.tasks) {
    json::object o;
    o["symbol"] = t.symbol;
    o["market_id"] = t.market_id;
    o["slug"] = t.slug;
    o["state"] = to_string(t.state);
    o["events"] = t.events;
    o["trades"] = t.trades;
    o["book_updates"] = t.book_updates;
    o["snapshots"] = t.snapshots;
    o["gaps"] = t.gaps;
    o["reconnects"] = t.reconnects;
    o["queue_depth"] = t.queue_depth;
    o["backpressure_waits"] = t.backpressure_waits;
    o["first_sequence"] = t.first_sequence;
    o["last_sequence"] = t.last_sequence;
    o["events_per_second"] = t.events_per_second;
    o["mean_latency_ns"] = t.mean_latency_ns;
    o["last_source_timestamp"] = format_iso8601(t.last_source_ns, TsPrecision::kMilliseconds);
    o["last_receive_timestamp"] = format_iso8601(t.last_receive_ns, TsPrecision::kNanoseconds);
    o["capture_dir"] = t.capture_dir;
    tasks.push_back(o);
  }

  json::array waiting;
  for (const auto& w : summary.waiting) waiting.push_back(json::string(w));

  json::object root;
  root["tasks"] = tasks;
  root["waiting"] = waiting;
  root["runtime_ns"] = summary.runtime_ns;
  root["disk_free_bytes"] = summary.disk_free_bytes;
  root["shutting_down"] = summary.shutting_down;
  return json::serialize(root);
}

StatusDisplay::StatusDisplay(bool enabled)
    : enabled_(enabled), tty_(::isatty(STDOUT_FILENO) == 1) {}

void StatusDisplay::update(const HealthSummary& summary) {
  if (!enabled_) return;
  const std::string text = render_status(summary);

  if (tty_ && last_lines_ > 0) {
    std::printf("\033[%dA\033[J", last_lines_);
  }
  std::fputs(text.c_str(), stdout);
  std::fflush(stdout);

  last_lines_ = 0;
  for (char c : text) {
    if (c == '\n') ++last_lines_;
  }
}

void StatusDisplay::clear() {
  if (!enabled_ || !tty_ || last_lines_ == 0) return;
  std::printf("\033[%dA\033[J", last_lines_);
  std::fflush(stdout);
  last_lines_ = 0;
}

}  // namespace pmdata::collect
