#!/usr/bin/env python3
"""Tests the Wi-Fi connection of a running device over its serial console (docs/architecture.md
section 9.2).

    python tools/test_wifi.py -p COM10                      an attempt that gets no address
    python tools/test_wifi.py -p COM10 --block CMD --unblock CMD [--restart]
    python tools/test_wifi.py -p COM10 --reconnects 20      reconnects in a row

No address: `wifi dhcp off` acts like a router that lets the device in but never answers its DHCP
request. --block and --unblock run these commands instead, which block the device at the real DHCP
server (a firewall rule, for one). The device has to give up the attempt after 30 s ("no address
from the router") and retry, and give up the retry the same way (the next saved network, if there
is one); once the router answers again it has to connect. --restart restarts the device while it
is blocked instead of reconnecting (only with --block: a restart ends `wifi dhcp off`). The
connection drops for one to two minutes.

Reconnects: every `wifi reconnect` has to end on the network the device started on, without an
error. A router that still holds the old connection (WPA3 with PMF) turns the first attempt away
now and then (reason 2 or 15); that attempt gets one more try instead of failing.

The device ends on the network it started on; nothing is stored. With `log on` the lines of the
network task are printed as well. Needs the development console (CONFIG_HC_DEV_CONSOLE) and a
connected device. The port is opened with DTR and RTS released, so opening it does not reset the
board.
"""

import argparse
import re
import shlex
import subprocess
import sys
import time

import serial

from bench import Console

TIMEOUT_S = 30
ERROR = "no address from the router"


def write(con: Console, line: str) -> None:
    """A command; the output before it stays (log lines), a port that vanished is opened again."""
    try:
        con.s.write(line.encode() + b"\r\n")
    except serial.SerialException:
        con.close()
        con.open()
        con.s.write(line.encode() + b"\r\n")


def status(con: Console) -> tuple[str, str, str]:
    """(state, ssid, error) of `wifi status`, ("booting", "", "") while the console does not answer;
    the network task's log lines on the way are printed"""
    write(con, "wifi status")
    try:
        _, lines = con.read_until(("policy:",), 5)
    except TimeoutError:
        return "booting", "", ""
    state, ssid, error = "", "", ""
    for line in lines:
        if m := re.search(r"(?:^|> )wifi:\s+([a-z ]+?)(?:, '([^']*)'|,|$)", line):
            state, ssid = m.group(1), m.group(2) or ""
        elif m := re.search(r"(?:^|> )error:\s+(.*)", line):
            error = m.group(1)
        elif m := re.search(r"[IWE] \(\d+\) network: (.*)", line):
            print(f"           log: {m.group(1)}")
    return state or "booting", ssid, error


def wait_for(con: Console, what: str, timeout: float, done) -> tuple[bool, str, str, str]:
    """`wifi status` every 2 s until done(state, ssid, error), printed on every change"""
    start = time.time()
    last = None
    while True:
        state, ssid, error = status(con)
        if (state, ssid, error) != last:
            print(f"  {time.time() - start:5.1f} s  {state}, '{ssid}'" + (f", error: {error}" if error else ""))
            last = (state, ssid, error)
        if done(state, ssid, error):
            return True, state, ssid, error
        if time.time() - start > timeout:
            print(f"  {what}: not within {timeout:.0f} s")
            return False, state, ssid, error
        time.sleep(2)


def run(command: str) -> None:
    print(f"+ {command}")
    subprocess.run(shlex.split(command), check=True)


def given_up_twice(con: Console, restart: bool) -> str | None:
    """what went wrong while no address comes, or None"""
    write(con, "restart" if restart else "wifi reconnect")
    time.sleep(1)
    # the attempt joins, gets no address and has to give up after TIMEOUT_S
    limit = TIMEOUT_S + (40 if restart else 20)
    ok, *_ = wait_for(con, "given up", limit, lambda s, i, e: e == ERROR)
    if not ok:
        return f"still no '{ERROR}' after {limit} s"
    # a retry follows (the error stays until a connection works) and is given up as well
    ok, *_ = wait_for(con, "next attempt", 30, lambda s, i, e: s == "connecting")
    if not ok:
        return "no retry after the attempt was given up"
    ok, *_ = wait_for(con, "given up again", TIMEOUT_S + 10, lambda s, i, e: s != "connecting" and e == ERROR)
    return None if ok else "the retry was not given up"


def no_address(con: Console, args, failed: list[str]) -> None:
    if args.block:
        run(args.block)
    else:
        write(con, "wifi dhcp off")
    try:
        if text := given_up_twice(con, args.restart):
            failed.append(text)
    finally:
        print("the router hands out addresses again")
        if args.unblock:
            run(args.unblock)
        else:
            write(con, "wifi dhcp on")
    ok, state, *_ = wait_for(con, "connected", 120, lambda s, i, e: s == "connected")
    if not ok:
        failed.append(f"not connected again: {state}")


def reconnects(con: Console, count: int, start_ssid: str, failed: list[str]) -> None:
    for n in range(1, count + 1):
        print(f"reconnect {n} of {count}")
        write(con, "wifi reconnect")
        time.sleep(1)
        errors = set()

        def done(s, i, e):
            if e:
                errors.add(e)
            return s == "connected"

        ok, state, ssid, _ = wait_for(con, "connected", 60, done)
        if not ok:
            failed.append(f"reconnect {n}: {state}")
            return
        if ssid != start_ssid or errors:
            failed.append(f"reconnect {n}: on '{ssid}'" + (f", error {', '.join(sorted(errors))}" if errors else ""))
            if ssid != start_ssid:
                write(con, "wifi reconnect")
                time.sleep(1)
                wait_for(con, "connected", 60, lambda s, i, e: s == "connected" and i == start_ssid)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("-p", "--port", required=True)
    parser.add_argument("--block", help="command that blocks the device at the DHCP server")
    parser.add_argument("--unblock", help="command that ends the block")
    parser.add_argument("--restart", action="store_true", help="restart the device while it is blocked")
    parser.add_argument("--reconnects", type=int, metavar="N", help="N reconnects in a row instead")
    args = parser.parse_args()
    if bool(args.block) != bool(args.unblock) or (args.restart and not args.block):
        parser.error("--block and --unblock go together, --restart needs them")

    con = Console(args.port)
    con.open()
    failed: list[str] = []
    ok, state, start_ssid, _ = wait_for(con, "connected", 60, lambda s, i, e: s == "connected")
    if not ok:
        sys.exit(f"the device is {state}, not connected: connect it first")
    if args.reconnects:
        reconnects(con, args.reconnects, start_ssid, failed)
    else:
        no_address(con, args, failed)
        state, ssid, _ = status(con)
        if state == "connected" and ssid != start_ssid:
            # the failed attempts moved the device to another saved network: back to the usual choice
            print(f"on '{ssid}', not '{start_ssid}': reconnecting")
            write(con, "wifi reconnect")
            time.sleep(1)
            wait_for(con, "connected", 60, lambda s, i, e: s == "connected" and i == start_ssid)
    con.close()

    for text in failed:
        print(f"FAIL: {text}")
    print("FAIL" if failed else "PASS")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
