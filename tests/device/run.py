#!/usr/bin/env python3
"""On-device hardware regression suite for dcc on AVR128DB28.

Verifies that dcc.hex is flashed (auto-flashing if out of date), streams C test
programs to the on-chip compiler over USART2 with XON/XOFF flow control, checks
runtime output and error/stack-guard recovery, and compares each compiled flash
image at 0x18000 byte-for-byte against the host `./dcc | ./dasm` pipeline.
"""
import argparse
import os
import re
import shlex
import subprocess
import sys
import tempfile
import threading
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("pyserial is required for on-device tests (pip install pyserial)")

DEV_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(DEV_DIR))
XON, XOFF = 0x11, 0x13


def detect_serial_port():
    ports = list(list_ports.comports())
    # Prefer Microchip / Atmel debuggers (MPLAB Snap, PICkit 4, Curiosity, EDBG)
    for p in ports:
        if p.vid in (0x03EB, 0x04D8):
            return p.device
    # Fall back to common USB-UART adapters (FTDI, CP210x, CH340, CDC)
    for p in ports:
        if p.device.startswith("/dev/ttyUSB"):
            return p.device
    for p in ports:
        if p.vid and "bluetooth" not in (p.product or "").lower():
            return p.device
    sys.exit("Could not auto-detect UART port; pass SERIAL_PORT=/dev/tty...")


