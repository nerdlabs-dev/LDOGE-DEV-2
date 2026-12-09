# LiteDoge 3.6.1.2

Faster, steadier syncing, a readable Peers tab, and staking reports. Lessons
from the FlapX 3.x wallet, adapted to LiteDoge (proof of stake only).

## Syncing

- **Look-ahead download**: as soon as a batch of 500 blocks is announced, the
  next batch is requested, so it downloads while the current one is checked.
  Before, the wallet sat idle for a full network round trip after every batch.
- **Blocks that arrive early are kept**: the limit was 40 blocks, less than one
  batch, so blocks that came in ahead of their parents were thrown away and
  downloaded again (one way a sync stalled and needed a restart). Now up to
  40 MB (`-maxorphanblocksmib`).
- **Picking the sync peer**: 3.6.1.1+ nodes first (they send 500 blocks per
  request, older ones 50), then the closest node by best ping. A node far taller
  than every other is not trusted on its own (it is usually on its own fork),
  and claimed heights are capped at what is possible. After 2 minutes, a much
  closer node of the same version takes over; with only old nodes connected,
  one connection keeps cycling to look for a newer node.
- **No serving while catching up**: a wallet well behind its peers doesn't
  answer other wallets' block requests until it has caught up.
- Incoming messages wake the network thread at once (it used to nap up to
  100 ms between blocks).
- Unanswered requests are forgotten after 15 minutes.

## Memory

- `-dbcache` (100 MB) now sizes only the block database; the wallet file has
  its own `-walletcache` (25 MB). Before, raising `-dbcache` grew both.
- Freed memory is handed back to the system after the sync and every 30
  minutes; on Linux one shared memory pool instead of one per thread.

## Wallet window

- **Peers tab** (Help > Debug window): address, direction (and which peer the
  chain comes from), version, height, ping and traffic, sortable; click a
  peer for details, right-click to disconnect it.
- **APR Tracking** menu:
  - *Stake Report*: what this wallet earned from staking per day (last 30
    days) and over the last 24 hours, 7, 30 and 365 days, including stakes
    that are still maturing. Copy button.
  - *Interest Estimate*: what an amount (or this wallet's staking coins) can
    expect to earn at the current network stake weight and block reward.

## RPC

- `getstakereport`: the stake report.
- `disconnectnode <ip:port | ip>`.
- `getpeerinfo`: `currentheight` and `minping`.

## Fixes

- Signatures in blocks are read with a lenient parser, as Bitcoin does
  (CVE-2014-8275). New OpenSSL versions reject signatures that aren't strict
  DER, which older wallets accept: one such signature could split new wallets
  from old ones.
- `verifymessage` and other compact-signature checks work with OpenSSL 1.1
  and 3 (the recovered key was always empty).
- Copying an unlock request in the wallet window no longer crashes.
- Leftover `peers.dat.XXXX` files from an interrupted save are cleaned up.
- UPnP finds routers behind an extra router.
- At most 2 incoming connections per IP address (local addresses exempt).

## Releases

Every build of `modern` updates the GitHub release for the wallet's version
(zipped Linux and Windows wallets).
