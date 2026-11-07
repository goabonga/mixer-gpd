# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>
"""Command line of the mixer on the demo card: --list, --get, --set, --audio-info."""
import os
import subprocess
import tempfile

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


def test_restore_missing_state():
    result = run('--restore', '/nonexistent/state')
    assert result.returncode == 0 and 'No saved state' in result.stdout, result


if __name__ == '__main__':
    for name, function in sorted(globals().items()):
        if name.startswith('test_'):
            function()
    print('cli: list, get, set, arguments, audio info and a missing state passed')
