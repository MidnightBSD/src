# SPDX-License-Identifier: BSD-2-Clause
"""GTK 3 front end for the MidnightBSD live installation media."""
from pathlib import Path
import sys
import threading

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import storage
import target

STEPS = ["Welcome", "Disk", "Region", "Network", "Accounts", "Software",
         "System", "Review"]
VERTICAL = Gtk.Orientation.VERTICAL


def style(widget, name):
    widget.get_style_context().add_class(name)
    return widget


def box(vertical=True, gap=10):
    return Gtk.Box(orientation=VERTICAL if vertical else Gtk.Orientation.HORIZONTAL,
                   spacing=gap)


def add(parent, widget, expand=False):
    parent.pack_start(widget, expand, expand, 0)
    return widget


def label(text, css="field"):
    result = Gtk.Label(label=text, xalign=0, wrap=True, max_width_chars=48)
    return style(result, css)


def action(text, callback):
    button = Gtk.Button(label=text)
    button.connect("clicked", callback)
    return button


def scroll(child, height=-1):
    view = Gtk.ScrolledWindow(min_content_height=height)
    view.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
    view.add(child)
    return view


class Installer(Gtk.Window):
    def __init__(self):
        super().__init__(title="Install MidnightBSD")
        self.set_icon_from_file(str(HERE / "moon.svg"))
        screen = Gdk.Display.get_default().get_monitor(0).get_workarea()
        self.set_default_size(min(850, screen.width - 30), min(580, screen.height - 65))
        self.set_position(Gtk.WindowPosition.CENTER)
        self.connect("delete-event", lambda *_: self.busy)
        self.connect("destroy", lambda *_: Gtk.main_quit() if Gtk.main_level() else None)
        self.busy = False
        self.software_incomplete = False
        self.fields, self.steps, self.checks = {}, [], {}
        self.apps, self.chosen = target.catalog(), set()
        self.nics = target.interfaces()
        self.index = 0
        css = Gtk.CssProvider()
        css.load_from_path(str(HERE / "style.css"))
        Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), css, 700)
        main = box(False, 0)
        main.set_name("main")
        self.add(main)
        rail = add(main, box(gap=4))
        rail.set_name("rail")
        rail.set_size_request(190, -1)
        brand = add(rail, box(False, 8))
        brand.set_margin_top(22)
        brand.set_margin_bottom(20)
        brand.set_margin_start(15)
        icon = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(HERE / "moon.svg"), 36, 36, True)
        add(brand, Gtk.Image.new_from_pixbuf(icon))
        add(brand, label("MidnightBSD", "brand"))
        for i, title in enumerate(STEPS):
            row = add(rail, style(box(False, 12), "step"))
            row.set_margin_start(12)
            row.set_margin_end(12)
            num = add(row, label(f"{i + 1:02d}", "num"))
            add(row, label(title, "steptext"))
            self.steps.append((row, num))
        add(rail, box(), True)
        live = add(rail, label("  ●   Live session", "done"))
        live.set_margin_start(16)
        live.set_margin_bottom(18)
        body = add(main, box(gap=0), True)
        self.stack = add(body, Gtk.Stack(homogeneous=False), True)
        for build in [self.welcome, self.disk, self.region, self.network,
                      self.accounts, self.software, self.system, self.review,
                      self.progress]:
            page = box(gap=13)
            page.set_border_width(26)
            build(page)
            self.stack.add_named(scroll(page), build.__name__)
        self.error = add(body, label("", "warning"))
        self.error.set_margin_start(26)
        self.error.set_margin_end(26)
        self.error.set_margin_bottom(8)
        foot = add(body, style(box(False), "footer"))
        self.leave = add(foot, action("Try MidnightBSD", lambda _: self.destroy()))
        add(foot, box(), True)
        self.back = add(foot, action("Back", lambda _: self.show_step(self.index - 1)))
        self.next = add(foot, style(action("Continue", self.advance), "primary"))
        self.show_all()
        self.show_step(0)

    def heading(self, page, title, note):
        add(page, label(title, "title"))
        add(page, label(note, "help"))

    def field(self, page, key, text, widget):
        row = add(page, box(False))
        add(row, label(text)).set_size_request(145, -1)
        self.fields[key] = add(row, widget, True)
        return widget

    def entry(self, page, key, name, hint="", secret=False):
        widget = Gtk.Entry(placeholder_text=hint, visibility=not secret)
        if secret:
            widget.set_input_purpose(Gtk.InputPurpose.PASSWORD)
        return self.field(page, key, name, widget)

    def select(self, page, key, name, choices, default=None):
        combo = Gtk.ComboBoxText()
        for value, text in choices.items():
            combo.append(value, text)
        combo.set_active(0)
        if default is not None:
            combo.set_active_id(default)
        return self.field(page, key, name, combo)

    def check(self, page, key, text, active=False):
        self.checks[key] = add(page, Gtk.CheckButton(label=text, active=active))
        return self.checks[key]

    def welcome(self, page):
        self.heading(page, "Welcome to MidnightBSD", "This live session has administrator access. Explore Midnight Workspace, connect to a network or open a terminal for recovery.")
        for icon, title, detail in [
            ("computer-symbolic", "Try the desktop", "Close this window to keep exploring. Open Install MidnightBSD from the applications menu to return."),
            ("drive-harddisk-symbolic", "Install on a whole disk", "Use GPT and ZFS with BIOS and UEFI boot support. You’ll review your choices before any disk is erased."),
            ("utilities-terminal-symbolic", "Need a different layout?", "Log out to use the text installer for UFS, MBR or advanced disk layouts.")]:
            row = add(page, style(box(False, 16), "card"))
            add(row, Gtk.Image.new_from_icon_name(icon, Gtk.IconSize.DND))
            info = add(row, box(gap=4), True)
            add(info, label(title, "section"))
            add(info, label(detail, "help"))

    def disk(self, page):
        self.heading(page, "Choose a disk", "Only idle whole disks are shown. Unmount rescue filesystems before selecting a disk. The live medium is excluded.")
        self.selector = self.select(page, "disk", "Target disk", {})
        self.diskinfo = add(page, label("", "help"))
        self.selector.connect("changed", self.disk_changed)
        add(page, action("Refresh disks", self.refresh))
        self.field(page, "swap", "Swap (GiB)", Gtk.SpinButton.new_with_range(0, 128, 1)).set_value(2)
        add(page, label("GPT    /    EFI + BIOS boot    /    Swap    /    ZFS", "section"))
        add(page, label("Installation permanently erases every partition on this disk. Back up any files you need first.", "warning"))

    def refresh(self, *_):
        self.selector.remove_all()
        self.disks = {}
        try:
            for d in storage.disks():
                self.disks[d["name"]] = d
                self.selector.append(d["name"], f'{d["name"]}   ·   {d["size"] / 2**30:.1f} GiB')
            self.disk_changed(self.selector)
        except Exception as error:
            self.diskinfo.set_text(f"Cannot list disks. {error}")

    def disk_changed(self, combo):
        d = self.disks.get(combo.get_active_id())
        self.diskinfo.set_text(d["description"] if d else
                               "Select a disk to see its model." if self.disks else
                               "No eligible disk found. Attach a disk of at least 8 GiB and refresh.")

    def region(self, page):
        self.heading(page, "Region and identity", "Choose the clock and console settings for the installed system.")
        self.entry(page, "hostname", "Host name").set_text("midnightbsd.local")
        self.select(page, "zone", "Time zone", {z: z.replace("_", " ") for z in target.zones()})
        self.select(page, "keymap", "Console keyboard", target.keymaps(), "us")
        add(page, label("The live keyboard stays unchanged while you enter passwords.", "help"))
        self.check(page, "local_rtc", "Hardware clock uses local time instead of UTC")
        add(page, label("System components", "section"))
        add(page, label("The base system and kernel are required.", "help"))
        self.extras = {}
        for name, desc in [("lib32", "32-bit compatibility libraries"), ("src", "System source"),
                           ("mports", "Ports collection"), ("tests", "System tests")]:
            filename = name + ".txz"
            if (target.DIST / filename).is_file():
                self.extras[filename] = self.check(page, filename, desc, name == "lib32")

    def network(self, page):
        self.heading(page, "Network", "Set up networking for the installed system. To download packages now, connect the live desktop separately below.")
        nic = self.select(page, "interface", "Interface", {"": "Configure later",
                          **{n: n + ("  ·  Wi-Fi" if wifi else "") for n, wifi in self.nics.items()}})
        self.net = add(page, box())
        self.wireless = add(self.net, box())
        self.entry(self.wireless, "ssid", "Wi-Fi network", "SSID")
        self.entry(self.wireless, "wifi_password", "WPA passphrase", secret=True)
        for v, hint in [("4", "192.0.2.10/24"), ("6", "2001:db8::10/64")]:
            mode = self.select(self.net, "mode" + v, "IPv" + v,
                               {"Automatic": "DHCP" if v == "4" else "Router advertisements",
                                "Manual": "Manual", "Off": "Off"})
            section = add(self.net, box())
            self.entry(section, "address" + v, "Address / prefix", hint)
            self.entry(section, "router" + v, "Default gateway", "Optional")
            mode.connect("changed", lambda w, group=section: group.set_visible(w.get_active_id() == "Manual"))
        dns = self.select(self.net, "provider", "DNS provider",
                          {n: n for n in [*target.DNS, "Manual"]})
        self.entry(self.net, "dns", "DNS servers", "Space-separated addresses")
        dns.connect("changed", lambda w: self.fields["dns"].get_parent().set_visible(w.get_active_id() == "Manual"))
        self.connect_button = add(self.net, action("Connect live desktop using DHCP", self.connect_live))
        self.connection = add(self.net, label("", "help"))
        nic.connect("changed", self.network_changed)
        self.fields["mode4"].connect("changed", lambda w:
            self.connect_button.set_sensitive(w.get_active_id() == "Automatic"))

    def connect_live(self, *_):
        s = self.values()
        self.busy = True
        self.stack.set_sensitive(False)
        self.back.set_sensitive(False)
        self.next.set_sensitive(False)
        self.leave.set_sensitive(False)
        self.connection.set_text("Requesting a network address…")

        def done(message):
            self.busy = False
            self.stack.set_sensitive(True)
            self.back.set_sensitive(True)
            self.next.set_sensitive(True)
            self.leave.set_sensitive(True)
            self.connection.set_text(message)

        def connect():
            try:
                target.connect_live(s)
            except Exception as error:
                GLib.idle_add(done, str(error))
            else:
                GLib.idle_add(done, "The live desktop has an IPv4 address.")

        threading.Thread(target=connect).start()

    def network_changed(self, nic):
        self.net.set_visible(bool(nic.get_active_id()))
        self.wireless.set_visible(self.nics.get(nic.get_active_id(), False))

    def accounts(self, page):
        self.heading(page, "Create your account", "Use a personal account for the desktop. The root password is for system administration and recovery.")
        self.entry(page, "user", "Login name", "Lowercase letters, numbers, _ or -")
        self.entry(page, "password", "Password", secret=True)
        self.entry(page, "password_again", "Confirm password", secret=True)
        self.check(page, "wheel", "Allow this user to switch to root (wheel)", True)
        add(page, Gtk.Separator())
        self.entry(page, "root", "Root password", secret=True)
        self.entry(page, "root_again", "Confirm root", secret=True)

    def software(self, page):
        self.heading(page, "Desktop and applications", "Choose software for the installed system. Items marked Network require a working live connection.")
        choices = {"": "Base system only"}
        if "midnightbsd-desktop" in self.apps:
            for session, (_, deps) in target.SESSIONS.items():
                if all(p in self.apps for p in deps):
                    local = all(self.apps[p][2] for p in ["midnightbsd-desktop", *deps])
                    choices[session] = session + ("" if local else "  ·  Network")
        session = self.select(page, "session", "Desktop", choices, "Midnight Workspace")
        login = self.check(page, "login", "Start graphical login at boot", True)
        session.connect("changed", lambda w: login.set_sensitive(bool(w.get_active_id())))
        login.set_sensitive(bool(session.get_active_id()))
        self.select(page, "mirror", "Package mirror", {"": "Choose at first boot", "us": "United States",
                                                      "uk": "United Kingdom", "jp": "Japan"})
        if not self.apps:
            add(page, label("No package catalog on this image. You can install software at first boot.", "help"))
            return
        search = add(page, Gtk.SearchEntry(placeholder_text="Search packages by name or description"))
        self.count = add(page, label("", "help"))
        self.results = box(gap=2)
        add(page, scroll(self.results, 145), True)
        search.connect("search-changed", self.search)
        self.search(search)

    def search(self, entry):
        term = entry.get_text().casefold()
        for widget in self.results.get_children():
            widget.destroy()
        count = 0
        for name, (version, desc, local) in self.apps.items():
            if name == "midnightbsd-desktop" or (not term and not local and name not in self.chosen):
                continue
            if term not in (name + " " + desc).casefold():
                continue
            count += 1
            if count > 100:
                break
            widget = add(self.results, Gtk.CheckButton(label=name + ("  ·  Network" if not local else "")))
            widget.get_child().set_ellipsize(3)
            widget.set_tooltip_text(f"{name} {version}\n{desc}")
            widget.set_active(name in self.chosen)
            widget.connect("toggled", self.choose_package, name)
        self.results.show_all()
        self.count.set_text("No matches" if not count else "First 100 matches • refine your search" if count > 100 else f"{count} matches")

    def choose_package(self, widget, name):
        (self.chosen.add if widget.get_active() else self.chosen.discard)(name)

    def system(self, page):
        self.heading(page, "Startup and security", "Choose services and hardening options for the installed system.")
        add(page, label("Services", "section"))
        for key, (text, default) in target.SERVICES.items():
            self.check(page, key, text, default)
        more = add(page, Gtk.Expander(label="System hardening"))
        settings = box(gap=8)
        more.add(settings)
        for key, (_, _, text) in target.HARDENING.items():
            self.check(settings, key, text)

    def review(self, page):
        self.heading(page, "Review installation", "Check the disk and settings carefully. You can still go back.")
        self.summary = add(page, style(label(""), "card"))
        self.warning = add(page, label("", "warning"))
        field = self.entry(page, "confirm", "Confirm disk")
        field.connect("changed", self.confirm_changed)

    def progress(self, page):
        self.message = add(page, label("Installing MidnightBSD", "title"))
        self.bar = add(page, Gtk.ProgressBar())
        self.status = add(page, label("", "help"))
        self.log = add(page, label(""))
        self.log.set_selectable(True)

    def values(self):
        s = {}
        for key, widget in self.fields.items():
            if isinstance(widget, Gtk.ComboBox):
                s[key] = widget.get_active_id()
            elif isinstance(widget, Gtk.SpinButton):
                s[key] = widget.get_value_as_int()
            else:
                s[key] = widget.get_text()
        s["wifi"] = self.nics.get(s["interface"], False)
        s["dns"] = target.DNS.get(s["provider"], s["dns"])
        for key in ["wheel", "login", "local_rtc"]:
            s[key] = self.checks[key].get_active()
        for key, group in [("services", target.SERVICES), ("hardening", target.HARDENING)]:
            s[key] = [name for name in group if self.checks[name].get_active()]
        s["packages"] = sorted(self.chosen)
        s["sets"] = ["base.txz", "kernel.txz"] + [n for n, w in self.extras.items() if w.get_active()]
        return s

    def show_step(self, index):
        self.index = index
        self.error.hide()
        page = self.stack.get_children()[index]
        self.stack.set_visible_child(page)
        page.get_vadjustment().set_value(0)
        for i, (row, num) in enumerate(self.steps):
            ctx = row.get_style_context()
            (ctx.add_class if i == index else ctx.remove_class)("current")
            num.set_text("✓" if i < index else f"{i + 1:02d}")
        self.back.set_visible(0 < index < len(STEPS))
        self.leave.set_label("Close" if index else "Try MidnightBSD")
        self.next.set_sensitive(True)
        self.next.set_label("Start setup" if not index else "Continue")
        self.next.get_style_context().remove_class("erase")
        if index == 1 and not hasattr(self, "disks"):
            self.refresh()
        if index == 3:
            self.network_changed(self.fields["interface"])
            for key in ("mode4", "mode6", "provider"):
                self.fields[key].emit("changed")
        if index == 7:
            s = self.values()
            d = self.disks[s["disk"]]
            names = target.requested(s)
            remote = [n for n in names if not self.apps[n][2]]
            self.summary.set_text("\n".join([
                f'{d["name"]}   ·   {d["description"]}   ·   {d["size"] / 2**30:.1f} GiB',
                f'GPT   ·   ZFS   ·   {s["swap"]} GiB swap',
                f'{s["hostname"]}   ·   {s["zone"]}   ·   {s["keymap"]}',
                f'Network    {s["interface"] or "Configure later"}',
                f'User    {s["user"]}' + ("  (wheel)" if s["wheel"] else ""),
                f'Desktop    {s["session"] or "None"}' + ("  ·  Graphical login" if s["session"] and s["login"] else ""),
                "Components    " + ", ".join(s["sets"]),
                "Applications    " + (", ".join(s["packages"]) or "No extras"),
                "Services    " + (", ".join(s["services"]) or "None"),
                "Hardening    " + (", ".join(s["hardening"]) or "None"),
            ] + (["Download from network    " + ", ".join(remote)] if remote else [])))
            self.warning.set_text(f'This will erase all data on {d["name"]}. Type {d["name"]} to confirm.')
            self.fields["confirm"].set_text("")
            self.next.set_label("Erase disk and install")
            style(self.next, "erase")
            self.confirm_changed(self.fields["confirm"])

    def confirm_changed(self, entry):
        self.next.set_sensitive(entry.get_text() == self.selector.get_active_id())

    def advance(self, *_):
        if self.busy or self.index >= len(STEPS):
            return
        s = self.values()
        try:
            if self.index == 1:
                if not s["disk"]:
                    raise ValueError("Select an available disk.")
                if self.disks[s["disk"]]["size"] < (8 + s["swap"]) * 2**30:
                    raise ValueError("Allow at least 8 GiB in addition to swap.")
            if self.index == 2:
                target.validate_region(s)
            if self.index == 3:
                target.network(s)
                if s["provider"] == "Manual" and s["interface"] and not s["dns"].strip():
                    raise ValueError("Enter at least one DNS server.")
            if self.index >= 4:
                if s["password"] != s["password_again"] or s["root"] != s["root_again"]:
                    raise ValueError("Passwords do not match. Check both pairs.")
                target.validate(s)
            if self.index >= 5:
                if s["session"] and self.disks[s["disk"]]["size"] < (24 + s["swap"]) * 2**30:
                    raise ValueError("Allow at least 24 GiB plus swap for the desktop or choose the base system.")
                if any(n not in self.apps for n in target.requested(s)):
                    raise ValueError("A selected package is unavailable.")
            if self.index == 7:
                if s["confirm"] != s["disk"]:
                    raise ValueError("Enter the selected disk name to confirm.")
                self.start_install(s)
                return
            self.show_step(self.index + 1)
        except ValueError as error:
            self.error.set_text(str(error))
            self.error.show()

    def start_install(self, s):
        disk = self.disks[s["disk"]].copy()
        self.busy = True
        self.show_step(len(STEPS))
        self.leave.hide()
        self.next.hide()
        for key in ("password", "root", "wifi_password", "password_again", "root_again"):
            self.fields[key].set_text("")
        self.status.set_text("Keep the installation media connected and leave the computer on.")
        GLib.timeout_add(150, self.pulse)

        def report(message):
            GLib.idle_add(self.log.set_text, message)

        def run():
            try:
                storage.install(disk, s["swap"], s["sets"],
                                lambda root: target.configure(root, s, report, self.retry_software), report)
            except Exception as error:
                GLib.idle_add(self.finish, str(error) or type(error).__name__)
            else:
                GLib.idle_add(self.finish, None)

        threading.Thread(target=run).start()

    def retry_software(self, error):
        # Keep the target mounted while the GTK thread asks about optional
        # packages. A retry must never re-enter the partitioning step.
        answered = threading.Event()
        choice = []

        def ask():
            dialog = Gtk.MessageDialog(transient_for=self, modal=True,
                                       message_type=Gtk.MessageType.WARNING,
                                       text="Software setup did not finish")
            dialog.format_secondary_text(
                f"{error}\n\nCheck your live network connection and retry, or finish with the packages already installed.")
            dialog.add_button("Finish with installed packages", Gtk.ResponseType.CANCEL)
            dialog.add_button("Retry software setup", Gtk.ResponseType.OK)
            dialog.set_default_response(Gtk.ResponseType.OK)
            choice.append(dialog.run() == Gtk.ResponseType.OK)
            dialog.destroy()
            answered.set()

        GLib.idle_add(ask)
        answered.wait()
        self.software_incomplete = not choice[0]
        return choice[0]

    def pulse(self):
        if self.busy:
            self.bar.pulse()
        return self.busy

    def finish(self, error):
        self.busy = False
        self.leave.set_label("Return to desktop")
        self.leave.show()
        if error:
            self.bar.hide()
            self.message.set_text("Installation stopped")
            self.status.set_text("The disk may be partially installed. Check the error before trying again.")
            self.log.set_text(error)
        else:
            self.bar.set_fraction(1)
            self.message.set_text("MidnightBSD is installed")
            self.status.set_text("You can continue using the live desktop. When ready, shut down and remove the live media before starting from the new disk.")
            self.log.set_text("Some software was skipped. Complete setup at first boot or with mport."
                              if self.software_incomplete else
                              "First boot will handle graphics hardware and any deferred setup.")


if __name__ == "__main__":
    Installer()
    Gtk.main()
