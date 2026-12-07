#!/usr/bin/env python3
"""Reads a board's flash over serial, a partition or a region, through a noisy link too.

    python tools/flash_read.py -p COM9 storage storage.bin          a partition, by its name
    python tools/flash_read.py -p COM9 0 0x400000 backup.bin        a region: the whole 4 MB

The baud rate is -b, else ESPBAUD, else 921600. esptool's `read-flash` (and parttool.py's
read_partition) reads everything in one transfer, checked by the board's MD5 at the end: one
damaged byte and all of it is lost. This reads 16 KB at a time, each piece checked by its own MD5
and read again when the transfer damaged it; a transfer that broke off (a damaged frame) connects
again first. From esp32-pixeled, where a board's link damaged about one byte in 100,000 on the way
to the PC (2026-12-03): a whole read never got through, this one does at full speed.

build_fs.py reads the storage partition with it. Run it in the ESP-IDF environment (esptool).
"""

import argparse
import os
import struct
import sys
import time

from esptool.cmds import attach_flash, detect_chip, reset_chip
from esptool.loader import ESPLoader

DEFAULT_BAUD = 921600
PIECE = 0x4000
# reads of one piece before giving up
TRIES = 8
PARTITION_TABLE = 0x8000
PARTITION_TABLE_SIZE = 0xC00


def fail(message: str) -> None:
    sys.exit(f"flash_read.py: {message}")


class Reader:
    def __init__(self, port: str, baud: int):
        self.port = port
        self.baud = baud
        self.esp: ESPLoader | None = None
        self.retries = 0
        self.connect()

    def connect(self) -> None:
        if self.esp is not None:
            try:
                self.esp._port.close()
            except OSError:
                pass
        esp = detect_chip(self.port, ESPLoader.ESP_ROM_BAUD)
        esp = esp.run_stub()
        if self.baud > ESPLoader.ESP_ROM_BAUD:
            esp.change_baud(self.baud)
        attach_flash(esp)
        self.esp = esp

    def read(self, offset: int, size: int, progress: bool = False) -> bytes:
        data = bytearray()
        start = time.time()
        for piece in range(offset, offset + size, PIECE):
            length = min(PIECE, offset + size - piece)
            for attempt in range(TRIES):
                try:
                    data += self.esp.read_flash(piece, length)
                    break
                # esptool's FatalError and esp_pylib's, both RuntimeError
                except RuntimeError as e:
                    if attempt == TRIES - 1:
                        fail(f"{piece:#x}: {TRIES} reads failed, the last: {e}")
                    self.retries += 1
                    # a damaged byte in a complete transfer leaves the board waiting for the
                    # next command; a broken frame leaves it in the middle of the transfer
                    if not str(e).startswith("Digest mismatch"):
                        self.connect()
            if progress:
                done = piece + length - offset
                print(f"\r{done // 1024} of {size // 1024} KB, {self.retries} pieces read again",
                      end="", flush=True)
        if progress:
            print(f"\nread {size // 1024} KB in {time.time() - start:.1f} s")
        return bytes(data)

    def partition(self, name: str) -> tuple[int, int]:
        table = self.read(PARTITION_TABLE, PARTITION_TABLE_SIZE)
        for i in range(0, len(table), 32):
            entry = table[i:i + 32]
            if entry[:2] != b"\xaa\x50":
                break
            offset, size = struct.unpack("<II", entry[4:12])
            if entry[12:28].rstrip(b"\0").decode(errors="replace") == name:
                return offset, size
        fail(f"the board's partition table has no '{name}'")
        return 0, 0

    def close(self) -> None:
        reset_chip(self.esp, "hard-reset")
        self.esp._port.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("-p", "--port", required=True)
    parser.add_argument("-b", "--baud", type=int, default=int(os.environ.get("ESPBAUD") or DEFAULT_BAUD))
    parser.add_argument("what", nargs="+", help="<partition> <output>, or <offset> <size> <output>")
    args = parser.parse_args()
    if len(args.what) not in (2, 3):
        fail("give <partition> <output>, or <offset> <size> <output>")
    output = args.what[-1]

    reader = Reader(args.port, args.baud)
    try:
        if len(args.what) == 2:
            offset, size = reader.partition(args.what[0])
            print(f"partition '{args.what[0]}' at {offset:#x}, {size // 1024} KB")
        else:
            offset, size = int(args.what[0], 0), int(args.what[1], 0)
        data = reader.read(offset, size, progress=True)
    finally:
        reader.close()
    with open(output, "wb") as f:
        f.write(data)
    print(f"flash_read.py: {output}")


if __name__ == "__main__":
    main()
