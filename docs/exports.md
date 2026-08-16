# Exports and analytics

The PMDF capture is the authoritative record. Everything here is a **derived
artefact**, generated from that capture after the fact — never during
collection.

```bash
pmdata export ./capture --format parquet --view trades
pmdata export ./capture --format xlsx --view trades --view bbo --view candles
```

## Views

| View | One row per | Notes |
| --- | --- | --- |
| `events` | every normalised event | the full stream, with type, ids, side, price, size, flags |
| `trades` | `TRADE` message | price, size, side, fee rate, transaction hash |
| `bbo` | best bid/ask change | bid, bid size, ask, ask size, midpoint, spread — reconstructed |
| `book` | price level per snapshot | every level of every `BOOK_SNAPSHOT` in the event stream |
| `snapshots` | price level per snapshot | same, from `snapshots.pmdf` (the periodic dumps) |
| `candles` | interval | OHLCV plus VWAP and trade count |
| `analytics` | interval | microstructure statistics, below |
| `gaps` | gap or recovery | reasons, expectations, details |
| `raw` | upstream frame | the verbatim payloads from the raw archive |

Every view carries the same timestamp columns: `source_timestamp`,
`source_precision`, `receive_timestamp`, `receive_timestamp_ns`,
`capture_sequence`, `market_sequence`. The precision column is there so nobody
downstream mistakes a nanosecond receive timestamp for exchange time.

The `bbo` view is derived by replaying the book, because the venue's
`best_bid_ask` event carries no sizes. Rows are emitted only when the top of
book actually changes.

## Formats

| Format | Notes |
| --- | --- |
| `json` | one array of row objects |
| `jsonl` | one object per line; good for streaming into other tools |
| `csv` | RFC-4180 quoting |
| `parquet` | one row group, PLAIN encoding, uncompressed, all columns required |
| `xlsx` | one workbook, one sheet per view, inline strings |

Several views in one command produce one file per view
(`<name>-trades.parquet`, `<name>-bbo.parquet`, …), except XLSX, which produces
a single workbook with one sheet each.

The Parquet and XLSX writers are hand-written rather than pulling in Arrow and
a spreadsheet library. Their output is validated against `pyarrow` and
`openpyxl` in the test suite (`ctest -R pmdata_export_formats`) — the point of
writing them was to avoid a multi-gigabyte dependency, not to avoid checking
the bytes.

XLSX is an export convenience. It is never the storage format, and a large
capture should go to Parquet or CSV instead.

## Precision in exports

Prices and sizes are exported as **strings holding the exact decimal text from
the capture**. That is deliberate: `0.1` is not representable in binary floating
point, and a research dataset that silently rounds is worse than no dataset.
Numeric columns (timestamps, sequences, counts) are exported as integers.

Derived values the collector computes itself — VWAP, depth, imbalance — are
exact decimals at a stated scale. Only genuinely statistical values
(volatility, trade intensity) are doubles, because they are estimates in the
first place.

## Candles

```bash
pmdata export ./capture --format csv --view candles --interval 1s
pmdata export ./capture --format csv --view candles --interval 5m
```

Any interval the duration parser accepts: `1s`, `5s`, `10s`, `30s`, `1m`, `5m`.
Columns: bucket start (ISO and ns), interval, open, high, low, close, volume,
VWAP, trade count. Buckets with no trades are omitted.

Candles are built from `TRADE` messages in the capture. They are never
generated during collection — the raw events are what get captured, and
candles are one of many possible derivations of them.

## Analytics

```bash
pmdata export ./capture --format parquet --view analytics --interval 10s
```

Per interval: trade count, volume, VWAP, open, close, price change, closing
midpoint, closing spread, closing bid and ask depth, closing depth imbalance,
trade-price volatility (sample standard deviation) and trade intensity (trades
per second).

Depth and imbalance are computed from the reconstructed book at the end of each
interval. Imbalance is `(bid_depth − ask_depth) / (bid_depth + ask_depth)` at
six decimal places.

## Round-tripping the raw archive

```bash
pmdata export ./capture --format jsonl --view raw --output ./frames
```

Gives every upstream frame back, byte-for-byte, with its capture sequence,
receive timestamps and connection id. That is what makes the normalisation
auditable: you can re-run a decoder over the original bytes and compare against
the PMDF stream.
