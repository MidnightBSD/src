# MidnightBSD live installer

The optional amd64 live image starts Midnight Workspace on a local graphics
console. Install MidnightBSD opens automatically. Close it to use the desktop
or Midnight Terminal for recovery. Relaunch it from the applications menu.
Logging out returns to the regular text installer. Serial consoles, unattended
installations and graphics startup failures use the text path directly.

The live session runs as **root**. Use trusted media and keep physical control
of the machine. SSH and inetd are disabled and X does not listen on TCP.
The home directory is temporary. Changes to mounted disks are real and
survive a reboot. Unmount rescue volumes before starting a separate CLI
installation. The original text installer can export pools and detach GELI
providers during automatic partitioning.

## Building

Use a native amd64 release build with a matching world and kernel and a
fresh release object directory. As for DVD staging, make a blessed mport
repository available locally with index.db and all required bundles. Use
the target release and architecture. A running system's downloads directory
is insufficient. The build uses sqlite3, sha256, chroot and a temporary devfs
mount in the image tree. Only use trusted packages and build as root in a
dedicated release environment.

```sh
make -C /usr/src/release liveiso MPORT_REPOSITORY=/usr/mports/Packages/amd64/All
```

The result is live.iso in the release object directory. Set WITH_LIVE=yes for
the usual release and install targets, or in release.conf. This does not
select WITH_DVD. Ordinary images retain the existing installer and do not
depend on Python or GTK. Use a fresh release tree when changing package
sets. The image contains both an installed live desktop and package bundles
and can exceed the capacity of an optical disc.

The live root uses Xorg, Midnight Workspace, mterm and GTK 3 via PyGObject.
LIVE_PYTHON_ABI defaults to 312 and must match the repository's python3.
Staging checks that the interpreter can load GTK and SVG images. The bundles
from DVD_PACKAGE_ROOTS are available offline alongside the desktop runtime
dependencies. The live build rejects ambiguous package names in its required
dependency tree and hides unrelated ambiguous names in the application list.
The original repository index is retained. See [DVD staging](../packages.md).

## Installation

The wizard installs one whole idle disk with GPT, a BIOS boot partition,
an EFI system partition, optional swap and one ZFS pool. There is no default
disk. Review the device, model and capacity and type the device name to
enable the final button. The installer checks the local distribution hashes,
rechecks the disk identity and refuses busy devices before partitioning.
There is no rollback once partitioning starts. Advanced layouts, encryption,
mirrors, MBR and UFS remain available through the text installer.

The installed system has its own host name, console keymap, time zone,
root password, personal account, services and security settings. Networking
supports one interface with automatic or manual IPv4 and IPv6, DNS overrides
and WPA personal Wi-Fi. The hardware clock can use UTC or local time. The explicit DHCP button connects the live session.
Manual address settings apply to the installed system. Network packages
require working connectivity and DNS before installation. The installer
uses the media index and prefers local bundles. If optional software fails,
retry just the software step or finish with the packages already installed.

Select a desktop and graphical login or install a base system. First boot
still handles graphics hardware and any deferred desktop and mirror choices.
When installation finishes, close the installer and shut down from the
desktop. Remove the media before starting the installed system.

## Validation

Run `make -C release/gui test` on MidnightBSD with Python 3, sqlite3 and
the installed bsdconfig helpers. With DISPLAY set, the tests also exercise
the GTK wizard using fake devices. Use an isolated X server such as Xvfb.
The storage tests simulate device changes and record partitioning commands.
The release tests use a temporary package catalog and substitute the
privileged staging operations.

Before publishing an image, boot it on BIOS and UEFI with a disposable
target. Check desktop autostart, close and relaunch, CLI fallback, network
access, offline desktop installation, first boot and graphical login.
Verify that an unrelated mounted rescue volume remains accessible.
