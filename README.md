# zenbook-numpad

Linux driver for the NumberPad built into the touchpad of Asus ZenBook laptops.

It is a small C daemon with no dependencies beyond the C library. It talks to the
kernel directly, so it does not depend on a particular desktop, on Wayland or on
X11.

- Tap to type, hold to repeat
- The touchpad still works while the numpad is on: moving, two-finger scrolling
  and clicking go through your desktop's own touchpad settings
- Brightness control and calculator shortcut from the top-left icon
- NumLock is handled automatically

## Supported laptops

| Laptop | Touchpad | Status |
|---|---|---|
| ZenBook 13 UX325EA | `ASUE140A 04F3:3134` | Tested (Fedora 45, GNOME on Wayland) |
| Other laptops with the same touchpad | `04F3:3134` | Untested; should work if the key layout is the one below |

Check which touchpad you have:

```sh
grep -i touchpad /proc/bus/input/devices
```

The driver expects this key layout:

```
 [calc/brightness]                 [NumLock]
      7      8      9      /    Backspace
      4      5      6      *    Backspace
      1      2      3      -      %
      0      .    Enter    +      =
```

It accepts any `04F3` touchpad that declares the NumberPad backlight command. A
laptop with a different key layout may therefore light up but type the wrong keys.

## Installation

### 1. Install the build tools

You need a C compiler, `make`, `git` and the Linux headers.

| Distribution | Command |
|---|---|
| Fedora, RHEL and derivatives | `sudo dnf install gcc make git kernel-headers` |
| Debian, Ubuntu, Mint, Pop!_OS | `sudo apt install build-essential git` |
| Arch, Manjaro, EndeavourOS | `sudo pacman -S --needed base-devel git` |
| openSUSE | `sudo zypper install gcc make git linux-glibc-devel` |
| Void | `sudo xbps-install base-devel git` |
| Alpine | `doas apk add build-base linux-headers git` |
| Gentoo | `sudo emerge --ask dev-vcs/git` (the rest is already there) |

The kernel must be 4.5 or newer, with `uinput`, `hidraw` and `hid-multitouch`
enabled, which is the case on mainstream distributions.

### 2. Remove other NumberPad drivers

Two drivers would fight over the touchpad. If you installed another one, such as
`asus-numberpad-driver`, stop and disable it first.

### 3. Build and install

```sh
git clone https://github.com/alexis-cnstntnpls/zenbook-numpad.git
cd zenbook-numpad
./install.sh
```

Run the script as your normal user: it builds the driver, then asks for your
password through `sudo`. It then:

1. lights up the numpad for about 4 seconds, and stops there if the touchpad
   refuses the command;
2. installs `/usr/local/bin/zenbook-numpad` and `/etc/zenbook-numpad.conf`;
3. on systemd distributions, installs the service and starts it, now and at
   every boot.

Without `sudo` (for example with `doas`), run `make`, then `./install.sh` as root.

To update, run `git pull` and `./install.sh` again. Your configuration is kept.

### Distributions without systemd

`install.sh` installs the program and its configuration. You then have to start
it at boot, as root. The examples below are untested.

First make sure `uinput` is loaded at boot, for example by adding `uinput` to
`/etc/modules` or a file in `/etc/modules-load.d/`, depending on the distribution.

**OpenRC** (Alpine, Gentoo, Artix): create `/etc/init.d/zenbook-numpad`

```sh
#!/sbin/openrc-run
description="ZenBook NumberPad touchpad driver"
supervisor=supervise-daemon
command=/usr/local/bin/zenbook-numpad

depend() {
	need dev
}
```

```sh
chmod +x /etc/init.d/zenbook-numpad
rc-update add zenbook-numpad default
rc-service zenbook-numpad start
```

**runit** (Void, Artix): create `/etc/sv/zenbook-numpad/run`

```sh
#!/bin/sh
exec /usr/local/bin/zenbook-numpad 2>&1
```

```sh
chmod +x /etc/sv/zenbook-numpad/run
ln -s /etc/sv/zenbook-numpad /var/service/    # Void; the path differs on Artix
```

**Anything else**: start `/usr/local/bin/zenbook-numpad` as root. It stays in the
foreground, logs to standard error and stops cleanly on `SIGTERM`.

### NixOS

`install.sh` does not apply to NixOS. Clone the repository next to your
configuration and adapt this module (untested):

