#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# [limit-616] the smallest eD2k server a real aMule logs in to (so it counts as connected and asks for sources), for
# tests/uplimit/amule-run.sh only, in its private network: a login gets a HighID, a source request gets the uploader
# of the test as the one source (with its user hash and crypt options when the client asks the obfuscated way).
# usage: amule_fake_server.py <address> <port> <spec file: "<ed2k hash hex> <size> <port> <user hash hex>"> <uploader address> <crypt options>
import socket
import struct
import sys
import threading

OP_LOGINREQUEST, OP_GETSOURCES, OP_GETSOURCES_OBFU = 0x01, 0x19, 0x23
OP_SERVERSTATUS, OP_IDCHANGE, OP_FOUNDSOURCES, OP_FOUNDSOURCES_OBFU = 0x34, 0x40, 0x42, 0x44
FLAGS = 0x1 | 0x8 | 0x10 | 0x40 | 0x80 | 0x100 | 0x400   # compression, new tags, unicode, related, int types, large files, obfuscation

addr, port, spec, upaddr, crypt = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4], int(sys.argv[5])


def packet(op, payload):
    return struct.pack('<BIB', 0xE3, len(payload) + 1, op) + payload


def ipbytes(a):
    return socket.inet_aton(a)


def serve(c, peer):
    buf = b''
    try:
        while True:
            d = c.recv(65536)
            if not d:
                return
            buf += d
            while len(buf) >= 6:
                proto, ln = struct.unpack('<BI', buf[:5])
                if len(buf) < 5 + ln:
                    break
                op, body = buf[5], buf[6:5 + ln]
                buf = buf[5 + ln:]
                if proto != 0xE3:
                    continue   # packed (0xD4) offers and the like: not needed
                if op == OP_LOGINREQUEST:
                    c.sendall(packet(OP_IDCHANGE, ipbytes(peer[0]) + struct.pack('<I', FLAGS)))
                    c.sendall(packet(OP_SERVERSTATUS, struct.pack('<II', 1, 1)))
                    print('login from', peer[0], flush=True)
                elif op in (OP_GETSOURCES, OP_GETSOURCES_OBFU):
                    try:
                        h, size, upport, uh = open(spec).read().split()
                    except (OSError, ValueError):
                        continue
                    if body[:16].hex() != h:
                        continue
                    if op == OP_GETSOURCES_OBFU and crypt:
                        src = ipbytes(upaddr) + struct.pack('<HB', int(upport), crypt | 0x80) + bytes.fromhex(uh)
                        c.sendall(packet(OP_FOUNDSOURCES_OBFU, body[:16] + bytes([1]) + src))
                    else:
                        c.sendall(packet(OP_FOUNDSOURCES, body[:16] + bytes([1]) + ipbytes(upaddr) + struct.pack('<H', int(upport))))
                    print('sources to', peer[0], 'obfuscated' if op == OP_GETSOURCES_OBFU and crypt else 'plain', flush=True)
    except OSError:
        return


s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind((addr, port))
s.listen(16)
while True:
    c, peer = s.accept()
    threading.Thread(target=serve, args=(c, peer), daemon=True).start()
