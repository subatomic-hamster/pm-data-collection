#include "market/types.h"

namespace pmdata::market {

std::string derive_status(const MarketInfo& m, std::int64_t now_ns) {
  if (m.closed || m.archived) return "CLOSED";
  if (m.end_ns != kNoTimestamp && now_ns > m.end_ns) return "ENDED";
  if (m.start_ns != kNoTimestamp && now_ns < m.start_ns) return "UPCOMING";
  return "OPEN";
}

}  // namespace pmdata::market
