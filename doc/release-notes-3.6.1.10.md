# LiteDoge 3.6.1.10

## Find peers without waiting

Two new buttons on the Peers tab (Help > Debug window > Peers):

- **Try seed nodes** looks the DNS seeds up again and tries every seed node,
  and the built-in ones, at once (up to 1 minute).
- **Try all known peers** tries every address in the wallet's peers file,
  ones it has connected to before first (up to 5 minutes).

Up to 16 connections are attempted in parallel, ignoring the usual
10-minute wait before retrying an address, until the outbound connection
slots are full. The normal rules still apply: one peer per network group,
bans, and the minimum protocol version. While a search runs, the buttons are
greyed out and the Peers tab says "looking for peers...".

The daemon has the same as `findpeers [seeds|all]`.

New text in all 12 languages.

Everything from 3.6.1.4 to 3.6.1.9 (checkpoints to 5,525,000, builds for
every platform, the theme fix): [release-notes-3.6.1.9.md](release-notes-3.6.1.9.md).
