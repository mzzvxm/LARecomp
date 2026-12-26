# Online servers

This folder builds the three programs behind LARecomp's online play, for anyone who wants to run their own.

- `larecomp_relay_server` carries the game traffic between players.
- `larecomp_master_server` keeps the server list and looks after player names.
- `larecomp_rmr_server` stores Rate My Ride and the leaderboards.

Most people only need a relay. The wiki explains how to set it up in [Relay Server](https://github.com/mzzvxm/LARecomp/wiki/Relay-Server), with the other two, their options and their admin panels.

Rooms hold up to 31 players, with up to 16 in a race. A relay only accepts online version 2 unless you set `online_version_min = 1` in its `server.toml`, and then every room is limited to 16 players.

The master keeps player names in `identity.sqlite3` in its data directory. Older versions used `identity_db.txt`. The first start of a new master imports that file and leaves it as it was. If the text file changes after that, because an older master ran on it, the new one refuses to start: move `identity.sqlite3` (with its `-wal` and `-shm` files) aside to import the text file again, which drops the names registered since the first import, or move `identity_db.txt` aside to keep the database.

The relay keeps its bans in `relay_bans.txt` in its data directory. The Bans page of its admin panel adds and lifts them, or you can stop the relay and edit the file, one ban per line:

- `203.0.113.7` blocks an address until you remove the line.
- `player <key> <address> <time> <name>` blocks a player. The key is the online identity and stays blocked at any address, until you remove the line. The address is blocked too, but only for a week, since other people may share it: `<time>` is when that ends, in seconds since 1970. A player without a proven identity has `-` for a key, and the whole ban ends with the week.

Kicks are not saved. They end when their time is up, or when the relay restarts.

## Building

You don't need the game or the SDK, only CMake and a C++23 compiler. From the root of the repository:

```
cmake -S servers -B out/servers
cmake --build out/servers --config Release
```

On Windows, run that from a Developer PowerShell with Clang. Add `-DLARECOMP_SERVER_VERSION=<commit>` if you want the servers to report which version they are.

To check the build, run the tests. They only talk to your own computer.

```
ctest --test-dir out/servers -C Release --output-on-failure
```
