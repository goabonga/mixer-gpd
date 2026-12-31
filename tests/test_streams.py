# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>
"""What the daemon plays and records, sample by sample, on PCMs that can be slow, stuck or refused (tests/stub_pcm.c), and the mixer that
commands it."""
import array
import concurrent.futures
import contextlib
import ctypes
import fcntl
import mmap
import os
import pty
import select
import signal
import socket
import struct
import subprocess
import tempfile
import termios
import threading
import time

DAEMON = os.environ.get('MIXER_DAEMON_BIN', './build/mixer-daemon')
STUB = os.path.abspath(os.environ.get('STUB_PCM', './build/libasound_module_pcm_stub.so'))
MIXER = os.environ.get('MIXER_BIN', './build/mixer')
STUB_CARD = os.path.abspath(os.environ.get('STUB_CTL', './build/libasound_module_ctl_stub.so'))
HEADSET = '01020304050601'
HEADSET_TEXT = '06:05:04:03:02:01'
SPEAKER = 'AABBCCDDEEFF01'
SPEAKER_TEXT = 'FF:EE:DD:CC:BB:AA'
RING = 9600  # frames: 200 ms, what applications ask for
PLAY, ACCEPT, REFUSE, TICK, LIST, STATE, SET, OK, OUTPUT, CAPTURE, INPUT, ROUTES = range(1, 13)
AUTO, ONLY_CARD, ONLY_DEVICE, DEFAULT = range(4)
OF_APP, LIST_ROUTES = 0x100, 0x200
CARD_MIC, HEADSET_MIC = 1000, 2000


class ClientInfo(ctypes.Structure):
    _fields_ = [('id', ctypes.c_char * 40), ('name', ctypes.c_char * 32), ('pid', ctypes.c_int32),
                ('percent', ctypes.c_int32), ('muted', ctypes.c_int32), ('rms_db', ctypes.c_float),
                ('peak_db', ctypes.c_float)]


class Accept(ctypes.Structure):
    _fields_ = [('frames', ctypes.c_uint32), ('id', ctypes.c_char * 40)]


class State(ctypes.Structure):
    _fields_ = [('count', ctypes.c_uint32), ('clipped', ctypes.c_uint32), ('output_open', ctypes.c_int32),
                ('rms_db', ctypes.c_float), ('peak_db', ctypes.c_float), ('output_mode', ctypes.c_int32),
                ('output_addr', ctypes.c_char * 15), ('input_mode', ctypes.c_int32),
                ('input_addr', ctypes.c_char * 15), ('clients', ClientInfo * 16)]


class Set(ctypes.Structure):
    _fields_ = [('id', ctypes.c_char * 40), ('percent', ctypes.c_int32), ('muted', ctypes.c_int32)]


class Choice(ctypes.Structure):
    _fields_ = [('mode', ctypes.c_int32), ('addr', ctypes.c_char * 15), ('id', ctypes.c_char * 40)]


class Route(ctypes.Structure):
    _fields_ = [('id', ctypes.c_char * 40), ('mode', ctypes.c_int32), ('addr', ctypes.c_char * 15),
                ('plays', ctypes.c_int32), ('plays_addr', ctypes.c_char * 15)]


class Routes(ctypes.Structure):
    _fields_ = [('count', ctypes.c_uint32), ('apps', Route * 16)]


class Payload(ctypes.Union):
    _fields_ = [('frames', ctypes.c_uint32), ('accept', Accept), ('error', ctypes.c_int32), ('state', State),
                ('set', Set), ('choice', Choice), ('routes', Routes)]


class Message(ctypes.Structure):
    """mg_msg, as the programs already installed know it: its size is part of the protocol."""
    _fields_ = [('version', ctypes.c_uint32), ('type', ctypes.c_uint32), ('u', Payload)]


def wait_until(condition, seconds=5.0):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if condition():
            return True
        time.sleep(.01)
    return bool(condition())


class Connection:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.socket.settimeout(5)
        self.socket.connect(path)

    def ask(self, kind, **payload):
        message = Message(version=1, type=kind)
        for name, value in payload.items():
            setattr(message.u, name, value)
        self.socket.send(bytes(message))
        while True:
            data, descriptors, _, _ = socket.recv_fds(self.socket, ctypes.sizeof(Message), 1)
            reply = Message.from_buffer_copy(data)
            if reply.type != TICK:
                return reply, descriptors

    def close(self):
        self.socket.close()


