# 7-Zip on GitHub
7-Zip website: [7-zip.org](https://7-zip.org)

Fork of [ip7z/7zip](https://github.com/ip7z/7zip). Upstream 7-Zip source files are unchanged. Additions are the workflows and documentation plus the fork-owned `CPP/7zip/UI/Bridge/` helper (`7zbridge`) that exposes the upstream `7z.dll`/`7z.so` shared library through a structured extraction report.

## Differences from upstream

| | Upstream | This fork |
|---|---|---|
| Builds | macOS only, manual | Windows x64, Linux x64, macOS arm64: `7zz`, `7z.dll`/`7z.so` (`Format7zF`), and `7zbridge` |
| Trigger | manual | push to `main`, daily 03:00 UTC, manual with `force` |
| Skip unchanged | no | skips when only `DOC/` or `*.md` changed |
| Flags | makefile defaults | MSVC `/arch:AVX2 /GL /Gw /Ob3 /O2` + `/LTCG`; GCC `-march=x86-64-v3 -O3 -flto` `--gc-sections`; clang `-mcpu=apple-m1 -O3 -flto=thin` |
| Test | `7zz b` benchmark | same benchmark on every platform, plus `7zbridge --protocol` and bridge extraction tests |
| Failed build | log artifact, macOS only | `build.log` printed and uploaded per platform |
| Output | artifacts, 7 days | rolling `nightly` release with zip archives and SHA-256/512 |

## Binaries

The `nightly` release is deleted and recreated on every build:

- `7zz-x86_64-pc-windows-msvc-<version>-<sha>.zip`
- `7zz-x86_64-unknown-linux-gnu-<version>-<sha>.zip`
- `7zz-aarch64-apple-darwin-<version>-<sha>.zip`
- `7zbridge-x86_64-pc-windows-msvc-<version>-<sha>.zip` (`7zbridge.exe`, `7z.dll`)
- `7zbridge-x86_64-unknown-linux-gnu-<version>-<sha>.zip` (`7zbridge`, `7z.so`)
- `7zbridge-aarch64-apple-darwin-<version>-<sha>.zip` (`7zbridge`, `7z.so`)

The `7zbridge-*` archives are the runtime tools used by WorkshopDecompressor. The `7zz` archives remain for standalone use and benchmark fixture creation.

x86-64 builds need Haswell (2013) or Zen (2017); arm64 needs macOS 11.

## 7zbridge

`7zbridge` loads the shared library selected by `--library` (or next to itself), checks its interface and version, opens the archive with the matching registered format handler, extracts with per-entry byte counts and CRC32, and writes the JSON report requested by `--report`.

Commands:

- `7zbridge --protocol [--library <path>]`: prints `{"v":1,"tool":"7zbridge","report_v":1,"library_version":"..."}`
- `7zbridge extract --archive <file> --out <dir> --report <path> [--library <path>] [--threads N]`

Exit 0 for extract means the report was written; archive results are in the report.

## Syncing with upstream

```sh
git fetch https://github.com/ip7z/7zip.git main
git merge FETCH_HEAD
git push origin main
```
