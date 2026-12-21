# Shared abuse core

`server_abuse.h` / `server_abuse.cpp` is the small host-testable piece shared by
the online servers. It has no sockets or runtime dependencies beyond the
standard library and `log_address.h` for address masking. Tests inject a fake
monotonic clock and, for the ban reloader, a fake file reader.

## Pieces

- **Limiter** — token buckets keyed by `(scope, class, id)` for address /32,
  /24, owner, key, and global scopes. Tables have a hard entry cap, sweep idle
  buckets on an interval (`sweep_interval_ms`), and evict from an O(1) LRU list
  when full; they never clear globally. Existing buckets are checked first and
  address buckets gate creation of the /24 and owner/key buckets, so refused
  requests do not grow the table. The current call's keys are protected from
  eviction. `scope_scale` lets a shared scope (for example `/24`) have a looser
  budget than one address. Class policies can be marked discretionary and are
  scaled by the pressure state; a non-positive rate/burst disables that class
  (unlimited).
- **Pressure state** — `normal` / `busy` / `critical` with separate enter and
  leave thresholds (hysteresis). Non-discretionary classes keep their full
  burst and rate; discretionary classes shrink according to `busy_scale` and
  `critical_scale`.
- **BanListReloader** — parses a canonical ban list, keeps an immutable
  snapshot behind a mutex, and polls the configured path while it is being
  used. Every reload opens the path afresh, so an atomic rename is visible.
  A missing file is an empty list until a non-empty list has loaded; after
  that, a missing file, or a file with no valid entries and at least one
  ignored line, keeps the last good snapshot, logs once for the repeated error
  and increments `reload_errors`. Malformed lines in an otherwise valid file
  are skipped and counted. Deleting the ban file after a non-empty load is a
  failed reload: every loaded ban stays active until a valid file replaces it.
  Clear bans with an explicit empty file, or rename an empty or valid file over
  it, not by deleting the file. Reads and parsing run outside the reloader mutex; the snapshot swap
  happens under it and logging happens after unlock. The default clock is the
  Unix clock.
- **RequestFileWriter** — appends request lines only to a pre-created fixed
  regular spool file. It opens with no-follow, rejects symlinks, directories,
  missing files, control characters and the byte/line caps, and on POSIX
  requires the fixed file to be owned by the service user and to have one hard
  link. POSIX appends use `O_APPEND`; a trailing partial line is repaired
  before the next append; `ClearConsumed(bytes)` removes only what a collector
  consumed while `Clear()` truncates the file; flushes run on a worker thread.
  Creation, rename and deletion are outside its contract.
- **Counters / RateLimitedLog / SummaryLine** — thread-safe named counters with
  JSON output, a bounded per-key log rate limiter with oldest-entry eviction
  and a folded suppressed count per emitted line,
  and service log lines whose addresses are masked by default
  (`203.0.113.x`, `2001:db8:0::x`, `[address hidden]`); the full address is
  only included with an explicit opt-in.

## Canonical ban list

The file is line-oriented UTF-8. Blank lines and `#` comments are ignored. An
optional header line is `# larecomp-bans-v1` (or `larecomp-bans-v1`); an
unknown `larecomp-bans-vN` version is rejected as an invalid file.

Legacy lines containing a single plain IPv4 address are accepted as permanent
`ip` bans with source `legacy`. The canonical form is:

```
<kind> <target> [until=<unix|0>] [source=<text>] [reason="<text>"] [id=<text>]
mute <kind> <target> [until=<unix|0>] [source=<text>] [reason="<text>"] [id=<text>]
```

Kinds are `ip`, `net` (IPv4 CIDR, e.g. `198.51.100.0/24`), `nick` (normalized
case-insensitively), `key` (64 hex), `ride` (8 hex), and `owner` (16 hex).
`mute` takes one of those target kinds. Fields may also be given positionally
as `until source reason id`; values with spaces, `#`, quotes or backslashes are
double-quoted with backslash escapes. `until=0` is permanent; a timed entry
stops matching once the unix clock reaches `until`. For RMR/LB, an `owner` ban
matches the 16-hex ride owner key derived from the player token and hides that
owner's rides everywhere a ride ban does. A `key` ban matches the lowercase
BLAKE2b-256 hex digest of the token; the admin `key-hex` action prints that
hex for a pinned owner in its reply and admin audit log (never in the service
log). Relay/master identity keys will use the same `key` kind when they adopt
the core.

Lookups: `IsBannedAddress` covers both `ip` and matching `net` entries;
`IsBannedRide`, `IsBannedOwner`, `IsBannedKey` and `IsBannedNick` cover the rest.
`IsMuted*` are separate from the ban checks.

## Clocks and status

`Limiter` and `RateLimitedLog` expect monotonic milliseconds (`DefaultClock`).
`BanListReloader` expects absolute milliseconds (`UnixClock`) so `until` and
`reloaded_at` are unix seconds. `StatusJson()` objects expose:

- limiter: `rate_drops` and `allowed` per class, `busiest_addresses` (masked
  address and allowed count per class), `pressure` (`level`, `since_ms`,
  `transitions`), and `buckets` (`size`, `max`, `peak`, `evictions`,
  `expired`, `sweeps`, `allowed`, `denied`);
- bans: `active`, `reloaded_at`, `reload_errors`, `reloads`, `ignored_lines`,
  `loaded`, `last_error`.

## RMR / leaderboard integration

`rmr_server_main.cpp` constructs one `AbuseRuntime` (limiter, ban reloader,
bounded-rate log, counters), reloads the configured ban file through the
request path at most once per second, and passes the immutable ride/owner ban
sets to the ride store per request (no reloader lock is taken under the store
mutex).

- Public RMR and LB POST requests are checked for address//24 bans before body
  decoding, then for owner and token-key bans after decoding. Rate limits use
  address, /24 and owner scopes together. Refusals are HTTP 200 with the
  protocol's `kNotAllowed` error, so old clients that retry transport/5xx
  failures do not amplify them; every attempt that arrives still consumes a
  token.
- A banned ride is hidden from owner reads, random candidates and ranked
  counts, its files are not downloadable, and rating, user-data, overwrite and
  upload-over-it writes return `kNotAllowed`. Admin delete/restore remains
  available. An owner ban hides that owner's rides the same way.
- Defaults are conservative and tunable on the command line:
  `--bans-file <path>` (`--bans-file=<path>` also accepted), and
  `--rate-<read|write|upload|download|rate|leaderboard_write|control>-per-sec <n>` /
  `--rate-<class>-burst <n>`. Class defaults per address are read 20/s
  (burst 40), write 5/s (10), upload 2/s (4), download 10/s (20), rate 10/s
  (20), leaderboard_write 5/s (burst 256, covering four 64-view session
  writes), control 5/s (10); the `/24` scope budget is 8x the address budget
  and the owner scope matches the address budget. `--rate-<class>-per-sec 0`
  turns that class's limiter off (unlimited).
- `/status` includes an `abuse` object with the limiter, bans and refusal
  counter JSON (`banned_address`, `banned_owner`, `banned_key`, `rate_refused`,
  per-class `rate_refused_<class>`, allowed per class and the masked busiest
  address per class).
- RMR and the leaderboards throttle shared addresses and do not issue
  automatic bans; automatic address cooldowns are reserved for services that
  can tell a single player from a shared address, and are always at most one
  hour. Automatic-ban spool writing and root collection/firewall tooling are
  not part of this service yet.
