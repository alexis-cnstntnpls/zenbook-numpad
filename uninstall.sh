#!/bin/sh
# Stops the driver and removes it, configuration included.
set -eu
cd "$(dirname "$0")"

if [ "$(id -u)" -ne 0 ]; then
	exec sudo ./uninstall.sh
fi
if [ -d /run/systemd/system ]; then
	systemctl disable --now zenbook-numpad.service || true
fi
make uninstall
if [ -d /run/systemd/system ]; then
	systemctl daemon-reload
fi
