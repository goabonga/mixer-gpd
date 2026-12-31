# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>
"""Command line of the mixer on the demo card: --list, --get, --set, --audio-info."""
import os
import socket
import subprocess
import tempfile
import threading
import time

MIXER = os.environ.get('MIXER_BIN', './build/mixer')


def run(*arguments, env=None):
    return subprocess.run([MIXER, *arguments], capture_output=True, text=True, env=env)


def test_list():
    listed = run('--demo', '--list').stdout
    for line in ('output Speaker: volume=yes mute=yes', 'output Ext Spk: volume=no mute=yes',
                 'output DAC1: volume=yes mute=no', 'input ADC: volume=yes mute=yes',
                 'app mpg123-1: volume=yes mute=yes'):
        assert line in listed, listed


def test_get():
    assert run('--demo', '--get', 'Speaker').stdout == '50 on\n'
    assert run('--demo', '--get', 'DAC1').stdout == '50 -\n'  # a volume without a switch
    assert run('--demo', '--get', 'Ext Spk').stdout == '- on\n'  # a switch without a volume
    assert run('--demo', '--get', 'mpg123-1').stdout == '100 on\n'  # a player of the daemon
    missing = run('--demo', '--get', 'Nope')
    assert missing.returncode == 1 and missing.stdout == ''
    assert 'No control named Nope' in missing.stderr
    assert run('--demo', '--get').returncode == 2  # no name


def test_set():
    for action, expected in (('5%+', '55 on\n'), ('5%-', '45 on\n'), ('30%', '30 on\n'), ('0%', '0 on\n'),
                             ('100%', '100 on\n'), ('toggle', '50 off\n'), ('mute', '50 off\n'),
                             ('unmute', '50 on\n'), ('100%+', '100 on\n'), ('100%-', '0 on\n')):
        result = run('--demo', '--set', 'Speaker', action)
        assert result.returncode == 0 and result.stdout == expected, (action, result)
    assert run('--demo', '--set', 'mpg123-1', '30%-').stdout == '70 on\n'  # a player of the daemon
    for action in ('150%', '5', '5%*', '-5%', '5%+x', 'up', '', '%'):
        result = run('--demo', '--set', 'Speaker', action)
        assert result.returncode == 2 and result.stdout == '', (action, result)
        assert 'Invalid action' in result.stderr, (action, result)
    for name, action in (('DAC1', 'toggle'), ('DAC1', 'mute'), ('Ext Spk', '5%+')):  # no switch, or no volume
        result = run('--demo', '--set', name, action)
        assert result.returncode == 1 and result.stdout == '', (name, action, result)
        assert 'Cannot change' in result.stderr, (name, action, result)
    missing = run('--demo', '--set', 'Nope', 'toggle')
    assert missing.returncode == 1 and 'No control named Nope' in missing.stderr
    assert run('--demo', '--set', 'Speaker').returncode == 2  # no action


class FakeBluetooth:
    """A bluetooth-daemon: sends one snapshot to each client and records its commands."""

    def __init__(self, directory, snapshot):
        self.path = os.path.join(directory, 'bluetooth.sock')
        self.snapshot = snapshot.encode()
        self.commands = []
        self.listener = socket.socket(socket.AF_UNIX)
        self.listener.bind(self.path)
        self.listener.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                client, _ = self.listener.accept()
            except OSError:
                return
            client.sendall(self.snapshot)
            pending = b''
            while True:
                data = client.recv(4096)
                if not data:
                    break
                pending += data
                while b'\n' in pending:
                    line, pending = pending.split(b'\n', 1)
                    self.commands.append(line.decode())
            client.close()

    def wait_for(self, count):
        deadline = time.monotonic() + 3
        while len(self.commands) < count and time.monotonic() < deadline:
            time.sleep(.01)
        return self.commands

    def close(self):
        self.listener.close()


SNAPSHOT = ('state\t0\t1\t0\t0\t0\t0\t0\n'
            'adapter\t00:11:22:33:44:55\tlaptop\n'
            'device\t01020304050601\t5\t0\tHeadset\n'
            'audio\t01020304050601\tstreaming\t40\tHeadset\n'
            'audio\taabbccddeeff01\tready\t70\tKitchen speaker\n'
            'audio\t0a0b0c0d0e0f01\tconnecting\t-1\tNew speaker\n'
            'audio\tbroken\n'
            'future\tsomething\n'
            'end\n')


