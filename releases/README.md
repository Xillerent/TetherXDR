# Release builds and package selection

The release identity is recorded in [`../release-version.json`](../release-version.json). Keep the Windows resource version, Windows UI badge, iPadOS build number, release folder, and package filenames aligned with that record.

## Build and archive

From the repository root in PowerShell, run:

```powershell
./windows/scripts/build_release.ps1 -IpaPath C:\path\to\TetherXDR-iPad-unsigned.ipa
```

The script builds Windows into `releases/<versionTag>/build/windows/Release` and archives it alongside the supplied iPadOS IPA. Use the same `versionTag` and build number on both platforms. Before publishing, verify the Windows file and UI versions and the IPA's `TetherXDRReleaseVersion` and `CFBundleVersion`.

The archive step refuses to replace an existing package or release snapshot. Keep prior folders in place; build a new version by updating the version record and matching app metadata first. Large binaries remain local/ignored by Git as before. `artifacts.json` records each archived filename, byte size, and SHA-256 digest.

## Open a release

- On Windows, double-click `Open latest Windows.cmd` in this folder to start the current release. The launcher also runs as `./releases/run_windows.ps1` from PowerShell.
- `./releases/v0.1.0-alpha.9/run_windows.ps1` is the versioned alpha.9 runtime entry.
- `./releases/run_windows.ps1 -VersionTag v0.1.0-alpha.8` selects a historical Windows build.
- `./releases/select_release.ps1` lists available versions and opens the chosen package folder in Explorer.

`latest.json` lists archived packages and points both latest entries to the highest version with a Windows ZIP and an iPadOS IPA. Single-platform builds can be archived and opened by explicit version.

## GitHub releases

For each completed version, push the verified source and relevant documentation. Tag the matching source commit, then publish a GitHub prerelease for alpha versions with both packages, `artifacts.json`, and release notes. Verify the online tag and asset checksums against the local archive.
