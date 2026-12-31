# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>
"""The systemd units must hand the daemon the socket path the plugin and the mixer use."""
import configparser
import os
import subprocess


def unit(name):
    parser = configparser.ConfigParser(strict=False, interpolation=None)
    parser.optionxform = str
    parser.read(os.path.join('routing', name))
    return parser


def test_socket_and_service():
    socket = unit('mixer-daemon.socket')
    service = unit('mixer-daemon.service')
    # a stream socket cannot be connected to with SOCK_SEQPACKET
    assert 'ListenStream' not in socket['Socket']
    # a system socket: it exists before any user logs in, and the group decides who connects
    assert socket['Socket']['ListenSequentialPacket'] == '/run/mixer/daemon.sock'
    assert socket['Socket']['SocketGroup'] == 'audio' and socket['Socket']['SocketMode'] == '0660'
    assert socket['Socket']['DirectoryMode'] == '0755'
    assert socket['Install']['WantedBy'] == 'sockets.target'
    assert service['Unit']['Requires'] == 'mixer-daemon.socket'
    assert service['Unit']['After'] == 'mixer-daemon.socket'
    # what the controllers choose is kept in the directory systemd gives to its user
    directory = '/var/lib/' + service['Service']['StateDirectory']
    assert service['Service']['ExecStart'] == f'/usr/bin/mixer-daemon --state {directory}/choices'
    # and not in the one of mixer-state.service, which runs as root
    assert service['Service']['StateDirectory'] != unit('mixer-state.service')['Service']['StateDirectory']
    # its own user, which reaches the sound card through the audio group
    assert service['Service']['User'] == 'mixer'
    assert service['Service']['SupplementaryGroups'].split() == ['audio', 'bluetooth']
    users = open('sysusers/mixer.conf').read().splitlines()
    assert any(line.startswith('u mixer ') for line in users) and 'm mixer audio' in users
    assert 'm mixer bluetooth' in users and 'g bluetooth -' in users
    # started by its socket, never enabled by itself
    assert 'Install' not in service


def test_state_service():
    """It restores at boot and saves on stop, both from the file StateDirectory creates."""
    state = unit('mixer-state.service')
    path = '/var/lib/mixer/chtrt5645.state'
    # ExecStop only runs while the unit is active
    assert state['Service']['Type'] == 'oneshot' and state['Service']['RemainAfterExit'] == 'yes'
    # '-': a missing card must not fail the boot
    assert state['Service']['ExecStart'] == '-/usr/bin/mixer --restore ' + path
    # the card shows up after the unit would start
    assert 'chtrt5645' in state['Service']['ExecStartPre'] and 'sleep' in state['Service']['ExecStartPre']
    assert state['Service']['ExecStop'] == '-/usr/bin/mixer --store ' + path
    assert os.path.dirname(path) == '/var/lib/' + state['Service']['StateDirectory']
    assert state['Unit']['ConditionPathExistsGlob'] == '/dev/snd/control*'
    assert 'sound.target' in state['Unit']['Before'].split()
    assert 'gpd-hotkeysd.service' in state['Unit']['Before'].split()
    assert state['Install']['WantedBy'] == 'sound.target'


def test_programs_accept_what_the_units_run():
    mixd = os.environ.get('MIXER_DAEMON_BIN', './build/mixer-daemon')
    help_text = subprocess.run([mixd, '--help'], capture_output=True, text=True).stdout
    assert 'mixer-daemon.socket' in help_text and '--state' in help_text
    mixer = os.environ.get('MIXER_BIN', './build/mixer')
    help_text = subprocess.run([mixer, '--help'], capture_output=True, text=True).stdout
    assert '--store' in help_text and '--restore' in help_text


if __name__ == '__main__':
    test_socket_and_service()
    test_state_service()
    test_programs_accept_what_the_units_run()
    print('systemd units: socket path, permissions, activation and the state service passed')
