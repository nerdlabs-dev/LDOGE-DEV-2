# Litedogecoin - LDOGE layer 1 Scrypt Algorithm Technology 
![8b55011e9d71b1e9da2ebfb528d43268](https://github.com/ldoge/LDOGE/blob/master/src/qt/res/icons/litedogecoin-128.png) 

# Punch List 

Enable Proof of work again, Make rewards up to 18 coins per P.O.W. Block, Electrum Wallet, make buildable on all systems

# Modern branch (3.6.1.10)

The `modern` branch builds on current Linux, Windows and macOS and fixes syncing and staking problems in 3.6.1.0.
GitHub Actions builds the GUI wallet and the `litedoged` daemon on every push: Linux (Ubuntu 22.04+ and an 18.04 build for older systems), 64-bit and 32-bit Windows (single self-contained .exe files) and macOS (Apple Silicon and Intel, a .dmg); download them from the run's Artifacts. Every push to `modern` also updates the GitHub release for the current version with all of them.

What changed for users (3.6.1.2 on top of 3.6.1.1: see [doc/release-notes-3.6.1.2.md](doc/release-notes-3.6.1.2.md)):

- **Staking**: the staking thread no longer quits for good if the wallet is unlocked (or not encrypted) while it is still syncing.
- **Syncing**: blocks are downloaded 500 at a time, and the next 500 are already on their way while the current ones are checked. Blocks are taken from 3.6.1.1+ nodes first, then the closest (lowest ping) node; a node far taller than everyone else is ignored. A stalled sync asks again after 60 seconds and moves to another peer if it stays stuck. Blocks that arrive early are kept (up to 40 MB) instead of thrown away. While well behind, the wallet stops serving blocks to others so its own download goes faster.
- **Block files** are kept in a `chain` folder in the data directory and roll over at 25 MiB. Block files from older versions are moved there automatically on the first start, no resync needed.
- **Database cache** defaults to 100 MB (`-dbcache`); the wallet file has its own cache (`-walletcache`, 25 MB).
- **Peers tab** (Help > Debug window): a readable, sortable table with each peer's version, height, ping and traffic, details underneath, and right-click to disconnect a peer. `disconnectnode` RPC.
- **APR Tracking** menu: Stake Report (what the wallet earned per day and over 24 hours, 7, 30 and 365 days; also the `getstakereport` RPC) and Interest Estimate (what an amount earns at the current network weight and block reward).
- The wallet learns its public IP address from its peers (no IP lookup website), so it can advertise itself.
- The status bar shows the current block height, and while syncing the speed (blocks/s) and the time left.
- The IRC page opens #litedoge on Libera Chat in your browser (build with `qmake USE_WEBKIT=1` for the old embedded browser).

Building on Ubuntu 22.04+ / Debian 12+:

```
sudo apt install build-essential libssl-dev libdb++-dev libboost-system-dev libboost-filesystem-dev \
  libboost-program-options-dev libboost-thread-dev libboost-chrono-dev libminiupnpc-dev zlib1g-dev \
  qtbase5-dev qttools5-dev-tools libqrencode-dev
qmake USE_UPNP=1 USE_QRCODE=1 litedoge-qt.pro
make -j$(nproc)
```

The daemon: `cd src && make -f makefile.unix USE_UPNP=1` (macOS with Homebrew: `make -f makefile.osx`).

The wallet uses Berkeley DB 5.3. A wallet.dat opened with it can no longer be opened by builds that use Berkeley DB 4.8, so back it up first.

## Block explorer

One command sets up a LiteDoge explorer server (Ubuntu 22.04 or 24.04): it
builds `litedoged`, installs MongoDB, Node.js and the explorer
([nerdlabs-dev/eiquidus-lab](https://github.com/nerdlabs-dev/eiquidus-lab),
LiteDoge settings and look), and leaves `~/litedoge-start.sh`,
`~/litedoge-stop.sh` and `~/litedoge-status.sh` to run it by hand (nothing
starts at boot unless you ask with `AUTOSTART=1`). Run it as your normal user:

```
bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
```

The explorer is then at `http://<server>:3002`. It can share a server with
the FlapX explorer (port 3001). Run the same command again to update.
Step-by-step instructions: [doc/explorer-setup.md](doc/explorer-setup.md).

# LiteDoge dev Repository

LiteDoge-LDOGE is a scrypt algorithm, proof of stake 2.0 based cryptocurrency.

Official Website: https://litedogeofficial.org

Latest Wallets: https://github.com/ldoge/LDOGE/releases

Wiki and Installation guides: https://github.com/ldoge/LDOGE/wiki

Block Explorer: http://blocks.litedogeofficial.org/

Bitcointalk: https://bitcointalk.org/index.php?topic=1308769.0

Development Channel: https://discord.gg/dVWy7MqE2J

# Development process

Developers work in their own trees, then submit pull requests when they think their feature or bug fix is ready.

The patch will be accepted if there is broad consensus that it is a good thing. Developers should expect to rework and resubmit patches if they don't match the project's coding conventions (see coding.txt) or are controversial.

The master branch is regularly built and tested, but is not guaranteed to be completely stable. Tags are regularly created to indicate new stable release versions of LiteDoge.

Feature branches are created when there are major new features being worked on by several people.

From time to time a pull request will become outdated. If this occurs, and the pull is no longer automatically mergeable; a comment on the pull will be used to issue a warning of closure. The pull will be closed 15 days after the warning if action is not taken by the author. Pull requests closed in this manner will have their corresponding issue labeled 'stagnant'.

Issues with no commits will be given a similar warning, and closed after 15 days from their last activity. Issues closed in this manner will be labeled 'stale'.

When Building Litedoge use qmake
