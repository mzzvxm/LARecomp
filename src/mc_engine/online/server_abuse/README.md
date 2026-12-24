# Abuse protection for the online servers

`server_abuse.h` holds what the servers use against floods and troublemakers: rate limits per address, subnet and player, a ban list, and log lines with addresses masked. It uses only the standard library, so its tests run with a fake clock.

At present the Rate My Ride and leaderboards server uses it. A limited or banned request gets an ordinary "not allowed" answer, and nothing is banned automatically, since one address can be many players.

## Ban list

Pass the file with `--bans-file`. It's read again while the server runs.

```
# larecomp-bans-v1
ip 203.0.113.7 reason="spam"
net 198.51.100.0/24 until=1798761600
nick SomeName
mute owner 0123456789abcdef
```

The kinds are `ip`, `net` (an IPv4 range), `nick`, `key` (64 hex digits), `ride` (8) and `owner` (16). `until` is a Unix time, and leaving it out makes the entry permanent. Put `mute` in front to mute instead of ban.

Deleting the file doesn't lift any bans: the server keeps the last list it read. To clear them, replace it with an empty file.

## Limits

Each kind of request has its own limit, changed with `--rate-<kind>-per-sec` and `--rate-<kind>-burst`. The kinds are `read`, `write`, `upload`, `download`, `rate`, `leaderboard_write` and `control`. A rate of 0 removes that limit. `/status` shows what has been refused.
