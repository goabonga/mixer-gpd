# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Chris <goabonga@pm.me>
"""The interface on the demo card, driven through a pseudo-terminal."""
import fcntl
import os
import pty
import re
import select
import struct
import subprocess
import termios
import time

MIXER = os.environ.get('MIXER_BIN', './build/mixer')


def read_for(master, output, seconds=.3):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if select.select([master], [], [], .02)[0]:
            output.extend(os.read(master, 65536))


def session(term):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 80, 0, 0))
    unicode_locale = term == 'xterm-256color'
    process = subprocess.Popen([MIXER, '--demo'], stdin=slave, stdout=slave, stderr=slave,
                               env=dict(os.environ, TERM=term, LC_ALL='C.UTF-8' if unicode_locale else 'C'))
    os.close(slave)
    return master, process


def drive(term):
    master, process = session(term)
    output = bytearray()
    try:
        read_for(master, output)
        assert b'Output' in output and b'Input' in output
        assert b'IN ' in output and b'OUT ' in output and b'Signal (simulated)' in output
        # Ext Spk is a checkbox in the frame of Speaker, flipped by the space key
        assert b'[x] Ext Spk' in output and b'Speaker' in output
        mark = len(output)
        os.write(master, b' \x0c')
        read_for(master, output)
        assert b'[ ] Ext Spk' in output[mark:]
        # the Bluetooth devices follow the controls of the card, with what they are doing
        assert b'Bluetooth Demo Headset' in output and b'PLAYING' in output
        assert b'Bluetooth Demo Speaker' in output and b'READY' in output
        mark = len(output)
        os.write(master, b'\x1bOB\x1bOB\x1bOB+\x0c')
        read_for(master, output)
        assert b' 45%' in output[mark:], 'volume of the first device'
        mark = len(output)
        os.write(master, b'm\x0c')
        read_for(master, output)
        assert b'MUTED' in output[mark:] and b'  0%' in output[mark:], 'mute of the device'
        os.write(master, b'm\x0c')
        read_for(master, output)
        # o chooses where the daemon plays, shown beside the title
        assert b'[o] Auto' in output
        for choice in (b'[o] Card', b'[o] Demo Headset', b'[o] Demo Speaker', b'[o] Auto'):
            mark = len(output)
            os.write(master, b'o\x0c')
            read_for(master, output)
            assert choice in output[mark:], choice
        if term == 'xterm-256color':
            assert b'\xee\x82\xb0' in output, 'Powerline chevrons missing'
            assert b'\xe2\x96\x88' in output, 'Unicode gauge missing'
            assert b'\xe2\x95\xad' in output, 'rounded frame missing'
        else:
            assert b'#' in output, 'ASCII gauge missing'
        # page 2, volume +5 %, mute, redraw
        os.write(master, b'2+m\x0c')
        read_for(master, output)
        assert b'Input / capture volume' in output
        assert b'ADC' in output and b'55%' in output and b'MUTED' in output
        # o chooses the microphone on this page
        assert b'[o] Card' in output
        for choice in (b'[o] Demo Headset', b'[o] Demo Speaker', b'[o] Card'):
            mark = len(output)
            os.write(master, b'o\x0c')
            read_for(master, output)
            assert choice in output[mark:], choice
        # the applications are a list of their own that scrolls with the selection
        for steps, name in ((4, b'mpg123-1'), (1, b'mpg123-2'), (1, b'firefox-1')):
            mark = len(output)
            os.write(master, b'\x1bOB' * steps + b'\x0c')
            read_for(master, output)
            assert b'Applications' in output[mark:] and name in output[mark:], name
        # the smallest supported size
        fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack('HHHH', 12, 44, 0, 0))
        os.write(master, b'\x1bOB\x1bOB\x1bOB\x1bOB\x0c')
        time.sleep(.1)
        os.write(master, b'q')
        assert process.wait(timeout=3) == 0
        while select.select([master], [], [], .05)[0]:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                break
        assert b'mixer-gpd' in output and b'Speaker' in output
        assert b'demo hw:chtrt5645' in output
        # the header carries an icon, not a name
        assert (b'\xef\x80\xa8' if term == 'xterm-256color' else b'[v]') in output
        assert b'MIXER GPD' not in output
        # no clock in the status bar
        assert re.search(rb'\d\d:\d\d', output) is None
        # no count, key hint or startup notice line under the controls
        for text in (b'volume setting', b'Tab | up/down', b'No settings changed'):
            assert text not in output, text
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(master)


if __name__ == '__main__':
    for terminal in ('xterm-256color', 'vt100'):
        drive(terminal)
    print('ui: tabs, signal bars, gauges, keys, applications and resize passed')
