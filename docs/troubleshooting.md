# Troubleshooting

Start with `pmdata doctor`. It checks REST reachability, market discovery, a
live WebSocket subscription, clock resolution and synchronisation, write
permissions, disk space, index accessibility and schema compatibility, and
tells you which one is unhappy.

## "nothing to collect"

`collect` needs at least one of `--market`, `--market-id` or `--slug`. If you
passed `--config`, check that the `markets:` list parsed — the config reader
handles nested maps, scalars and scalar lists, and rejects anything else with a
line number.

## A family will not resolve

```bash
pmdata markets --market BTC5M
```

If that comes back empty, either the symbol does not map to a live series or
Gamma returned nothing. Check the derived slug against the series that actually
exist; `<ASSET><N><M|H|D>` becomes `<asset>-up-or-down-<cadence>`, where the
cadence word is `5m`, `15m`, `hourly` or `daily` — not the digits. `BTC7M`
correctly fails, because no such series exists.

For a family the grammar cannot express, map it explicitly:

```yaml
market_families:
  MYPAIR: some-series-slug
```

## Lots of `BBO_DIVERGENCE` gaps

A handful per market, usually in the first seconds, is normal: the book is
still warming up and the venue's reported best bid/ask is compared against a
partially built ladder.

Hundreds or thousands means the reconstruction is genuinely wrong. Check
`--view gaps` for a **crossed book** (a local bid above the local ask), which
is the signature of a snapshot being applied over newer state. If you see that
with the current collector, it is a bug worth reporting — the reconciliation
path buffers deltas specifically to prevent it.

```bash
pmdata export ./capture --format jsonl --view gaps --output ./g
```

## Verification fails

| Finding | Meaning |
| --- | --- |
| `events.pmdf ends with a partial message` | the process died mid-write; run `pmdata recover`, then treat the capture as `INCOMPLETE` |
| `checksum mismatch` | the file changed after finalisation — corruption, or an edited file |
| `capture sequence jumps` | events and snapshots share one sequence space; a jump means a file is missing or truncated |
| `metadata declares N events, file holds M` | the capture never finalised cleanly; `recover` re-derives the counts |
| `file schema vN is newer than this build` | the capture was written by a newer pmdata; upgrade rather than reading it |

Warnings that are not failures: recorded gaps, `INCOMPLETE` status, snapshots
that disagree with the incremental reconstruction (expected after a recovery,
since REST snapshots are taken at a different instant).

## Latency numbers look wrong

`inspect` reports source-to-receive latency as
`receive_wall_ns − source_timestamp_ns`. It is only meaningful when:

- the host clock is synchronised — check `ntp_synchronised` and
  `ntp_max_error_us` in the capture's `metadata.json`, or run `pmdata doctor`
- you remember the source timestamp is a **millisecond** value, which bounds
  the measurement to roughly a millisecond no matter how precisely arrival was
  recorded

Negative latency means the host clock is behind Polymarket's. That is a clock
problem, not a data problem, and the diagnostics in the metadata will say so.

For a clock-independent measure, use `write_wall_ns − receive_wall_ns`
(collector-to-storage), which compares two readings of the same clock.

## `ingest_backpressure` warnings

The per-market queue filled and the reader blocked rather than dropping events.
Nothing was lost. If it happens continuously, the writer cannot keep up:

- check disk throughput (`--no-raw` roughly halves write volume)
- raise `--worker-threads`
- raise `--queue-capacity` to absorb bursts

## Reconnect loops

Each reconnect writes `CONNECTION`, a `GAP(CONNECTION_LOST)` and a `RECOVERY`
into the capture, so the event stream shows exactly how often it happened. If
the collector connects and then goes quiet, `websocket_idle_timeout` in the
logs means no frame arrived for 45s and the connection was torn down
deliberately — usually a subscription that never took, or a market with no
activity.

## Disk fills up

A busy 5-minute crypto market runs roughly 15–20 MB of PMDF plus 20–25 MB of
raw archive. Ten families running continuously is tens of gigabytes a day.

- `--no-raw` drops the raw archive (you lose the byte-exact audit trail)
- collection refuses to start with under 512 MB free
- old captures are self-contained directories; archiving is `mv`, and
  `pmdata search --reindex` rebuilds the index afterwards

## Build problems

| Symptom | Fix |
| --- | --- |
| `Could NOT find Boost` | install Boost 1.80+ development packages (json, program_options, unit_test_framework) |
| SQLite amalgamation download fails | install SQLite development headers; CMake prefers the system library when it finds one |
| `<coroutine>` or C++23 errors | GCC 14+/Clang 18+ required |
| Parquet/XLSX test skipped | optional; needs `pyarrow` and `openpyxl`. The C++ suite still runs |
