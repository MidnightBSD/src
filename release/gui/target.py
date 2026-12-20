# SPDX-License-Identifier: BSD-2-Clause
"""Configuration of the freshly extracted system, never the live root."""
import hashlib
import ipaddress
import os
from pathlib import Path
import pwd
import re
import shutil
import subprocess

MEDIA = Path("/packages")
DIST = Path("/usr/midnightbsd-dist")
SERVICES = {
    "sshd": ("Secure shell (SSH)", True),
    "moused": ("Console mouse", True),
    "ntpd": ("Synchronize the clock with NTP", True),
    "powerd": ("Dynamic CPU frequency", False),
    "mdnsd": ("Multicast DNS", True),
    "local_unbound": ("Local caching DNS resolver", False),
    "dumpdev": ("Save kernel crash dumps", True),
}
# File, directive and description follow bsdinstall hardening.
HARDENING = {
    "hide_uids": ("sysctl", "security.bsd.see_other_uids=0", "Hide other users’ processes"),
    "hide_gids": ("sysctl", "security.bsd.see_other_gids=0", "Hide other groups’ processes"),
    "hide_jail": ("sysctl", "security.bsd.see_jail_proc=0", "Hide jailed processes"),
    "read_msgbuf": ("sysctl", "security.bsd.unprivileged_read_msgbuf=0", "Restrict the kernel message buffer"),
    "proc_debug": ("sysctl", "security.bsd.unprivileged_proc_debug=0", "Restrict process debugging"),
    "random_pid": ("sysctl", "kern.randompid=1", "Randomize process IDs"),
    "clear_tmp": ("rc", 'clear_tmp_enable="YES"', "Clean /tmp at startup"),
    "disable_syslogd": ("rc", 'syslogd_flags="-ss"', "Disable remote syslog"),
    "disable_sendmail": ("rc", 'sendmail_enable="NONE"', "Disable Sendmail"),
    "secure_console": ("ttys", "", "Require a password for single-user mode"),
    "disable_ddtrace": ("loader", "security.bsd.allow_destructive_dtrace=0", "Disable destructive DTrace actions"),
}
SESSIONS = {
    "Midnight Workspace": ("midnight-wm", ["midnight-wm"]),
    "Xfce": ("startxfce4", ["xfce"]),
    "Cinnamon": ("cinnamon-session-cinnamon", ["cinnamon"]),
    "MATE": ("mate-session", ["mate-base"]),
    "GNOME": ("gnome-session", ["gnome"]),
    "KDE Plasma": ("startplasma-x11", ["kde"]),
    "Window Maker and GNUstep": ("wmaker", ["windowmaker", "gnustep"]),
}
DNS = {
    "Automatic": "",
    "Cloudflare": "1.1.1.1 1.0.0.1",
    "Cloudflare Malware": "1.1.1.2 1.0.0.2",
    "Cloudflare Family": "1.1.1.3 1.0.0.3",
    "Google": "8.8.8.8 8.8.4.4",
    "Quad9": "9.9.9.9 149.112.112.112",
    "OpenDNS": "208.67.222.222 208.67.220.220",
}


def catalog(media=MEDIA):
    rows = {}
    if (media / "catalog.tsv").is_file():
        # Avoid thousands of failed lookups on optical media.
        bundles = {p.name for p in media.glob("*.mport") if p.is_file()}
        for line in (media / "catalog.tsv").read_text(errors="replace").splitlines():
            fields = line.split("\t")
            if len(fields) != 4:
                continue
            name, version, comment, bundle = fields
            if (re.fullmatch(r"[A-Za-z0-9_+.][A-Za-z0-9_+.,:~-]*", name)
                    and re.fullmatch(r"[A-Za-z0-9_+.,:~-]+\.mport", bundle)):
                rows[name] = (version, comment, bundle in bundles)
    return rows


