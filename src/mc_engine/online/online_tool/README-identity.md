# Online identity from the command line

There are no accounts or passwords online. Each profile has a key, made the first time the game starts with it, and the first player to use a name on a name server owns it there. A recovery code or a backup file moves the name to another computer.

`larecomp_online_tool identity` does what the game's My profile tab does, for the launcher.

```
identity show             <profile>
identity check            --server H[:P] <profile> [--claim | --refresh]
identity backup           --file F --password-stdin <profile>
identity restore          --file F --password-stdin [--replace] <profile>
identity recovery show    <profile>
identity recovery check   --code-stdin <profile>
identity recovery confirm <profile>
identity recovery remind  (--days N | --never) <profile>
identity recover          --server H[:P] --code-stdin <profile>
identity cancel           --server H[:P] <profile>
identity rename           --nick NEW --config larecomp.toml <profile>
```

`<profile>` is `--saves <folder> --gamertag <name>`, or `--profile <id>`. `--server` is a relay, the same address as `mcla_online_server`.

Some things to know before you use it:

- Passwords and recovery codes are read from standard input. The tool refuses them on the command line.
- Anything that changes your profile needs `--game-exe <path to larecomp.exe>` and a closed game.
- `check --claim` registers the name if it's free. Without it, `check` changes nothing.
- A key is never deleted. `restore` over a different key needs `--replace` and keeps the old one.
- `recover` starts a move that the name's owner can stop with `cancel`. The move completes later, by default after a week.
- Don't call it on a timer. The name server limits how often one address may ask.
