# Release builds and package selection

The release identity is recorded in [`../release-version.json`](../release-version.json). Keep the Windows resource version, Windows UI badge, iPadOS build number, release folder, and package filenames aligned with that record.

## Build and archive

From the repository root in PowerShell, run:

```powershell
./windows/scripts/build_release.ps1
```

The script builds Windows into `releases/<versionTag>/build/windows/Release`, then archives the runnable folder under `releases/<versionTag>/binaries/`. It does not use `windows/out/`. To include an already built unsigned iPad package in the same archive and catalog, pass `-IpaPath <path-to-ipa>`.

The archive step refuses to replace an existing package or release snapshot. Keep prior folders in place; build a new version by updating the version record and matching app metadata first. Large binaries remain local/ignored by Git as before. `artifacts.json` records each archived filename, byte size, and SHA-256 digest.

## Open a release

- On Windows, double-click `Open latest Windows.cmd` in this folder to start the current release. The launcher also runs as `./releases/run_windows.ps1` from PowerShell.
- `./releases/v0.1.0-alpha.9/run_windows.ps1` is the versioned alpha.9 runtime entry.
- `./releases/run_windows.ps1 -VersionTag v0.1.0-alpha.8` selects a historical Windows build.
- `./releases/select_release.ps1` lists available versions and opens the chosen package folder in Explorer.

`latest.json` is regenerated from packages that actually exist under each version's `binaries/` folder. Until a new package is archived, the previous available package remains the latest runnable one.
