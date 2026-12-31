#!/usr/bin/env python3
"""Host-side QEMU/QMP driver for GUI verification.

Standard library only.  Launches QEMU in the repository root, talks QMP over a
Unix socket, waits on serial-log markers, captures native PPM screendumps, and
runs simple input scripts.
"""

import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import time

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
QEMU = os.environ.get("QEMU", "qemu-system-x86_64")


def die(msg):
    print(f"[qmp] FAIL: {msg}", file=sys.stderr)
    sys.exit(1)


class QMP:
    def __init__(self, socket_path, timeout=15.0):
        deadline = time.time() + timeout
        self.sock = None
        last = None
        while time.time() < deadline:
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.settimeout(timeout)
                s.connect(socket_path)
                self.sock = s
                break
            except OSError as exc:
                last = exc
                time.sleep(0.1)
        if self.sock is None:
            raise RuntimeError(f"cannot connect QMP socket: {last}")
        self.file = self.sock.makefile("rwb")
        greeting = self._recv()
        if "QMP" not in greeting:
            raise RuntimeError(f"bad QMP greeting: {greeting!r}")
        self.command("qmp_capabilities")

    def _recv(self):
        line = self.file.readline()
        if not line:
            raise RuntimeError("QMP connection closed")
        return json.loads(line.decode("utf-8"))

    def command(self, execute, arguments=None):
        msg = {"execute": execute, "id": execute}
        if arguments is not None:
            msg["arguments"] = arguments
        self.file.write((json.dumps(msg) + "\n").encode("utf-8"))
        self.file.flush()
        while True:
            reply = self._recv()
            if "event" in reply:
                continue
            if reply.get("id") == execute:
                if "error" in reply:
                    raise RuntimeError(f"QMP {execute}: {reply['error']}")
                return reply.get("return")

    def close(self):
        try:
            self.file.close()
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


class SerialLog:
    def __init__(self, path):
        self.path = path
        self.pos = 0
        self.text = ""

    def poll(self):
        try:
            with open(self.path, "rb") as f:
                f.seek(self.pos)
                data = f.read()
                self.pos += len(data)
            if data:
                self.text += data.decode("latin-1", errors="replace")
        except FileNotFoundError:
            pass
        return self.text

    def wait_for(self, needle, timeout, proc=None):
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.poll()
            if needle in self.text:
                return True
            if proc is not None and proc.poll() is not None:
                self.poll()
                if needle in self.text:
                    return True
                return False
            time.sleep(0.05)
        self.poll()
        return needle in self.text

    def wait_quiet(self, ms):
        deadline = time.time() + ms / 1000.0
        while time.time() < deadline:
            self.poll()
            time.sleep(0.02)
        self.poll()


def parse_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    tokens = []
    i = 0
    n = len(data)
    while len(tokens) < 4:
        while i < n and data[i] in b" \t\r\n":
            i += 1
        if i < n and data[i] == ord("#"):
            while i < n and data[i] not in b"\r\n":
                i += 1
            continue
        start = i
        while i < n and data[i] not in b" \t\r\n":
            i += 1
        if start == i:
            raise ValueError("truncated PPM header")
        tokens.append(data[start:i])
    if tokens[0] != b"P6":
        raise ValueError(f"unsupported PPM magic {tokens[0]!r}")
    width = int(tokens[1])
    height = int(tokens[2])
    maxval = int(tokens[3])
    if maxval != 255:
        raise ValueError(f"unsupported PPM maxval {maxval}")
    i += 1
    pixels = data[i:]
    if len(pixels) < width * height * 3:
        raise ValueError("truncated PPM pixel data")
    return width, height, pixels


def ppm_pixel(pixels, width, x, y):
    off = (y * width + x) * 3
    return pixels[off], pixels[off + 1], pixels[off + 2]


