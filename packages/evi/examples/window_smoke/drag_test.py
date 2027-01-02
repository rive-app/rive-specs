"""Drags files from a GTK window onto evi_smoke, on a display of its own.

  drag_test.py x11|wayland path/to/evi_smoke

X11 needs Xvfb, xdotool and xclip, Wayland needs sway, and both GTK 3 for
Python.
"""

import json
import os
import pathlib
import pwd
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

WIDTH, HEIGHT = 400, 600


def source(paths):
    import gi

    gi.require_version("Gtk", "3.0")
    from gi.repository import Gdk, Gtk

    window = Gtk.Window(title="source")
    window.set_default_size(WIDTH, HEIGHT)
    area = Gtk.EventBox()
    window.add(area)
    area.drag_source_set(
        Gdk.ModifierType.BUTTON1_MASK, [], Gdk.DragAction.COPY | Gdk.DragAction.MOVE
    )
    area.drag_source_add_uri_targets()
    uris = [pathlib.Path(path).as_uri() for path in paths]
    area.connect("drag-data-get", lambda _w, _c, data, *_: data.set_uris(uris))
    area.connect(
        "drag-end",
        lambda _w, drag: print(
            "source ended", drag.get_selected_action().value_nicks, flush=True
        ),
    )
    window.connect("map", lambda *_: print("source ready", flush=True))
    window.show_all()
    Gtk.main()


class Desktop:
    def __init__(self, folder):
        self.folder = folder
        self.env = dict(os.environ, LIBGL_ALWAYS_SOFTWARE="1")
        self.processes = []

    def start(self, name, *command, **options):
        log = open(self.folder / f"{name}.log", "w")
        process = subprocess.Popen(
            command, env=self.env, stdout=log, stderr=subprocess.STDOUT, **options
        )
        self.processes.append(process)
        return process

    def said(self, name):
        return (self.folder / f"{name}.log").read_text(errors="replace")

    def until(self, what, done, seconds=20):
        deadline = time.monotonic() + seconds
        while not (result := done()):
            if time.monotonic() > deadline:
                raise AssertionError(f"timed out waiting for {what}")
            time.sleep(0.05)
        return result

    def run(self, *command):
        return subprocess.run(
            command,
            env=self.env,
            check=True,
            capture_output=True,
            text=True,
            timeout=20,
        ).stdout

    def drag(self, start, end, answer):
        self.move(*start)
        self.button(True)
        for step in range(1, 21):
            self.move(
                *(round(a + (b - a) * step / 20) for a, b in zip(start, end))
            )
            time.sleep(0.03)
        self.until(
            f"the window to say it {answer}",
            lambda: self.said("smoke").splitlines()[-1] == answer,
        )
        # Nothing tells when the source has heard it too.
        time.sleep(0.3)
        self.button(False)

    def close(self):
        for process in reversed(self.processes):
            process.terminate()
        for process in self.processes:
            try:
                process.wait(5)
            except subprocess.TimeoutExpired:
                process.kill()


class X11(Desktop):
    def begin(self):
        read, write = os.pipe()
        self.start(
            "display",
            "Xvfb", "-displayfd", str(write), "-screen", "0", "1280x720x24",
            pass_fds=[write],
        )
        os.close(write)
        with os.fdopen(read) as number:
            self.env["DISPLAY"] = ":" + number.readline().strip()
        self.env.update(EVI_X11="1", GDK_BACKEND="x11")
        self.env.pop("WAYLAND_DISPLAY", None)

    def place(self, title, left):
        def find():
            found = subprocess.run(
                ["xdotool", "search", "--onlyvisible", "--name", f"^{title}$"],
                env=self.env, capture_output=True, text=True,
            ).stdout.split()
            return found and found[0]

        window = self.until(f"the window {title}", find)
        self.run("xdotool", "windowmove", "--sync", window, str(left), "10")
        self.run("xdotool", "windowsize", window, str(WIDTH), str(HEIGHT))
        time.sleep(0.5)
        return window, (left, 10, WIDTH, HEIGHT)

    def move(self, x, y):
        self.run("xdotool", "mousemove", str(x), str(y))

    def button(self, down):
        self.run("xdotool", "mousedown" if down else "mouseup", "1")

    def paste(self, window):
        # Past what one property holds, so it comes in pieces.
        size = 3_000_000
        text = self.folder / "large.txt"
        text.write_text("x" * size)
        self.start("clipboard", "xclip", "-quiet", "-selection", "clipboard", str(text))
        self.until(
            "the clipboard",
            lambda: subprocess.run(
                ["xclip", "-o", "-selection", "clipboard", "-t", "TARGETS"],
                env=self.env, capture_output=True, timeout=20,
            ).returncode == 0,
        )
        self.run("xdotool", "windowfocus", "--sync", window)
        self.run("xdotool", "key", "v")
        self.until("the paste", lambda: "pasted" in self.said("smoke"))
        assert f"pasted {size}\n" in self.said("smoke")


