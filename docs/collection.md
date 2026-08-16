# Collection

## What gets captured

The collector subscribes to Polymarket's public CLOB market channel
(`wss://ws-subscriptions-clob.polymarket.com/ws/market`) with
`custom_feature_enabled` set, which is a superset of the default subscription:

| Upstream event | PMDF message |
| --- | --- |
| `book` | `BOOK_SNAPSHOT` |
| `price_change` | one `BOOK_UPDATE` per changed level |
| `last_trade_price` | `TRADE` |
| `best_bid_ask` | `BBO` |
| `tick_size_change` | `TICK_SIZE_CHANGE` |
| `new_market` | `MARKET_STATUS` |
| `market_resolved` | `MARKET_END` |
| PING / PONG | `HEARTBEAT` (debug logging only) |
| anything else | `UNKNOWN_RAW_EVENT`, payload preserved whole |

REST is used for what a stream cannot give you: discovery, metadata, token ids,
tick sizes, the initial book, and reconciliation after a suspected gap. It is
never used to poll for something the WebSocket already delivers.

A frame that is not valid JSON is still captured — as `UNKNOWN_RAW_EVENT` with
the original bytes, and counted in `normalizer.undecodable_frames`.

## Capture layout

```
data/<symbol>/YYYY/MM/DD/HH-MM-SS-<market_id>/
├── metadata.json
├── events.pmdf
├── snapshots.pmdf
├── raw/raw.rawlog
└── checksums.sha256
```

`metadata.json` carries the market (including the verbatim Gamma object), the
capture statistics, per-file SHA-256 checksums, explicit statements of
timestamp and sequencing semantics, clock diagnostics, and the gap log.

### Atomic finalisation

Files are written as `events.pmdf.partial` and renamed to `events.pmdf` only
after a successful flush and `fdatasync`. A capture killed mid-write leaves
`.partial` files, which no reader will mistake for a valid capture.

Status transitions, recorded in `metadata.json`:

```text
COLLECTING → FINALIZING → COMPLETE
                        ↘ INCOMPLETE
```

`COMPLETE` means the capture covered the market's entire advertised window. A
capture stopped early — force shutdown, `--duration-mode immediate`, operator
intervention — is a valid, checksummed, fully readable file that is nonetheless
a partial record of the market, and is marked `INCOMPLETE` for that reason.

## Snapshots

An initial book snapshot is taken for every market at startup, from the CLOB
REST `/book` endpoint, reconciled against the live stream (see below). The
WebSocket also delivers its own `book` snapshot on subscribe, which is applied
directly.

Periodic reconstructed snapshots are written to `snapshots.pmdf` every
`--snapshot-interval` (default 30s), plus one final snapshot at close. They
carry their own sequence and timestamp metadata, are flagged `SYNTHETIC`, and
exist to make replay faster, recovery easier, and book reconstruction
independently checkable.

## Gaps and recovery

**Polymarket's market channel publishes no sequence number.** There is nothing
to do arithmetic on, so gaps cannot be found the way `1001, 1002, 1009` finds
them. The collector uses the signals that do exist:

| Reason | Trigger |
| --- | --- |
| `CONNECTION_LOST` | any reconnect — a new connection is never assumed continuous |
| `BBO_DIVERGENCE` | the reconstructed best bid/ask disagrees with the venue's own reported values for several consecutive frames |
| `TIMESTAMP_REGRESSION` | a source timestamp jumps backwards by more than 2s |
| `SUBSCRIPTION_FAILED` | a subscription did not establish |
| `SOURCE_SEQUENCE_GAP` | reserved, for a venue that provides sequence numbers |

`BBO_DIVERGENCE` is the interesting one. Every `price_change` entry carries the
venue's `best_bid` and `best_ask` as of that change, which is a free
cross-check on the local book. The comparison is made once per frame, after the
whole batch is applied (the venue reports post-batch state), and only a
divergence that survives three consecutive frames is treated as a gap — a
single disagreement is a batch boundary, not lost data. Without that debounce
the detector fires thousands of times an hour on healthy data and tells you
nothing.