def with_daemon(action):
    with tempfile.TemporaryDirectory() as directory:
        daemon = FakeBluetooth(directory, SNAPSHOT)
        try:
            action(daemon, dict(os.environ, MIXER_BLUETOOTH_SOCKET=daemon.path))
        finally:
            daemon.close()


def test_bluetooth_demo():
    listed = run('--demo', '--list').stdout
    assert 'output Bluetooth Demo Headset: volume=yes mute=yes' in listed, listed
    assert 'output Bluetooth Demo Speaker: volume=yes mute=yes' in listed, listed
    assert run('--demo', '--get', 'Bluetooth Demo Headset').stdout == '40 on\n'
    assert run('--demo', '--get', 'Bluetooth').stdout == '40 on\n'  # the first device
    assert run('--demo', '--set', 'Bluetooth Demo Speaker', '30%').stdout == '30 on\n'
    assert run('--demo', '--set', 'Bluetooth', '5%-').stdout == '35 on\n'
    assert run('--demo', '--set', 'Bluetooth', 'mute').stdout == '0 off\n'
    assert run('--demo', '--set', 'Bluetooth', 'unmute').stdout == '40 on\n'


def test_bluetooth_daemon():
    def check(daemon, env):
        listed = run('--demo', '--list', env=env).stdout
        assert 'output Bluetooth Headset: volume=yes mute=yes' in listed, listed
        assert 'output Bluetooth Kitchen speaker: volume=yes mute=yes' in listed, listed
        assert 'Demo' not in listed, listed  # the demo devices are only for the demo without a daemon
        assert 'Bluetooth badaddr' not in listed and 'broken' not in listed
        assert run('--demo', '--get', 'Bluetooth', env=env).stdout == '40 on\n'
        assert run('--demo', '--get', 'Bluetooth Kitchen speaker', env=env).stdout == '70 on\n'
        result = run('--demo', '--set', 'Bluetooth Kitchen speaker', '10%-', env=env)
        assert result.returncode == 0 and result.stdout == '60 on\n', result
        result = run('--demo', '--set', 'Bluetooth', 'mute', env=env)
        assert result.returncode == 0 and result.stdout == '0 off\n', result
        assert daemon.wait_for(2) == ['volume aabbccddeeff01 60', 'volume 01020304050601 0'], daemon.commands

    with_daemon(check)


def test_bluetooth_unknown_volume():
    def check(daemon, env):
        assert run('--demo', '--get', 'Bluetooth New speaker', env=env).stdout == '- -\n'
        result = run('--demo', '--set', 'Bluetooth New speaker', '30%', env=env)
        assert result.returncode == 1 and result.stdout == '', result
        assert 'Cannot change' in result.stderr, result
        time.sleep(.1)
        assert daemon.commands == [], daemon.commands

    with_daemon(check)


def test_bluetooth_absent():
    with tempfile.TemporaryDirectory() as directory:
        env = dict(os.environ, MIXER_BLUETOOTH_SOCKET=os.path.join(directory, 'none.sock'))
        started = time.monotonic()
        listed = run('--demo', '--list', env=env).stdout
        assert 'Bluetooth' not in listed and 'app mpg123-1' in listed, listed  # as before
        missing = run('--demo', '--get', 'Bluetooth', env=env)
        assert missing.returncode == 1 and 'No control named Bluetooth' in missing.stderr
        assert time.monotonic() - started < 2, 'a missing daemon must not make the command wait'


def test_output_demo():
    assert run('--demo', '--get-output').stdout == 'Auto\n'
    assert run('--demo', '--set-output', 'card').stdout == 'Card\n'
    assert run('--demo', '--set-output', 'AUTO').stdout == 'Auto\n'
    assert run('--demo', '--set-output', 'Demo Speaker').stdout == 'Demo Speaker\n'
    assert run('--demo', '--set-output', 'Bluetooth Demo Headset').stdout == 'Demo Headset\n'
    assert run('--demo', '--set-output', 'aabbccddeeff01').stdout == 'Demo Speaker\n'
    missing = run('--demo', '--set-output', 'Nope')
    assert missing.returncode == 1 and missing.stdout == ''
    assert 'Cannot choose the output' in missing.stderr
    assert run('--demo', '--set-output').returncode == 2  # no value


