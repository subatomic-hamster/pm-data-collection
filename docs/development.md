# Development

## Build

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
ctest --test-dir build --output-on-failure
```

| Option | Default | Meaning |
| --- | --- | --- |
| `PMDATA_BUILD_TESTS` | `ON` | build the unit test binary |
| `PMDATA_WERROR` | `OFF` | treat warnings as errors |

Dependencies: Boost 1.80+ (json, program_options, unit_test_framework; Beast
and Asio are header-only), OpenSSL 3, zlib, libcurl. SQLite is used through the
system library when development headers exist, and otherwise fetched as the
official amalgamation, pinned by SHA-256.

Beast and Asio are template-heavy; `net/ws.cpp` and `collect/market_task.cpp`
are the slow translation units. Incremental builds elsewhere are fast.

## Testing

```bash
ctest --test-dir build --output-on-failure
./build/tests/pmdata_tests --list_content          # what exists
./build/tests/pmdata_tests --run_test=book_suite   # one suite
```

| Suite | Covers |
| --- | --- |
| `decimal_suite`, `clock_suite`, `hash_suite` | exact decimals, timestamp precision, digests |
| `pmdf_suite` | header and payload round-trips, truncation detection, atomic finalisation |
| `book_suite` | reconstruction, BBO, midpoint, spread, depth, imbalance |
| `normalizer_suite` | fixture-driven decoding, gap detection, reconciliation, unknown events |
| `resolver_suite`, `config_suite` | symbol grammar, scheduling, pre-warm windows, config parsing |
| `store_suite` | raw archive, capture lifecycle, checksums, index |
| `export_replay_suite` | views, formats, replay determinism and pacing |
| `pmdata_export_formats` | Parquet and XLSX read back by pyarrow and openpyxl |

**No test contacts Polymarket.** `tests/fixtures/market_frames.json` holds
frames recorded verbatim from a live capture, including a batched frame and the
newline-containing `book` frame the venue really sends. CI needs no network and
no live market.

To refresh the fixtures from a capture you have taken:

```bash
pmdata export ./capture --format jsonl --view raw --output /tmp/frames
# pick one frame of each event_type into tests/fixtures/market_frames.json
```

The Parquet/XLSX check is skipped automatically when `pyarrow` and `openpyxl`
are unavailable, so it never becomes a hard CI dependency.

## Layout

```text
src/
├── cli/         command dispatch and per-command option parsing
├── core/        clocks, decimals, logging, hashing, config
├── net/         HTTP (libcurl), WebSocket (Beast), Polymarket endpoints
├── market/      market types and the family resolver
├── feed/        normalisation, sequencing, gap detection
├── book/        order-book engine
├── pmdf/        canonical binary format
├── store/       raw archive, capture directories, SQLite index
├── collect/     market tasks, scheduler, health display
├── replay/      feed interface and replay engine
├── exporter/    views, table model, JSON/CSV/Parquet/XLSX writers
└── verify/      integrity verification
```

## Conventions

- C++23. `std::filesystem`, `std::optional`, `<=>` where they earn their place.
- Prices and sizes are `Decimal` or exact text. **Never `double` in the capture
  path.** `to_double()` exists for exports and analytics only.
- Timestamps are `std::int64_t` nanoseconds with `kNoTimestamp` for absent.
  Never substitute a plausible value for a missing one.
- Logging is structured: a stable snake_case event name plus fields, never an
  interpolated sentence.
- Comments explain *why*. The code already says what.
- A deliberate shortcut with a known ceiling gets a `ponytail:` comment naming
  the ceiling and the upgrade path.

## Adding a market family

Usually nothing to write — `<ASSET><N><M|H|D>` derives the series slug at
runtime. For a cadence the grammar does not cover, extend `recurrence_slug()`
in `market/resolver.cpp`; for a one-off, map it in the config under
`market_families:`.

Resist adding a per-family class. Every family is one generic rule with
different parameters.

## Adding an upstream event type

1. Decode it in `Normalizer::decode_event` and map it to a PMDF message type.
   If it does not map cleanly to an existing type, leave it as
   `UNKNOWN_RAW_EVENT` rather than forcing it.
2. If it needs a new message type, add it to `pmdf::MessageType` with a **new**
   value, document the payload in `docs/pmdf.md`, and add a `decode()`
   overload.
3. Add a recorded frame to the fixtures and a case to `normalizer_suite`.

Existing type values never change meaning, and old files must stay readable.

## Adding a venue

The seam is deliberately narrow:

1. Discovery and metadata: a `net/<venue>.{h,cpp}` producing
   `market::MarketInfo`.
2. Decoding: a normaliser emitting `pmdf::Message`.
3. Set `venue` in the PMDF file header.

Book reconstruction, storage, verification, replay and export are already
venue-agnostic. Do not add a second venue speculatively — add it when there is
a second venue.

## Performance notes

The WebSocket read path does exactly three things: two clock readings, a move
into the queue, and a post. Everything else — JSON parsing, book updates, disk
writes, checksums — happens on a different thread pool, serialised per market
by a strand.

Things that must never move onto the ingest path: XLSX generation, database
queries, analytics, anything that allocates unboundedly.

`bench_suite` in the test binary measures the paths that matter and asserts
they have not collapsed. It prints real numbers:

```bash
./build/tests/pmdata_tests --run_test=bench_suite --log_level=message
```

Measured on one developer machine (GCC 16, `RelWithDebInfo`, NVMe):

| Path | Throughput |
| --- | --- |
| PMDF serialise + write | ~800k messages/s (221 bytes/message) |
| PMDF read | ~1.7M messages/s |
| Order-book level updates | ~7M/s over a 100-level ladder |
| BBO + midpoint queries | ~27M/s |
| Frame decode → normalised events | ~168k frames/s (~336k events/s) |
| Replay with book maintenance | ~640k messages/s |
| `wall_now_ns()` + `mono_now_ns()` pair | ~69 ns |

For scale: a busy Polymarket 5-minute crypto market delivers a few hundred
frames a second, so normalisation runs with roughly three orders of magnitude
of headroom and the ingest queue never approaches its 65,536-frame bound.
A full 5-minute market capture is about 15–20 MB of PMDF and 20–25 MB of raw
archive.