class Stream(Connection):
    """An application that plays or records, as the ALSA plugin does: a ring in shared memory."""

    def __init__(self, path, kind):
        super().__init__(path)
        reply, descriptors = self.ask(kind, frames=RING)
        assert reply.type == ACCEPT, reply.type
        self.id = reply.u.accept.id.decode()
        self.memory = mmap.mmap(descriptors[0], 32 + 4 * RING)
        os.close(descriptors[0])
        self.stopping = threading.Event()
        self.thread = None

    def run(self, on=True):
        struct.pack_into('=I', self.memory, 8, int(on))

    @property
    def written(self):
        return struct.unpack_from('=Q', self.memory, 16)[0]

    @property
    def consumed(self):
        return struct.unpack_from('=Q', self.memory, 24)[0]

    def feed(self, frames):
        """Keeps the ring full with frames (bytes), over and over, until stopped."""
        def loop():
            position = 0
            while not self.stopping.is_set():
                room = RING - (self.written - self.consumed)
                start = self.written % RING
                count = min(room, RING - start, len(frames) // 4 - position)
                if count:
                    self.memory[32 + 4 * start:32 + 4 * (start + count)] = frames[4 * position:4 * (position + count)]
                    position = (position + count) % (len(frames) // 4)
                    struct.pack_into('=Q', self.memory, 16, self.written + count)
                else:
                    time.sleep(.005)
        self.thread = threading.Thread(target=loop, daemon=True)
        self.thread.start()
        wait_until(lambda: self.written >= RING)
        self.run()
        return self

    def advances(self, seconds=.4):
        """Whether the audio is taken at about the real rate."""
        before = self.consumed
        time.sleep(seconds)
        return self.consumed - before > 48000 * seconds * .6

    def heard(self):
        """The last frame recorded."""
        written = self.written
        struct.pack_into('=Q', self.memory, 24, written)
        return struct.unpack_from('=h', self.memory, 32 + 4 * ((written - 1) % RING))[0] if written else None

    def stop(self):
        self.stopping.set()
        if self.thread:
            self.thread.join()
        self.close()


def constant(value):
    return struct.pack('=hh', value, value) * 4800


def snapshot(*devices):
    lines = ['state\t0\t1\t0\t0\t0\t0\t0']
    lines += [f'audio\t{address}\t{state}\t40\tDevice {address[:2]}' for address, state in devices]
    return '\n'.join(lines + ['end', '']).encode()


class Daemon:
    """The daemon on stub PCMs in a directory of its own, with a fake bluetooth-daemon."""

    def __init__(self, directory, devices=()):
        self.directory = directory
        self.path = os.path.join(directory, 'daemon.sock')
        self.log = os.path.join(directory, 'log')
        self.choices = os.path.join(directory, 'choices')
        self.bluetooth = socket.socket(socket.AF_UNIX)
        self.bluetooth.bind(os.path.join(directory, 'bluetooth.sock'))
        self.bluetooth.listen(4)
        self.clients = []
        self.snapshot = snapshot(*devices)
        threading.Thread(target=self.accept, daemon=True).start()
        with open(os.path.join(directory, 'alsa.conf'), 'w') as conf:
            conf.write(f'pcm_type.stub {{ lib "{STUB}" }}\n')
            conf.write(f'ctl_type.stub {{ lib "{STUB_CARD}" }}\nctl.stub {{ type stub }}\n')
            conf.write(f'pcm.card {{ type stub dir "{directory}" name "card" }}\n')
            conf.write(f'pcm.card_mic {{ type stub dir "{directory}" name "card_mic" value {CARD_MIC} }}\n')
            conf.write(f'pcm.bluetooth_out {{ type stub dir "{directory}" name "any" }}\n')
            for name, value in (('device', 0), ('device_mic', HEADSET_MIC)):
                prefix = 'mic-' if value else ''
                conf.write(f'pcm.{name} {{ @args [ ADDRESS ] @args.ADDRESS {{ type string }}\n'
                           f' type stub dir "{directory}" value {value}\n'
                           f' name {{ @func concat strings [ "{prefix}" $ADDRESS ] }} }}\n')
        self.environment = dict(os.environ, ALSA_CONFIG_PATH=os.path.join(directory, 'alsa.conf'),
                                MIXER_SOCKET=self.path,
                                MIXER_BLUETOOTH_SOCKET=os.path.join(directory, 'bluetooth.sock'))
        self.streams = []
        self.start()

    def start(self):
        with open(self.log, 'w') as log:
            self.process = subprocess.Popen(
                [DAEMON, '--socket', self.path, '--device', 'card', '--bluetooth-address-pcm', 'device',
                 '--input-device', 'card_mic', '--bluetooth-input-address-pcm', 'device_mic',
                 '--state', self.choices],
                stderr=log, env=self.environment)
        assert wait_until(lambda: self.clients)
        assert wait_until(lambda: os.path.exists(self.path))
        self.control = Connection(self.path)

    def restart(self):
        self.clients.clear()
        self.streams.clear()
        with contextlib.suppress(FileNotFoundError):
            os.unlink(self.path)
        self.start()

    def accept(self):
        """The fake bluetooth-daemon: whoever connects gets the devices."""
        with contextlib.suppress(OSError):
            while True:
                client, _ = self.bluetooth.accept()
                with contextlib.suppress(OSError):
                    client.sendall(self.snapshot)
                self.clients.append(client)

    def devices(self, *devices):
        self.snapshot = snapshot(*devices)
        for client in self.clients:
            with contextlib.suppress(OSError):  # a command that ended
                client.sendall(self.snapshot)

    def mixer(self, *arguments):
        """Runs the mixer on this daemon, with a card that is not there either."""
        return subprocess.run([MIXER, '--card', 'stub', *arguments], capture_output=True, text=True, timeout=10,
                              env=self.environment)

    def tell(self, name, what, on=True):
        path = os.path.join(self.directory, f'{name}.{what}')
        if on:
            open(path, 'w').close()
        else:
            os.unlink(path)

    def is_there(self, name, what):
        return os.path.exists(os.path.join(self.directory, f'{name}.{what}'))

    def played(self, name):
        """The left samples written to a PCM so far."""
        path = os.path.join(self.directory, f'{name}.raw')
        if not os.path.exists(path):
            return array.array('h')
        with open(path, 'rb') as raw:
            data = raw.read()
        return array.array('h', data[:len(data) // 4 * 4])[::2]

    def player(self, frames):
        self.streams.append(Stream(self.path, PLAY).feed(frames))
        return self.streams[-1]

    def recorder(self):
        self.streams.append(Stream(self.path, CAPTURE))
        self.streams[-1].run()
        return self.streams[-1]

    def state(self):
        reply, _ = self.control.ask(LIST)
        assert reply.type == STATE
        return reply.u.state

    def answers(self):
        """The longest of a few exchanges with the daemon, in seconds."""
        longest = 0
        for _ in range(20):
            started = time.monotonic()
            self.state()
            longest = max(longest, time.monotonic() - started)
            time.sleep(.01)
        return longest

    def choose(self, mode, address=None):
        reply, _ = self.control.ask(OUTPUT, choice=Choice(mode=mode, addr=(address or '').encode()))
        assert reply.type == OK

    def route(self, app, mode, address=None):
        """Chooses the output of one application."""
        choice = Choice(mode=OF_APP | mode, addr=(address or '').encode(), id=app.id.encode())
        reply, _ = self.control.ask(OUTPUT, choice=choice)
        assert reply.type == OK, reply.u.error

    def routes(self):
        """What was chosen for each application, and where it plays."""
        reply, _ = self.control.ask(OUTPUT, choice=Choice(mode=LIST_ROUTES))
        assert reply.type == ROUTES
        return {app.id.decode(): (app.mode, app.addr.decode(), app.plays, app.plays_addr.decode())
                for app in reply.u.routes.apps[:reply.u.routes.count]}

    def hears(self, name, value, seconds=5):
        """Waits until a PCM plays value, and nothing else."""
        return wait_until(lambda: set(self.played(name)[-480:]) == {value}, seconds)

    def silent(self, name, seconds=.3):
        """Whether a PCM plays no application any more."""
        before = len(self.played(name))
        time.sleep(seconds)
        return not any(self.played(name)[before:])

    def choose_input(self, address=None):
        choice = Choice(mode=1, addr=address.encode()) if address else Choice(mode=0)
        reply, _ = self.control.ask(INPUT, choice=choice)
        assert reply.type == OK

    def lines(self):
        with open(self.log) as log:
            return log.read().splitlines()

    def stop(self):
        """Ends the daemon as systemd does, and returns how long it took."""
        for stream in self.streams:
            stream.stop()
        self.control.close()
        started = time.monotonic()
        self.process.send_signal(signal.SIGTERM)
        status = self.process.wait(timeout=10)
        assert status == 0, (status, self.lines())
        return time.monotonic() - started

    def abandon(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        self.bluetooth.shutdown(socket.SHUT_RDWR)
        self.bluetooth.close()
        for client in self.clients:
            client.close()


@contextlib.contextmanager
def daemon(*devices):
    with tempfile.TemporaryDirectory(prefix='mg_streams_') as directory:
        d = Daemon(directory, devices)
        try:
            yield d
            if d.process.poll() is None:
                d.stop()
        except BaseException:
            print('\n'.join(d.lines()))
            raise
        finally:
            d.abandon()


def test_slow_microphone():
    """The microphone of a headset takes seconds to open: nothing else waits for it."""
    with daemon((HEADSET, 'ready')) as d:
        microphone = f'mic-{HEADSET_TEXT}'
        recorder = d.recorder()
        assert wait_until(lambda: recorder.heard() == CARD_MIC)
        d.choose(ONLY_CARD)
        player = d.player(constant(5000))
        assert wait_until(player.advances)
        d.tell(microphone, 'slow')
        d.choose_input(HEADSET)
        time.sleep(.2)
        assert player.advances(1), 'the sound stops while the microphone opens'
        assert d.answers() < .1
        d.tell(microphone, 'slow', False)
        assert wait_until(lambda: recorder.heard() == HEADSET_MIC)
        # changing one's mind while it opens
        d.choose_input()
        assert wait_until(lambda: recorder.heard() == CARD_MIC)
        d.tell(microphone, 'slow')
        d.choose_input(HEADSET)
        time.sleep(.2)
        d.choose_input()
        assert wait_until(lambda: recorder.heard() == CARD_MIC)
        d.tell(microphone, 'slow', False)
        time.sleep(.2)
        assert recorder.heard() == CARD_MIC
        assert not d.is_there(microphone, 'twice') and not d.is_there('card_mic', 'twice')


def test_stop_with_a_stuck_microphone():
    """A microphone that never opens does not keep the daemon from ending."""
    with daemon((HEADSET, 'ready')) as d:
        d.tell(f'mic-{HEADSET_TEXT}', 'slow')
        d.choose_input(HEADSET)
        d.recorder()
        time.sleep(.3)
        assert d.stop() < 4


def test_slow_output():
    """A headset takes seconds to open: the application goes on where it is, then moves without losing a sample."""
    with daemon() as d:
        ramp = array.array('h', [v for i in range(1, 30001) for v in (i, i)]).tobytes()
        player = d.player(ramp)
        assert wait_until(player.advances)
        d.tell('any', 'slow')
        d.devices((HEADSET, 'ready'))
        time.sleep(.2)
        assert player.advances(1), 'the sound stops while the headset opens'
        assert d.answers() < .1
        d.tell('any', 'slow', False)
        assert wait_until(lambda: any(d.played('any')))
        assert player.advances()
        card, headset = d.played('card'), d.played('any')
        joined = [v for v in card if v] + [v for v in headset if v]
        assert all(b == a % 30000 + 1 for a, b in zip(joined, joined[1:])), 'samples are lost in the move'
        assert wait_until(lambda: not d.is_there('card', 'open')), 'the card stays open'
        # it goes: the card takes over at once
        d.devices()
        assert wait_until(lambda: d.is_there('card', 'open') and player.advances(.2), 2)
        assert wait_until(lambda: not d.is_there('any', 'open'))


def test_output_that_stops():
    """A headset that takes no more audio, one that holds its thread, and one that fails: the card takes over."""
    for trouble in ('hold', 'stuck', 'gone'):
        with daemon((HEADSET, 'ready')) as d:
            player = d.player(constant(5000))
            assert d.hears('any', 5000)
            d.tell('any', trouble)
            started = time.monotonic()
            assert wait_until(lambda: d.hears('card', 5000, .1), 6), trouble
            assert time.monotonic() - started < 5
            assert player.advances() and d.answers() < .1
            # well again, it is used again
            d.tell('any', trouble, False)
            played = len(d.played('any'))
            assert wait_until(lambda: len(d.played('any')) > played and d.hears('any', 5000, .1), 10), trouble
            assert not d.is_there('any', 'twice')


def test_stop_with_a_stuck_output():
    """An output that never opens, or never returns, does not keep the daemon from ending."""
    for trouble in ('slow', 'stuck'):
        with daemon((HEADSET, 'ready')) as d:
            d.tell('any', trouble)
            d.player(constant(5000))
            time.sleep(.5)
            assert d.stop() < 4, trouble


def test_several_devices():
    """Automatic keeps the device it plays on when another comes; idle, it takes the last one that came."""
    with daemon((HEADSET, 'ready')) as d:
        player = d.player(constant(5000))
        assert d.hears('any', 5000)
        d.devices((HEADSET, 'streaming'), (SPEAKER, 'ready'))
        time.sleep(.5)
        assert d.hears('any', 5000) and not d.played(SPEAKER_TEXT)
        # chosen by its address, it is the same output: not opened again
        d.choose(ONLY_DEVICE, HEADSET)
        time.sleep(.3)
        assert player.advances() and not d.played(HEADSET_TEXT)
        d.choose(AUTO)
        d.devices((SPEAKER, 'ready'))
        assert d.hears(SPEAKER_TEXT, 5000) or d.hears('any', 5000)
        assert wait_until(player.advances)
    with daemon((HEADSET, 'ready')) as d:
        d.devices((HEADSET, 'ready'), (SPEAKER, 'ready'))
        time.sleep(.2)
        d.player(constant(5000))
        assert d.hears(SPEAKER_TEXT, 5000) and not d.played('any') and not d.played(HEADSET_TEXT)


def test_application_outputs():
    """Each application is heard on its output and only there, whatever happens to the others."""
    with daemon((HEADSET, 'ready'), (SPEAKER, 'ready')) as d:
        d.choose(ONLY_CARD)
        first, second, third = (d.player(constant(v)) for v in (1000, 200, 30))
        assert d.hears('card', 1230)
        d.route(second, ONLY_DEVICE, HEADSET)
        d.route(third, ONLY_DEVICE, SPEAKER.lower())
        assert d.hears('card', 1000) and d.hears(HEADSET_TEXT, 200) and d.hears(SPEAKER_TEXT, 30)
        assert d.routes() == {first.id: (DEFAULT, '', ONLY_CARD, ''),
                              second.id: (ONLY_DEVICE, HEADSET, ONLY_DEVICE, HEADSET),
                              third.id: (ONLY_DEVICE, SPEAKER.lower(), ONLY_DEVICE, SPEAKER.lower())}
        assert set(d.played(HEADSET_TEXT)) <= {0, 200} and set(d.played(SPEAKER_TEXT)) <= {0, 30}
        # its volume and its mute follow it
        d.control.ask(SET, set=Set(id=second.id.encode(), percent=-1, muted=1))
        assert d.hears(HEADSET_TEXT, 0) and d.hears('card', 1000)
        d.control.ask(SET, set=Set(id=second.id.encode(), percent=-1, muted=0))
        assert d.hears(HEADSET_TEXT, 200)
        # a headset that stops holds back neither the others nor the daemon
        d.tell(HEADSET_TEXT, 'stuck')
        time.sleep(.2)
        assert first.advances(1) and third.advances() and d.answers() < .1
        # the card stands in for it, and it comes back by itself
        assert wait_until(lambda: d.hears('card', 1200, .1), 6)
        d.tell(HEADSET_TEXT, 'stuck', False)
        assert wait_until(lambda: d.hears('card', 1000, .1), 12) and d.hears(HEADSET_TEXT, 200)
        d.devices((SPEAKER, 'ready'))
        assert d.hears('card', 1200)
        assert d.routes()[second.id] == (ONLY_DEVICE, HEADSET, ONLY_CARD, '')
        d.devices((SPEAKER, 'ready'), (HEADSET, 'ready'))
        assert d.hears(HEADSET_TEXT, 200) and d.hears('card', 1000)
        assert d.routes()[second.id] == (ONLY_DEVICE, HEADSET, ONLY_DEVICE, HEADSET)
        # the default changes: only those that follow it move
        d.choose(ONLY_DEVICE, SPEAKER)
        assert d.hears(SPEAKER_TEXT, 1030) and d.hears(HEADSET_TEXT, 200)
        assert wait_until(lambda: not d.is_there('card', 'open')), 'the card stays open'
        d.route(first, ONLY_CARD)
        assert d.hears('card', 1000) and d.hears(SPEAKER_TEXT, 30)
        d.route(first, DEFAULT)
        assert d.hears(SPEAKER_TEXT, 1030)
        for name in ('card', HEADSET_TEXT, SPEAKER_TEXT):
            assert not d.is_there(name, 'twice'), name


def test_shared_output():
    """Automatic and an address that are the same device share one output."""
    with daemon((HEADSET, 'ready')) as d:
        first, second = d.player(constant(1000)), d.player(constant(200))
        assert d.hears('any', 1200)
        d.route(second, ONLY_DEVICE, HEADSET)
        time.sleep(.3)
        assert d.hears('any', 1200) and not d.played(HEADSET_TEXT)
        # automatic comes to a device that an application already has
        d.choose(ONLY_CARD)
        assert d.hears('card', 1000) and d.hears('any', 200)
        d.choose(AUTO)
        assert d.hears('any', 1200) and not d.played(HEADSET_TEXT)
        assert first.advances() and not d.is_there('any', 'twice')


def test_output_is_remembered():
    """The output of an application is kept by its name; one that waits starts where it was sent."""
    with daemon((HEADSET, 'ready')) as d:
        d.choose(ONLY_CARD)
        player = d.player(constant(1000))
        assert d.hears('card', 1000)
        player.run(False)
        time.sleep(.2)
        played = len([v for v in d.played('card') if v])
        d.route(player, ONLY_DEVICE, HEADSET)
        time.sleep(.2)
        player.run()
        assert d.hears(HEADSET_TEXT, 1000)
        assert len([v for v in d.played('card') if v]) == played, 'it is heard where it was before'
        player.stop()
        assert wait_until(lambda: not d.routes())
        again = d.player(constant(1000))
        assert again.id == player.id and d.routes()[again.id][:2] == (ONLY_DEVICE, HEADSET)
        played = len([v for v in d.played('card') if v])
        assert d.hears(HEADSET_TEXT, 1000) and len([v for v in d.played('card') if v]) == played


def test_choices_outlive_the_daemon():
    """The next daemon plays each application where the last one did, with its volume."""
    with daemon((HEADSET, 'ready')) as d:
        d.choose(ONLY_CARD)
        player = d.player(constant(1000))
        assert d.hears('card', 1000)
        d.route(player, ONLY_DEVICE, HEADSET)
        assert d.mixer('--set', player.id, 'mute').returncode == 0
        # it is written while the daemon runs, for the day it does not end well
        assert wait_until(lambda: os.path.exists(d.choices) and 'muted' in open(d.choices).read())
        assert d.mixer('--set', player.id, 'unmute').returncode == 0
        d.stop()
        d.restart()
        assert d.state().output_mode == ONLY_CARD
        played = len([v for v in d.played('card') if v])
        again = d.player(constant(1000))
        assert again.id == player.id and d.routes()[again.id][:2] == (ONLY_DEVICE, HEADSET)
        assert d.hears(HEADSET_TEXT, 1000), 'unmuted just before the end'
        assert len([v for v in d.played('card') if v]) == played


def test_foreign_choices_file():
    """A file that is not one of the daemon is told about, and left alone."""
    with daemon() as d:
        d.stop()
        with open(d.choices, 'w') as file:
            file.write('something else\n')
        d.restart()
        d.choose(ONLY_CARD)
        d.stop()
        assert any('Cannot read ' + d.choices in line for line in d.lines())
        with open(d.choices) as file:
            assert file.read() == 'something else\n'


def test_without_card():
    """No card: its applications go on in silence, and the ones of a headset are heard."""
    with daemon((HEADSET, 'ready')) as d:
        d.tell('card', 'refuse')
        d.choose(ONLY_CARD)
        first, second = d.player(constant(1000)), d.player(constant(200))
        d.route(second, ONLY_DEVICE, HEADSET)
        assert wait_until(first.advances) and d.hears(HEADSET_TEXT, 200)
        d.tell('card', 'refuse', False)
        assert d.hears('card', 1000)


def test_refused_routes():
    with daemon() as d:
        player = d.player(constant(1000))
        for error, choice in ((22, Choice(mode=OF_APP | AUTO, id=player.id.encode())),
                              (22, Choice(mode=OF_APP | 9, id=player.id.encode())),
                              (22, Choice(mode=OF_APP | ONLY_DEVICE, addr=b'xyz', id=player.id.encode())),
                              (22, Choice(mode=DEFAULT)),
                              (2, Choice(mode=OF_APP | ONLY_CARD, id=b'nobody-1'))):
            reply, _ = d.control.ask(OUTPUT, choice=choice)
            assert reply.type == REFUSE and reply.u.error == error, (error, reply.u.error)
        assert d.routes()[player.id][0] == DEFAULT


def test_commands():
    """mixer --app reads and chooses the output of an application of the daemon."""
    with daemon((HEADSET, 'ready')) as d:
        d.choose(ONLY_CARD)
        player = d.player(constant(1000))
        assert d.hears('card', 1000)
        assert f'app {player.id}: ' in d.mixer('--list').stdout
        assert d.mixer('--set', player.id, '40%').stdout == '40 on\n'
        assert d.mixer('--get', player.id).stdout == '40 on\n'
        assert d.mixer('--set', player.id, '100%').returncode == 0
        assert d.mixer('--app', player.id, '--get-output').stdout == 'Default\n'
        assert d.mixer('--app', player.id, '--set-output', 'Device 01').stdout == 'Device 01\n'
        assert d.hears(HEADSET_TEXT, 1000)
        assert d.mixer('--app', player.id, '--get-output').stdout == 'Device 01\n'
        assert d.mixer('--get-output').stdout == 'Card\n', 'the output of the daemon does not change'
        d.devices((HEADSET, 'connecting'))
        assert d.hears('card', 1000)
        assert d.mixer('--app', player.id, '--get-output').stdout == 'Device 01 (on Card)\n'
        refused = d.mixer('--app', player.id, '--set-output', 'Nope')
        assert refused.returncode == 1 and 'Cannot choose the output of' in refused.stderr
        missing = d.mixer('--app', 'nobody-1', '--get-output')
        assert missing.returncode == 1 and 'No control named nobody-1' in missing.stderr
        assert d.mixer('--app', player.id, '--set-output', 'default').stdout == 'Default\n'
        assert d.routes()[player.id][0] == DEFAULT


def test_interface():
    """The select box of an application moves it, says when the card stands in, and closes when it leaves."""
    def screen():
        """What the interface draws from nothing."""
        os.write(master, b'\x0c')
        output, deadline = bytearray(), time.monotonic() + .4
        while time.monotonic() < deadline:
            if select.select([master], [], [], .02)[0]:
                output.extend(os.read(master, 65536))
        return bytes(output)

    with daemon((HEADSET, 'ready')) as d:
        d.choose(ONLY_CARD)
        first, second = d.player(constant(1000)), d.player(constant(200))
        assert d.hears('card', 1200)
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 32, 80, 0, 0))
        interface = subprocess.Popen(
            [MIXER, '--card', 'stub', '--no-meters'], stdin=slave, stdout=slave, stderr=slave,
            env=dict(d.environment, TERM='xterm-256color', LC_ALL='C.UTF-8', XDG_CONFIG_HOME=d.directory))
        os.close(slave)
        try:
            assert b'Speaker' in screen()
            os.write(master, b'2')
            assert second.id.encode() in screen()
            os.write(master, b'\x1bOBo\x1bOF\r')
            assert d.hears(HEADSET_TEXT, 200) and d.hears('card', 1000)
            shown = screen()
            assert b'Device 01' in shown and b'(on Card)' not in shown
            d.devices()
            assert d.hears('card', 1200)
            assert b'Device 01 (on Card)' in screen()
            os.write(master, b'o')
            assert b'Device 01 (absent)' in screen()
            second.stop()
            d.streams.remove(second)
            assert wait_until(lambda: b'absent' not in screen()), 'the box of an application that left'
            os.write(master, b'q')
            assert interface.wait(timeout=5) == 0
        finally:
            interface.kill()
            interface.wait()
            os.close(master)
        assert d.routes() == {first.id: (DEFAULT, '', ONLY_CARD, '')}


if __name__ == '__main__':
    # mostly waiting, each on a daemon of its own
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for result in [pool.submit(function) for name, function in sorted(globals().items())
                       if name.startswith('test_')]:
            result.result()
    print('streams: outputs of applications, slow, stuck, failing and several outputs, slow and stuck microphones, choices kept, commands and interface passed')
