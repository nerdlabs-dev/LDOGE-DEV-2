# LiteDoge 3.6.1.3

## Look

- **New LiteDoge theme** (Options > Display > Theme): deep blue and gold from
  the LiteDoge coin logo, with the coin on the Overview page. Dark stays the
  default; Light is the system's own look. Takes effect after a restart.
  Settings from older versions carry over (black theme off = Light).
- Peers tab and Stake Report: no more alternating row colours.

## Interest Estimate

- Checked against LiteDoge's own rules: the fixed proof-of-stake reward for
  the current height (500 LDOGE), 64-second blocks, coins stake from 8 hours
  old, network stake weight as getstakinginfo reports it (15-second stake
  timestamps). Nothing from other coins.
- "My wallet" while the wallet is staking no longer counts the wallet's own
  coins twice (they are already part of the network weight).

## Checkpoints

- `dumpcheckpoints [step] [depth] [start]` makes a complete new list for
  checkpoints.cpp: the genesis block and every 25,000 blocks, up to at least
  5,000 blocks below the tip, with no limit on how many. It first checks every
  checkpoint the wallet already has against the node's chain and refuses if
  any differs.
