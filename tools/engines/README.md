# Local external engines (git-ignored)
Drop Gomocup pbrain engines here. Binaries must not be committed.

## Rapfi
- Source: https://github.com/dotb1ue/rapfi, release `250615`, asset `Rapfi-engine.7z`
- SHA-256: `1a3e24024062a153ac079060ee9589a37c6bdd1ecc54fed3908793c519594e05`
- License: GPL-3.0. Rapfi is only an external opponent; it is downloaded at run time, never committed,
  cached, or uploaded as an artifact, and nothing of it enters `include/` or `src/`.
- Extract the archive into `tools/engines/rapfi/` and use `pbrain-rapfi-windows-avx2.exe`
  (`pbrain-rapfi-windows-sse.exe` on CPUs without AVX2). The `.github/workflows/rapfi.yml` job does the same.

```sh
python tools/arena.py --bot-a build/release/omok_bot.exe --bot-b tools/engines/rapfi/pbrain-rapfi-windows-avx2.exe --protocol-b pbrain --pbrain-timeout-ms 100
```
