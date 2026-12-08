"""Desktop probe of the CoD4x join steps. For a private test server you run yourself, never a public one.

usage: python cod4x_probe.py <ip> <port>
Written from the observed protocol; no CoD4x code. SPDX-License-Identifier: GPL-3.0-only
"""
import random, socket, struct, sys, time

if len(sys.argv) < 3:
    sys.exit(__doc__)
SERVER = (sys.argv[1], int(sys.argv[2]))
OOB = b'\xff\xff\xff\xff'
RELIABLE = 0xfffffff0
BS = chr(92)
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(0.05)


def oob(text):
    s.sendto(OOB + text.encode(), SERVER)


def wait_oob(prefix, seconds=3):
    end = time.time() + seconds
    while time.time() < end:
        try:
            p = s.recv(4096)
        except socket.timeout:
            continue
        if p[:4] == OOB:
            print('<- oob', p[4:200])
            if p[4:].startswith(prefix.encode()) or p[4:].startswith(b'error'):
                return p[4:]
    return None


oob('getchallenge 0 ""')
r = wait_oob('challengeResponse')
if not r:
    sys.exit('no challenge')
challenge = int(r.split()[1])
qport = random.randrange(1, 32000)
info = {'protocol': '21', 'challenge': challenge, 'qport': qport, 'name': 'CoD4PS2', 'xver': 'CoD4PS2', 'rate': '25000', 'snaps': '20'}
oob('connect "' + ''.join(f'{BS}{k}{BS}{v}' for k, v in info.items()) + '"')
r = wait_oob('connectResponse')
if not r or not r.startswith(b'connectResponse'):
    sys.exit('not connected')

rx_next, rx_frags, rx_stream = 0, {}, b''
tx_frags, tx_seq, tx_acked = {}, 0, 0
out_seq = 0
messages = []


def reliable_packet(seq, data):
    p = struct.pack('<IHiiB', RELIABLE, qport, seq, rx_next, 0) + b'\0' + struct.pack('<HH', 20, len(data)) + data
    s.sendto(p, SERVER)


def reliable_send(command, body):
    global tx_seq
    payload = struct.pack('<ii', len(body) + 4, command) + body
    for i in range(0, len(payload), 1200):
        tx_frags[tx_seq] = payload[i:i + 1200]
        tx_seq += 1


def netchan_idle():
    """A sequenced packet with no commands: serverId 0 makes the server send the game state."""
    global out_seq
    out_seq += 1
    s.sendto(struct.pack('<IHiiii', out_seq, qport, 0, 0, 0, 0), SERVER)


def handle(msg):
    command = struct.unpack_from('<i', msg, 0)[0]
    body = msg[4:]
    print(f'<- reliable command {command}, {len(body)} bytes: {body[:80]!r}')
    messages.append((command, body))
    if command == 8:          # steam: we have none, which the stock CoD4x client also reports this way
        # server steam id (8 bytes), sub-command (0 = authorise), text; answer the first "waiting"
        if body[8:12] == bytes(4) and body[12:].startswith(b'waiting') and tx_seq == 0:
            reliable_send(8, bytes([1, 0]))
    elif command == 9:        # stats request: we have none
        reliable_send(9, bytes([0]))


seq_kinds = {}
start = last_idle = last_tx = time.time()
while time.time() - start < 75:  # the server gives up on authorisation within this time
    now = time.time()
    if now - last_idle > 0.1:
        last_idle = now
        netchan_idle()
    if now - last_tx > 0.1:
        last_tx = now
        if tx_acked < tx_seq:
            reliable_packet(tx_acked, tx_frags[tx_acked])
        else:
            reliable_packet(-1, b'')
    try:
        p = s.recv(4096)
    except socket.timeout:
        continue
    if p[:4] == OOB:
        print('<- oob', p[4:200])
        if p[4:].startswith(b'disconnect') or p[4:].startswith(b'error'):
            break
        continue
    seq = struct.unpack_from('<I', p, 0)[0]
    if seq != RELIABLE:
        seq_kinds['netchan'] = seq_kinds.get('netchan', 0) + 1
        continue
    _, _, frag, ack, flags, nsel = struct.unpack_from('<IHiiBB', p, 0)
    at = 16 + 4 * nsel
    window, size = struct.unpack_from('<HH', p, at)
    tx_acked = max(tx_acked, ack)
    if frag >= 0 and frag >= rx_next:
        rx_frags[frag] = p[at + 4:at + 4 + size]
        while rx_next in rx_frags:
            rx_stream += rx_frags.pop(rx_next)
            rx_next += 1
        while len(rx_stream) >= 4:
            n = struct.unpack_from('<i', rx_stream, 0)[0]
            if len(rx_stream) < 4 + n:
                break
            handle(rx_stream[4:4 + n])
            rx_stream = rx_stream[4 + n:]

print('netchan packets:', seq_kinds, 'reliable fragments in:', rx_next, 'out acked:', tx_acked, 'of', tx_seq)
if any(c == 1 for c, _ in messages):
    print('the server sent a game state')
oob('disconnect')
