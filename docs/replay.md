# Replay

```bash
pmdata replay ./data/btc5m/2026/08/16/03-50-18-3595692 --speed 100x
```

Replay reads a capture and re-emits its events in order, optionally paced to
wall-clock time. It is the same data the collector wrote — replay never
modifies, repairs or re-derives the event stream.

## Determinism

Events are ordered by **source timestamp**, falling back to the local receive
timestamp when the venue supplied none, with **`capture_sequence` as the
tie-breaker**. Two replays of the same file emit the same events in the same
order, at any speed.

This is not the same as file order. The capture is written in arrival order,
and a venue that batches events can deliver a message whose source timestamp
precedes one already written. Replay puts those back in time order; the
capture keeps the arrival order it actually observed. Both orderings are
available, and neither is lost.

## Speed

| `--speed` | Behaviour |
| --- | --- |
| `1x` | real time |
| `10x`, `100x` | that multiple of real time |
| `max` | as fast as the machine allows (default) |

Pacing is anchored: each event is scheduled against the *first* event's
timestamp and the monotonic clock, so a slow consumer causes the replay to run
late rather than to drift progressively.

## Ranges

```bash
pmdata replay ./capture --from 12:01:00 --to 12:02:00
pmdata replay ./capture --from-sequence 100000 --to-sequence 110000
pmdata replay ./capture --from +30s --to +90s
pmdata replay ./capture --type TRADE --type BOOK_UPDATE
```

Bare times of day resolve against the UTC date of the capture's first event.
`+30s` is relative to the capture start. Filters compose.

## The feed interface

Live collection and replay are designed to expose the same event interface, so
a strategy or backtest can switch between them without rewriting its
market-data handling:

```cpp
namespace pmdata::replay {

class MarketDataFeed {
 public:
  virtual bool next(pmdf::Message* out) = 0;
  virtual const char* mode() const = 0;   // "LIVE" or "REPLAY"
};

}  // namespace pmdata::replay
```

`ReplayFeed` implements it over a capture. Both sides carry the same
`pmdf::Message` — the same header, the same sequences, the same timestamps, the
same payloads — because the collector's normaliser produces exactly what the
capture stores.

```cpp
std::string error;
auto feed = replay::ReplayFeed::open(capture_dir, {.speed = 0.0}, &error);

pmdf::Message message;
while (feed->next(&message)) {
  switch (message.header.type) {
    case pmdf::MessageType::kTrade: {
      pmdf::TradePayload trade;
      if (pmdf::decode(message, &trade)) on_trade(trade);
      break;
    }
    case pmdf::MessageType::kBookUpdate:
      // feed->books() already holds the reconstructed book at this point
      break;
    default:
      break;
  }
}
```

With `maintain_book` (on by default), the feed rebuilds the full order book as
it goes, so `feed->books()` is the exact book state as of the message just
returned — best bid/ask, sizes, midpoint, spread and depth, all as exact
decimals.

## Reading a capture directly

Replay is a convenience over the format, not a gate to it. Anything can read a
PMDF file:

```cpp
auto reader = pmdf::Reader::open("events.pmdf");
pmdf::Message m;
while (reader->next(&m)) { /* ... */ }
if (reader->truncated()) { /* the capture was interrupted */ }
```

The format is documented in [pmdf.md](pmdf.md) precisely so that a reader in
another language is a few hundred lines of work.
