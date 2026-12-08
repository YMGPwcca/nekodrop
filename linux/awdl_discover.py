#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Bounded, opt-in AirDrop DNS-SD and HTTPS discovery; never receive files."""
import argparse
import http.client
import ipaddress
import plistlib
import secrets
import signal
import socket
import ssl
import struct
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from types import SimpleNamespace

# Isolated Python (-I) omits the script directory from sys.path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from awdl_mdns import GROUP, SERVICE, read_name, airdrop_ptr_count, query

NAME = 'NekoDrop-Linux'
PORT = 8770  # Conventional AirDrop port, including Owly DISC-5 fallback.
MAX_BODY = 65536
DURATION = 17
MAX_ANNOUNCEMENTS = 24


def question_types(packet):
    """Strict, bounded mDNS questions, including known-answer sections."""
    if not 12 <= len(packet) <= 1232:
        return set()
    ident, flags, q, a, ns, ar = struct.unpack_from('!6H', packet)
    if ident or flags & 0xf80f or q + a + ns + ar > 128:
        return set()
    pos, out = 12, set()
    try:
        for _ in range(q):
            name, pos = read_name(packet, pos)
            typ, cls = struct.unpack_from('!HH', packet, pos)
            pos += 4
            if cls & 0x7fff in (1, 255):
                out.add((name, typ, bool(cls & 0x8000)))
        for _ in range(a + ns + ar):
            _, pos = read_name(packet, pos)
            _, _, _, n = struct.unpack_from('!HHIH', packet, pos)
            pos += 10 + n
            if pos > len(packet):
                return set()
    except (ValueError, struct.error):
        return set()
    return out if pos == len(packet) else set()


def load_engine(path):
    sys.path.insert(0, str(Path(path).resolve()))
    import mdns
    import receiver
    import transfer
    return mdns, receiver, transfer


class DiscoverHandler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def setup(self):
        self.request.settimeout(2)
        self.request.do_handshake()
        super().setup()

    def log_message(self, *_args):
        pass  # Never log peer identifiers, headers or metadata.

    def reply(self, status, body=b''):
        self.send_response(status)
        self.send_header('Content-Length', str(len(body)))
        if status == 200 and body:
            self.send_header('Content-Type', 'application/octet-stream')
        self.send_header('Connection', 'close')
        self.end_headers()
        self.close_connection = True
        if body:
            self.wfile.write(body)
        self.wfile.flush()

    def handle_expect_100(self):
        if self.command != 'POST' or self.path != '/Discover':
            self.reply(403)
            return False
        return super().handle_expect_100()

    def do_POST(self):
        if self.path != '/Discover':
            with self.server.lock:
                self.server.refused += 1
            self.reply(403)
            return
        # Reuse upstream's bounded body reader; do not parse/store sender data.
        try:
            self.server.transfer.read_small_body(self.rfile, self.headers, limit=MAX_BODY)
        except (OSError, self.server.transfer.RequestBodyError):
            self.reply(400)
            return
        identity = plistlib.loads(self.server.receiver.Handler.identity_plist(self))
        identity['StatusCode'] = 100  # Everyone, as in NekoDrop upstream.
        self.reply(200, plistlib.dumps(identity, fmt=plistlib.FMT_BINARY))
        with self.server.lock:
            self.server.discovered += 1

    def do_GET(self):
        self.reply(405)

    do_HEAD = do_GET


class DiscoverServer(ThreadingHTTPServer):
    address_family = socket.AF_INET6
    daemon_threads = True
    block_on_close = False
    allow_reuse_address = False
    request_queue_size = 4

    def __init__(self, source, iface, context, receiver, transfer, *, test=False):
        self.source, self.iface, self.test = source, iface, test
        self.receiver, self.transfer = receiver, transfer
        self.settings = SimpleNamespace(name=NAME, model=receiver.DEFAULT_MODEL)
        self.lock = threading.Lock()
        self.slots = threading.BoundedSemaphore(4)
        self.discovered = self.refused = self.connections = 0
        # HTTPServer accepts an IPv6 tuple; bind only the session's own address.
        super().__init__((str(source), 0 if test else PORT, 0, iface), DiscoverHandler)
        try:
            self.socket = context.wrap_socket(self.socket, server_side=True,
                                              do_handshake_on_connect=False)
        except Exception:
            self.server_close()
            raise

    def verify_request(self, request, addr):
        remote = ipaddress.IPv6Address(addr[0])
        if self.test:
            return remote.is_loopback
        return remote.is_link_local and remote != self.source and addr[3] == self.iface

    def process_request(self, request, addr):
        with self.lock:
            if self.connections >= 24 or not self.slots.acquire(blocking=False):
                self.shutdown_request(request)
                return
            self.connections += 1
        try:
            super().process_request(request, addr)
        except Exception:
            self.slots.release()
            raise

    def process_request_thread(self, request, addr):
        try:
            super().process_request_thread(request, addr)
        finally:
            self.slots.release()

    def handle_error(self, *_args):
        pass  # Do not print untrusted HTTP content or peer addresses.


