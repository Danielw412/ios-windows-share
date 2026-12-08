#!/bin/sh
# Install or update the iOS Windows Share relay for the current Linux user.
#
#   curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh | sh
#
# Optional settings, given as environment variables:
#   IPHONE=<name>      Tailscale device name of the iPhone, when the tailnet has several iOS devices
#   PORT=8799          relay port for a new installation
#   VERSION=v1.0.0     release to install instead of the latest one
#   RELAY_BINARY=path  install a share-relay binary you built instead of downloading one
#
# Remove the service and program (settings stay in ~/.local/share/ios-windows-share):
#   curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh | sh -s uninstall
set -eu

REPO="Danielw412/ios-windows-share"
NAME="ios-windows-share"
BIN="$HOME/.local/bin/share-relay"
DATA="$HOME/.local/share/$NAME"
CONFIG="$DATA/relay.json"
UNIT="$HOME/.config/systemd/user/$NAME.service"

say() { printf '%s\n' "$*"; }
die() {
	printf '\nError: %s\n' "$*" >&2
	exit 1
}
fetch() {
	if command -v curl >/dev/null 2>&1; then
		curl -fsSL --retry 3 -o "$2" "$1"
	else
		wget -q -O "$2" "$1"
	fi
}

if [ "${1:-}" = uninstall ]; then
	systemctl --user disable --now "$NAME" 2>/dev/null || true
	if [ -f "$CONFIG" ]; then
		port=$(sed -n 's/.*"listen": *"[^"]*:\([0-9]*\)".*/\1/p' "$CONFIG")
		[ -n "$port" ] && tailscale serve --https="$port" off 2>/dev/null || true
	fi
	rm -f "$UNIT" "$BIN"
	systemctl --user daemon-reload 2>/dev/null || true
	say "Removed the relay service and program."
	say "Settings, tokens, and waiting files remain in $DATA. Delete that folder to remove them."
	exit 0
fi

[ "$(uname -s)" = Linux ] || die "the relay runs on Linux."
command -v tailscale >/dev/null 2>&1 || die "Tailscale is not installed. Install it from https://tailscale.com/download/linux and run 'sudo tailscale up'."
command -v systemctl >/dev/null 2>&1 || die "this installer needs systemd."
systemctl --user show-environment >/dev/null 2>&1 ||
	die "there is no systemd user session. Log in to this account directly or over SSH (not with su or sudo) and try again."
command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 || die "install curl or wget first."

case "$(uname -m)" in
x86_64 | amd64) arch=amd64 ;;
aarch64 | arm64) arch=arm64 ;;
armv6l | armv7l | armv8l) arch=arm ;;
*) die "unsupported processor $(uname -m)." ;;
esac

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [ -n "${RELAY_BINARY:-}" ]; then
	cp "$RELAY_BINARY" "$tmp/share-relay"
else
	version="${VERSION:-latest}"
	if [ "$version" = latest ]; then
		base="https://github.com/$REPO/releases/latest/download"
	else
		base="https://github.com/$REPO/releases/download/$version"
	fi
	asset="share-relay-linux-$arch"
	say "Downloading $asset ($version)..."
	fetch "$base/$asset" "$tmp/share-relay" || die "download failed: $base/$asset"
	fetch "$base/SHA256SUMS" "$tmp/SHA256SUMS" || die "download failed: $base/SHA256SUMS"
	want=$(awk -v f="$asset" '$2 == f || $2 == "*" f { print $1 }' "$tmp/SHA256SUMS")
	got=$(sha256sum "$tmp/share-relay" | cut -d ' ' -f 1)
	[ -n "$want" ] && [ "$want" = "$got" ] || die "the downloaded file does not match its published checksum."
fi
chmod 755 "$tmp/share-relay"
"$tmp/share-relay" -version >/dev/null 2>&1 || die "the relay program does not run on this machine."

mkdir -p "$(dirname "$BIN")" "$(dirname "$UNIT")"
mkdir -p "$DATA" && chmod 700 "$DATA"
cp "$tmp/share-relay" "$BIN.new" && mv -f "$BIN.new" "$BIN"
say "Installed $BIN ($("$BIN" -version))."

say "Configuring the relay and Tailscale Serve..."
summary=$("$BIN" -config "$CONFIG" -setup -iphone "${IPHONE:-auto}" -port "${PORT:-8799}") || exit 1

cat >"$UNIT" <<'EOF'
[Unit]
Description=iOS Windows Share relay
After=network-online.target

[Service]
ExecStart=%h/.local/bin/share-relay -config %h/.local/share/ios-windows-share/relay.json
Restart=on-failure
RestartSec=3
UMask=0077
NoNewPrivileges=true

[Install]
WantedBy=default.target
EOF
systemctl --user daemon-reload
systemctl --user enable "$NAME" >/dev/null 2>&1
systemctl --user restart "$NAME"

if [ "$(loginctl show-user "$(id -un)" -p Linger --value 2>/dev/null)" != yes ]; then
	loginctl enable-linger "$(id -un)" 2>/dev/null ||
		say "Note: run 'sudo loginctl enable-linger $(id -un)' so the relay also runs while you are logged out."
fi

url=$(printf '%s\n' "$summary" | sed -n 's/^Relay URL: *//p')
healthy=no
for _ in 1 2 3 4 5 6 7 8 9 10; do
	if fetch "$url/health" "$tmp/health" 2>/dev/null; then
		healthy=yes
		break
	fi
	sleep 1
done

say ""
if [ "$healthy" = yes ]; then
	say "The relay is running and reachable at $url."
else
	say "The relay was installed, but $url did not answer yet."
	say "Check it with: systemctl --user status $NAME"
fi
say ""
say "$summary"
say ""
say "Next steps:"
say "  Windows: install the tray app, then paste the relay URL and Windows token into its Settings window."
say "  iPhone:  build the four Shortcuts using the relay URL above."
say "  Guide:   https://github.com/$REPO#setup"