def keymaps():
    directory = Path("/usr/share/vt/keymaps")
    maps = {"us": "United States"}
    for line in (directory / "INDEX.keymaps").read_text(errors="replace").splitlines():
        parts = line.split(":", 2)
        if (len(parts) == 3 and parts[1] in ("en", "")
                and re.fullmatch(r"[\w.-]+\.kbd", parts[0])
                and (directory / parts[0]).is_file()):
            maps[parts[0][:-4]] = parts[2]
    return maps


def zones():
    lines = Path("/usr/share/zoneinfo/zone.tab").read_text().splitlines()
    return ["UTC"] + sorted({line.split("\t")[2] for line in lines
                             if line and not line.startswith("#")})


def interfaces():
    names = subprocess.check_output(["/sbin/ifconfig", "-l"], text=True).split()
    wireless = subprocess.check_output(
        ["/sbin/sysctl", "-in", "net.wlan.devices"], text=True).split()
    return {n: n in wireless for n in names + wireless
            if re.fullmatch("[a-z][a-z0-9_]*[0-9]", n)
            and not n.startswith(("lo", "wlan", "pflog", "pfsync"))}


def network(s):
    """Return rc.conf lines, resolver addresses and optional WPA config."""
    iface = s["interface"]
    lines, servers, wpa = [], [], ""
    if not iface:
        return lines, servers, wpa
    if not re.fullmatch("[a-z][a-z0-9_]*[0-9]", iface):
        raise ValueError("Invalid network interface.")
    prefix = ""
    if s["wifi"]:
        ssid, password = s["ssid"].encode(), s["wifi_password"].encode()
        if not 1 <= len(ssid) <= 32:
            raise ValueError("Enter a wireless network name of 1–32 bytes.")
        if not 8 <= len(password) <= 63:
            raise ValueError("Enter a WPA passphrase of 8–63 bytes.")
        key = hashlib.pbkdf2_hmac("sha1", password, ssid, 4096, 32).hex()
        wpa = f"network={{\n\tssid={ssid.hex()}\n\tpsk={key}\n}}\n"
        lines.append(f'wlans_{iface}="wlan0"')
        iface, prefix = "wlan0", "WPA "
    for version, address, gateway in [(4, ipaddress.IPv4Interface, ipaddress.IPv4Address),
                                      (6, ipaddress.IPv6Interface, ipaddress.IPv6Address)]:
        mode = s[f"mode{version}"]
        name = f"ifconfig_{iface}" + ("_ipv6" if version == 6 else "")
        value = prefix if version == 4 else ""
        if mode == "Automatic":
            value += "DHCP" if version == 4 else "inet6 accept_rtadv"
            if version == 6:
                lines.append('rtsold_enable="YES"')
        elif mode == "Manual":
            raw, router = s[f"address{version}"], s[f"router{version}"]
            if "/" not in raw or "%" in raw + router:
                raise ValueError("Use an address with a prefix, without a scope ID.")
            value += ("inet " if version == 4 else "inet6 ") + str(address(raw))
            if router:
                route = "defaultrouter" if version == 4 else "ipv6_defaultrouter"
                lines.append(f'{route}="{gateway(router)}"')
        elif mode != "Off":
            raise ValueError("Invalid network mode.")
        if value:
            lines.append(f'{name}="{value.strip()}"')
    if s["mode4"] == s["mode6"] == "Off":
        raise ValueError("Enable IPv4 or IPv6, or choose no network.")
    for server in s["dns"].replace(",", " ").split():
        if "%" in server:
            raise ValueError("Use an unscoped DNS address.")
        servers.append(str(ipaddress.ip_address(server)))
    if servers:
        lines.append('resolv_enable="NO"')
    return lines, servers, wpa