def screenshot(qmp, path):
    os.makedirs(os.path.dirname(os.path.abspath(path)) or ".", exist_ok=True)
    if os.path.exists(path):
        os.remove(path)
    qmp.command("screendump", {"filename": os.path.abspath(path)})
    if not os.path.exists(path):
        raise RuntimeError(f"screendump did not create {path}")


def wait_file(path, timeout):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(path):
            return True
        time.sleep(0.05)
    return os.path.exists(path)


def find_ovmf():
    pairs = [
        ("/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/OVMF/OVMF_VARS_4M.fd"),
        ("/usr/share/OVMF/OVMF_CODE.fd", "/usr/share/OVMF/OVMF_VARS.fd"),
        ("/usr/share/edk2/ovmf/OVMF_CODE.fd", "/usr/share/edk2/ovmf/OVMF_VARS.fd"),
    ]
    for code, var in pairs:
        if os.path.exists(code) and os.path.exists(var):
            os.makedirs(os.path.join(REPO, "build"), exist_ok=True)
            vars_copy = os.path.join(REPO, "build", "gui-ovmf-vars.fd")
            shutil.copyfile(var, vars_copy)
            return code, vars_copy
    single = "/usr/share/ovmf/OVMF.fd"
    if os.path.exists(single):
        return single, None
    return None, None


def qemu_args(boot, serial_path, socket_path):
    args = [
        QEMU,
        "-display", "none",
        "-monitor", "none",
        "-qmp", f"unix:{socket_path},server=on,wait=off",
        "-serial", f"file:{serial_path}",
    ]
    if boot == "uefi":
        code, vars_copy = find_ovmf()
        if code is None:
            raise RuntimeError("OVMF firmware not found")
        if vars_copy is not None:
            args += [
                "-m", "1024",
                "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
                "-drive", f"if=pflash,format=raw,file={vars_copy}",
                "-cdrom", os.path.join(REPO, "autismos.iso"),
                "-boot", "d",
            ]
        else:
            args += ["-m", "1024", "-bios", code,
                     "-cdrom", os.path.join(REPO, "autismos.iso"), "-boot", "d"]
        return args
    args += [
        "-m", "1024",
        "-cdrom", os.path.join(REPO, "autismos.iso"),
        "-boot", "d",
        "-vga", "std",
        "-global", "VGA.vgamem_mb=64",
    ]
    if boot == "xhci":
        args += [
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-kbd,bus=xhci.0",
            "-device", "usb-mouse,bus=xhci.0",
        ]
    elif boot == "fat":
        image = os.environ.get("FAT_IMAGE", os.path.join(REPO, "build", "fat32.img"))
        if not os.path.exists(image):
            raise RuntimeError(f"FAT fixture image missing: {image}")
        args += ["-hda", image]
    elif boot != "bios":
        raise RuntimeError(f"unknown boot scenario {boot}")
    return args


def send_events(qmp, events):
    qmp.command("input-send-event", {"events": events})


def send_move(qmp, dx, dy):
    events = []
    if dx:
        events.append({"type": "rel", "data": {"axis": "x", "value": int(dx)}})
    if dy:
        events.append({"type": "rel", "data": {"axis": "y", "value": int(dy)}})
    if events:
        send_events(qmp, events)


def send_button(qmp, button, down):
    send_events(qmp, [{"type": "btn",
                       "data": {"down": bool(down), "button": button}}])


def send_key(qmp, qcode, down):
    send_events(qmp, [{"type": "key",
                       "data": {"down": bool(down),
                                "key": {"type": "qcode", "data": qcode}}}])


