#!/usr/bin/env bash
# Install org.unixnu.console LaunchAgent and expose port 8787 on Tailnet ONLY (never Funnel).
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
PLIST_SRC="$SCRIPT_DIR/org.unixnu.console.plist"
PLIST_DST="$HOME/Library/LaunchAgents/org.unixnu.console.plist"
TOKEN_DIR="$HOME/.config/unixnu-console"
TOKEN_FILE="$TOKEN_DIR/token"
TS_CLI="/Applications/Tailscale.app/Contents/MacOS/Tailscale"

mkdir -p "$HOME/Library/LaunchAgents" "$HOME/Library/Logs" "$TOKEN_DIR"
chmod 700 "$TOKEN_DIR"
if [ ! -f "$TOKEN_FILE" ]; then
  /opt/local/bin/python3 -c "import secrets, pathlib; p = pathlib.Path('$TOKEN_FILE'); p.write_text(secrets.token_hex(32) + '\n')"
  chmod 600 "$TOKEN_FILE"
  echo "Generated token at $TOKEN_FILE"
fi

cp -f "$PLIST_SRC" "$PLIST_DST"
DOMAIN="gui/$(id -u)"
launchctl bootout "$DOMAIN/org.unixnu.console" >/dev/null 2>&1 || true
launchctl bootstrap "$DOMAIN" "$PLIST_DST"
launchctl kickstart -k "$DOMAIN/org.unixnu.console"

echo "--- LaunchAgent status ---"
launchctl print "$DOMAIN/org.unixnu.console" | grep -E "state =|pid =" | head -n 5 || true

if [ -x "$TS_CLI" ]; then
  echo "--- Before Tailscale serve ---"
  "$TS_CLI" serve status || true
  echo "--- Enabling Tailnet-only HTTPS :8787 -> http://127.0.0.1:8787 ---"
  "$TS_CLI" serve --bg --https=8787 http://127.0.0.1:8787
  echo "--- After Tailscale serve ---"
  "$TS_CLI" serve status || true
else
  echo "WARNING: Tailscale CLI not found at $TS_CLI"
fi