def validate_region(s):
    host = s["hostname"]
    if len(host) > 253 or not all(re.fullmatch(
            r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?", part)
            for part in host.split(".")):
        raise ValueError("Enter a valid host name, for example midnight.local.")
    if s["keymap"] not in keymaps() or s["zone"] not in zones():
        raise ValueError("Select a time zone and keyboard layout.")


def validate(s):
    validate_region(s)
    network(s)
    if s["mirror"] not in ("", "us", "uk", "jp"):
        raise ValueError("Select an available mirror.")
    if s["session"] and s["session"] not in SESSIONS:
        raise ValueError("Unknown desktop session.")
    if not set(s["services"]) <= SERVICES.keys() or not set(s["hardening"]) <= HARDENING.keys():
        raise ValueError("Unknown service or hardening option.")
    if not re.fullmatch("[a-z_][a-z0-9_-]{0,30}", s["user"]) or s["user"] == "root":
        raise ValueError("Use a lowercase login name, starting with a letter or underscore.")
    try:
        pwd.getpwnam(s["user"])
    except KeyError:
        pass
    else:
        raise ValueError("This account name is reserved. Choose another login name.")
    for key in ("root", "password"):
        password = s[key]
        if not 1 <= len(password.encode()) <= 128 or any(c in password for c in "\0\r\n"):
            raise ValueError("Enter both passwords, each at most 128 bytes.")


def append(path, lines):
    if lines:
        with path.open("a") as f:
            f.write("\n" + "\n".join(lines) + "\n")


def accounts(root, s):
    # pw -h reads the cleartext password from an inherited pipe, never argv.
    groups = "video" + (",wheel" if s["wheel"] else "")
    for args, password in [(["usermod", "root"], s["root"]),
                           (["useradd", s["user"], "-m", "-G", groups,
                             "-s", "/bin/sh"], s["password"])]:
        subprocess.run(["/usr/sbin/chroot", str(root), "/usr/sbin/pw",
                        *args, "-h", "0"], check=True, input=password.encode())


def requested(s):
    names = list(s["packages"])
    if any(not re.fullmatch(r"[A-Za-z0-9_+.][A-Za-z0-9_+.,:~-]*", n) for n in names):
        raise ValueError("Invalid package name.")
    if s["session"]:
        names = ["midnightbsd-desktop", *SESSIONS[s["session"]][1], *names]
    return list(dict.fromkeys(names))


def packages(root, s, progress):
    def mport(*args, check=True):
        return subprocess.run(["/usr/sbin/mport", "-c", str(root), *args],
                              env=dict(os.environ, MPORT_GUI="1"),
                              stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                              check=check).returncode

    etc = root / "etc"
    if s["mirror"]:
        mport("config", "set", "mirror_region", s["mirror"])
        (etc / "bsdinstall-mirror").touch()
    names = requested(s)
    if not names:
        return
    db = root / "var/db/mport"
    db.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(MEDIA / "index.db", db / "index.db")
    for name in names:
        if mport("-U", "info", "-e", name, check=False) == 0:
            continue
        progress(f"Installing {name} and its dependencies…")
        mport("-U", "install", "-y", name)
        mport("-U", "info", "-e", name)
    if not s["session"]:
        return
    cmd = SESSIONS[s["session"]][0]
    manager = "gdm" if s["session"] == "GNOME" else "mlogind"
    prefix = root / "usr/local"
    required = ["bin/" + cmd, "etc/rc.d/dbus"]
    if s["login"]:
        required.append("etc/rc.d/" + manager)
    for name in required:
        if not os.access(prefix / name, os.X_OK):
            raise RuntimeError(f"Missing desktop component {name}.")
    session = prefix / "etc/X11/xinit/xinitrc.d/default-session.sh"
    session.parent.mkdir(parents=True, exist_ok=True)
    session.write_text(f'DEFAULT_SESSION="{cmd}"\n')
    session.chmod(0o755)
    login = "YES" if s["login"] else "NO"
    append(etc / "rc.conf", ['dbus_enable="YES"', f'{manager}_enable="{login}"'])
    (etc / "bsdinstall-desktop").touch()


def configure(root, s, progress, retry=None):
    if root.resolve() == Path("/") or not (root / "etc/fstab").is_file():
        raise RuntimeError("No mounted installation target.")
    validate(s)
    progress("Setting up accounts and system preferences…")
    accounts(root, s)
    etc = root / "etc"
    rc, servers, wpa = network(s)
    if wpa:
        path = etc / "wpa_supplicant.conf"
        with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC |
                               os.O_NOFOLLOW, 0o600), "w") as f:
            os.fchmod(f.fileno(), 0o600)
            f.write(wpa)
    if (etc / "resolv.conf").is_symlink():
        raise RuntimeError("Unexpected resolver symlink in the installed base.")
    if servers:
        (etc / "resolv.conf").write_text("".join(f"nameserver {ip}\n" for ip in servers))
    elif (s["interface"] or requested(s)) and Path("/etc/resolv.conf").is_file():
        shutil.copyfile("/etc/resolv.conf", etc / "resolv.conf")
    rc.extend([f'hostname="{s["hostname"]}"', f'keymap="{s["keymap"]}"'])
    for service in SERVICES:
        enabled = service in s["services"]
        if service == "dumpdev":
            rc.append('dumpdev="AUTO"' if enabled else 'dumpdev="NO"')
        else:
            rc.append(service + ('_enable="YES"' if enabled else '_enable="NO"'))
    settings = {"rc": rc, "sysctl": [], "loader": []}
    for feature in s["hardening"]:
        file, line, _ = HARDENING[feature]
        if file == "ttys":
            path = etc / "ttys"
            path.write_text(path.read_text().replace("unknown\toff secure", "unknown\toff insecure"))
        else:
            settings[file].append(line)
    append(etc / "rc.conf", rc)
    append(etc / "sysctl.conf", settings["sysctl"])
    append(root / "boot/loader.conf", settings["loader"])
    shutil.copyfile(root / "usr/share/zoneinfo" / s["zone"], etc / "localtime")
    (root / "var/db/zoneinfo").write_text(s["zone"] + "\n")
    if s.get("local_rtc"):
        (etc / "wall_cmos_clock").touch()
    while True:
        try:
            packages(root, s, progress)
            return
        except (subprocess.CalledProcessError, RuntimeError) as error:
            if retry is None:
                raise
            if not retry(str(error)):
                return