def run_script(qmp, serial, proc, script_path, out_dir, timeout):
    with open(script_path, "r", encoding="utf-8") as f:
        lines = f.readlines()
    shots = {}
    for lineno, raw in enumerate(lines, 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        cmd = parts[0]
        try:
            if cmd == "wait":
                needle = " ".join(parts[1:])
                if not needle:
                    raise RuntimeError("wait needs text")
                if not serial.wait_for(needle, timeout, proc):
                    raise RuntimeError(f"timeout waiting for marker: {needle}")
            elif cmd == "expect":
                needle = " ".join(parts[1:])
                serial.poll()
                if needle not in serial.text:
                    raise RuntimeError(f"missing serial text: {needle}")
            elif cmd == "expect-count":
                if len(parts) < 3:
                    raise RuntimeError("expect-count needs a count and text")
                want = int(parts[1])
                needle = " ".join(parts[2:])
                serial.poll()
                got = serial.text.count(needle)
                if got != want:
                    raise RuntimeError(
                        f"expected {want} occurrences of {needle!r}, got {got}")
            elif cmd == "expect-clean":
                serial.poll()
                bad = ["KERNEL PANIC", "PAGE FAULT", "kheap: corruption",
                       "kheap: out of memory", "kheap: bad magic",
                       "kheap: double free"]
                for b in bad:
                    if b in serial.text:
                        raise RuntimeError(f"serial contains fatal marker: {b}")
            elif cmd == "shot":
                name = parts[1]
                if not name.lower().endswith(".ppm"):
                    name += ".ppm"
                path = name if os.path.isabs(name) else os.path.join(out_dir, name)
                screenshot(qmp, path)
                shots[os.path.basename(name)] = path
                print(f"[qmp] shot {path}")
            elif cmd == "move":
                send_move(qmp, int(parts[1]), int(parts[2]))
            elif cmd == "move-steps":
                dx, dy = int(parts[1]), int(parts[2])
                steps = int(parts[3]) if len(parts) > 3 else 8
                for _ in range(steps):
                    send_move(qmp, dx // steps, dy // steps)
                    time.sleep(0.03)
            elif cmd == "click":
                button = parts[1] if len(parts) > 1 else "left"
                send_button(qmp, button, True)
                time.sleep(0.06)
                send_button(qmp, button, False)
                time.sleep(0.08)
            elif cmd == "doubleclick":
                button = parts[1] if len(parts) > 1 else "left"
                send_button(qmp, button, True)
                time.sleep(0.05)
                send_button(qmp, button, False)
                time.sleep(0.12)
                send_button(qmp, button, True)
                time.sleep(0.05)
                send_button(qmp, button, False)
                time.sleep(0.08)
            elif cmd == "drag":
                button = parts[1]
                dx, dy = int(parts[2]), int(parts[3])
                steps = int(parts[4]) if len(parts) > 4 else 8
                step_delay = float(parts[5]) if len(parts) > 5 else 0.03
                send_button(qmp, button, True)
                time.sleep(0.08)
                for _ in range(steps):
                    send_move(qmp, dx // steps, dy // steps)
                    time.sleep(step_delay)
                time.sleep(0.05)
                send_button(qmp, button, False)
                time.sleep(0.08)
            elif cmd == "key":
                for qcode in parts[1:]:
                    send_key(qmp, qcode, True)
                    time.sleep(0.05)
                    send_key(qmp, qcode, False)
                    time.sleep(0.05)
            elif cmd == "wheel":
                value = int(parts[1])
                button = "wheel-up" if value > 0 else "wheel-down"
                for _ in range(abs(value)):
                    send_button(qmp, button, True)
                    time.sleep(0.05)
                    send_button(qmp, button, False)
                    time.sleep(0.05)
            elif cmd == "sleep":
                serial.wait_quiet(int(parts[1]))
            elif cmd == "assert-pixel":
                name, xs, ys, hexrgb = parts[1], int(parts[2]), int(parts[3]), parts[4]
                tol = int(parts[5]) if len(parts) > 5 else 0
                path = shots.get(os.path.basename(name))
                if not path and os.path.exists(name):
                    path = name
                if not path:
                    raise RuntimeError(f"assert-pixel: no screenshot named {name}")
                w, h, px = parse_ppm(path)
                if xs < 0 or ys < 0 or xs >= w or ys >= h:
                    raise RuntimeError(f"assert-pixel out of bounds {xs},{ys} {w}x{h}")
                got = ppm_pixel(px, w, xs, ys)
                want = (int(hexrgb[0:2], 16), int(hexrgb[2:4], 16),
                        int(hexrgb[4:6], 16))
                if any(abs(got[i] - want[i]) > tol for i in range(3)):
                    raise RuntimeError(f"assert-pixel {xs},{ys}: got {got}, want {want} tol={tol}")
            elif cmd == "assert-nonuniform":
                name = parts[1]
                x, y, w, h = int(parts[2]), int(parts[3]), int(parts[4]), int(parts[5])
                path = shots.get(os.path.basename(name))
                if not path and os.path.exists(name):
                    path = name
                if not path:
                    raise RuntimeError(f"assert-nonuniform: no screenshot named {name}")
                iw, ih, px = parse_ppm(path)
                if x < 0 or y < 0 or x + w > iw or y + h > ih or w <= 0 or h <= 0:
                    raise RuntimeError("assert-nonuniform out of bounds")
                first = ppm_pixel(px, iw, x, y)
                varied = False
                for yy in range(y, y + h):
                    for xx in range(x, x + w):
                        if ppm_pixel(px, iw, xx, yy) != first:
                            varied = True
                            break
                    if varied:
                        break
                if not varied:
                    raise RuntimeError(f"assert-nonuniform region {x},{y} {w}x{h} is uniform")
            elif cmd in ("assert-region-equal", "assert-region-differs"):
                if len(parts) not in (7, 8):
                    raise RuntimeError(f"{cmd} needs two shots and x y w h")
                name_a, name_b = parts[1], parts[2]
                x, y, w, h = (int(parts[3]), int(parts[4]),
                              int(parts[5]), int(parts[6]))
                # Allow a trailing tolerance value; default exact match.
                tol = int(parts[7]) if len(parts) > 7 else 0
                paths = []
                for name in (name_a, name_b):
                    path = shots.get(os.path.basename(name))
                    if not path and os.path.exists(name):
                        path = name
                    if not path:
                        raise RuntimeError(f"{cmd}: no screenshot named {name}")
                    paths.append(path)
                wa, ha, pxa = parse_ppm(paths[0])
                wb, hb, pxb = parse_ppm(paths[1])
                if (wa, ha) != (wb, hb):
                    raise RuntimeError(
                        f"{cmd}: screenshot sizes differ {wa}x{ha} vs {wb}x{hb}")
                if x < 0 or y < 0 or x + w > wa or y + h > ha or w <= 0 or h <= 0:
                    raise RuntimeError(f"{cmd} out of bounds")
                differ = False
                first_diff = None
                for yy in range(y, y + h):
                    for xx in range(x, x + w):
                        a = ppm_pixel(pxa, wa, xx, yy)
                        b = ppm_pixel(pxb, wa, xx, yy)
                        if any(abs(a[i] - b[i]) > tol for i in range(3)):
                            differ = True
                            first_diff = (xx, yy, a, b)
                            break
                    if differ:
                        break
                if cmd == "assert-region-equal" and differ:
                    xx, yy, a, b = first_diff
                    raise RuntimeError(
                        f"assert-region-equal {name_a} {name_b}: first diff "
                        f"at {xx},{yy} {b} != {a}")
                if cmd == "assert-region-differs" and not differ:
                    raise RuntimeError(
                        f"assert-region-differs {name_a} {name_b}: region "
                        f"{x},{y} {w}x{h} is identical")
            else:
                raise RuntimeError(f"unknown script command: {cmd}")
        except Exception as exc:
            raise RuntimeError(f"{script_path}:{lineno}: {exc}") from exc


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="sub", required=True)
    run = sub.add_parser("run")
    run.add_argument("--boot", choices=["bios", "xhci", "fat", "uefi"], default="bios")
    run.add_argument("--name", default="run")
    run.add_argument("--marker", default=None)
    run.add_argument("--shot", default=None)
    run.add_argument("--script", default=None)
    run.add_argument("--serial", default=None)
    run.add_argument("--out-dir", default=None)
    run.add_argument("--timeout", type=float, default=30.0)
    run.add_argument("--post-ms", type=int, default=300)
    run.add_argument("--no-clean-check", action="store_true")
    args = ap.parse_args()

    out_dir = args.out_dir or os.path.join(REPO, "build", "gui-tests", args.name)
    out_dir = os.path.abspath(out_dir)
    os.makedirs(out_dir, exist_ok=True)
    serial_path = os.path.abspath(args.serial or os.path.join(out_dir, "serial.log"))
    os.makedirs(os.path.dirname(serial_path), exist_ok=True)
    if os.path.exists(serial_path):
        os.remove(serial_path)
    socket_path = os.path.join(out_dir, "qmp.sock")
    # AF_UNIX sockets on /mnt/c are unreliable under WSL; keep the control
    # socket in the Linux temp directory.
    socket_path = f"/tmp/autismos-qmp-{os.getpid()}-{args.name[-24:]}.sock"
    socket_path = "".join(c if c.isalnum() or c in "-_/" else "_" for c in socket_path)
    if os.path.exists(socket_path):
        os.remove(socket_path)

    try:
        args_list = qemu_args(args.boot, serial_path, socket_path)
    except Exception as exc:
        die(str(exc))
    print(f"[qmp] boot={args.boot} out={out_dir}")
    proc = subprocess.Popen(args_list, cwd=REPO,
                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    qmp = None
    serial = SerialLog(serial_path)
    ok = False
    try:
        try:
            if not wait_file(socket_path, 3.0):
                try:
                    err = proc.stderr.read(2000).decode("utf-8", errors="replace")
                except Exception:
                    err = ""
                raise RuntimeError(f"QMP socket not created\nqemu stderr:\n{err}")
            qmp = QMP(socket_path, timeout=10.0)
        except Exception as exc:
            serial.wait_quiet(500)
            raise RuntimeError(f"{exc}\nserial tail:\n{serial.text[-2000:]}")
        if args.script:
            run_script(qmp, serial, proc, os.path.abspath(args.script),
                       out_dir, args.timeout)
        if args.marker:
            if not serial.wait_for(args.marker, args.timeout, proc):
                raise RuntimeError(
                    f"timeout waiting for marker: {args.marker}\n"
                    f"serial tail:\n{serial.text[-3000:]}")
        serial.wait_quiet(args.post_ms)
        if args.script:
            # Script markers/shots already ran; still honor --marker/--shot.
            pass
        if args.shot:
            shot_path = os.path.abspath(args.shot)
            screenshot(qmp, shot_path)
            print(f"[qmp] shot {shot_path}")
        else:
            shot_path = os.path.join(out_dir, "final.ppm")
            screenshot(qmp, shot_path)
            print(f"[qmp] shot {shot_path}")
        serial.poll()
        if not args.no_clean_check:
            for bad in ["KERNEL PANIC", "PAGE FAULT", "kheap: corruption",
                        "kheap: out of memory", "kheap: bad magic",
                        "kheap: double free"]:
                if bad in serial.text:
                    raise RuntimeError(f"serial contains fatal marker: {bad}")
        ok = True
        print(f"[qmp] PASS {args.name} serial={serial_path}")
    except Exception as exc:
        die(str(exc))
    finally:
        if qmp is not None:
            try:
                qmp.command("quit")
            except Exception:
                pass
            qmp.close()
        try:
            proc.wait(timeout=3)
        except Exception:
            proc.terminate()
            try:
                proc.wait(timeout=2)
            except Exception:
                proc.kill()
        try:
            if os.path.exists(socket_path):
                os.remove(socket_path)
        except Exception:
            pass
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
