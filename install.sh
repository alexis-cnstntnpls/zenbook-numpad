#!/bin/sh
# Builds the driver as the current user, then installs it as root.
set -eu
cd "$(dirname "$0")"

conf=/etc/zenbook-numpad.conf

if [ "$(id -u)" -ne 0 ]; then
	make
	if command -v sudo >/dev/null; then
		exec sudo ./install.sh
	fi
	echo "Built. Now run ./install.sh as root to install." >&2
	exit 1
fi
if [ ! -x zenbook-numpad ]; then
	echo "Run ./install.sh as a normal user first, to build the driver." >&2
	exit 1
fi

echo "Backlight test: the numpad should light up for about 4 seconds."
./zenbook-numpad --test-light

had_conf=no
[ -e "$conf" ] && had_conf=yes

if [ -d /run/systemd/system ]; then
	make install-systemd
else
	make install
fi

# "%" is not on the 5 key on French and Belgian keyboards.
if [ "$had_conf" = no ] &&
   { localectl status; cat /etc/default/keyboard /etc/vconsole.conf; } 2>/dev/null |
   grep -qE '(X11 Layout: |XKBLAYOUT="?|KEYMAP="?)(fr|be)'; then
	sed -i 's/^percent_key = .*/percent_key = 40/' "$conf"
	echo "AZERTY keyboard detected: percent_key set to 40."
fi

if [ -d /run/systemd/system ]; then
	if command -v restorecon >/dev/null; then
		restorecon /usr/local/bin/zenbook-numpad "$conf" \
			/etc/systemd/system/zenbook-numpad.service || true
	fi
	systemctl daemon-reload
	systemctl enable zenbook-numpad.service
	systemctl restart zenbook-numpad.service
	echo "Installed and running. Hold the top-right icon to turn the numpad on."
else
	echo "Installed. systemd is not running here: see the README to start"
	echo "/usr/local/bin/zenbook-numpad at boot with your init system."
fi