class VirtualPointer:
    """A headless compositor has no mouse, so this adds one."""

    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.connect(str(path))
        self.socket.settimeout(10)
        registry, done, manager, self.pointer = 2, 3, 4, 5
        self.ask(1, 1, struct.pack("=I", registry))
        self.ask(1, 0, struct.pack("=I", done))
        interface = b"zwlr_virtual_pointer_manager_v1"
        name = None
        while True:
            sender, _, body = self.event()
            if sender == done:
                break
            size = struct.unpack_from("=I", body, 4)[0] if sender == registry else 0
            if size and body[8 : 8 + size - 1] == interface:
                name = struct.unpack_from("=I", body)[0]
        text = struct.pack("=I", len(interface) + 1) + interface + b"\0"
        text += b"\0" * (-len(text) % 4)
        self.ask(registry, 0, struct.pack("=I", name) + text + struct.pack("=II", 1, manager))
        # On no seat in particular.
        self.ask(manager, 0, struct.pack("=II", 0, self.pointer))

    def ask(self, target, request, body):
        size = 8 + len(body)
        self.socket.sendall(struct.pack("=II", target, size << 16 | request) + body)

    def event(self):
        sender, head = struct.unpack("=II", self.socket.recv(8, socket.MSG_WAITALL))
        size = (head >> 16) - 8
        body = self.socket.recv(size, socket.MSG_WAITALL) if size else b""
        return sender, head & 0xFFFF, body

    def move(self, x, y, width, height):
        now = int(time.monotonic() * 1000) & 0xFFFFFFFF
        self.ask(self.pointer, 1, struct.pack("=5I", now, x, y, width, height))
        self.ask(self.pointer, 4, b"")

    def button(self, down):
        now = int(time.monotonic() * 1000) & 0xFFFFFFFF
        left = 0x110
        self.ask(self.pointer, 2, struct.pack("=3I", now, left, int(down)))
        self.ask(self.pointer, 4, b"")


class Wayland(Desktop):
    def begin(self):
        config = self.folder / "sway.conf"
        config.write_text("output * resolution 1280x720\ndefault_border none\n")
        self.env.update(
            XDG_RUNTIME_DIR=str(self.folder),
            WLR_BACKENDS="headless",
            WLR_LIBINPUT_NO_DEVICES="1",
            WLR_RENDERER="pixman",
            GDK_BACKEND="wayland",
        )
        for name in ("DISPLAY", "WAYLAND_DISPLAY", "EVI_X11", "SWAYSOCK"):
            self.env.pop(name, None)
        # Sway refuses to run as root, which our runners do.
        user = {}
        if os.geteuid() == 0:
            nobody = pwd.getpwnam("nobody")
            user = {"user": nobody.pw_uid, "group": nobody.pw_gid}
            shutil.chown(self.folder, **user)
        self.start("display", "sway", "--config", str(config), **user)
        sway = self.until("sway", lambda: list(self.folder.glob("sway-ipc.*.sock")))
        display = self.until(
            "the display",
            lambda: [p for p in self.folder.glob("wayland-*") if p.suffix != ".lock"],
        )
        self.env.update(SWAYSOCK=str(sway[0]), WAYLAND_DISPLAY=display[0].name)
        self.pointer = VirtualPointer(display[0])

    def place(self, title, left):
        def find(node):
            if node.get("name") == title and node.get("pid"):
                return node
            for child in node.get("nodes", []):
                if found := find(child):
                    return found
            return None

        self.until(
            f"the window {title}",
            lambda: find(json.loads(self.run("swaymsg", "-t", "get_tree"))),
        )
        # Once the other window has shrunk to make room.
        time.sleep(1)
        rect = find(json.loads(self.run("swaymsg", "-t", "get_tree")))["rect"]
        return None, (rect["x"], rect["y"], rect["width"], rect["height"])

    def move(self, x, y):
        self.pointer.move(x, y, 1280, 720)

    def button(self, down):
        self.pointer.button(down)

    def paste(self, _window):
        pass


def test(kind, smoke):
    with tempfile.TemporaryDirectory() as name:
        folder = pathlib.Path(name)
        folder.chmod(0o700)
        paths = [folder / "one two.txt", folder / "\u3042 100%.riv"]
        for path in paths:
            path.write_text("")
        desktop = {"x11": X11, "wayland": Wayland}[kind](folder)
        try:
            desktop.begin()
            desktop.start("source", sys.executable, __file__, "source", *map(str, paths))
            desktop.place("source", 10)
            desktop.start("smoke", smoke)
            window, (x, y, width, height) = desktop.place("evi smoke", 500)
            _, (left, top, across, down) = desktop.place("source", 10)
            start = (left + across // 2, top + down // 2)

            def drag(part, answer, ends):
                end = (x + round(width * part), y + height // 2)
                desktop.drag(start, end, answer)
                desktop.until(
                    "the drag to end",
                    lambda: desktop.said("smoke").count("drag end") == ends
                    and desktop.said("source").count("source ended") == ends,
                )

            drag(0.25, "refuses", 1)
            assert "drop" not in desktop.said("smoke"), "a refused drop came"
            drag(0.75, "accepts", 2)
            heard = [s for s in desktop.said("source").splitlines() if "ended" in s]
            assert heard[1] == "source ended ['copy']", heard
            dropped = [
                line.split(" ", 3)
                for line in desktop.said("smoke").splitlines()
                if line.startswith("drop ")
            ]
            assert [line[3] for line in dropped] == [str(path) for path in paths]
            for _, at_x, at_y, _ in dropped:
                assert abs(int(at_x) - width * 0.75) <= 2, at_x
                assert abs(int(at_y) - height // 2) <= 2, at_y
            desktop.paste(window)
            print(f"{kind}: passed")
        finally:
            desktop.close()
            for log in sorted(folder.glob("*.log")):
                print(f"--- {log.stem}\n{log.read_text(errors='replace')[-4000:]}")


if __name__ == "__main__":
    if sys.argv[1] == "source":
        source(sys.argv[2:])
    else:
        test(sys.argv[1], os.path.abspath(sys.argv[2]))
