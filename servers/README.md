# LARecomp online servers

The online relay, master server and Rate My Ride server are standalone
programs. They do not need the game, the SDK, the GPU or the game data; only
a C++23 compiler and CMake are needed.

## Build

From the repository root:

```sh
cmake -S servers -B out/servers -DLARECOMP_SERVER_VERSION=<git-commit>
cmake --build out/servers
```

With Ninja (the repository's usual generator):

```sh
cmake -S servers -B out/servers -G Ninja -DLARECOMP_SERVER_VERSION=<git-commit>
cmake --build out/servers
```

On Windows, use a Clang toolchain with the Visual Studio build tools in the
environment (for example from a Developer PowerShell), the same compiler the
game uses. A multi-config generator also works:

```powershell
cmake -S servers -B out\servers -DLARECOMP_SERVER_VERSION=<git-commit>
cmake --build out\servers --config Release
```

`LARECOMP_SERVER_VERSION` is compiled into the servers and appears in their
`/status` response and startup log. It defaults to `unknown` when the option is
not given.

On Linux, the build adds the hardening flags from the release build:
`-D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE` at compile time and
`-pie -Wl,-z,relro,-z,now` at link time. The default build type is `Release`.

The build produces:

- `larecomp_relay_server`
- `larecomp_master_server`
- `larecomp_rmr_server`
- their host test programs (see below)

## Host tests

The host tests need no game, SDK, network or real server. They run on loopback
only and use scratch folders under the system temporary folder:

```sh
ctest --test-dir out/servers --output-on-failure
```

or run an individual program from `out/servers` (exit code 0 means passed):

```sh
out/servers/larecomp_server_store_durability_test
out/servers/larecomp_identity_registry_limits_test
out/servers/larecomp_identity_registry_startup_test
out/servers/larecomp_master_server_test
out/servers/larecomp_rmr_server_test
out/servers/larecomp_http_server_test
out/servers/larecomp_online_server_compat_test
out/servers/larecomp_online_tool_identity_test
out/servers/larecomp_bind_address_test
out/servers/larecomp_durable_file_test
out/servers/larecomp_rmr_log_test
out/servers/larecomp_tournament_awards_test
out/servers/larecomp_lb_store_limits_test
out/servers/larecomp_relay_http_test
out/servers/larecomp_relay_privacy_test
out/servers/larecomp_relay_state_test
```

## Server options

When updating an older relay, change `limit_unanswered_pps = 200` to
`limit_unanswered_pps = 1000` in `server.toml`. A player joining a full room
can send 20 updates a second to 30 players before they answer. The relay
keeps any limit you set explicitly.

The master server and Rate My Ride accept `--data-dir DIR` (every data, key and
state file is resolved there; the default is the program's own folder, or
`rmr_data` next to it for Rate My Ride) and `--bind <ip>` (or `LARECOMP_BIND`).
Request bodies are bounded per protocol, with a shared 64 MiB buffered-body
budget by default (`--http-body-budget <bytes>`). Route body limits are applied
before a body is read: 4 KiB for the master's identity requests, 256 bytes for
`/servers`, 4 KiB for leaderboard requests, and 418,814 bytes for Rate My Ride
requests; a larger request is refused with HTTP 413.
The master allows up to 50 new nicks per caller address per day
(`--registrations-per-ip-per-day <n>`) and has no global daily cap by default
(`--registrations-per-day <n>` sets one, 0 disables it). An owner claiming a
nick it already holds does not write to the nick database while the stored
last-seen time is under six hours old.
The nicks are in `identity.sqlite3` in the master's data directory. A master from
before it kept them in `identity_db.txt`: the first start imports that file and
leaves it unchanged. If the text file later differs from what was imported, the
master refuses to start, because an older master ran on it and may have
registered nicks the database does not have. Move `identity.sqlite3` (with its
`-wal` and `-shm` files) aside to import the text file again, which drops the
nicks registered since the first import, or move `identity_db.txt` aside to keep
the database.
Rate My Ride stores at most 10,000 rides or 2 GiB of current ride files by
default (`--max-rides`, `--max-ride-bytes`). A new ride or write is refused over
a per-address and a per-owner limit per UTC day. A carrier-grade NAT puts many
players behind one address, so the address limits hold 50 players' worth:
1,000 new rides / 2,500 writes (`--new-rides-per-address-per-day`,
`--writes-per-address-per-day`); one player (the token's owner key) is held to
20 new rides / 50 writes (`--new-rides-per-owner-per-day`,
`--writes-per-owner-per-day`). A write is an upload, an overwrite or an owner
user-data save; ratings and purchases have their own daily caps, 25,000 per
address and 500 per owner (`--ratings-per-address-per-day`,
`--ratings-per-owner-per-day`). The owner counters live in the same
`address_daily` table, under the key `o:<owner hex>`.
Leaderboards cap total views, rows and logical bytes at 1024 / 200,000 / 64
MiB (`--max-lb-views`, `--max-lb-rows`, `--max-lb-bytes`), and new rows (a new
view/owner pair) at 25,000 per address and 500 per owner per UTC day
(`--new-lb-rows-per-address-per-day`, `--new-lb-rows-per-owner-per-day`);
updating an existing row does not count.
A GET of the status line on the Rate My Ride or leaderboard path takes the same
per-address control bucket as any other request and is answered with HTTP 429
when it is empty. The HTTP side of the master and Rate My Ride servers holds up
to 768 open connections (the listen backlog is 128).
The address is the IPv4 peer address; a non-IPv4 peer is tracked under its
complete text. Daily address rows older than seven days are pruned. All caps
are configurable; if a cap is lowered below current use, an overwrite that
does not increase usage (smaller or same size) is still allowed.
`--quota-alert-percent` (default 85) sets the threshold
reported as `quota_alert` / `lb_quota_alert` in `/status`, which also exposes
the current usage and limits. Over-cap writes get HTTP 200 with the protocol
error `kNotAllowed`, before any file or row is written; nothing is deleted
automatically.
Owner token pins live in `owner_pins` in `rmr.sqlite3`: the first upload (or
first leaderboard write) pins a domain-separated BLAKE2b of the token for the
owner key, and later overwrites, user data writes and leaderboard writes with a
different token are refused; ratings use the rater's owner pin the same way.
Pre-existing rides and rows stay open until their first write pins them.
The master has an admin panel, off by default: `--admin-port <port>` serves it on
127.0.0.1 only. Its key is in `<data-dir>/master_admin.key`. From another machine,
forward the same port over SSH (`ssh -L 31005:127.0.0.1:31005 <server>` for
`--admin-port 31005`) and open `http://127.0.0.1:31005/?key=<key>`; the panel
refuses any other host name or port. It can hide a relay from the public list;
nicks are read-only. The relay's own panel is on its HTTP port (UDP port + 1).

The loopback-only admin endpoint `/admin/v1` (key in `<data-dir>/rmr_admin.key`
by default, or `--admin-key-file <path>`, passed in the `X-Admin-Key` request
header and compared in constant time) accepts
`action=delete-ride|restore-ride&id=<hex>`,
`action=delete-row|restore-row&view=<id>&owner=<hex>` and
`action=clear-pin&owner=<hex>`. Ride delete moves the
record (with its ratings) and files into the deleted archive for restore;
leaderboard rows are archived in SQLite (deleting a row again replaces its
archive entry, so restore brings back the newest deleted row). Requests from
non-loopback peers get 404, a bad or missing key 403. `action=key-hex&owner=<hex>`
returns the 64-hex token key of a pinned owner in the reply's `key` field and
records it in the admin audit log (`--admin-audit-log`, default
`<data-dir>/rmr_admin_audit.log`), never in the normal service log; use that
hex in a canonical `key <hex> until=...` ban line. Each audit line starts with
a UTC timestamp. Admin actions are refused with HTTP 500 when the audit path
cannot be prepared; if the append fails after a mutating action has run, the
reply is HTTP 500 with `action applied, audit write failed`.
An `owner <16-hex>` ban
hides that owner's rides everywhere a ride ban does. Pins created before the
key-hex column existed have no stored key hex until `clear-pin` and a new
owner write.
Ban files reload while the server runs; once a non-empty ban list has loaded,
deleting its file is treated as a failed reload and keeps every ban. Clear
bans with an explicit empty file, or rename an empty or valid file over it,
not by deleting the file.
Leaderboard writes are rate-limited in their own `leaderboard_write` class
(default 5/s with a burst of 256 per address, separate from Rate My Ride's
write class); `--rate-<class>-per-sec 0` disables that class's limiter.
The master and Rate My Ride answer `GET /status` only to loopback clients, handle `SIGTERM` by
finishing in-flight work, saving and exiting 0, and use systemd socket
activation when `LISTEN_PID` names the process and `LISTEN_FDS` is at least 1.
On a clean stop they fold SQLite's write-ahead log into the databases. Copy a
database only with the server stopped, or through SQLite's online backup.
See each program's header comment for its full option list.

## Hosting large rooms

The relay defaults to `online_version_min = 2` in `server.toml`. Rooms can hold up to 31 players, with up to 16 racers. A game that sends no version counts as version 1.

To allow older games, set `online_version_min = 1`. This limits every room to 16 players. After raising the minimum back to 2, the limit stays until the last version 1 player disconnects. If an older file sets only `online_version_max = 1`, it accepts version 1 alone.

| Relay setting | Default | What it limits |
|---|---|---|
| `limit_peer_pps` | 5000 | Packets per second per player |
| `limit_discovery_pps` | 50 | Discovery packets per second per player |
| `limit_unanswered_pps` | 1000 | Packets per second to players who have yet to reply |
| `limit_ip_pps` | 80000 | Packets per second from everyone at one address |
| `limit_fanout_pps` | 100000 | Broadcast copies per second across the relay |
| `max_peers_per_ip` | 128 | Simultaneous players per address, configurable from 1 to 4096 |

Zero disables the corresponding packet limit. Stateless queries have a separate budget of 120 per second per address and 20,000 per second overall.

## Accessing the two panels

Keep the keys and complete URLs private. Read the key from the indicated file in each server's data directory. Replace `KEY` in the URL. Use a local browser or forward the port over SSH. Keep the panels off public proxies.

| Service | Local address | Key | Actions |
|---|---|---|---|
| Relay on UDP 31000 | `http://127.0.0.1:31001/?key=KEY` | `relay_admin.key` | Inspect sessions and players, kick a player, ban or unban an address. Bans persist in `relay_bans.txt`. |
| Master with `--admin-port 31005` | `http://127.0.0.1:31005/?key=KEY` | `master_admin.key` | Under **Relays**, hide or restore a listing. Hidden relays stay hidden even if you restart without the panel. **Nicks** is read-only. |

For a remote host, run the following on your computer with your SSH login and host. For the relay, the local port must match the relay’s panel port. Make relay changes from the dashboard itself. The relay rejects changes sent from other pages. Leave the connection open while using the panels, then close it.

```sh
ssh -N -L 127.0.0.1:31001:127.0.0.1:31001 -L 127.0.0.1:31005:127.0.0.1:31005 user@server
```

The relay serves public mod downloads on the same TCP port as the dashboard. Only local connections can use the dashboard and its API. The master's panel listens only on loopback and is off unless you set its port.
