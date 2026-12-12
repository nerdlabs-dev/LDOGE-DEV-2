# LiteDoge 3.6.1.7

## Checkpoints

- 222 checkpoints: the genesis block and every 25,000 blocks up to 5,525,000
  (was 146, up to 3,694,000). Made with `dumpcheckpoints` on a synced node,
  which first confirmed all 146 old checkpoints match the chain.

## Every platform

The release now has the GUI wallet and the `litedoged` daemon for:

- Linux x86_64 (Ubuntu 22.04 / Debian 12 and newer)
- Linux x86_64 built on Ubuntu 18.04, for older systems (glibc 2.27)
- Windows 64-bit and 32-bit, each a single .exe that needs nothing else
- macOS Apple Silicon and Intel: LiteDoge-Qt in a .dmg, and the daemon (on
  Apple Silicon with a `libs` folder that must stay next to it). The app is not notarised, so the
  first time, right-click it and choose Open.

## Fixes

- The Theme setting (Options > Display) is saved again: choosing LiteDoge or
  Light had been stored as Dark. Takes effect after a restart.
