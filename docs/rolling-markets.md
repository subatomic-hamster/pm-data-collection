# Rolling markets

## What a symbol means

```bash
pmdata collect --market BTC5M
```

does **not** mean "collect the BTC 5-minute market that happens to be open
right now". It means: *follow the BTC 5-minute family, continuously, until
told to stop.*

```text
12:00–12:05  Market A
12:05–12:10  Market B
12:10–12:15  Market C
12:15–12:20  Market D          ... indefinitely
```

## Symbol grammar

Symbols are `<ASSET><COUNT><UNIT>` and resolve to a Polymarket recurring series
at runtime:

| Symbol | Series slug |
| --- | --- |
| `BTC5M` | `btc-up-or-down-5m` |
| `ETH15M` | `eth-up-or-down-15m` |
| `SOL1H` | `sol-up-or-down-hourly` |
| `BTC1D` | `btc-up-or-down-daily` |
| `ADA5M` | `ada-up-or-down-5m` |

Nothing about a market id, slug or boundary time is hard-coded. `ADA5M` works
without a code change even though nobody has tested it, because the resolver
derives the series slug from the symbol and asks Gamma what exists.

`pmdata markets` lists the built-in families;
`pmdata markets --market BTC5M` shows the live schedule. For a family the
grammar cannot express, map it in the config:

```yaml
market_families:
  MYPAIR: some-other-series-slug
```

There is deliberately no per-family subclass. Every family is the same generic
rule with different parameters — a `BTC5MResolver` class would be five copies
of one function.

## Resolution

The resolver queries Gamma for events in the series whose window has not yet
ended, ordered by end time, and reports:

- **current** — the market whose window contains now, or the next one to open
- **next** — the one after that
- **subsequent** — the one after *that*
- plus everything else discovered, ordered by end time

Each carries its market id, condition id, token ids, slug, question, start and
end times, tick size, and upstream status flags. Markets whose window has
already closed are dropped even if a stale page still lists them.

## Pre-warming and overlap

```text
Market A
0──────────────────────────────300
                           ▲
                           │ T−15s: discover, subscribe, snapshot Market B
                           │        Market A keeps collecting
                           ▼
Market B                   285─────────────────────────────────585
```

At `T−prewarm` (15s by default) the collector discovers the next market,
resolves its metadata and token ids, opens **its own** WebSocket connection and
capture directory, takes an initial book snapshot, and starts collecting
whatever arrives — while the outgoing market continues untouched.

That overlap is the point. Markets do not begin and end exactly on theoretical
boundaries, and the first events of a new market are often the most
interesting. Waiting for the old market to close before opening the new
subscription would lose them.

```bash
pmdata collect --market BTC5M --prewarm 5s
pmdata collect --market BTC5M --prewarm 30s
pmdata collect --market BTC5M --prewarm 60s   # multiple overlapping markets
```

With a pre-warm longer than the market cadence, more than two markets in a
family run at once. The scheduler handles that: each market is its own
independent task, and there is no assumption that only one is active.

## When a market actually finishes

A market task ends when the **market's** advertised end time has passed plus
`--linger` (30s by default), not when the clock says the boundary arrived. Late
trades and the resolution event land after the nominal end, and the linger
window catches them. `market_resolved` from the venue is captured as
`MARKET_END` whenever it arrives.

Nothing about the handover is driven by wall-clock arithmetic on the family's
cadence: the scheduler starts new markets from upstream metadata and stops old
ones from their own advertised end time.

## Several families at once

```bash
pmdata collect --market BTC5M --market ETH5M --market SOL15M --market-id 3595692
```

```text
Collector
├── BTC5M   ├── current market   └── next market (pre-warming)
├── ETH5M   ├── current market   └── next market
├── SOL15M  └── current market
└── 3595692 (explicit, no family — collected once, then done)
```

Every market is an independent state machine with its own connection, book,
capture directory and statistics. Families and explicit market ids mix freely,
and a run consisting only of explicit markets exits when those markets end.

Concurrency is asynchronous, not thread-per-market: sessions are coroutines on
a small I/O pool and processing is serialised per market by a strand, so the
architecture supports hundreds of simultaneous subscriptions if the venue and
the host allow.
