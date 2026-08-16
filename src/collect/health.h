#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "collect/market_task.h"

namespace pmdata::collect {

struct HealthSummary {
  std::vector<TaskSnapshot> tasks;
  std::vector<std::string> waiting;  // families with no active market yet
  std::int64_t runtime_ns = 0;
  std::uint64_t disk_free_bytes = 0;
  std::uint64_t bytes_written = 0;
  bool shutting_down = false;
};

std::string render_status(const HealthSummary& summary);
std::string render_status_json(const HealthSummary& summary);

// Redraws in place on a TTY, appends plainly otherwise.
class StatusDisplay {
 public:
  explicit StatusDisplay(bool enabled);
  void update(const HealthSummary& summary);
  void clear();

 private:
  bool enabled_ = false;
  bool tty_ = false;
  int last_lines_ = 0;
};

std::string format_bytes(std::uint64_t bytes);
std::string format_count(std::uint64_t value);

}  // namespace pmdata::collect
