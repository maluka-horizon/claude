#!/usr/bin/env python3
"""Automated QEMU test suite for Nordlys.

Boots the image in QEMU (reference configuration: q35, 4 vCPUs, 4 GiB RAM),
runs the guest test programs and an interactive shell session over the serial
console, and writes machine-readable results to build/test-results/.

Suites:
  guest      boot (BIOS) with "nordlys.test": runs /system/tests/runner inside
             Nordlys, which runs every t_* program and reports TEST lines
  uefi       boot the raw disk image (IMG) through OVMF (UEFI) and run a
             short guest test
  shell      boot to the login shell and drive it over the serial port

Nothing here decides a result on its own: every PASS comes from output the
guest produced (TEST lines, command output, markers).
"""
import argparse
import json
import os
import queue
import re
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUN_QEMU = os.path.join(ROOT, "tools", "run-qemu.sh")


class Qemu:
    """A QEMU instance with the guest serial port on a pipe."""

    def __init__(self, image, cmdline, uefi=False, smp=4, mem="4G", log_path=None):
        args = [RUN_QEMU, "--headless", "--serial", "stdio", "--smp", str(smp), "--mem", mem]
        if uefi:
            args.append("--uefi")
        if image.endswith(".img"):
            args += ["--img", image]
        else:
            args += ["--iso", image]
        if cmdline:
            args += ["--cmdline", cmdline]
        self.start = time.monotonic()
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, bufsize=0)
        self.lines = queue.Queue()
        self.output = []
        self.log = open(log_path, "w", encoding="utf-8", errors="replace") if log_path else None
        self.marks = {}
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        buf = b""
        while True:
            chunk = self.proc.stdout.read1(4096) if hasattr(self.proc.stdout, "read1") else self.proc.stdout.read(1)
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                self._line(line)
        if buf:
            self._line(buf)
        self.lines.put(None)

    def _line(self, raw):
        text = raw.decode("utf-8", errors="replace").replace("\r", "")
        text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)  # strip ANSI sequences
        now = time.monotonic() - self.start
        self.output.append((now, text))
        if self.log:
            self.log.write(text + "\n")
            self.log.flush()
        self.lines.put((now, text))

    def expect(self, pattern, timeout):
        """Waits for a line matching `pattern`; returns the match or None."""
        rx = re.compile(pattern)
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return None
            try:
                item = self.lines.get(timeout=left)
            except queue.Empty:
                return None
            if item is None:
                return None
            t, text = item
            m = rx.search(text)
            if m:
                self.marks[pattern] = t
                return m

    def send(self, text):
        try:
            self.proc.stdin.write(text.encode())
            self.proc.stdin.flush()
        except (BrokenPipeError, OSError):
            pass

    def wait_exit(self, timeout):
        try:
            return self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            return None

    def kill(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        if self.log:
            self.log.close()
            self.log = None

    def text(self):
        return "\n".join(t for _, t in self.output)


def result(name, ok, detail="", **extra):
    r = {"name": name, "status": "PASS" if ok else "FAIL", "detail": detail}
    r.update(extra)
    mark = "PASS" if ok else "FAIL"
    print(f"  [{mark}] {name}" + (f" — {detail}" if detail else ""), flush=True)
    return r


def panic_lines(q):
    out = q.text().splitlines()
    for i, line in enumerate(out):
        if "KERNEL PANIC" in line or "NORDLYS-PANIC" in line:
            return "\n".join(out[max(0, i - 12):i + 12])
    return ""


def show_tail(q, n=60):
    """Prints the last serial lines (for CI logs, where artifacts may be out of reach)."""
    lines = q.text().splitlines()[-n:]
    print(f"    ---- last {len(lines)} serial lines ----", flush=True)
    for line in lines:
        print("    | " + line, flush=True)
    print("    ----", flush=True)


def suite_guest(args, outdir, uefi=False, tests=None):
    name = "uefi" if uefi else "guest"
    cmdline = "nordlys.test" + (f"={tests}" if tests else "")
    image = args.img if uefi else args.image
    q = Qemu(image, cmdline, uefi=uefi, log_path=os.path.join(outdir, f"serial-{name}.log"))
    results = []
    metrics = {}
    try:
        boot = q.expect(r"NORDLYS-BOOT-OK|NORDLYS-PANIC", args.boot_timeout)
        if not boot or "PANIC" in boot.group(0):
            results.append(result(f"{name}/boot", False, "no NORDLYS-BOOT-OK", log=panic_lines(q)))
            show_tail(q)
            return results, metrics
        metrics["boot_ok_s"] = round(q.marks[r"NORDLYS-BOOT-OK|NORDLYS-PANIC"], 2)
        results.append(result(f"{name}/boot", True, f"kernel up after {metrics['boot_ok_s']} s (wall clock, incl. firmware)"))
        if q.expect(r"Nordlys init: system ready", 60):
            metrics["init_ready_s"] = round(q.marks[r"Nordlys init: system ready"], 2)
            results.append(result(f"{name}/init", True, f"init ready after {metrics['init_ready_s']} s"))
        else:
            results.append(result(f"{name}/init", False, "init did not start", log=panic_lines(q)))
            show_tail(q)
            return results, metrics
        seen = set()
        end = time.monotonic() + args.test_timeout
        while time.monotonic() < end:
            m = q.expect(r"^TEST (\S+) (PASS|FAIL) (.*) (\d+)ms$|^TESTS-SUMMARY|NORDLYS-PANIC|NORDLYS-TESTS-DONE",
                         end - time.monotonic())
            if not m:
                results.append(result(f"{name}/runner", False, "timed out waiting for test output"))
                break
            line = m.group(0)
            if line.startswith("TEST "):
                tname, status, detail, ms = m.group(1), m.group(2), m.group(3), int(m.group(4))
                seen.add(tname)
                results.append(result(f"{name}/{tname}", status == "PASS", detail, duration_ms=ms))
            elif "PANIC" in line:
                results.append(result(f"{name}/kernel", False, "kernel panic", log=panic_lines(q)))
                break
            elif line.startswith("NORDLYS-TESTS-DONE"):
                break
        text = q.text()
        checks = re.findall(r"^\s+(t_\w+): (\d+) checks passed, (\d+) failed", text, re.M)
        metrics["checks"] = {n: {"passed": int(p), "failed": int(f)} for n, p, f in checks}
        mt = re.search(r"INFO meminfo: MemTotal:\s+(\d+) kB", text)
        mf = re.search(r"INFO meminfo: MemFree:\s+(\d+) kB", text)
        if mt and mf:
            metrics["mem_used_after_tests_kib"] = int(mt.group(1)) - int(mf.group(1))
        up = re.search(r"INFO uptime: ([\d.]+)", text)
        if up:
            metrics["guest_uptime_s"] = float(up.group(1))
        failures = re.findall(r"not ok: .*", text)
        if failures:
            metrics["failed_checks"] = failures[:50]
            for f in failures[:30]:
                print(f"    {f}", flush=True)
        # The output of each failed test (including the kernel thread dump the
        # runner requests on a timeout), for CI logs without artifacts.
        lines = text.splitlines()
        shown = False
        for r in results:
            tname = r["name"].split("/", 1)[1]
            if r["status"] != "FAIL" or not tname.startswith("t_"):
                continue
            start = next((i for i, l in enumerate(lines) if l.strip() == f"RUN {tname}"), None)
            if start is None:
                continue
            stop = next((i for i in range(start + 1, len(lines)) if lines[i].startswith(f"TEST {tname} ")), len(lines))
            seg = lines[start:stop + 1]
            if len(seg) > 200:
                seg = seg[:100] + [f"... ({len(seg) - 200} lines left out) ..."] + seg[-100:]
            print(f"    ---- output of {tname} ----", flush=True)
            for line in seg:
                print("    | " + line, flush=True)
            print("    ----", flush=True)
            shown = True
        if any(r["status"] == "FAIL" for r in results) and not failures and not shown:
            show_tail(q)
        if q.wait_exit(30) is None:
            results.append(result(f"{name}/poweroff", False, "machine did not power off"))
        else:
            results.append(result(f"{name}/poweroff", True, "ACPI power-off"))
    finally:
        q.kill()
    return results, metrics


SHELL_STEPS = [
    # (command, regex expected in the output, description)
    ("echo nordlys-$((6*7))", r"^nordlys-42$", "shell arithmetic and echo"),
    ("uname -s -m", r"^Nordlys x86_64$", "uname"),
    ("cat /etc/hostname", r"^nordlys$", "read a file"),
    ("echo data-123 > /tmp/f && cat /tmp/f && rm /tmp/f && ls /tmp/f 2>&1 | grep -c 'No such'",
     r"^1$", "write, read and delete a file"),
    ("mkdir -p /tmp/d/e && touch /tmp/d/e/x && find /tmp/d | wc -l", r"^3$", "directories and find"),
    ("seq 1 1000 | sort -rn | head -1", r"^1000$", "pipeline of three processes"),
    ("ls /bin | wc -l", r"^\s*\d{2,}$", "busybox applets installed"),
    ("grep -c ^processor /proc/cpuinfo", r"^4$", "/proc/cpuinfo sees 4 CPUs"),
    ("sleep 1 & wait $! && echo bg-done", r"^bg-done$", "background job and wait"),
    ("ps | grep -c ' -sh'", r"^[1-9]$", "ps lists processes"),
    ("free | awk '/Mem:/ {print ($3 < 524288) ? \"ok\" : \"high\"}'", r"^ok$", "idle memory use below 512 MiB"),
    ("cd /proc/self && pwd -P | grep -c '^/proc/[0-9]'", r"^1$", "/proc/self"),
    ("dd if=/dev/zero of=/tmp/big bs=1024 count=4096 2>/dev/null && wc -c < /tmp/big && rm /tmp/big",
     r"^4194304$", "4 MiB file through dd"),
    ("printf 'b\\na\\nc\\n' | sort | tr '\\n' ,", r"^a,b,c,", "sort and tr"),
]


def suite_shell(args, outdir):
    q = Qemu(args.image, "nodesktop", log_path=os.path.join(outdir, "serial-shell.log"))
    results = []
    metrics = {}
    try:
        if not q.expect(r"NORDLYS-BOOT-OK", args.boot_timeout):
            results.append(result("shell/boot", False, "no NORDLYS-BOOT-OK", log=panic_lines(q)))
            return results, metrics
        if not q.expect(r"Nordlys init: system ready", 60):
            results.append(result("shell/init", False, "init did not start", log=panic_lines(q)))
            show_tail(q)
            return results, metrics
        time.sleep(1.0)
        # Synchronise with the prompt using a unique marker.
        q.send("echo READY-$((1+1))\n")
        if not q.expect(r"^READY-2$", 30):
            results.append(result("shell/prompt", False, "no shell response"))
            return results, metrics
        results.append(result("shell/prompt", True, "login shell answers on the console"))
        for i, (cmd, rx, desc) in enumerate(SHELL_STEPS):
            marker = f"END-{i}-$((1000+{i}))"
            q.send(f"{cmd}; echo {marker}\n")
            # Collect lines until the marker (expanded form) shows up.
            want = re.compile(rx)
            got = []
            ok = False
            end = time.monotonic() + args.step_timeout
            while time.monotonic() < end:
                try:
                    item = q.lines.get(timeout=end - time.monotonic())
                except queue.Empty:
                    break
                if item is None:
                    break
                _, text = item
                if text.strip() == f"END-{i}-{1000 + i}":
                    break
                if cmd in text:
                    continue  # the echoed command line
                got.append(text)
                if want.search(text.strip()):
                    ok = True
            results.append(result(f"shell/{desc}", ok, "" if ok else f"output: {got[-5:]!r}"))
        # Orderly power-off through BusyBox poweroff -> init (SIGUSR2).
        q.send("poweroff\n")
        code = q.wait_exit(60)
        results.append(result("shell/poweroff", code is not None, "init shut the machine down" if code is not None
                               else "machine still running 60 s after poweroff"))
    finally:
        q.kill()
    return results, metrics


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--iso", dest="image", default=os.path.join(ROOT, "build", "nordlys.iso"))
    ap.add_argument("--img", default=os.path.join(ROOT, "build", "nordlys.img"),
                    help="raw disk image for the UEFI suite")
    ap.add_argument("--suite", action="append", choices=["guest", "uefi", "shell"],
                    help="suites to run (default: all)")
    ap.add_argument("--tests", default=None, help="comma-separated guest tests (default: all)")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "test-results"))
    ap.add_argument("--boot-timeout", type=float, default=120)
    ap.add_argument("--test-timeout", type=float, default=1800)
    ap.add_argument("--step-timeout", type=float, default=60)
    args = ap.parse_args()
    suites = args.suite or ["guest", "uefi", "shell"]
    os.makedirs(args.out, exist_ok=True)
    if not os.path.exists(args.image):
        print(f"image not found: {args.image} (run 'make iso')", file=sys.stderr)
        return 2

    accel = "kvm" if os.access("/dev/kvm", os.W_OK) else "tcg"
    report = {
        "image": os.path.relpath(args.image, ROOT),
        "image_bytes": os.path.getsize(args.image),
        "img_bytes": os.path.getsize(args.img) if os.path.exists(args.img) else None,
        "qemu": subprocess.run(["qemu-system-x86_64", "--version"], capture_output=True, text=True).stdout.splitlines()[0],
        "config": {"machine": "q35", "cpus": 4, "memory": "4G", "accel": accel},
        "suites": {},
        "started": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    }
    all_results = []
    for s in suites:
        print(f"== suite {s}", flush=True)
        t0 = time.monotonic()
        if s == "guest":
            res, met = suite_guest(args, args.out, tests=args.tests)
        elif s == "uefi":
            if not os.path.exists("/usr/share/OVMF/OVMF_CODE_4M.fd"):
                res, met = [result("uefi/boot", False, "OVMF firmware not installed")], {}
            elif not os.path.exists(args.img):
                res, met = [result("uefi/boot", False, f"disk image not found: {args.img}")], {}
            else:
                res, met = suite_guest(args, args.out, uefi=True, tests="t_file,t_mem")
        else:
            res, met = suite_shell(args, args.out)
        report["suites"][s] = {"results": res, "metrics": met, "seconds": round(time.monotonic() - t0, 1)}
        all_results += res
    passed = sum(1 for r in all_results if r["status"] == "PASS")
    failed = len(all_results) - passed
    report["passed"], report["failed"] = passed, failed
    with open(os.path.join(args.out, "results.json"), "w") as f:
        json.dump(report, f, indent=2)
    with open(os.path.join(args.out, "summary.md"), "w") as f:
        f.write(f"# Nordlys test results\n\n{report['qemu']}, q35, 4 vCPU, 4 GiB, accel={accel}\n\n")
        f.write("| Test | Result | Detail |\n|---|---|---|\n")
        for r in all_results:
            f.write(f"| {r['name']} | {r['status']} | {r['detail']} |\n")
        f.write(f"\n**{passed} passed, {failed} failed**\n")
        for s, data in report["suites"].items():
            if data["metrics"]:
                f.write(f"\n## Metrics: {s}\n\n```json\n{json.dumps(data['metrics'], indent=2)}\n```\n")
    print(f"== {passed} passed, {failed} failed (results in {os.path.relpath(args.out, ROOT)})")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
