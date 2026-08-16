# CLI reference

```text
pmdata <command> [options]

  collect   Collect live market data into a PMDF capture
  markets   Resolve and list markets / market families
  inspect   Summarise a capture
  verify    Verify capture integrity (nonzero exit on failure)
  replay    Deterministically replay a capture
  export    Export a capture to JSON/JSONL/CSV/Parquet/XLSX
  search    Search the local capture index
  doctor    Check connectivity, clocks, storage and schema
  recover   Detect and finalise incomplete captures
  version   Print version information
```

Every command accepts `--help`, `--config FILE`, `--quiet`, `--verbose` and
`--json-logs`. Logs go to stderr; machine-readable command output goes to
stdout, so `--json` output can always be piped.

Exit codes: `0` success, `1` the command's own failure (verification failed, no
results, capture unreadable), `2` usage error.

## collect

```bash
pmdata collect --market BTC5M
pmdata collect --market BTC5M --duration 6h
pmdata collect --market BTC5M --market ETH5M --market SOL5M
pmdata collect --market-id 3595692 --market-id 3596011
pmdata collect --market BTC5M --prewarm 30s --snapshot-interval 10s
pmdata collect --config pmdata.yaml --market DOGE5M      # config + extra family
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--market`, `-m` | — | rolling family symbol; repeatable |
| `--market-id` | — | explicit Gamma market id; repeatable |
| `--slug` | — | explicit market slug; repeatable |
| `--output`, `-o` | `./data` | data directory |
| `--duration` | indefinite | stop after this long |
| `--duration-mode` | `graceful` | `graceful` finishes active markets, `immediate` does not |
| `--prewarm` | `15s` | how early to start the next market in a family |
| `--snapshot-interval` | `30s` | periodic book snapshot cadence (0 disables) |
| `--linger` | `30s` | keep collecting this long past a market's end time |
| `--raw` / `--no-raw` | raw on | byte-exact upstream frame archive |
| `--force` | off | first signal forces shutdown instead of graceful |
| `--json-status` | off | status as JSON log lines instead of a live display |
| `--io-threads` | 2 | WebSocket I/O threads |
| `--worker-threads` | 2 | decode/write worker threads |
| `--queue-capacity` | 65536 | per-market ingest queue depth |

Mixing families and explicit ids is fine; they do not have to belong to the
same family or cadence.

## markets

```bash
pmdata markets                      # built-in families
pmdata markets --market BTC5M       # current, next and subsequent market
pmdata markets search BTC           # free-text search over live markets
pmdata markets --market ETH5M --json
```

Useful for testing the resolver without collecting anything.

## inspect

```bash
pmdata inspect ./data/btc5m/2026/08/16/03-50-18-3595692
pmdata inspect ./capture/events.pmdf --json
```

Prints the market, event counts, sequence range, gap count, first and last
event times, receive-latency statistics, checksum, schema version, collector
version and capture status. `--no-book` skips order-book reconstruction for a
faster summary of a large capture.

## verify

```bash
pmdata verify ./data/btc5m/2026/08/16/03-50-18-3595692
pmdata verify ./capture --json
echo $?     # 0 valid, 1 failed
```

Checks file integrity and CRCs, schema version, message lengths, sequence
monotonicity and contiguity, timestamp ordering, market and asset identities,
order-book reconstruction, snapshot consistency, the raw archive, SHA-256
checksums against the manifest, and metadata agreement with the file contents.

Repeated findings of the same kind are collapsed in the output. Errors fail the
verification; warnings (recorded gaps, an `INCOMPLETE` status, snapshots that
disagree with the reconstruction) do not.

`--no-checksums`, `--no-book`, `--no-raw` skip individual passes.

## replay

```bash
pmdata replay ./capture --speed 1x
pmdata replay ./capture --speed 100x
pmdata replay ./capture --speed max
pmdata replay ./capture --from 12:01:00 --to 12:02:00
pmdata replay ./capture --from-sequence 100000 --to-sequence 110000
pmdata replay ./capture --type TRADE --limit 20
pmdata replay ./capture --json | jq .
```

`--from`/`--to` accept `HH:MM:SS` (resolved against the capture's first event
date), a full ISO-8601 instant, or `+30s` relative to the capture start.
`--summary-only` prints just the closing statistics.

## export

```bash
pmdata export ./capture --format json
pmdata export ./capture --format parquet --view trades
pmdata export ./capture --format xlsx --view trades --view bbo --view candles
pmdata export ./capture --format csv --view candles --interval 1s
pmdata export ./capture --format jsonl --view raw --output ./frames
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--format`, `-f` | `json` | `json`, `jsonl`, `csv`, `parquet`, `xlsx` |
| `--view` | `events` | `events`, `trades`, `bbo`, `book`, `snapshots`, `candles`, `analytics`, `gaps`, `raw`; repeatable |
| `--output`, `-o` | beside the capture | output file, or basename when several views |
| `--interval` | `1m` | candle/analytics bucket size |
| `--depth` | all | book levels per side |
| `--from`, `--to` | whole capture | time range |
| `--from-sequence`, `--to-sequence` | whole capture | sequence range |
| `--overwrite` | off | replace existing output files |

XLSX writes one workbook with a sheet per view; every other format writes one
file per view.

## search

```bash
pmdata search --market BTC5M
pmdata search --date 2026-08-16
pmdata search --market-id 3595692
pmdata search --status INCOMPLETE
pmdata search --text "Bitcoin" --limit 10 --json
pmdata search --reindex          # rebuild the index from capture metadata
```

Reads the SQLite index at `<data-dir>/index.sqlite`. The index is derived — if
it is lost or stale, `--reindex` rebuilds it by walking the captures.

## doctor

```bash
pmdata doctor
pmdata doctor --symbol ETH5M --data-dir /mnt/capture --json
```

Checks Gamma and CLOB REST reachability, market discovery, a live WebSocket
subscription, clock resolution and NTP synchronisation, write permissions, free
disk space, index accessibility and PMDF schema compatibility. `--no-websocket`
skips the live subscription test. Exits nonzero if any check fails.

## recover

```bash
pmdata recover --data-dir ./data --dry-run
pmdata recover --data-dir ./data
```

Finds captures that are not `COMPLETE`, promotes surviving `.partial` files,
re-derives counts, recomputes checksums, marks them `INCOMPLETE` and re-indexes
them.

## Configuration file

CLI options always win over the file. See `pmdata.example.yaml`.

```yaml
collector:
  output_directory: ./data
  prewarm: 15s
  snapshot_interval: 30s
  store_raw: true

markets:
  - BTC5M
  - ETH5M

storage:
  canonical: pmdf
  index: sqlite

market_families:
  XRP5M: xrp-up-or-down-5m
```

The parser handles nested maps, scalars and lists of scalars with `#` comments
— the documented configuration shape. It is not a general YAML implementation.
