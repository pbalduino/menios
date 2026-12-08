#!/usr/bin/env python3
"""Validate DNS against a controlled Ethernet peer, including TCP and policy reload."""
import argparse
from collections import Counter
from pathlib import Path
import select
import socket
import struct
import tempfile
import threading
from qemu_network_image import network_image
from qemu_network_validation import boot
from qemu_stack_validation import checksum


def wire_name(name):
    return b''.join(bytes([len(part)]) + part.encode() for part in name.split('.')) + b'\0'


def question(packet):
    position, parts = 12, []
    while packet[position]:
        count = packet[position]
        assert count <= 63
        parts.append(packet[position+1:position+1+count].decode().lower())
        position += count+1
    position += 1
    kind, klass = struct.unpack('!HH', packet[position:position+4])
    assert klass == 1 and position+4 == len(packet)
    return '.'.join(parts), kind


class Peer:
    def __init__(self, endpoint, guest, index=0):
        self.endpoint, self.guest, self.index = endpoint, guest, index
        self.counts = Counter()
        self.connections = {}
        self.mac = bytes.fromhex('020000000001')
        self.guest_mac = bytes.fromhex(f'5254001234{0x56+index:02x}')

    def ip(self, source, destination, protocol, payload):
        header = bytearray(struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20+len(payload), 0, 0x4000,
                                       64, protocol, 0, source, destination))
        header[10:12] = struct.pack('!H', checksum(header))
        self.endpoint.sendto(self.guest_mac+self.mac+b'\x08\x00'+header+payload, self.guest)

    def udp(self, source, destination, port, packet, source_port=53):
        payload = bytearray(struct.pack('!HHHH', source_port, port, len(packet)+8, 0)+packet)
        pseudo = source+destination+b'\x00\x11'+struct.pack('!H', len(payload))
        payload[6:8] = struct.pack('!H', checksum(pseudo+payload) or 65535)
        self.ip(source, destination, 17, payload)

    def tcp(self, state, flags=0x10, data=b''):
        payload = bytearray(struct.pack('!HHIIBBHHH', 53, state['port'], state['send'], state['receive'],
                                        0x50, flags, 8192, 0, 0)+data)
        pseudo = state['server']+state['client']+b'\x00\x06'+struct.pack('!H', len(payload))
        payload[16:18] = struct.pack('!H', checksum(pseudo+payload))
        self.ip(state['server'], state['client'], 6, payload)
        state['send'] = (state['send']+len(data)+bool(flags & 2)+bool(flags & 1)) & 0xffffffff

    def answer(self, query, server, tcp=False):
        name, kind = question(query)
        key = ('tcp' if tcp else 'udp', name, server[-1])
        self.counts[key] += 1
        if name == 'timeout.test' or (name == 'retry.test' and self.counts[key] == 1):
            return None
        result = bytearray(query)
        result[2:4] = b'\x81\x80'
        if name == 'tcp.test' and not tcp:
            result[2] |= 2
            return result
        if name == 'missing.test':
            result[3] |= 3
            return result
        result[6:8] = struct.pack('!H', 2 if name == 'alias.test' else 1)
        ttl = 1 if name == 'normal.test' else 60
        value = bytes([192, 0, 2, 43 if self.index or server[-1] == 99 else 42])
        owner = b'\xc0\x0c'
        if name == 'bad.test':
            owner = struct.pack('!H', 0xc000 | len(result))
        if name == 'alias.test':
            target = wire_name('final.test')
            result += owner+struct.pack('!HHIH', 5, 1, ttl, len(target))+target
            owner = target
        if kind == 12:
            value = wire_name('host.test')
        result += owner+struct.pack('!HHIH', kind, 1, ttl, len(value))+value
        return result

    def frame(self, frame):
        if frame[12:14] == b'\x08\x06':
            if frame[20:22] == b'\x00\x01' and frame[38:42] in (bytes([10, 0, 2+self.index, 2]), bytes([10, 0, 2+self.index, 99])):
                reply = frame[6:12]+self.mac+b'\x08\x06'+struct.pack('!HHBBH', 1, 0x800, 6, 4, 2)
                reply += self.mac+frame[38:42]+frame[6:12]+frame[28:32]
                self.endpoint.sendto(reply, self.guest)
            return
        if frame[12:14] != b'\x08\x00':
            return
        ip = frame[14:]
        assert ip[0] == 0x45 and checksum(ip[:20]) == 0
        payload = ip[20:int.from_bytes(ip[2:4], 'big')]
        client, server = ip[12:16], ip[16:20]
        if ip[9] not in (6, 17):
            return
        assert checksum(client+server+bytes([0, ip[9]])+struct.pack('!H', len(payload))+payload) == 0
        port, destination = struct.unpack('!HH', payload[:4])
        assert destination == 53
        if ip[9] == 17:
            query = payload[8:]
            answer = self.answer(query, server)
            if answer is None:
                return
            if question(query)[0] == 'source.test':
                self.udp(server, client, port, answer, source_port=54)
                wrong = bytearray(answer)
                wrong[0] ^= 1
                self.udp(server, client, port, wrong)
            self.udp(server, client, port, answer)
            return
        sequence, ack = struct.unpack('!II', payload[4:12])
        flags = payload[13]
        key = (client, server, port)
        if flags & 4:
            self.connections.pop(key, None)
            return
        if flags & 2:
            state = dict(client=client, server=server, port=port, send=0x54321000,
                         receive=(sequence+1) & 0xffffffff, data=bytearray(), answered=False)
            self.connections[key] = state
            self.tcp(state, 0x12)
            return
        state = self.connections.get(key)
        if state is None:
            return
        data = payload[(payload[12] >> 4)*4:]
        if sequence == state['receive']:
            state['receive'] = (state['receive']+len(data)+bool(flags & 1)) & 0xffffffff
            state['data'].extend(data)
        if data or flags & 1:
            self.tcp(state)
        request = state['data']
        if not state['answered'] and len(request) >= 2 and len(request) >= 2+int.from_bytes(request[:2], 'big'):
            state['answered'] = True
            answer = self.answer(bytes(request[2:]), server, tcp=True)
            assert answer is not None
            framed = struct.pack('!H', len(answer))+answer
            # Deliberately split the two-byte length prefix and the DNS header.
            self.tcp(state, 0x18, framed[:1])
            self.tcp(state, 0x18, framed[1:7])
            self.tcp(state, 0x19, framed[7:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, default=Path('menios.hdd'))
    args = parser.parse_args()
    out = Path(tempfile.mkdtemp(prefix='menios-dns-')).resolve()
    print(f'Artifacts: {out}', flush=True)
    policy = 'version=1\n[eth0]\nmethod=static\naddress=10.0.2.15\nnetmask=255.255.255.0\ndns=10.0.2.2\n'
    image = network_image(args.image, out, policy)
    stop = threading.Event()
    failures = []
    with tempfile.TemporaryDirectory(prefix='mdns-', dir='/tmp') as directory:
        endpoints, peers, network = [], [], []
        for index in range(2):
            endpoint = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
            endpoint.bind(f'{directory}/host{index}')
            endpoints.append(endpoint)
            peers.append(Peer(endpoint, f'{directory}/guest{index}', index))
            network += ['-netdev', f'dgram,id=net{index},local.type=unix,local.path={directory}/guest{index},'
                        f'remote.type=unix,remote.path={directory}/host{index}', '-device',
                        f'e1000,netdev=net{index},mac=52:54:00:12:34:{0x56+index:02x}']

        def serve():
            while not stop.is_set():
                try:
                    ready, _, _ = select.select(endpoints, [], [], .1)
                    for endpoint in ready:
                        peers[endpoints.index(endpoint)].frame(endpoint.recv(65536))
                except Exception as error:
                    failures.append(error)
                    print(f'Peer error: {error!r}', flush=True)
                    return

        worker = threading.Thread(target=serve, daemon=True)
        worker.start()
        try:
            boot(image, out, 'dns', 'dns', marker='STACK PASS: DNS', network_args=network)
        finally:
            stop.set()
            worker.join(2)
            for endpoint in endpoints:
                endpoint.close()
        if failures:
            raise failures[0]
        peer = peers[0]
        assert peer.counts[('udp', 'normal.test', 2)] == 2, peer.counts
        assert peer.counts[('tcp', 'tcp.test', 2)] == 1, peer.counts
        assert peer.counts[('udp', 'retry.test', 2)] == 2, peer.counts
        assert peer.counts[('udp', 'timeout.test', 2)] == 2, peer.counts
        assert peer.counts[('udp', 'config.test', 2)] == 2, peer.counts
        assert peer.counts[('udp', 'config.test', 99)] == 2, peer.counts
        assert peers[1].counts[('udp', 'config.test', 53)] == 1, peers[1].counts
        assert peers[1].counts[('tcp', 'tcp.test', 53)] == 1, peers[1].counts
    (out / 'queries.txt').write_text(repr([p.counts for p in peers])+'\n')
    print('PASS native DNS: A/PTR, TTL, CNAME, retries, source/ID checks, TCP framing, policy reload, manual override and two-NIC routes', flush=True)


if __name__ == '__main__':
    main()
