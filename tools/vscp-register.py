#!/usr/bin/env python3
"""Read or write VSCP Level II registers via the native TCP/IP daemon."""

import argparse
import getpass
import os
import socket
import sys
import time


def numeric(value):
    return int(value, 16 if value.lower().startswith("0x") else 10)


def parse_guid(value):
    fields = value.split(":")
    if len(fields) != 16 or any(len(field) != 2 for field in fields):
        raise argparse.ArgumentTypeError("GUID must contain 16 two-digit hex bytes")
    try:
        return bytes(int(field, 16) for field in fields)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(str(exc)) from exc


def exchange(host, port, user, password, guid, address, count, values):
    address_bytes = address.to_bytes(4, "big")
    payload = guid + address_bytes + (values if values is not None else count.to_bytes(2, "big"))
    event_type = 1 if values is None else 2
    event = f"SEND 96,1024,{event_type},0,,0,-," + ",".join(map(str, payload))

    with socket.create_connection((host, port), timeout=5) as conn, conn.makefile("rb") as stream:
        def line():
            data = stream.readline(4096)
            if not data or not data.endswith(b"\n"):
                raise RuntimeError("Daemon closed the connection or sent a long line")
            return data.decode().strip()

        def expect_ok(context):
            if line().split(" ", 1)[0] != "+OK":
                raise RuntimeError(f"Daemon rejected {context}")

        def command(text):
            conn.sendall(text.encode() + b"\r\n")

        expect_ok("connection")
        for label, argument in (("USER", user), ("PASS", password)):
            if "\r" in argument or "\n" in argument:
                raise RuntimeError(f"{label} contains a newline")
            command(f"{label} {argument}")
            expect_ok(label)

        command(event)
        expect_ok("SEND")
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            command("CDTA")
            queued = numeric(line())
            expect_ok("CDTA")
            for _ in range(min(queued, 32)):
                command("RETR 1")
                response = line()
                if response.startswith("-OK"):
                    break
                expect_ok("RETR")
                fields = response.split(",")
                if len(fields) < 11:
                    continue
                try:
                    if numeric(fields[1]) != 1024 or numeric(fields[2]) != 3:
                        continue
                    if parse_guid(fields[6]) != guid:
                        continue
                    data = bytes(numeric(value) for value in fields[7:])
                except (ValueError, argparse.ArgumentTypeError):
                    continue
                if data[:4] == address_bytes and len(data) == count + 4:
                    return data[4:]
            time.sleep(0.10)
    raise RuntimeError("No matching register response")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="localhost")
    parser.add_argument("--port", type=int, default=9598)
    parser.add_argument("--user", default=os.environ.get("VSCP_USER"))
    parser.add_argument("--guid", required=True, type=parse_guid)
    commands = parser.add_subparsers(dest="mode", required=True)
    read = commands.add_parser("read")
    read.add_argument("address", type=numeric)
    read.add_argument("count", type=numeric, nargs="?", default=1)
    write = commands.add_parser("write")
    write.add_argument("address", type=numeric)
    write.add_argument("values", type=numeric, nargs="+")
    args = parser.parse_args()
    if not args.user:
        parser.error("set --user or VSCP_USER")
    try:
        values = bytes(args.values) if args.mode == "write" else None
        count = len(values) if values is not None else args.count
        if not (1 <= count <= (492 if values is not None else 508)
                and 0 <= args.address <= 0xFFFFFFFF - count + 1):
            raise ValueError("Invalid register address or count")
        password = os.environ.get("VSCP_PASSWORD")
        if password is None:
            password = getpass.getpass("VSCP password: ")
        result = exchange(args.host, args.port, args.user, password,
                          args.guid, args.address, count, values)
        print(f"0x{args.address:08X}  {result.hex(' ').upper()}   ({', '.join(map(str, result))})")
        if values is not None and result != values:
            print("Write readback differs from requested values.", file=sys.stderr)
            return 2
        return 0
    except (OSError, ValueError, RuntimeError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    raise SystemExit(main())
