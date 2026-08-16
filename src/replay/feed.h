#pragma once

#include "pmdf/pmdf.h"

namespace pmdata::replay {

// The single event interface a strategy or backtest sees, whichever side it is
// wired to. ReplayFeed implements it over a capture; a live feed implements it
// over the collector's normalized output. Both emit exactly the same
// pmdf::Message, so switching LIVE <-> REPLAY changes nothing above this line.
class MarketDataFeed {
 public:
  virtual ~MarketDataFeed() = default;

  // Returns false once the feed is exhausted (replay) or stopped (live).
  virtual bool next(pmdf::Message* out) = 0;

  // "LIVE" or "REPLAY".
  virtual const char* mode() const = 0;
};

}  // namespace pmdata::replay
