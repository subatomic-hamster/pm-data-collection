# pmdata — Polymarket market data collector

A market-data capture engine for Polymarket, built the way an exchange feed
handler is built: capture everything once, preserve it exactly, and derive
everything else later.

It collects the CLOB market channel over WebSocket, normalises it into a
versioned binary format (PMDF), reconstructs the full order book, detects and
recovers from gaps, and gives you replay, verification and export on top of the
same canonical capture.

```bash
pmdata collect --market BTC5M          # follow the BTC 5-minute family, indefinitely
pmdata inspect  ./data/btc5m/.../       # what did we capture?
pmdata verify   ./data/btc5m/.../       # is it intact? (nonzero exit if not)
pmdata replay   ./data/btc5m/.../ --speed 100x
pmdata export   ./data/btc5m/.../ --format parquet --view trades
```

## What it does

- **Follows rolling markets.** `--market BTC5M` does not mean "the market open
  right now" — it means the BTC 5-minute *family*, forever. The collector
  discovers each new market, pre-warms it before the previous one ends, and
  runs both simultaneously through the handover.
- **Captures the whole feed.** Book snapshots, price-level changes, trades,
  best bid/ask, tick-size changes, market lifecycle events, heartbeats and
  connection events. Event types it does not recognise are stored whole as
  `UNKNOWN_RAW_EVENT` rather than dropped.
- **Keeps the raw bytes.** Every frame is archived verbatim alongside the
  normalised stream, so the normalisation is checkable and re-runnable.
- **Is honest about time.** Source timestamps are preserved at exactly the
  precision Polymarket publishes (milliseconds today). Local receive timestamps
  are nanosecond-resolution host clock readings and are never presented as
  exchange time. See [docs/pmdf.md](docs/pmdf.md#timestamps).
- **Never silently tolerates a gap.** Polymarket's market channel carries no
  sequence number, so gaps are detected from connection events and from the
  reconstructed book diverging from the venue's own reported best bid/ask.
  Every suspicion is recorded, and recovery is a snapshot plus replayed deltas.
- **Does not round anything.** Prices and sizes are stored as the exact decimal
  text the venue sent. No binary floats anywhere in the capture path.

## Install

Requirements: a C++23 compiler (GCC 14+/Clang 18+), CMake 3.24+, Ninja, Boost
1.80+ (json, program_options, and for tests unit_test_framework), OpenSSL 3,
zlib and libcurl. SQLite is used for the capture index and is fetched
automatically if your system has no development headers.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure
sudo cmake --install build      # optional
```

The test suite runs entirely off recorded fixtures — it never contacts
Polymarket.

## Quick start

```bash
# Is everything reachable and sane?
pmdata doctor

# What is BTC5M right now, and what comes next?
pmdata markets --market BTC5M

# Collect for an hour, then finish the market in flight and exit.
pmdata collect --market BTC5M --duration 1h

# Several families and an explicit market at once.
pmdata collect --market BTC5M --market ETH5M --market-id 3595692

# Ctrl+C once: finish the active market(s), flush, verify, exit.
# Ctrl+C twice: stop now.
```

Captures land in a time-addressed tree:

```
data/btc5m/2026/08/16/03-50-18-3595692/
├── metadata.json      market metadata, capture stats, checksums, clock diagnostics
├── events.pmdf        canonical event stream
├── snapshots.pmdf     periodic reconstructed book snapshots
├── raw/raw.rawlog     verbatim upstream frames
└── checksums.sha256
```

## Documentation

| Document | What's in it |
| --- | --- |
| [architecture.md](docs/architecture.md) | Module map and the ingest pipeline |
| [pmdf.md](docs/pmdf.md) | Binary format, message types, timestamps, sequencing |
| [collection.md](docs/collection.md) | Collecting, gaps, recovery, shutdown, backpressure |
| [rolling-markets.md](docs/rolling-markets.md) | Market families, pre-warming, overlap |
| [cli.md](docs/cli.md) | Every command and option |
| [replay.md](docs/replay.md) | Deterministic replay and the feed interface |
| [exports.md](docs/exports.md) | Views, formats and derived analytics |
| [troubleshooting.md](docs/troubleshooting.md) | When something looks wrong |
| [development.md](docs/development.md) | Building, testing, extending to new venues |

## A note on precision

The collector records source timestamps at the maximum precision provided by
Polymarket, and records local receive timestamps at the highest practical host
clock resolution. These are different things and the format keeps them apart.

Polymarket's market channel publishes **millisecond** event timestamps. A
capture's nanosecond `receive_timestamp_ns` says when *this host observed* the
message — it is not, and is never labelled as, exchange time. No part of this
project manufactures precision the venue did not provide.

## Licence

See the repository for licensing terms.
