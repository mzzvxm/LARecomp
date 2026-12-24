# larecomp_online_tool

The launcher uses this small program to talk to the online servers without starting the game: the server list, the players and rooms on each server, Rate My Ride, the leaderboards and the weekly tournament. It's built from the same code as the game, so both read an answer the same way.

```
cmake --build <build dir> --target larecomp_online_tool
```

Every call prints one JSON document. `ok` says whether it worked, `command` which command ran, and `schema` changes only when a field changes meaning or goes away, so ignore fields you don't know.

## Commands

```
larecomp_online_tool --version
larecomp_online_tool --protocol
larecomp_online_tool servers [--master H[:P]] [--servers a,b] [--current H[:P]] [--icons DIR] [--pretty]
larecomp_online_tool rmr table|top|mine|photo|rate ...
larecomp_online_tool lb views|size|top|around|owners ...
larecomp_online_tool tournament current|standings|next|rewards ...
larecomp_online_tool identity <command> ...
larecomp_online_tool --help
```

`--help` lists the options of each. `--protocol` reports what this build supports, which is how the launcher decides what to show. The `identity` commands have [their own page](README-identity.md).

`servers` asks the list you give it with `--master`, plus your own relays with `--servers`. It has no list address built in.

| Exit code | Meaning |
| --- | --- |
| 0 | The document is the answer, even if a server didn't reply. |
| 1 | The command was fine but couldn't be done, for example the profile has no key. `error.code` says why. |
| 2 | The command line was wrong. |

## Using it from another program

Give a `servers` call a timeout of about 30 seconds. The `rmr`, `lb` and `tournament` commands can make many requests in one call and stop starting new ones after a minute (`--deadline-ms`), so give them about 90. Don't repeat `servers` more than every 8 seconds, and don't run it while the game is running. Apart from the `identity` commands, only `rmr rate` changes anything on a server, and it needs `--confirm`.

## Tests

`larecomp_online_tool_test` and `larecomp_online_tool_remote_test` only talk to your own computer. Don't test against a real server or with a real player's name or key.
