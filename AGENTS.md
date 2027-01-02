# Agent Instructions

Scope: `third_party/7zip`, fork of `ip7z/7zip` (version `26.07` in `C/7zVersion.h`). Upstream C/C++/Asm sources are unchanged. Fork changes live in `.github/workflows/build.yml`, `CPP/7zip/UI/Bridge/`, `README.md`, and `AGENTS.md`. The fork builds the console `7zz`, the full shared library `7z.dll`/`7z.so` (`Format7zF`), and the structured extraction helper `7zbridge`; the parent project bundles `7zbridge` plus the matching shared library as `resources/bin/<OS>/7zbridge[.exe]` and `7z.dll`/`7z.so`, while `7zz` is kept for standalone and benchmark fixture use.

## Build

- `build.yml` is the source of truth for flags. All platforms build `CPP/7zip/Bundles/Alone2` (`7zz`), `CPP/7zip/Bundles/Format7zF` (`7z.dll` / `7z.so`), and `CPP/7zip/UI/Bridge` (`7zbridge`).
- Flag overrides are passed only through make variables: `MY_ARCH`, `FLAGS_FLTO`, `LDFLAGS_STATIC_3`, `CFLAGS_WARN_WALL` (see `CPP/7zip/7zip_gcc.mak`), and `CFLAGS_O1`/`CFLAGS_O2` with `LFLAGS=/LTCG` on MSVC. `LDFLAGS_STATIC_3` is passed to Linux 7zz/7zbridge but not `Format7zF`. Never edit upstream sources or makefiles for tuning.
- Debian 13 WSL is installed as `wsl -d Debian`. Use it to test and compile Linux programs and binaries. Run `wsl --terminate Debian` when the WSL session is no longer needed.
- Local Windows build example (Developer Command Prompt): `nmake /NOLOGO -f makefile PLATFORM=x64` in `CPP/7zip/Bundles/Format7zF`, then in `CPP/7zip/UI/Bridge`. From `CPP/7zip/UI/Bridge` run `x64\7zbridge.exe --protocol --library ..\..\Bundles\Format7zF\x64\7z.dll` (or `CPP\7zip\UI\Bridge\x64\7zbridge.exe --protocol --library CPP\7zip\Bundles\Format7zF\x64\7z.dll` from the repo root).
- Bridge tests: `python CPP\7zip\UI\Bridge\tests\test_bridge.py CPP\7zip\UI\Bridge\x64\7zbridge.exe CPP\7zip\Bundles\Format7zF\x64\7z.dll`.

## CI and Release

- Workflow `Nightly 7zz console`: push to `main`, daily 03:00 UTC, or manual `workflow_dispatch` (`force` input). Every job is gated on `github.repository == 'Mitra-88/7zip'`.
- The `changes` job compares HEAD to the commit at the `nightly` tag and skips when HEAD equals the tag or only `DOC/` and `*.md` changed; a missing tag or diff forces a build. Changes under `CPP/7zip/UI/Bridge/` force a build.
- Build jobs verify `7zz b -md22 -mtic=31 -mmt2 -bt`, `7zbridge --protocol`, and `CPP/7zip/UI/Bridge/tests/test_bridge.py`, then upload transport artifacts for `7zz` and `7zbridge` plus the shared library.
- The `release` job packages `7zz-<target>-<version>-<7-char-sha>.zip` (`7zz` binary) and `7zbridge-<target>-<version>-<7-char-sha>.zip` (`7zbridge` plus `7z.dll`/`7z.so`) for Windows x64 and Linux x64; every zip also includes `License.txt` copied from `DOC/License.txt`. It deletes the old `nightly` release and tag, then recreates them with release notes listing both archive families, metadata, up to 20 linked commits, a compare link when a previous `nightly` tag exists, and SHA-256/512 checksums.
- `VERSION` comes from `MY_VERSION_NUMBERS` in `C/7zVersion.h`.

## Gotchas & quirks

- x86-64-v3 (AVX2, BMI1/2, F16C, FMA, LZCNT, MOVBE, XSAVE) is intentional; Windows uses MSVC `/arch:AVX2` as the closest documented equivalent. Do not lower the baseline to fix a local toolchain.
- Keep fork additions in `.github/`, `CPP/7zip/UI/Bridge/`, `README.md`, and `AGENTS.md`. Upstream sync per README: `git fetch https://github.com/ip7z/7zip.git main`, `git merge FETCH_HEAD`, `git push origin main`.
- `Format7zF` on Windows is `7z.dll`; on Linux `makefile.gcc` produces `7z.so` with `-shared -fPIC`. `7zbridge` loads it through `CreateObject`/`IInArchive` and writes JSON reports with exact `IArchive.h` operation-result codes (`kDataAfterEnd` is code 6, never message text).
- The bridge supports only `.zip`, `.rar`, and `.7z` archives and rejects other extensions. For a supported extension it selects only handlers whose registered extension matches (no content-sniffing fallback), because `Split` matches arbitrary bytes and `Tar` handles empty tar archives through `IArchiveOpenVolumeCallback`.
- Bridge path policy splits on `/` and `\`, drops `.`/`..`/empty components (falling back to `_` when empty), replaces NUL with `_` everywhere, and on Windows additionally replaces invalid characters and trailing dots/spaces with `_` and prefixes reserved device names with `_`. `path` keeps the original name and `output` reports the sanitized relative path with forward slashes. Duplicate paths follow last-occurrence behavior. Symlinks from `kpidSymLink` or Unix `S_IFLNK` attributes are created only for safe relative targets.
- The parent's tool recovery picks `7zbridge-*` assets per OS and expects the zip to contain both `7zbridge` and `7z.dll`/`7z.so`. Package names must keep the OS keywords (`windows`, `linux`).
- `DOC/` and `*.md` changes alone skip push/schedule builds unless `workflow_dispatch` sets `force=true`; only `DOC/License.txt` is copied into release zips (as `License.txt`), and only on a later build.