def connect_live(s):
    """Bring up an unused adapter for live downloads on explicit request."""
    marker = Path("/etc/midnightbsd-live")
    if os.geteuid() or not marker.is_file() or marker.is_symlink():
        raise PermissionError("Connecting requires the live image.")
    iface = s["interface"]
    if not iface or interfaces().get(iface) != s["wifi"] or s["mode4"] != "Automatic":
        raise ValueError("Select a current adapter and automatic IPv4.")
    _, _, wpa = network(s)

    def run(*args):
        return subprocess.run(args, stdin=subprocess.DEVNULL, capture_output=True,
                              text=True, check=True, timeout=60).stdout

    if wpa:
        # Let the kernel allocate a free unit. Never replace a rescue connection.
        device = run("/sbin/ifconfig", "wlan", "create", "wlandev", iface).strip()
        if not re.fullmatch("wlan[0-9]+", device):
            raise RuntimeError("Could not identify the new wireless interface.")
        iface = device
        path = Path("/var/run") / f"midnightbsd-{device}.conf"
        with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
            f.write(wpa)
        run("/usr/sbin/wpa_supplicant", "-B", "-i", iface, "-c", str(path))
    elif "inet " in run("/sbin/ifconfig", iface, "inet"):
        raise ValueError("This interface already has an IPv4 address.")
    run("/sbin/ifconfig", iface, "up")
    run("/sbin/dhclient", iface)
    if "inet " not in run("/sbin/ifconfig", iface, "inet"):
        raise RuntimeError("No IPv4 address was assigned.")
