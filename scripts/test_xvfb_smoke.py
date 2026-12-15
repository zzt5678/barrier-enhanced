#!/usr/bin/env python3
"""Isolated real TLS/input/clipboard smoke test; never uses the user's DISPLAY."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import subprocess
import tempfile
import time
import io
import ctypes
import ctypes.util
from PIL import Image
from urllib.parse import urlparse, unquote


MIXED_DISPLAYS = {
    "right": ((2560, 1440), (1920, 1080), "left"),
    "left": ((1280, 720), (2160, 3840), "right"),
    "up": ((3840, 2160), (1080, 1920), "down"),
    "down": ((1080, 1920), (2560, 1440), "up"),
}


def wait_for(predicate, description, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.1)
    raise RuntimeError("Timed out: " + description)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin-dir", type=Path, required=True)
    parser.add_argument("--cycles", type=int, default=1, help="Additional cross-screen/return cycles (1-10000)")
    parser.add_argument("--file-mib", type=int, default=0,
                        help="Synthetic file size in MiB (0 retains the 112 KiB smoke fixture; max 64)")
    parser.add_argument("--motion-burst", action="store_true",
                        help="Pause only the isolated client and verify hover backlog coalescing")
    parser.add_argument("--clipboard-policy", action="store_true",
                        help="Verify a device opt-out blocks both directions while input remains active")
    parser.add_argument("--extended-clipboard", action="store_true",
                        help="Test multilingual text in both directions and a multi-file selection")
    parser.add_argument("--clipboard-focus", action="store_true",
                        help="Run only the isolated foreground clipboard scenarios")
    parser.add_argument("--mixed-resolution", choices=MIXED_DISPLAYS,
                        help="Check native pointer positions across unequal X displays")
    args = parser.parse_args()
    if args.mixed_resolution and (args.clipboard_focus or args.extended_clipboard or
                                  args.clipboard_policy or args.motion_burst or args.file_mib):
        parser.error("--mixed-resolution runs on its own pair of displays")
    if args.clipboard_focus and (args.extended_clipboard or args.clipboard_policy or args.motion_burst):
        parser.error("--clipboard-focus only accepts --cycles and --file-mib")
    if not 1 <= args.cycles <= 10000:
        parser.error("--cycles must be between 1 and 10000")
    if not 0 <= args.file_mib <= 64:
        parser.error("--file-mib must be between 0 and 64")
    binaries = args.bin_dir.resolve()
    for name in ("Xvfb", "xdotool", "xclip", "openssl"):
        if not shutil.which(name):
            parser.error("Missing dependency: " + name)
    root = Path(tempfile.mkdtemp(prefix="weave-xvfb-smoke-"))
    root.chmod(0o700)
    processes, streams = [], []
    burst_window = None
    report = {"artifacts": str(root), "checks": [], "ok": False}

    def run(command, env=None, **kwargs):
        return subprocess.run(command, env=env, check=True, capture_output=True,
                              timeout=10, **kwargs)

    def start(command, name, env=None, **kwargs):
        stream = open(root / (name + ".log"), "wb")
        streams.append(stream)
        process = subprocess.Popen(command, env=env, stdout=stream, stderr=stream,
                                   start_new_session=True, **kwargs)
        processes.append(process)
        return process

    def logs(name):
        return (root / (name + ".log")).read_text(errors="replace")

    def xdisplay(name, size):
        read_fd, write_fd = os.pipe()
        try:
            start(["Xvfb", "-displayfd", str(write_fd), "-screen", "0", f"{size[0]}x{size[1]}x24",
                   "-nolisten", "tcp", "-noreset"], name, pass_fds=(write_fd,))
            os.close(write_fd)
            write_fd = None
            if not select.select([read_fd], [], [], 5)[0]:
                raise RuntimeError("Xvfb did not allocate display")
            number = os.read(read_fd, 32).decode().strip()
            if not number.isdigit():
                raise RuntimeError("Invalid Xvfb display")
        finally:
            os.close(read_fd)
            if write_fd is not None:
                os.close(write_fd)
        env = os.environ.copy()
        env.update(DISPLAY=":" + number, XDG_DATA_HOME=str(root / name / "data"),
                   XDG_CONFIG_HOME=str(root / name / "config"), TMPDIR=str(root))
        env.pop("XAUTHORITY", None)
        return env

    def profile(name):
        directory = root / name
        ssl = directory / "SSL"
        (ssl / "Fingerprints").mkdir(parents=True)
        run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=" + name, "-keyout", str(ssl / "key.pem"), "-out", str(ssl / "cert.pem")])
        (ssl / "Barrier.pem").write_bytes((ssl / "key.pem").read_bytes() + (ssl / "cert.pem").read_bytes())
        der = run(["openssl", "x509", "-in", str(ssl / "cert.pem"), "-outform", "DER"]).stdout
        fingerprint = "v2:sha256:" + hashlib.sha256(der).hexdigest() + "\n"
        (ssl / "Fingerprints" / "Local.txt").write_text(fingerprint)
        return directory, fingerprint

    try:
        direction = args.mixed_resolution or "right"
        local_size, peer_size, back = MIXED_DISPLAYS.get(args.mixed_resolution,
                                                         ((800, 600), (800, 600), "left"))
        server_env = xdisplay("server-x", local_size)
        client_env = xdisplay("client-x", peer_size)
        server_profile, server_fp = profile("server-profile")
        client_profile, client_fp = profile("client-profile")
        (server_profile / "SSL/Fingerprints/TrustedClients.txt").write_text(server_fp)
        (client_profile / "SSL/Fingerprints/TrustedServers.txt").write_text(server_fp)
        config = root / "server.conf"
        config.write_text("section: screens\n smoke-server:\n smoke-client:\nend\n"
                          f"section: links\n smoke-server:\n  {direction} = smoke-client\n"
                          f" smoke-client:\n  {back} = smoke-server\nend\n")
        if args.clipboard_focus:
            with config.open("a") as f:
                f.write("section: options\n clipboardFollowFocus = true\nend\n")
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        if port == 24800:
            raise RuntimeError("Refusing reserved production port")
        report["port"] = port
        server = start([str(binaries / "weaves"), "-f", "--no-restart", "--enable-drag-drop", "--debug", "DEBUG",
               *(["--low-latency-mode"] if args.motion_burst else []),
               "--name", "smoke-server", "--profile-dir", str(server_profile),
               "--config", str(config), "--address", f"127.0.0.1:{port}"], "server", server_env)
        wait_for(lambda: "started server" in logs("server"), "server start")
        client_command = [str(binaries / "weavec"), "-f", "--no-restart", "--enable-drag-drop", "--debug", "DEBUG",
               "--name", "smoke-client", "--profile-dir", str(client_profile),
               f"127.0.0.1:{port}"]
        untrusted = start(client_command, "untrusted-client", client_env)
        wait_for(lambda: "peer certificate fingerprint does not match" in logs("server"), "untrusted client refusal")
        if "connected to server" in logs("untrusted-client"):
            raise RuntimeError("Untrusted client reached application handshake")
        if untrusted.poll() is None:
            os.killpg(untrusted.pid, signal.SIGTERM)
            untrusted.wait(timeout=3)
        report["checks"].append("untrusted client certificate rejected")
        (server_profile / "SSL/Fingerprints/TrustedClients.txt").write_text(client_fp)
        if args.motion_burst:
            client_env["WEAVE_INPUT_TRACE_PREFIX"] = str(root / "motion-trace")
        if args.extended_clipboard:
            # A clipboard manager can already own the selection when Weave
            # starts. Its pre-session data is not a new copy by this client.
            previous = start(["xclip", "-selection", "clipboard", "-in", "-quiet"],
                             "before-client-start", client_env, stdin=subprocess.PIPE)
            previous.stdin.write(b"older-client-selection")
            previous.stdin.close()
            def seeded():
                result = subprocess.run(["xclip", "-selection", "clipboard", "-out"],
                                        env=client_env, capture_output=True, timeout=2)
                return result.returncode == 0 and result.stdout == b"older-client-selection"
            wait_for(seeded, "pre-session client clipboard")
        client = start(client_command, "client", client_env)
        wait_for(lambda: "connected to server" in logs("client"), "authenticated application handshake")
        report["checks"].append("mutually-trusted TLS application handshake")

        def pointer(env):
            fields = run(["xdotool", "getmouselocation", "--shell"], env).stdout.decode().splitlines()
            values = dict(field.split("=", 1) for field in fields)
            return [int(values["X"]), int(values["Y"])]

        if args.mixed_resolution:
            axis = 0 if direction in ("left", "right") else 1
            sign = 1 if direction in ("right", "down") else -1
            last, peer_last = local_size[1 - axis] - 1, peer_size[1 - axis] - 1
            edge = local_size[axis] - 1 if sign > 0 else 0
            entry = 16 if sign > 0 else peer_size[axis] - 1 - 16
            report.update(direction=direction, local=local_size, peer=peer_size, samples=[])

            def point(along, across):
                return [along, across] if axis == 0 else [across, along]

            def move(command, coords):
                run(["xdotool", command, "--", *map(str, coords)], server_env)

            def expect(env, expected, label):
                try:
                    wait_for(lambda: pointer(env) == expected, label, timeout=3)
                except RuntimeError as error:
                    raise RuntimeError(f"{label}: expected {expected}, observed {pointer(env)}") from error

            samples = [0, 1, last // 4, last // 2, last * 3 // 4, last - 1, last]
            for iteration in range(args.cycles):
                for pixel in samples:
                    mapped = (pixel * peer_last + last // 2) // last
                    before = logs("server").count("target acknowledged committed input handoff")
                    move("mousemove", point(local_size[axis] // 2, pixel))
                    move("mousemove_relative", point(sign * local_size[axis], 0))
                    wait_for(lambda: logs("server").count("target acknowledged committed input handoff")
                             > before, "committed cross-screen movement")
                    expect(client_env, point(entry, mapped), "peer pointer")
                    # The physical X pointer on the source is parked while the peer owns input.
                    move("mousemove_relative", point(-sign * 80, 0))
                    expect(server_env, point(edge - sign * 16, pixel), "local return")
                    if not iteration:
                        report["samples"].append([pixel, mapped, pixel])
                report["cycles_completed"] = iteration + 1
            if "rolling back committed input" in logs("server") or client.poll() is not None:
                raise RuntimeError("input handoff failed during display projection")
            report["checks"].append("native pointer alignment and exact return at both corners and interior")
            report["ok"] = True
            return 0
        if args.clipboard_focus:
            wait_for(lambda: "weave clipboard focus 1" in logs("server") and
                     "weave clipboard focus 1" in logs("client"), "focus option on both ends")
            def paste(env, selection="clipboard", target="UTF8_STRING"):
                try:
                    p = subprocess.run(["xclip", "-selection", selection, "-out", "-target", target],
                                       env=env, capture_output=True, timeout=1)
                    return p.stdout if p.returncode == 0 else None
                except subprocess.TimeoutExpired:
                    return None

            def copy(env, value, label, selection="clipboard", target="UTF8_STRING"):
                p = start(["xclip", "-selection", selection, "-in", "-quiet", "-target", target],
                          label, env, stdin=subprocess.PIPE)
                p.stdin.write(value)
                p.stdin.close()
                wait_for(lambda: paste(env, selection, target) == value, "local owner " + label)

            def cross(outbound):
                marker = ("input backend committed enter sequence" if outbound else
                          "input backend revoked source lease")
                previous = logs("client").count(marker)
                if outbound:
                    run(["xdotool", "mousemove", "400", "300"], server_env)
                run(["xdotool", "mousemove_relative", "--", "950" if outbound else "-950", "0"],
                    server_env)
                wait_for(lambda: logs("client").count(marker) > previous, "focus handoff")

            def require_unchanged(env, value, label):
                # Look for transient overwrites as well as the final value.
                until = time.monotonic() + .35
                while time.monotonic() < until:
                    if paste(env) != value:
                        raise RuntimeError(label)
                    time.sleep(.02)

            copy(server_env, b"server-A", "a")
            copy(client_env, b"background", "inactive-before-entry")
            require_unchanged(server_env, b"server-A", "inactive copy before entry displaced A")
            cross(True)
            wait_for(lambda: paste(client_env) == b"server-A", "first transfer after entry")
            copy(client_env, b"client-B", "b")
            copy(client_env, b"highlight", "highlight", "primary")
            cross(False)
            wait_for(lambda: paste(server_env) == b"client-B", "explicit client copy B")
            if paste(server_env, "primary") == b"highlight":
                raise RuntimeError("highlight escaped its X11 display")
            copy(client_env, b"background-again", "inactive-after-return")
            require_unchanged(server_env, b"client-B", "background copy after return displaced B")
            report["checks"].append("foreground copies follow focus, highlights and background owners stay local")

            # Exercise the other direction and a late, lower-priority local owner.
            cross(True)
            copy(client_env, b"foreground-B2", "b2")
            copy(server_env, b"old-background", "background-source")
            require_unchanged(client_env, b"foreground-B2", "inactive server displaced active copy")
            cross(False)
            wait_for(lambda: paste(server_env) == b"foreground-B2", "active B2 wins on return")

            def file_ready(env, source, expected):
                value = paste(env, target="text/uri-list")
                if not value:
                    return False
                paths = [Path(unquote(urlparse(line).path)).resolve()
                         for line in value.decode().splitlines() if line]
                return (len(paths) == 1 and root in paths[0].parents and paths[0] != source and
                        paths[0].name == source.name and paths[0].is_file() and
                        paths[0].read_bytes() == expected)

            # Leave immediately, including when the native provider is still
            # preparing its snapshot. Above the in-memory limit the reverse
            # direction must run the server's asynchronous disk commit timer.
            for forward in (True, False):
                sender, receiver = (server_env, client_env) if forward else (client_env, server_env)
                label = "outgoing" if forward else "return"
                fixture = root / f"选择 #{label}.txt"
                payload = os.urandom(args.file_mib * 1024 * 1024) if args.file_mib else (
                    label + " 中文 🧑‍💻\n").encode()
                fixture.write_bytes(payload)
                copy(sender, (fixture.as_uri() + "\r\n").encode(), label, target="text/uri-list")
                cross(forward)
                wait_for(lambda: file_ready(receiver, fixture, payload),
                         "focused file transfer " + label, timeout=25)
                report[label + "_file_bytes"] = len(payload)
                report["checks"].append(label + " file preserved its name and exact contents")

            copy(server_env, b"after-file", "after-file")
            cross(True)
            wait_for(lambda: paste(client_env) == b"after-file", "text after file transfer")
            cross(False)

            for i in range(args.cycles):
                suffix = ("中文 👋\tcode\n" * 30000 if i % 5 == 4 else "") + "  "
                a = ("A-" + str(i) + suffix).encode()
                b = ("B-" + str(i) + suffix).encode()
                copy(server_env, a, "out-" + str(i))
                cross(True)
                wait_for(lambda: paste(client_env) == a, "new server clipboard", 3)
                copy(client_env, b, "return-" + str(i))
                cross(False)
                wait_for(lambda: paste(server_env) == b, "new client clipboard", 3)
                report["cycles_completed"] = i + 1
            if "snapshot was rejected" in logs("client") or "missequenced" in logs("server"):
                raise RuntimeError("clipboard conflict during rapid handoffs")
            report["checks"].append("alternating large and short copies followed handoffs without rejection")
            report["ok"] = True
            return 0
        token = "weave-isolated-clipboard-" + root.name
        clipboard = start(["xclip", "-selection", "clipboard", "-in", "-quiet"], "clipboard-owner", server_env,
                          stdin=subprocess.PIPE)
        clipboard.stdin.write(token.encode())
        clipboard.stdin.close()
        run(["xdotool", "mousemove", "400", "300"], server_env)
        run(["xdotool", "mousemove_relative", "--", "450", "0"], server_env)
        wait_for(lambda: 'switch from "smoke-server" to "smoke-client"' in logs("server"), "cross-screen movement")
        report["checks"].append("mouse entered client")
        initial_pointer = pointer(client_env)
        run(["xdotool", "mousemove_relative", "--", "40", "0"], server_env)
        wait_for(lambda: pointer(client_env) != initial_pointer, "client X pointer moved")
        report["client_pointer_before"] = initial_pointer
        report["client_pointer_after"] = pointer(client_env)
        report["checks"].append("client X pointer changed from injected server motion")
        if args.motion_burst:
            before = pointer(client_env)
            begin = time.time_ns()
            # This is our child on a private Xvfb display, never a live desktop.
            os.kill(client.pid, signal.SIGSTOP)
            try:
                for _ in range(14):
                    run(["xdotool", "mousemove_relative", "--", "3", "0"], server_env)
                    time.sleep(0.005)
                time.sleep(0.02)
            finally:
                os.kill(client.pid, signal.SIGCONT)
            expected = [before[0] + 42, before[1]]
            wait_for(lambda: pointer(client_env) == expected, "latest queued pointer position")
            burst_window = (begin, time.time_ns(), client.pid)
            report["burst_pointer_expected"] = expected
            report["burst_pointer_actual"] = pointer(client_env)

        def clipboard_matches():
            try:
                received = subprocess.run(["xclip", "-selection", "clipboard", "-out"],
                                          env=client_env, capture_output=True, timeout=1)
                return received.returncode == 0 and received.stdout.decode() == token
            except subprocess.TimeoutExpired:
                return False
        wait_for(clipboard_matches, "exact clipboard publication")
        report["checks"].append("exact text clipboard propagated")
        if args.extended_clipboard:
            # Only the private Xvfb displays created in this run own these selections.
            def set_text(env, value, label):
                owner = start(["xclip", "-selection", "clipboard", "-in", "-quiet"],
                              label, env, stdin=subprocess.PIPE)
                owner.stdin.write(value.encode("utf-8"))
                owner.stdin.close()
            def matches_text(env, value):
                try:
                    data = subprocess.run(["xclip", "-selection", "clipboard", "-out"],
                                          env=env, capture_output=True, timeout=1)
                    return data.returncode == 0 and data.stdout == value.encode("utf-8")
                except subprocess.TimeoutExpired:
                    return False
            code = '  def show():\n\tprint("中文 🧑‍💻")\n\n' + 'x' * 4096 + '  \n'
            for n in (1,2):
                value = code + str(n) + '\n  '
                set_text(server_env, value, "multi-text-"+str(n))
                wait_for(lambda: matches_text(client_env, value), "Unicode code with common prefix")
            report["checks"].append("common-prefix edits, indentation, Unicode and final spaces preserved")
            def offered(env):
                return set(run(["xclip", "-selection", "clipboard", "-target", "TARGETS", "-out"],
                               env).stdout.decode().splitlines())
            extras = {"text/html", "application/x-moz-nativehtml", "image/png",
                      "text/uri-list", "x-special/gnome-copied-files"}
            unexpected = offered(client_env) & extras
            if unexpected:
                raise RuntimeError("Plain text gained unrequested formats: " + str(sorted(unexpected)))
            literal_file = root / "this-is-plain-text.txt"
            literal_file.write_text("never export this file from a plain-text copy", encoding="utf-8")
            literal = literal_file.as_uri()
            set_text(server_env, literal, "literal-uri-text")
            wait_for(lambda: matches_text(client_env, literal), "literal file URI remains plain text")
            if offered(client_env) & extras or "cached local file clipboard" in logs("server"):
                raise RuntimeError("Literal file URI became a file selection")
            report["checks"].append("plain text including a literal file URI did not acquire HTML or file targets")
            if ("preserving unsent local clipboard" in logs("client") or
                    "clipboard 0 snapshot was rejected" in logs("client") or
                    'ignored screen "smoke-client" grab of clipboard 0' in logs("server")):
                raise RuntimeError("Pre-session client clipboard raced the initial server copy")
            report["checks"].append("pre-session client clipboard did not race the initial server copy")
            rich = "<strong>中文 👋</strong><br>  αβ".encode("utf-8")
            rich_owner = start(["xclip", "-selection", "clipboard", "-target", "text/html", "-in", "-quiet"],
                               "rich-owner", server_env, stdin=subprocess.PIPE)
            rich_owner.stdin.write(rich)
            rich_owner.stdin.close()
            def matches_html():
                result = subprocess.run(["xclip", "-selection", "clipboard", "-target", "text/html", "-out"],
                                        env=client_env, capture_output=True, timeout=1)
                return result.returncode == 0 and result.stdout == rich
            wait_for(matches_html, "explicitly offered UTF-8 HTML")
            report["checks"].append("explicitly offered UTF-8 HTML preserved")
            long_code = ("   中文 🧑‍💻\tline\n" * 14000) + "  end  "
            set_text(server_env, long_code, "incremental-text")
            wait_for(lambda: matches_text(client_env, long_code), "incremental UTF-8 clipboard")
            report["incremental_text_bytes"] = len(long_code.encode("utf-8"))
            report["checks"].append("long text preserved through X11 incremental transfer")
            reverse = '"回传 🐈"\n\tαβ\n'
            set_text(client_env, reverse, "reverse-text")
            run(["xdotool", "mousemove_relative", "--", "-900", "0"], server_env)
            wait_for(lambda: matches_text(server_env, reverse), "reverse Unicode clipboard")
            report["checks"].append("reverse Unicode clipboard propagated")
            run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-server" to "smoke-client"') >= 2,
                     "return to client after reverse copy")
        fixture = Image.new("RGB", (64, 48))
        fixture.putdata([((x * 17) % 256, (y * 29) % 256, ((x + y) * 11) % 256)
                         for y in range(48) for x in range(64)])
        encoded = io.BytesIO()
        fixture.save(encoded, format="PNG")
        image_owner = start(["xclip", "-selection", "clipboard", "-target", "image/png", "-in", "-quiet"],
                            "image-owner", server_env, stdin=subprocess.PIPE)
        image_owner.stdin.write(encoded.getvalue())
        image_owner.stdin.close()
        def image_matches():
            try:
                received = subprocess.run(["xclip", "-selection", "clipboard", "-target", "image/png", "-out"],
                                          env=client_env, capture_output=True, timeout=1)
                if received.returncode:
                    return False
                actual = Image.open(io.BytesIO(received.stdout)).convert("RGB")
                return actual.size == fixture.size and actual.tobytes() == fixture.tobytes()
            except (subprocess.TimeoutExpired, OSError):
                return False
        wait_for(image_matches, "PNG clipboard decoded pixel equality")
        report["checks"].append("PNG clipboard decoded pixels exactly equal")
        source = root / "synthetic-transfer.txt"
        content = ("isolated weave file payload\n" * 4096).encode()
        if args.file_mib:
            size = args.file_mib * 1024 * 1024
            content = (content * ((size + len(content) - 1) // len(content)))[:size]
        report["file_bytes"] = len(content)
        report["file_sha256"] = hashlib.sha256(content).hexdigest()
        source.write_bytes(content)
        selected = [source]
        if args.extended_clipboard:
            empty = root / "空白 #100%.txt"
            empty.write_bytes(b"")
            folder = root / "资料 & 报告"
            folder.mkdir()
            (folder / "笔记 🐈.md").write_text("精确传输", encoding="utf-8")
            selected += [empty, folder]
        file_owner = start(["xclip", "-selection", "clipboard", "-target", "text/uri-list", "-in", "-quiet"],
                           "file-owner", server_env, stdin=subprocess.PIPE)
        file_owner.stdin.write("".join(p.as_uri() + "\r\n" for p in selected).encode())
        file_owner.stdin.close()
        wait_for(lambda: "cached local file clipboard" in logs("server"), "file clipboard captured")
        run(["xdotool", "mousemove_relative", "--", "-900", "0"], server_env)
        wait_for(lambda: logs("server").count('switch from "smoke-client" to "smoke-server"') >=
                 (2 if args.extended_clipboard else 1), "return before file paste")
        run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
        wait_for(lambda: logs("server").count('switch from "smoke-server" to "smoke-client"') >=
                 (3 if args.extended_clipboard else 2), "reenter for file paste")
        def file_matches():
            try:
                result = subprocess.run(["xclip", "-selection", "clipboard", "-target", "text/uri-list", "-out"],
                                        env=client_env, capture_output=True, timeout=1)
                lines = result.stdout.decode().splitlines()
                if args.extended_clipboard:
                    destinations = [Path(unquote(urlparse(line).path)).resolve() for line in lines if line]
                    if len(destinations) != len(selected) or any(
                            root not in p.parents or p in selected for p in destinations):
                        return False
                    by_name = {p.name:p for p in destinations}
                    if set(by_name) != {p.name for p in selected} or by_name[empty.name].read_bytes() != b"":
                        return False
                    if (by_name[folder.name] / "笔记 🐈.md").read_text(encoding="utf-8") != "精确传输":
                        return False
                    report["selected_roots_verified"] = len(destinations)
                for line in lines:
                    parsed = urlparse(line)
                    if parsed.scheme != "file":
                        continue
                    destination = Path(unquote(parsed.path)).resolve()
                    if destination == source or root not in destination.parents:
                        continue
                    if destination.is_file() and destination.read_bytes() == content:
                        report["file_materialized_relative_path"] = str(destination.relative_to(root))
                        report["materialized_file_sha256"] = hashlib.sha256(destination.read_bytes()).hexdigest()
                        return True
                return False
            except (subprocess.TimeoutExpired, OSError, UnicodeError):
                return False
        wait_for(file_matches, "file URI materialization and content integrity", timeout=20)
        report["checks"].append("file clipboard materialized distinct temporary file with exact contents")
        if args.extended_clipboard:
            # Two actual PNGs, not the first file's pixels standing in for
            # the whole selection. Verify both original names and file bytes.
            photos = [root / "照片 甲.png", root / "第二张 #2.png"]
            photos[0].write_bytes(encoded.getvalue())
            Image.new("RGB", (8, 10), (50, 70, 100)).save(photos[1])
            count = logs("server").count("cached local file clipboard")
            owner = start(["xclip", "-selection", "clipboard", "-target", "text/uri-list",
                           "-in", "-quiet"], "photo-batch", server_env, stdin=subprocess.PIPE)
            owner.stdin.write("".join(p.as_uri() + "\r\n" for p in photos).encode())
            owner.stdin.close()
            wait_for(lambda: logs("server").count("cached local file clipboard") > count,
                     "multiple photos recognized as files")
            before = logs("server").count('switch from "smoke-client" to "smoke-server"')
            run(["xdotool", "mousemove_relative", "--", "-900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-client" to "smoke-server"') > before,
                     "return before multiple images")
            run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
            def photo_batch():
                try:
                    result = subprocess.run(["xclip","-selection","clipboard","-target","text/uri-list","-out"],
                                            env=client_env,capture_output=True,timeout=1)
                    files = [Path(unquote(urlparse(line).path)).resolve()
                             for line in result.stdout.decode().splitlines() if line]
                    return len(files) == 2 and all(root in f.parents and f not in photos for f in files) and (
                        {f.name:f.read_bytes() for f in files} == {f.name:f.read_bytes() for f in photos})
                except (subprocess.TimeoutExpired, OSError, UnicodeError):
                    return False
            wait_for(photo_batch, "two image files preserved", timeout=15)
            report["checks"].append("two distinct PNG files preserved with original Unicode names and bytes")
        # Stress input independently after validating the large-file data path.
        text_owner = start(["xclip", "-selection", "clipboard", "-in", "-quiet"],
                           "restored-text-owner", server_env, stdin=subprocess.PIPE)
        text_owner.stdin.write(token.encode())
        text_owner.stdin.close()
        wait_for(clipboard_matches, "text clipboard restored before input stress")
        if args.clipboard_policy:
            original_config = config.read_text()
            def reload_config(contents):
                before = logs("server").count("reloaded configuration")
                config.write_text(contents)
                os.kill(server.pid, signal.SIGHUP)
                wait_for(lambda: logs("server").count("reloaded configuration") > before,
                         "isolated policy reload")
            def own_text(env, value, label):
                owner = start(["xclip", "-selection", "clipboard", "-in", "-quiet"],
                              label, env, stdin=subprocess.PIPE)
                owner.stdin.write(value.encode()); owner.stdin.close()
            def read_text(env):
                return run(["xclip", "-selection", "clipboard", "-out"], env).stdout.decode()
            disabled_before = logs("client").count("clipboard sharing is disabled")
            reload_config(original_config.replace(" smoke-client:\n", " smoke-client:\n  clipboardSharing = false\n", 1)
                          + "section: options\n clipboardSharing = true\nend\n")
            wait_for(lambda: logs("client").count("clipboard sharing is disabled") > disabled_before,
                     "client received effective disabled policy")
            # Only this isolated child is restarted. A fresh bulk attachment
            # used to bypass routing policy and retry an initial empty snapshot.
            os.kill(client.pid, signal.SIGTERM); client.wait(timeout=3)
            client = start(client_command, "client", client_env)
            wait_for(lambda: "connected to server" in logs("client") and
                     "clipboard sharing is disabled" in logs("client"),
                     "excluded client reconnected with policy")
            entered = logs("server").count('switch from "smoke-server" to "smoke-client"')
            run(["xdotool", "mousemove", "400", "300"], server_env)
            run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-server" to "smoke-client"') > entered,
                     "entry into reconnected excluded client")
            server_only, client_only = token + "-server-only", token + "-client-only"
            own_text(client_env, client_only, "excluded-client-copy")
            own_text(server_env, server_only, "server-policy-copy")
            time.sleep(1.5)
            if read_text(client_env) != client_only or read_text(server_env) != server_only:
                raise RuntimeError("Excluded device clipboard was overwritten")
            if "snapshot was rejected" in logs("client") or "snapshot was queued for publication" in logs("client"):
                raise RuntimeError("Clipboard retry bypassed excluded-device policy after reconnect")
            report["checks"].append("excluded client reconnect produced no clipboard publication or rejection")
            before = pointer(client_env)
            run(["xdotool", "mousemove_relative", "--", "25", "0"], server_env)
            wait_for(lambda: pointer(client_env) != before, "input still delivered to clipboard-excluded client")
            returned = logs("server").count('switch from "smoke-client" to "smoke-server"')
            run(["xdotool", "mousemove_relative", "--", "-900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-client" to "smoke-server"') > returned,
                     "return from excluded client")
            time.sleep(1.2)
            if read_text(server_env) != server_only:
                raise RuntimeError("Excluded client clipboard leaked on return")
            report["checks"].append("device opt-out blocked both clipboard directions; pointer and return still worked")
            reload_config(original_config)
            token += "-reenabled"
            own_text(server_env, token, "reenabled-server-copy")
            entered = logs("server").count('switch from "smoke-server" to "smoke-client"')
            run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-server" to "smoke-client"') > entered,
                     "entry after clipboard opt-in")
            wait_for(clipboard_matches, "clipboard policy opt-in restored exact text")
            report["checks"].append("clipboard opt-in restored on the existing connection")
        inward_before = logs("server").count('switch from "smoke-client" to "smoke-server"')
        outward_before = logs("server").count('switch from "smoke-server" to "smoke-client"')
        run(["xdotool", "mousemove_relative", "--", "-900", "0"], server_env)
        wait_for(lambda: logs("server").count('switch from "smoke-client" to "smoke-server"') > inward_before, "mouse return across edge")
        report["checks"].append("mouse returned across left edge")
        run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
        wait_for(lambda: logs("server").count('switch from "smoke-server" to "smoke-client"') > outward_before,
                 "second client entry")
        x11 = ctypes.CDLL(ctypes.util.find_library("X11"))
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XQueryKeymap.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
        def keys_pressed(env):
            display = x11.XOpenDisplay(env["DISPLAY"].encode())
            if not display:
                raise RuntimeError("Cannot inspect isolated keymap")
            try:
                keymap = ctypes.create_string_buffer(32)
                x11.XQueryKeymap(display, keymap)
                report.setdefault("pressed_keycodes", {})[env["DISPLAY"]] = [
                    byte * 8 + bit for byte, value in enumerate(keymap.raw)
                    for bit in range(8) if value & (1 << bit)]
                return any(keymap.raw)
            finally:
                x11.XCloseDisplay(display)
        run(["xdotool", "keydown", "ctrl", "shift"], server_env)
        wait_for(lambda: keys_pressed(client_env), "held modifiers reached client")
        run(["xdotool", "key", "ctrl+alt+shift+F12"], server_env)
        wait_for(lambda: "emergency return to primary" in logs("server"), "emergency return")
        report["checks"].append("Ctrl+Alt+Shift+F12 returned primary")
        run(["xdotool", "keyup", "ctrl", "shift", "alt", "F12"], server_env)
        def all_keys_released():
            client_pressed = keys_pressed(client_env)
            server_pressed = keys_pressed(server_env)
            return not client_pressed and not server_pressed
        wait_for(all_keys_released, "all held keys released")
        report["checks"].append("held modifiers released on both X displays after emergency return")
        stress_started = time.monotonic()
        for cycle in range(args.cycles):
            outward = logs("server").count('switch from "smoke-server" to "smoke-client"')
            inward = logs("server").count('switch from "smoke-client" to "smoke-server"')
            run(["xdotool", "mousemove_relative", "--", "900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-server" to "smoke-client"') > outward,
                     "stress outward crossing")
            run(["xdotool", "mousemove_relative", "--", "-900", "0"], server_env)
            wait_for(lambda: logs("server").count('switch from "smoke-client" to "smoke-server"') > inward,
                     "stress inward crossing")
            report["cycles_completed"] = cycle + 1
            if (cycle + 1) % 100 == 0:
                print(f"Completed {cycle + 1}/{args.cycles} isolated crossing cycles", flush=True)
        report["checks"].append("repeated crossing and return cycles completed")
        report["stress_seconds"] = round(time.monotonic() - stress_started, 3)
        if any(process.poll() is not None for process in [processes[0], processes[1], server, client]):
            raise RuntimeError("Core/display process exited prematurely")
        report["ok"] = True
    except Exception as error:
        report["error"] = str(error)
    finally:
        for process in reversed(processes):
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGTERM)
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
        for stream in streams:
            stream.close()
        if burst_window is not None:
            try:
                begin, end, pid = burst_window
                with (root / f"motion-trace.{pid}.csv").open() as trace:
                    rows = [row for row in csv.DictReader(trace)
                            if begin <= int(row["wall_ns"]) <= end]
                received = sum(row["stage"] == "R" for row in rows)
                posted = sum(row["stage"] == "P" for row in rows)
                report["burst_received_positions"] = received
                report["burst_native_posts"] = posted
                if received < 8 or not 0 < posted < received:
                    raise RuntimeError(f"hover backlog was not coalesced: received={received}, posts={posted}")
                report["checks"].append("queued hover positions coalesced with exact final X pointer")
            except Exception as error:
                report["ok"] = False
                report["error"] = str(error)
        # The ephemeral certificate keys are not useful artifacts.
        for name in ("server-profile", "client-profile"):
            if (root / name).exists():
                shutil.rmtree(root / name)
        (root / "result.json").write_text(json.dumps(report, indent=2) + "\n")
        print(json.dumps(report, indent=2))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
