# Legacy Rate My Ride fixtures

Written by the old `rmr.db` writer (the local writer at `f024a6b00`) through
`larecomp_rmr_store_local_test --write-fixtures <this folder>`.

- `primary/`: `rmr.db` with two rides, two ratings and three ride files
  (`52000001.car`, `52000002.jpg`, `52000003.car`), next record 3, next file 4.
- `backup_only/`: the same database as a lone `rmr.db.bak`, with `rmr.db`
  absent, plus the three ride files.

The files are unmodified inputs for the server import tests.