def test_app_output_demo():
    def app(*arguments):
        return run('--demo', '--app', 'mpg123-1', *arguments)

    assert app('--get-output').stdout == 'Default\n'
    for value, shown in (('card', 'Card'), ('DEFAULT', 'Default'), ('Demo Speaker', 'Demo Speaker'),
                         ('Bluetooth Demo Headset', 'Demo Headset'), ('aabbccddeeff01', 'Demo Speaker')):
        assert app('--set-output', value).stdout == shown + '\n', value
    for value in ('auto', 'Nope'):  # automatic is a choice of the daemon
        refused = app('--set-output', value)
        assert refused.returncode == 1 and refused.stdout == '', value
        assert 'Cannot choose the output of mpg123-1' in refused.stderr
    assert run('--demo', '--app', 'nobody-1', '--get-output').returncode == 1
    assert run('--demo', '--app', 'Speaker', '--get-output').returncode == 1  # not an application
    assert run('--demo', '--app', 'mpg123-1').returncode == 2  # what about it?


def test_input_demo():
    assert run('--demo', '--get-input').stdout == 'Card\n'
    assert run('--demo', '--set-input', 'Demo Headset').stdout == 'Demo Headset\n'
    assert run('--demo', '--set-input', 'aabbccddeeff01').stdout == 'Demo Speaker\n'
    assert run('--demo', '--set-input', 'card').stdout == 'Card\n'
    for value in ('auto', 'Nope'):  # automatic is for the output only
        refused = run('--demo', '--set-input', value)
        assert refused.returncode == 1 and refused.stdout == '', value
        assert 'Cannot choose the microphone' in refused.stderr
    assert run('--demo', '--set-input').returncode == 2  # no value


def test_arguments():
    assert run('--help').returncode == 0
    assert run('--version').stdout.startswith('mixer ')
    assert run('--unknown').returncode == 2
    assert run('--store', 'a', '--restore', 'b').returncode == 2
    assert run('--demo').returncode == 1  # no terminal: use --list, --get or --set


def test_audio_info():
    with tempfile.TemporaryDirectory() as directory:
        config = os.path.join(directory, 'alsa.conf')
        with open(config, 'w') as f:
            f.write('pcm.mixer_input { type null }\n')
        env = dict(os.environ, ALSA_CONFIG_PATH=config)
        result = run('--audio-info', env=env)
        assert result.returncode == 0, result.stderr
        assert 'Input PCM: mixer_input' in result.stdout, result.stdout
        result = run('--audio-info', '--input-device', 'custom-in', '--output-monitor', 'custom-out', env=env)
        assert 'Input PCM: custom-in' in result.stdout and 'Output monitor: custom-out' in result.stdout


def test_config():
    dumped = run('--dump-config')
    assert dumped.returncode == 0 and dumped.stdout.startswith('# mixer-gpd configuration'), dumped
    example = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'examples', 'config.toml')
    with open(example) as f:
        assert f.read() == dumped.stdout, 'examples/config.toml is not what --dump-config prints'
    with tempfile.TemporaryDirectory() as directory:
        env = dict(os.environ, XDG_CONFIG_HOME=directory)
        path = os.path.join(directory, 'mixer-gpd', 'config.toml')
        result = run('--check-config', env=env)
        assert result.returncode == 0 and result.stdout == 'Configuration valid: defaults\n', result
        os.mkdir(os.path.dirname(path))
        with open(path, 'w') as f:
            f.write(dumped.stdout)
        result = run('--check-config', env=env)
        assert result.returncode == 0 and result.stdout == f'Configuration valid: {path}\n', result
        with open(path, 'w') as f:
            f.write('[theme]\nbar = 300\n')
        result = run('--check-config', env=env)
        assert result.returncode == 1 and result.stdout == '', result
        assert result.stderr == f'Invalid configuration: {path}: bar: expected -1..255, a color name or #RRGGBB\n'
        # the commands do not read the file
        assert run('--demo', '--get', 'Speaker', env=env).stdout == '50 on\n'
        assert run('--dump-config', env=env).stdout == dumped.stdout


def test_restore_missing_state():
    result = run('--restore', '/nonexistent/state')
    assert result.returncode == 0 and 'No saved state' in result.stdout, result


if __name__ == '__main__':
    for name, function in sorted(globals().items()):
        if name.startswith('test_'):
            function()
    print('cli: list, get, set, output, input, arguments, audio info, configuration and a missing state passed')
