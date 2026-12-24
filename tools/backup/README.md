# Repository backup

`backup_repo.ps1` saves the whole repository, with every branch and tag and your uncommitted work, into one Git bundle.

```powershell
.\tools\backup\backup_repo.ps1
```

Bundles go to `larecomp-backups` next to the repository, and the last ten are kept. `-Dest` picks another folder, `-Keep` another number (0 keeps all) and `-SkipDirty` leaves uncommitted work out. Keep a copy on another disk.

To restore one, `git clone` it. The uncommitted work is under `refs/backup/`:

```powershell
git fetch "<bundle>" "refs/backup/*:refs/backup/*"
```