class Runner:
    def __init__(self, port, baud, bootsize_fuse, avrdude_flags):
        self.port = detect_serial_port() if port == "auto" else port
        self.baud = baud
        self.bootsize_fuse = bootsize_fuse
        self.app_start = bootsize_fuse * 512
        self.avrdude_cmd = ["avrdude"] + shlex.split(avrdude_flags)

    def avrdude(self, extra_args, timeout=90, check=True):
        r = subprocess.run(
            self.avrdude_cmd + extra_args,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        if check and r.returncode != 0:
            raise RuntimeError(
                f"avrdude {' '.join(extra_args)} failed:\n{r.stderr[-800:]}"
            )
        return r

    def reset_chip(self):
        r = self.avrdude(["-U", "signature:r:-:h"], timeout=30)
        if "0x1e,0x97,0xe" not in (r.stdout + r.stderr).lower():
            raise RuntimeError("Unexpected signature output:\n" + r.stdout)

    def preflight(self):
        hex_path = os.path.join(ROOT, "dcc.hex")
        r = self.avrdude(
            ["-U", "bootsize:r:-:h", "-U", f"flash:v:{hex_path}:i"],
            check=False,
        )
        m = re.search(r"^0x([0-9a-fA-F]+)\s*$", r.stdout, re.MULTILINE)
        if not m:
            raise RuntimeError(
                f"Failed to talk to AVR128DB28 via UPDI:\n{r.stderr[-800:]}"
            )
        bootsize = int(m.group(1), 16)
        if bootsize != self.bootsize_fuse:
            raise RuntimeError(
                f"BOOTSIZE fuse is 0x{bootsize:02X}, expected "
                f"0x{self.bootsize_fuse:02X} "
                f"(run: make fuses BOOTSIZE_FUSE=0x{self.bootsize_fuse:02X})"
            )
        if r.returncode != 0 or "verified" not in (r.stdout + r.stderr):
            print("Flashing updated dcc.hex to device...")
            self.avrdude(["-U", f"flash:w:{hex_path}:i"], timeout=120)
        print(
            f"Using UART {self.port} @ {self.baud} baud "
            f"(APP_START=0x{self.app_start:X}, dcc.hex verified)"
        )

    def host_compile(self, src_path):
        dcc = os.path.join(ROOT, "dcc")
        dasm = os.path.join(ROOT, "dasm")
        p1 = subprocess.run(
            [dcc, src_path], capture_output=True, text=True, check=True
        )
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tf:
            bin_path = tf.name
        try:
            subprocess.run(
                [dasm, "--base", f"0x{self.app_start:X}", "-o", bin_path],
                input=p1.stdout,
                text=True,
                capture_output=True,
                check=True,
            )
            with open(bin_path, "rb") as f:
                return f.read()
        finally:
            if os.path.exists(bin_path):
                os.remove(bin_path)

    def read_app_flash(self, size):
        with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as tf:
            bin_path = tf.name
        try:
            self.avrdude(
                ["-T", f"save flash 0x{self.app_start:X} {size} {bin_path}:r"],
                timeout=30,
            )
            with open(bin_path, "rb") as f:
                return f.read()
        finally:
            if os.path.exists(bin_path):
                os.remove(bin_path)


class SerialSession:
    def __init__(self, port, baud):
        self.ser = serial.Serial(port, baud, timeout=0.05)
        self.baud = baud
        self.buf = bytearray()
        self.stopped = False
        self.lock = threading.Lock()
        self.alive = True
        self.thread = threading.Thread(target=self._rx_loop, daemon=True)
        self.thread.start()

    def _rx_loop(self):
        while self.alive:
            data = self.ser.read(256)
            if not data:
                continue
            with self.lock:
                for b in data:
                    if b == XOFF:
                        self.stopped = True
                    elif b == XON:
                        self.stopped = False
                    else:
                        self.buf.append(b)

    def text(self, start=0):
        with self.lock:
            return self.buf[start:].decode("latin-1")

    def pos(self):
        with self.lock:
            return len(self.buf)

    def wait_for(self, targets, timeout, start=0):
        if isinstance(targets, str):
            targets = (targets,)
        deadline = time.time() + timeout
        while time.time() < deadline:
            txt = self.text(start)
            for t in targets:
                if t in txt:
                    return t
            time.sleep(0.05)
        return None

    def send_source(self, src_bytes, timeout=180):
        deadline = time.time() + timeout
        for b in src_bytes + b"\x04":
            while self.stopped:
                if time.time() > deadline:
                    raise TimeoutError("Timed out waiting for XON from device")
                time.sleep(0.005)
            self.ser.write(bytes([b]))
            self.ser.flush()
            time.sleep(10.5 / self.baud)

    def close(self):
        self.alive = False
        self.thread.join()
        self.ser.close()


def assert_true(cond, msg):
    if not cond:
        raise AssertionError(msg)


def verify_flash_matches_host(runner, src_path, label):
    host_bin = runner.host_compile(src_path)
    dev_bin = runner.read_app_flash(len(host_bin))
    assert_true(
        dev_bin == host_bin,
        f"{label}: on-chip flash ({len(dev_bin)} B) differs from host output",
    )
    return len(host_bin)


def test_features(runner):
    src_path = os.path.join(ROOT, "tests", "device", "features.c")
    src = open(src_path, "rb").read()
    sess = SerialSession(runner.port, runner.baud)
    try:
        time.sleep(0.15)
        runner.reset_chip()
        assert_true(
            sess.wait_for("====================\r\n", 10),
            "Timed out waiting for bootloader prompt",
        )
        sess.send_source(src)
        matched = sess.wait_for(("Jumping to app...", "discarding input"), 45)
        log = sess.text()
        assert_true(
            matched == "Jumping to app...",
            f"features.c failed to compile on device:\n{log[-800:]}",
        )
        assert_true(
            "\r\r\n" not in log,
            "Found duplicate CR (\\r\\r\\n) in bootloader output",
        )
        app_start_pos = sess.pos()
        assert_true(
            sess.wait_for("]OK\r\n", 10, start=app_start_pos),
            f"features.c runtime checks failed: {sess.text(app_start_pos)!r}",
        )
        app_out = sess.text(app_start_pos)
        expected_ids = [chr(c) for c in range(ord("a"), ord("z") + 1)] + [
            chr(c) for c in range(ord("A"), ord("G") + 1)
        ]
        for cid in expected_ids:
            assert_true(
                f"{cid}+ " in app_out,
                f"Check '{cid}' missing or failed in output: {app_out!r}",
            )
    finally:
        sess.close()

    size = verify_flash_matches_host(runner, src_path, "features.c")
    m = re.search(r"Codegen RAM low watermark: (\d+)", log)
    wm = f", RAM low watermark {m.group(1)} B" if m else ""
    print(
        f"PASS: test_device_features "
        f"({len(expected_ids)}/{len(expected_ids)} checks, {size} B{wm})"
    )


def test_semantics(runner):
    src_path = os.path.join(DEV_DIR, "semantics.c")
    src = open(src_path, "rb").read()
    sess = SerialSession(runner.port, runner.baud)
    try:
        time.sleep(0.15)
        runner.reset_chip()
        assert_true(
            sess.wait_for("====================\r\n", 10),
            "Timed out waiting for bootloader prompt",
        )
        sess.send_source(src)
        matched = sess.wait_for(("Jumping to app...", "discarding input"), 45)
        log = sess.text()
        assert_true(
            matched == "Jumping to app...",
            f"semantics.c failed to compile on device:\n{log[-800:]}",
        )
        app_start_pos = sess.pos()
        assert_true(
            sess.wait_for("]OK\r\n", 10, start=app_start_pos),
            f"semantics.c runtime checks failed: {sess.text(app_start_pos)!r}",
        )
        app_out = sess.text(app_start_pos)
        expected_ids = [chr(c) for c in range(ord("a"), ord("v") + 1)]
        for cid in expected_ids:
            assert_true(
                f"{cid}+ " in app_out,
                f"Check '{cid}' missing or failed in output: {app_out!r}",
            )
    finally:
        sess.close()

    size = verify_flash_matches_host(runner, src_path, "semantics.c")
    m = re.search(r"Codegen RAM low watermark: (\d+)", log)
    wm = f", RAM low watermark {m.group(1)} B" if m else ""
    print(
        f"PASS: test_device_semantics "
        f"({len(expected_ids)}/{len(expected_ids)} checks, {size} B{wm})"
    )


def test_isr(runner):
    src_path = os.path.join(ROOT, "tests", "device", "isr.c")
    src = open(src_path, "rb").read()
    sess = SerialSession(runner.port, runner.baud)
    try:
        time.sleep(0.15)
        runner.reset_chip()
        assert_true(
            sess.wait_for("====================\r\n", 10),
            "Timed out waiting for bootloader prompt",
        )
        sess.send_source(src)
        matched = sess.wait_for(("Jumping to app...", "discarding input"), 45)
        log = sess.text()
        assert_true(
            matched == "Jumping to app...",
            f"isr.c failed to compile on device:\n{log[-800:]}",
        )
        app_start_pos = sess.pos()
        assert_true(
            sess.wait_for("IV0000\r\n", 5, start=app_start_pos),
            f"Expected IVSEL=0 (IV0000), got: {sess.text(app_start_pos)!r}",
        )
        sess.ser.write(b"xyz")
        sess.ser.flush()
        assert_true(
            sess.wait_for("T0040 ", 5, start=app_start_pos),
            f"RTC_PIT ticks did not advance: {sess.text(app_start_pos)!r}",
        )
        app_out = sess.text(app_start_pos)
        assert_true(
            "R0003 L007a B0000" in app_out,
            f"USART2_RXC or register-clobber check failed: {app_out!r}",
        )
    finally:
        sess.close()

    size = verify_flash_matches_host(runner, src_path, "isr.c")
    print(f"PASS: test_device_isr (IVSEL=0, RTC_PIT, USART2_RXC, {size} B)")


def test_recovery_and_blink(runner):
    bad_src = (
        b"int main(void) {\n  int a = 10;\n  int b = a / 2;\n  return b;\n}\n"
        b"int trailing_after_error(void) { return 1; }\n"
    )
    deep_src = (
        b"int main(void) {\n  int x = "
        + b"(" * 500
        + b"1"
        + b")" * 500
        + b";\n  return x;\n}\n"
    )
    blink_path = os.path.join(ROOT, "samples", "blink.c")
    blink_src = open(blink_path, "rb").read()

    sess = SerialSession(runner.port, runner.baud)
    try:
        time.sleep(0.15)
        runner.reset_chip()
        assert_true(
            sess.wait_for("====================\r\n", 10),
            "Timed out waiting for initial prompt",
        )
        m0 = re.search(r"Free RAM: (\d+)", sess.text())
        assert_true(m0 is not None, "Missing Free RAM banner")
        initial_ram = int(m0.group(1))

        # 1. Compile error + trailing input draining
        mark = sess.pos()
        sess.send_source(bad_src)
        assert_true(
            sess.wait_for("====================\r\n", 20, start=mark),
            f"Did not recover after compile error:\n{sess.text(mark)}",
        )
        err_log = sess.text(mark)
        assert_true(
            "unsupported binary operator SLASH" in err_log,
            f"Missing operator error diagnostic:\n{err_log}",
        )
        m1 = re.search(r"Free RAM: (\d+)", err_log)
        assert_true(
            m1 and int(m1.group(1)) == initial_ram,
            f"RAM leaked after compile error ({initial_ram} -> {m1})",
        )

        # 2. Stack-collision guard + input draining
        mark = sess.pos()
        sess.send_source(deep_src)
        assert_true(
            sess.wait_for("====================\r\n", 20, start=mark),
            f"Did not recover after stack guard error:\n{sess.text(mark)}",
        )
        deep_log = sess.text(mark)
        assert_true(
            "stack would collide with heap" in deep_log,
            f"Missing stack-guard diagnostic:\n{deep_log}",
        )
        m2 = re.search(r"Free RAM: (\d+)", deep_log)
        assert_true(
            m2 and int(m2.group(1)) == initial_ram,
            f"RAM leaked after stack guard error ({initial_ram} -> {m2})",
        )

        # 3. Compile samples/blink.c in the same recovered session
        mark = sess.pos()
        sess.send_source(blink_src)
        assert_true(
            sess.wait_for("Jumping to app...", 30, start=mark),
            f"blink.c failed after error recovery:\n{sess.text(mark)}",
        )
    finally:
        sess.close()

    size = verify_flash_matches_host(runner, blink_path, "samples/blink.c")
    print(
        f"PASS: test_device_recovery_and_blink "
        f"(0 B leaked across 2 recoveries, blink {size} B)"
    )


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", default="auto", help="UART port (default: auto)")
    ap.add_argument("--baud", type=int, default=2400, help="UART baud rate")
    ap.add_argument(
        "--bootsize-fuse",
        type=lambda s: int(s, 0),
        default=0xC0,
        help="BOOTSIZE fuse in 512-byte pages (default: 0xC0 -> 0x18000)",
    )
    ap.add_argument(
        "--avrdude-flags",
        default="-p avr128db28 -c snap_updi -P usb -B 5",
        help="Flags passed to avrdude",
    )
    args = ap.parse_args()

    runner = Runner(
        args.port, args.baud, args.bootsize_fuse, args.avrdude_flags
    )
    t0 = time.time()
    runner.preflight()
    test_features(runner)
    test_semantics(runner)
    test_isr(runner)
    test_recovery_and_blink(runner)
    print(f"All on-device tests passed in {time.time() - t0:.1f}s!")


if __name__ == "__main__":
    main()
