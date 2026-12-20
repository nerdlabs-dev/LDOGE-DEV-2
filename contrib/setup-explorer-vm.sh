#!/usr/bin/env bash
# LiteDoge block explorer setup. The setup lives with the explorer code
# (nerdlabs-dev/eiquidus-lab), shared by all the coins; this runs it for
# LiteDoge. It asks before each step, uses what's already installed, and
# never starts or stops the wallet. See doc/explorer-setup.md.
#
#   bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
exec bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/eiquidus-lab/master/scripts/setup-explorer.sh) litedoge "$@"
