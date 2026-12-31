# Agent Instructions

Scope: `third_party/7zip`, fork of `ip7z/7zip` (version `26.07` in `C/7zVersion.h`). Upstream C/C++/Asm sources are unchanged; fork changes live in `.github/workflows/build.yml`, `README.md`, and `AGENTS.md`. The built `7zz` console binary is shipped as `resources/bin/<OS>/7zz[.exe]` in the parent project.

## Build

- No local build recipe is maintained; `.github/workflows/build.yml` is the source of truth. All platforms build the console bundle `CPP/7zip/Bundles/Alone2`.
- Flag overrides are passed only through make variables: `MY_ARCH`, `FLAGS_FLTO`, `LDFLAGS_STATIC_3`, `CFLAGS_WARN_WALL` (see `CPP/7zip/7zip_gcc.mak`) and `CFLAGS_O1`/`CFLAGS_O2` with `LFLAGS=/LTCG` on MSVC. Never edit sources or makefiles for tuning.

| Platform | Build | Output |
|----------|-------|--------|
| Windows x64 | `nmake /NOLOGO -f makefile PLATFORM=x64 CFLAGS_O1="$(CFLAGS) /arch:AVX2 /GL /Gw /Ob3 /O2" CFLAGS_O2="$(CFLAGS) /arch:AVX2 /GL /Gw /Ob3 /O2"` (after `vcvars64.bat`) | `CPP/7zip/Bundles/Alone2/x64/7zz.exe` |
| Linux x64 | `make -j$(nproc) -f makefile.gcc MY_ARCH="-march=x86-64-v3" FLAGS_FLTO="-O3 -flto=auto -pipe -fno-semantic-interposition -fno-plt -ffunction-sections -fdata-sections" LDFLAGS_STATIC_3="-static-libstdc++ -Wl,--gc-sections" CFLAGS_WARN_WALL="-Wall -Wextra"` | `CPP/7zip/Bundles/Alone2/_o/7zz` |
| macOS arm64 | `make -j$(sysctl -n hw.ncpu) -f makefile.gcc CC=clang CXX=clang++ MY_ARCH="-arch arm64 -mcpu=apple-m1" FLAGS_FLTO="-O3 -flto=thin" CFLAGS_WARN_WALL="-Wall -Wextra"`, then `strip _o/7zz` | `CPP/7zip/Bundles/Alone2/_o/7zz` |

- Every platform verifies with the round-trip benchmark `7zz b -md22 -mtic=31 -mmt2 -bt`.

## CI and Release

- Workflow `Nightly 7zz console`: push to `main`, daily 03:00 UTC, or manual `workflow_dispatch` (`force` input). Every job is gated on `github.repository == 'Mitra-88/7zip'`.
- The `changes` job compares HEAD to the commit at the `nightly` tag and skips when HEAD equals the tag or only `DOC/` and `*.md` changed; a missing tag or diff forces a build.
- Build jobs hand off transport artifacts (`7zz-windows-x64-v3`, `7zz-linux-x64-v3`, `7zz-macos-arm64`); the `release` job packages `7zz` + `DOC/License.txt` as `7zz-x86_64-pc-windows-msvc-<version>-<sha>.zip`, `7zz-x86_64-unknown-linux-gnu-<version>-<sha>.zip`, and `7zz-aarch64-apple-darwin-<version>-<sha>.zip` with SHA-256/512, deletes the old `nightly` release and tag, then recreates them with release notes matching fastgmad (metadata table, linked changes and compare link, downloads table, checksum details). `VERSION` comes from `MY_VERSION_NUMBERS` in `C/7zVersion.h`, and the macOS job records `macos-version.txt` for the download label.

## Gotchas & quirks

- x86-64-v3 (AVX2, BMI1/2, F16C, FMA, LZCNT, MOVBE, XSAVE) is intentional; Windows uses MSVC `/arch:AVX2` as the closest documented equivalent. Do not lower the baseline to fix a local toolchain.
- Keep fork additions in `.github/`, `README.md`, and `AGENTS.md`. Upstream sync per README: `git fetch https://github.com/ip7z/7zip.git main`, `git merge FETCH_HEAD`, `git push origin main`.
- Upstream's `macos-build.yml` was deliberately removed (commit `e3db1d3`); `build.yml` is the only workflow. Action pins use commit SHAs with version comments; keep the pin when bumping.
- The parent's tool recovery requires exactly one `nightly` asset per OS keyword (`windows`, `linux`, `darwin`/`macos`) with a GitHub `digest` and `size`; package names must keep those keywords.
- `DOC/` and `*.md` changes alone skip push/schedule builds unless `workflow_dispatch` sets `force=true`; they ship only with a later source or workflow change.
- Release notes diff `nightly..HEAD`, cap at 20 commits, link each commit and a compare view, and fall back to the current commit when the tag is unavailable.
- Build logs from failed jobs are uploaded as `build-log-<platform>` artifacts (7 days); transport artifacts are deleted after release.