### Recovery

```text
1. detect the divergence or disconnect
2. write a GAP message; stop treating the local book as authoritative
   (every subsequent message is flagged BOOK_SUSPECT)
3. write RECOVERY(STARTED) and start buffering incoming level updates
4. fetch a fresh REST snapshot for every token
5. apply the snapshot, then replay the buffered updates that are newer than
   the snapshot's own timestamp
6. write the reconciled BOOK_SNAPSHOT and RECOVERY(COMPLETED)
7. clear the suspect flag and resume
```

Step 5 is the part that matters. A REST snapshot is fetched out of band, so by
the time it arrives the stream has already moved on; applying it raw would
rewind the book and can leave it crossed — a bid above an ask. Buffering the
deltas and replaying the ones newer than the snapshot is the standard
snapshot-plus-deltas reconciliation, and it is why recovery improves the book
instead of corrupting it.

Gaps are never swallowed. Every one is written into the event stream as a
`GAP` message, listed in `metadata.json`, counted in `capture.gap_count`,
surfaced by `inspect` and `verify`, and exportable as its own view
(`--view gaps`).

## Reconnection

The WebSocket layer reconnects on its own with exponential backoff plus jitter
(500ms doubling to 30s, reset by any successful connection). Each attempt gets
a **new `connection_id`**, recorded in every message header, so a capture can
always be split by connection.

On reconnect: resubscribe, emit `CONNECTION`, emit `GAP(CONNECTION_LOST)`,
reconcile via REST snapshot, emit `RECOVERY`, resume. Reconnecting is never
treated as a seamless continuation of the stream.

A connection that receives no frame at all for `idle_timeout` (45s default) is
considered dead even if TCP has not noticed, and is torn down so the backoff
ladder can restart.

## Backpressure

Each market has a bounded ingest queue (65,536 frames by default). The
WebSocket read handler stamps two clocks, moves the payload into the queue, and
posts a drain task — nothing else. Decoding, book maintenance and disk writes
happen on a separate thread pool.

If the queue fills, the reader **blocks** rather than dropping. Backpressure
propagates through TCP to the venue, `ingest_backpressure` is logged, and the
wait count appears in the status display and in `TaskSnapshot`. Nothing is ever
dropped because a downstream stage is slow. In practice the queue does not
fill: a busy 5-minute crypto market runs a few hundred frames a second against
a queue sized for tens of thousands.

## Shutdown

| Signal | Behaviour |
| --- | --- |
| First `SIGINT`/`SIGTERM` | graceful: no new markets, finish the active ones, flush, finalise, verify, exit |
| Second signal | force: stop now, but still flush and finalise every open file |
| `--force` | treat the first signal as a force |

Graceful shutdown prints what it is waiting for:

```text
Graceful shutdown requested.
No new markets will be started.
Waiting for active market(s) to complete...
Press Ctrl+C again to force immediate shutdown.
```

`--duration` behaves the same way: on expiry the collector stops scheduling new
markets and lets the active ones finish (`--duration-mode graceful`, the
default), or stops them immediately (`--duration-mode immediate`). Either way
buffers are flushed and metadata written before exit.

## Crash recovery

If the process dies outright, the capture directory is left with `.partial`
files and a `metadata.json` still reading `COLLECTING`. Then:

```bash
pmdata recover --data-dir ./data            # promote, re-checksum, re-index
pmdata recover --data-dir ./data --dry-run  # report only
```

`recover` promotes surviving `.partial` files, re-derives the event counts from
what actually landed, recomputes checksums, marks the capture `INCOMPLETE`, and
re-indexes it. `verify` will then report the truncated trailing message as an
error, which is correct — the data before it is intact and usable, and the file
says exactly what happened to it.