```nix
{ pkgs, ... }:
let
  zenbook-numpad = pkgs.stdenv.mkDerivation {
    name = "zenbook-numpad";
    src = ./zenbook-numpad;
    installPhase = "install -Dm755 zenbook-numpad $out/bin/zenbook-numpad";
  };
in {
  boot.kernelModules = [ "uinput" ];
  environment.etc."zenbook-numpad.conf".source = ./zenbook-numpad/data/zenbook-numpad.conf;
  systemd.services.zenbook-numpad = {
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      ExecStart = "${zenbook-numpad}/bin/zenbook-numpad";
      Restart = "on-failure";
      RestartPreventExitStatus = 2;
    };
  };
}
```

### Fedora Silverblue, Kinoite and other image-based systems

Build inside a toolbox that has the build tools, then run the installer on the
host (untested):

```sh
toolbox run make      # in the cloned folder
sudo ./install.sh     # on the host
```

The installer itself calls `make`. If the host does not have it, layer it first
with `rpm-ostree install make`.

### Packaging

`make install` and `make install-systemd` honour `DESTDIR`, `PREFIX`,
`SYSCONFDIR` and `UNITDIR`:

```sh
make PREFIX=/usr
make install-systemd DESTDIR="$pkgdir" PREFIX=/usr UNITDIR=/usr/lib/systemd/system
```

## Usage

| Gesture | Effect |
|---|---|
| Hold the top-right icon (0.4 s) | Turn the numpad on or off |
| Tap a key | Type it |
| Hold a key | Repeat it |
| Slide, scroll with two fingers, click | Same as the normal touchpad |
| Press the top-left icon | Next brightness level |
| Slide from the top-left icon | Open the calculator |

## Configuration

Edit `/etc/zenbook-numpad.conf`, then restart the driver:

```sh
sudo systemctl restart zenbook-numpad
```

| Setting | Default | Meaning |
|---|---|---|
| `percent_key` | `6` | Code of the key that types `%` on your layout |
| `percent_shift` | `1` | Whether that key needs Shift (`0` or `1`) |
| `decimal_key` | `83` | Key code sent by the `.` key |
| `toggle_ms` | `400` | Long press that turns the numpad on or off |
| `hold_ms` | `400` | Delay before a key counts as held |
| `brightness` | `1` | Initial brightness step, from 1 to 4 |

**If `%` types something else:** keypads have no `%` key, so the driver presses
the one from your main keyboard, which depends on your layout. The installer picks
`40` on French and Belgian layouts and `6` (Shift+5) elsewhere. For other layouts,
find your key in `/usr/include/linux/input-event-codes.h`.

## Troubleshooting

Start with the service and its log:

```sh
systemctl status zenbook-numpad
journalctl -b -u zenbook-numpad
```

| Symptom | What to do |
|---|---|
| `No supported NumberPad touchpad found` | Your touchpad is not supported; see [Supported laptops](#supported-laptops) |
| `/dev/uinput: No such file or directory` | Run `sudo modprobe uinput`, then restart the service |
| `Backlight command failed` | The touchpad refused the command. Please open an issue with the output of the backlight test below |
| The numpad does not turn on | Use one finger and keep it still on the icon |
| Keys do nothing right after turning on | Lift the finger from the icon first |
| The touchpad seems stuck | `sudo systemctl stop zenbook-numpad` gives it back to the desktop |
| The numpad is off after suspend | Expected: turn it on again with the icon |

Test the backlight alone:

```sh
sudo zenbook-numpad --test-light
```

Watch what the driver sees, without sending anything to the desktop:

```sh
sudo systemctl stop zenbook-numpad
sudo zenbook-numpad --dry-run
```

`--dry-run` and `--verbose` print every key you type on the numpad. Do not enter a
PIN or password while they are running, and check the output before sharing it.

## Uninstall

```sh
./uninstall.sh
```

This also removes `/etc/zenbook-numpad.conf`. On systems without systemd, remove
the service you created as well.

## How it works

- **Touches** are read from the touchpad's evdev device. While the numpad is on,
  the driver grabs that device so that taps do not click.
- **Keys** are sent through a virtual keyboard created with uinput.
- **Slides, scrolls and clicks** are passed on to a virtual copy of the touchpad
  with the same size, resolution and identity. The desktop therefore applies its
  usual acceleration and settings.
- **The backlight** is driven by a HID feature report that the touchpad declares
  itself, sent through hidraw. There is no raw I2C access, so nothing competes
  with the kernel driver for the bus.

The systemd service runs as root, but without any capability or network access,
and it can only open input, hidraw and uinput devices.

## Development

```sh
make         # build
make test    # gesture tests, no hardware or root needed
```

- `src/numpad.c`: gestures and key layout, free of any I/O
- `src/main.c`: touchpad, backlight, virtual devices and configuration
- `tests/test_numpad.c`: plays touch sequences and checks what comes out

## License

[MIT](LICENSE)
