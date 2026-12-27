# Online servers

This folder builds the three programs behind LARecomp's online play, for anyone who wants to run their own.

- `larecomp_relay_server` carries the game traffic between players.
- `larecomp_master_server` keeps the server list and looks after player names.
- `larecomp_rmr_server` stores Rate My Ride and the leaderboards.

Most people only need a relay. The wiki explains how to set it up in [Relay Server](https://github.com/mzzvxm/LARecomp/wiki/Relay-Server), with the other two, their options and their admin panels.

Rooms hold up to 31 players, with up to 16 in a race. A relay only accepts online version 2 unless you set `online_version_min = 1` in its `server.toml`, and then every room is limited to 16 players.

The master keeps player names in `identity.sqlite3` in its data directory. Older versions used `identity_db.txt`. The first start of a new master imports that file and leaves it as it was. If the text file changes after that, because an older master ran on it, the new one refuses to start: move `identity.sqlite3` (with its `-wal` and `-shm` files) aside to import the text file again, which drops the names registered since the first import, or move `identity_db.txt` aside to keep the database.

## Reported decals

`larecomp_rmr_server` also stores the decals players make. When someone reports one, `decal_reports/larecomp_decal_reports.py` posts it to a Discord channel, with the uploader's name, the picture hidden as a spoiler, and buttons that block the decal or stop that player from uploading for 1, 7 or 30 days or forever. It needs Python and nothing else. The top of the script lists its settings, and `larecomp-decal-reports.service` runs it on Linux.

Without the script, use the server's admin address on the same computer, `/admin/v1`, with the key in `<data-dir>/rmr_admin.key` as the `X-Admin-Key` header:

- `action=decal-reports` lists the reports.
- `action=decal-picture&decal=<hex>` returns the picture, 512x512 in BC3.
- `action=block-decal&decal=<hex>` deletes the decal and refuses it from then on. It leaves the cars of everyone online within 30 seconds. `unblock-decal` allows it again.
- `action=decal-uploads&owner=<hex>&until=<unix time or forever>` refuses decals from a player until then. `until=0` allows them again. The decals they already uploaded stay.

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
