# Legacy leaderboard fixtures

Written by the local-mode `lb::Store` writer before the server moved to
`leaderboards.sqlite3`. `primary/` holds `leaderboards.db` with two views: four
rows in view 5 and one row in view 12. Every row has several cells: the rating
column (`0xFFFE`, int64), an int64 time column (attribute 10, negative bits)
and an int32 column (attribute 11); view 12 also aggregates the rating and both
extra columns. `backup_only/` holds the same bytes under `leaderboards.db.bak`
with no primary file, for the backup-only import case.

The generator is `src/mc_engine/online/fixtures/gen_legacy_fixtures.cpp`; its
header gives the local-mode compile and copy commands. The server leaves these
legacy files untouched and imports them on first start.