def run(source, engine, duration=DURATION):
    max_announcements = MAX_ANNOUNCEMENTS if duration == DURATION else 64
    mdns, receiver, transfer = engine
    iface = socket.if_nametoindex('awdl0')
    index = struct.pack('=I', iface)
    service_id = secrets.token_hex(6)
    mdns.TTL_SERVICE = mdns.TTL_HOST = 15  # Ephemeral discovery, not a permanent advertisement.
    service = mdns.Service(receiver.SERVICE_TYPE, service_id, service_id + '.local',
                           source, PORT, f'flags={receiver.DEFAULT_FLAGS}')
    instance = (service_id.encode(),) + SERVICE
    host = (service_id.encode(), b'local')
    expected = {SERVICE: {12, 255}, instance: {16, 33, 255}, host: {1, 28, 47, 255}}
    wire = service.response()
    if len(wire) > 1232 or airdrop_ptr_count(wire) != 1:
        raise RuntimeError('pinned engine generated unexpected DNS-SD response')
    announcements = queries = local_queries = remote_ptr = 0
    browse_queries = qu_responses = 0
    socket_rx = rejected_source = rejected_pktinfo = accepted = 0
    with tempfile.TemporaryDirectory(prefix='neko-discover-') as keys:
        context = receiver.tls_context(keys)
        with DiscoverServer(source, iface, context, receiver, transfer) as server, \
                socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as s:
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_IF, iface)
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_HOPS, 255)
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_UNICAST_HOPS, 255)
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_MULTICAST_LOOP, 0)
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_RECVPKTINFO, 1)
            s.bind(('::', 5353))
            s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_JOIN_GROUP, GROUP.packed + index)
            s.settimeout(0.1)
            group = (str(GROUP), 5353, 0, iface)
            ancillary = [(socket.IPPROTO_IPV6, socket.IPV6_PKTINFO, source.packed + index)]

            def send(data, dst):
                if s.sendmsg([data], ancillary, 0, dst) != len(data):
                    raise RuntimeError('short DNS-SD send')

            worker = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': 0.1}, daemon=True)
            worker.start()
            print(f'P3c3 DISCOVER ready: {NAME}; HTTPS /Discover only, no file acceptance', flush=True)
            start = time.monotonic()
            next_announcement, last_send = start, start - 1
            next_browse = start + 3
            next_report = start + 10
            try:
                while time.monotonic() - start < duration:
                    now = time.monotonic()
                    if now >= next_report:
                        print(f'P3c3 DNS-SD progress t={int(now-start)}s: browse={browse_queries} '
                              f'local-queries={local_queries} remote-PTR={remote_ptr}', flush=True)
                        next_report += 10
                    if now >= next_browse and browse_queries < max(5, (duration + 9) // 10):
                        send(query(), group)
                        browse_queries += 1
                        next_browse = now + 10
                    if now >= next_announcement and announcements < max_announcements:
                        send(wire, group)
                        announcements += 1
                        last_send = now
                        next_announcement = now + 2
                    try:
                        packet, anc, flags, peer = s.recvmsg(1232, socket.CMSG_SPACE(20))
                    except TimeoutError:
                        continue
                    socket_rx += 1
                    addr = ipaddress.IPv6Address(peer[0])
                    if (flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or peer[1] != 5353 or
                            not addr.is_link_local or addr == source):
                        rejected_source += 1
                        continue
                    if not any(level == socket.IPPROTO_IPV6 and typ == socket.IPV6_PKTINFO and
                               len(value) == 20 and value[16:] == index and
                               value[:16] in (source.packed, GROUP.packed)
                               for level, typ, value in anc):
                        rejected_pktinfo += 1
                        continue
                    accepted += 1
                    remote_ptr += bool(airdrop_ptr_count(packet))
                    asked = question_types(packet)
                    queries += bool(asked)
                    relevant = [(name, typ, qu) for name, typ, qu in asked
                                if typ in expected.get(name, ())]
                    if relevant:
                        local_queries += 1
                        now = time.monotonic()
                        if now - last_send >= 0.2 and announcements < max_announcements:
                            # RFC 6762 QU: send a unicast response as well as
                            # the multicast announcement, matching upstream.
                            if any(x[2] for x in relevant) and announcements + 1 < max_announcements:
                                send(wire, (str(addr), 5353, 0, iface))
                                announcements += 1
                                qu_responses += 1
                            send(wire, group)
                            announcements += 1
                            last_send = now
                send(service.response(alive=False), group)
            finally:
                server.shutdown()
                worker.join()
            with server.lock:
                completed, refused, connections = server.discovered, server.refused, server.connections
    print(f'P3c3 DNS-SD announcements={announcements} remote-query-packets={queries} '
          f'local-service-query-packets={local_queries} remote-airdrop-ptr-packets={remote_ptr} '
          f'browse-queries={browse_queries} QU-replies={qu_responses}', flush=True)
    print(f'P4c mDNS socket-rx={socket_rx} accepted={accepted} '
          f'rejected-source-port-or-truncated={rejected_source} rejected-pktinfo={rejected_pktinfo}', flush=True)
    print(f'P3c3 HTTPS connections={connections} Discover-served={completed} other-posts-refused={refused}', flush=True)
    return 0 if completed else 1


def selftest(engine):
    mdns, receiver, transfer = engine
    source = ipaddress.IPv6Address('fe80::1')
    service = mdns.Service(receiver.SERVICE_TYPE, '123456789abc', '123456789abc.local',
                           source, PORT, f'flags={receiver.DEFAULT_FLAGS}')
    assert airdrop_ptr_count(service.response()) == 1
    q = query()
    assert question_types(q) == {(SERVICE, 12, False)}
    assert question_types(q[:-2] + b'\x80\x01') == {(SERVICE, 12, True)}
    assert not question_types(service.response())
    assert not question_types(q + b'\0')
    for n in range(len(q)):
        assert not question_types(q[:n])
    with tempfile.TemporaryDirectory(prefix='neko-discover-test-') as keys:
        tls = receiver.tls_context(keys)
        with DiscoverServer(ipaddress.IPv6Address('::1'), 0, tls, receiver, transfer, test=True) as server:
            worker = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': 0.05}, daemon=True)
            worker.start()
            client_tls = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
            client_tls.check_hostname = False
            client_tls.verify_mode = ssl.CERT_NONE
            try:
                def request(path, body):
                    c = http.client.HTTPSConnection('::1', server.server_port, timeout=3, context=client_tls)
                    try:
                        c.request('POST', path, body)
                        r = c.getresponse()
                        content_type = r.getheader('Content-Type')
                        result = r.status, r.read()
                        if r.status == 200:
                            assert content_type == 'application/octet-stream'
                        return result
                    finally:
                        c.close()
                code, body = request('/Discover', b'')
                assert code == 200 and plistlib.loads(body)['ReceiverComputerName'] == NAME
                assert plistlib.loads(body)['StatusCode'] == 100
                assert request('/Ask', b'test') == (403, b'')
                assert request('/Upload', b'test') == (403, b'')
                assert request('/Discover', b'x' * (MAX_BODY + 1))[0] == 400
                with server.lock:
                    assert server.discovered == 1 and server.refused == 2
            finally:
                server.shutdown()
                worker.join()
    print('AirDrop DNS-SD and HTTPS discovery-only loopback fixture PASS')
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', nargs='?', type=ipaddress.IPv6Address)
    p.add_argument('--self-test', action='store_true')
    p.add_argument('--engine-dir', required=True)
    p.add_argument('--duration', type=int, choices=(17, 50, 70), default=DURATION)
    a = p.parse_args()
    engine = load_engine(a.engine_dir)
    if a.self_test:
        return selftest(engine)
    if not a.source or not a.source.is_link_local or a.source.scope_id or __import__('os').geteuid() == 0:
        p.error('run unprivileged with the unscoped awdl0 link-local address')
    def terminate(_sig, _frame):
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, terminate)
    signal.signal(signal.SIGHUP, terminate)
    try:
        return run(a.source, engine, a.duration)
    except KeyboardInterrupt:
        return 130
    except (OSError, RuntimeError) as e:
        print(f'P3c3 discovery probe failed: {type(e).__name__}', flush=True)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
