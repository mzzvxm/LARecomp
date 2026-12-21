# Legacy leaderboard fixtures

Written by the local-mode `lb::Store` writer before the server moved to
`leaderboards.sqlite3`. `primary/` holds `leaderboards.db` with two views (four
rows in view 5 and one row in view 12, with rating and extra columns);
`backup_only/` holds the same bytes under `leaderboards.db.bak` with no primary
file, for the backup-only import case.

The server leaves these legacy files untouched and imports them on first start.
