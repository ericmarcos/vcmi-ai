# Preparing a VCMI AI release

The fork promotes selected packages from **Daily Builds and Tests** to a new **draft**. The workflow never publishes. No personal access token is required. The draft job has read access to Actions and write access to repository contents.

1. Land the workflow and release changes on the fork’s default branch, `develop`. Run the [daily workflow](https://github.com/ericmarcos/vcmi-ai/actions/workflows/github.yml) through a push to that branch. Wait for the run to complete. Copy the numeric ID following `/runs/` in its URL. A manual build or pull request run cannot be promoted.
2. Open **Actions → Prepare VCMI AI release → Run workflow** on `develop`. Enter the run ID and a fresh tag such as `ai-v0.1.0-preview.1` or `ai-v0.1.0`. Keep the desired platform names in the comma-separated list. A Mac-only preview can use `mac-arm,mac-intel`.
3. Review the draft, its notes and the build logs. Describe user-visible changes, supported platforms, any failed unrelated jobs, known issues and signing status. Check the source revision, package list and checksums before publishing manually.

| Input | Download file |
| --- | --- |
| mac-arm | VCMI-AI-macOS-arm64.dmg |
| mac-intel | VCMI-AI-macOS-x64.dmg |
| windows-x64 | VCMI-AI-Windows-x64.zip |
| linux-x64 | VCMI-AI-Linux-x64.AppImage |
| linux-arm64 | VCMI-AI-Linux-arm64.AppImage |

The Windows ZIP avoids the upstream installer’s shared installation identity. Separate application folders can still share VCMI user data. The fork’s package configuration disables upstream updates.

## Checks and recovery

The run must match the dispatch commit. All four Build+Test jobs, Validate Code, Upload Source Code Package and each requested platform build must pass. Stable tags require a successful run. A preview may omit failed platforms if all required jobs passed. Never substitute artifacts from a different run. Missing, ambiguous, expired or corrupt files stop the workflow. Each original unarchived artifact is verified against the Actions size and SHA-256 digest. The release includes the matching source with submodules as `VCMI-AI-Sources.tar.gz` and a `SHA256SUMS` file.

If checks fail, fix the issue and use the new push run. After an interrupted upload, inspect the draft for incomplete files. An existing tag or draft is never intentionally overwritten. Use a fresh version for a new attempt.

## Before publishing

- Download the draft assets and verify them against SHA256SUMS, for example with `shasum -a 256 -c SHA256SUMS` in a folder with all assets.
- Check **Configure codesigning for macOS** and **Notarize macOS dmg** for skipped steps. Signing uses `MACOS_KEYCHAIN_PASSWORD`, `MACOS_SIGNING_CERTIFICATE_BASE64` and `MACOS_SIGNING_CERTIFICATE_PASSWORD`. Notarization uses `MACOS_NOTARIZATION_APPLE_ID`, `MACOS_NOTARIZATION_APPLE_ID_PASSWORD` and `MACOS_NOTARIZATION_TEAM_ID`. A successful build alone does not establish notarization.
- Check that the [telemetry server](../telemetry/README.md) is up and accepts every event of this version, and say in the release notes that the game sends anonymous usage data and how to turn it off.
- On a fresh user account per target, verify installation, asset import, `--ai-check`, subscription discovery, a short game and save/reload. Keep credentials and game data out of release assets.
- Refresh the HeroesBench option reference against this commit, check the website and README links, and review the release notes before making the draft public. The site reads public releases automatically and prefers stable builds for each platform. Keep package names and tag rules aligned with `site/vcmi-ai/guide.js`.

Run the offline workflow tests from the fork root with `python3 -B -m unittest discover -s CI -p test_ai_release.py`.
