# Legacy tournament fixtures

Written by the local-mode `tournament::Awards` writer before the server moved
to `tournament.sqlite3`: one settled week (week 700, slot 13) and three reward
rows. `primary/` holds `tournament_weeks.txt` and `tournament_awards.txt`;
`backup_only/` holds the same bytes only as their `.bak` copies, for the
backup-only import case.

The generator is `gen_legacy_fixtures.cpp` beside this directory (see its
header for the local-mode compile and copy commands). The server leaves these
legacy files untouched and imports them on first start.
