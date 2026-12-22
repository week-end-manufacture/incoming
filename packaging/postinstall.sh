#!/bin/sh
# Settings live in each user's home, so a package cannot create them.
cat <<'MESSAGE'
incoming: before the first run, copy the example settings to your home folder:
  mkdir -p ~/.config/incoming
  cp -Rn /usr/share/incoming/config/* ~/.config/incoming/
MESSAGE
