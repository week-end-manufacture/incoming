#!/bin/sh
# Settings live in each user's home, so a package cannot create them.
cat <<'MESSAGE'
incoming runs with its default settings. To change them, copy them to your home folder:
  mkdir -p ~/.config/incoming
  cp -Rn /usr/share/incoming/config/* ~/.config/incoming/
MESSAGE
