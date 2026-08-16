# Architecture

```text
                         ┌──────────────────────┐
                         │   Market Resolver    │  market/resolver.{h,cpp}
                         └──────────┬───────────┘
                                    │
Polymarket Gamma REST ──────────────┤
Polymarket CLOB  REST ──────────────┤
                                    ▼
Polymarket CLOB  WebSocket ────► Collector          collect/{collector,market_task}
                                    │
                                    ▼
                         ┌──────────────────────┐
                         │ Normalisation Layer  │  feed/normalizer.{h,cpp}
                         │ + Sequencing + Gaps  │
                         └──────────┬───────────┘
                                    │
                     ┌──────────────┼──────────────┐
                     ▼              ▼              ▼
                 Raw Archive      PMDF        Book Engine
             store/raw_archive  pmdf/pmdf      book/book
                     │              │              │
                     └──────────────┼──────────────┘
                                    ▼
                            Capture Storage          store/capture
                                    │
             ┌──────────────────────┼─────────────────────┐
             ▼                      ▼                     ▼
          Replay                 Export               Verification
        replay/replay          exporter/*             verify/verify
             │                      │
             │             ┌────────┼────────┬─────────┐
             │             ▼        ▼        ▼         ▼
             │           JSON     CSV    Parquet     XLSX
             ▼
       Strategy / Backtest  (replay/feed.h)
```

## Modules

Each of these is a separate translation unit with no back-references to the
layers above it.

| Module | Path | Responsibility |
| --- | --- | --- |
| CLI | `cli/` | Argument parsing, command dispatch, human and JSON output |
| Configuration | `core/config.*` | YAML-subset config file; CLI always overrides |
| Clocks | `core/clock.*` | Timestamp types, precision, host clock diagnostics |
| Decimal | `core/decimal.*` | Exact base-10 arithmetic; no binary floats in the capture path |
| Logging | `core/log.*` | Structured events, human or JSON, to stderr |
| Hashing | `core/hash.*` | SHA-256 and CRC-32 |
| REST client | `net/http.*` | Blocking HTTPS with retry/backoff (libcurl) |
| Polymarket API | `net/polymarket.*` | Gamma discovery, CLOB books, response parsing |
| WebSocket client | `net/ws.*` | Async TLS WebSocket, reconnect, heartbeat (Beast/Asio) |
| Market resolver | `market/resolver.*` | Symbol → series → concrete markets; current/next/subsequent |
| Normalizer | `feed/normalizer.*` | Decode, sequence, gap-detect, drive the book |
| Order book | `book/book.*` | Full-depth reconstruction, BBO, midpoint, spread, depth |
| PMDF | `pmdf/pmdf.*` | Canonical binary format: writer, reader, codecs |
| Raw archive | `store/raw_archive.*` | Byte-exact upstream frame log |
| Capture | `store/capture.*` | Directory layout, metadata, atomic finalisation, checksums |
| Index | `store/index.*` | SQLite capture index for `search` |
| Market task | `collect/market_task.*` | One market = one state machine |
| Collector | `collect/collector.*` | Discovery, rollover, signals, duration, lifecycle |
| Health | `collect/health.*` | Live status rendering |
| Replay | `replay/*` | Deterministic replay behind a shared feed interface |
| Exporter | `exporter/*` | Views and output formats |
| Verification | `verify/verify.*` | Integrity, sequencing, reconstruction, metadata checks |

## The ingest pipeline

```text
WebSocket read (io_context thread)
    │  stamp receive_wall_ns + receive_mono_ns immediately
    ▼
bounded queue (per market)
    │  the reader blocks rather than dropping if it fills
    ▼
per-market strand on a shared worker pool
    ├─► raw archive     (byte-exact, written first)
    ├─► decoder + normaliser
    ├─► order book
    └─► PMDF writer
```

The WebSocket read handler does three things and no more: take two clock
readings, move the payload into the queue, and post a drain task. Decoding,
book maintenance, and disk writes happen on the market's strand, on a different
thread pool, so a slow writer can never stall another market's socket reads.

Concurrency is asynchronous rather than thread-per-market: WebSocket sessions
are Asio coroutines on a small `io_context` pool, and each market's processing
is serialised by its own strand on a shared `thread_pool`. Hundreds of
concurrent subscriptions cost hundreds of strands, not hundreds of threads.

### Priority under pressure

When resources are constrained the pipeline preserves, in order:

1. raw event capture
2. canonical PMDF capture
3. book reconstruction
4. derived analytics (never computed during collection)
5. the status display

Analytics and exports are strictly downstream of the capture and never run on
the ingest path.

## Extensibility

`MarketDataSource` is not a class hierarchy for its own sake — the seam is
where Polymarket-specific knowledge lives:

- **New venue:** implement discovery (`net/polymarket.*` equivalent) and a
  decoder that emits `pmdf::Message` (`feed/normalizer.*` equivalent). The
  book, storage, replay, verification and export layers are venue-agnostic
  already; the PMDF header carries `venue` for exactly this reason.
- **New market family:** usually nothing to write. `<ASSET><N><M|H|D>` derives
  a series slug at runtime, and `market_families:` in the config maps anything
  the grammar does not cover.
- **New distribution:** the capture writer is the only consumer of the
  normalised stream today, but the stream itself is just `pmdf::Message`
  values — a WebSocket server, Kafka producer or multicast feed is another
  consumer of the same messages, not a change to the pipeline.
