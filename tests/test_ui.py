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
import tempfile
import termios
import time

MIXER = os.environ.get('MIXER_BIN', './build/mixer')


def read_for(master, output, seconds=.3):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if select.select([master], [], [], .02)[0]:
            output.extend(os.read(master, 65536))


def session(term, home, rows=24, columns=80):
    """The interface in a pseudo-terminal, reading its configuration under home."""
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, columns, 0, 0))
    unicode_locale = term == 'xterm-256color'
    process = subprocess.Popen([MIXER, '--demo'], stdin=slave, stdout=slave, stderr=slave,
                               env=dict(os.environ, TERM=term, XDG_CONFIG_HOME=home,
                                        LC_ALL='C.UTF-8' if unicode_locale else 'C'))
    os.close(slave)
    return master, process


def configure(home, text):
    os.makedirs(os.path.join(home, 'mixer-gpd'), exist_ok=True)
    with open(os.path.join(home, 'mixer-gpd', 'config.toml'), 'w') as file:
        file.write(text)


def finish(master, process, output, keys=b'q'):
    """Sends keys, which end the interface, and returns the exit status; output holds everything it wrote."""
    os.write(master, keys)
    status = process.wait(timeout=3)
    while select.select([master], [], [], .05)[0]:
        try:
            output.extend(os.read(master, 65536))
        except OSError:
            break
    return status


def stop(master, process):
    if process.poll() is None:
        process.kill()
        process.wait()
    os.close(master)


def theme(home):
    """The [theme] table sets the colours: here the bar and the selected frame."""
    output = bytearray()
    master, process = session('xterm-256color', home)
    try:
        read_for(master, output)
        assert finish(master, process, output) == 0
        assert b'48;5;17m' not in output and b'38;5;201m' not in output
    finally:
        stop(master, process)
    configure(home, '[theme]\nbar = 17\naccent = 201\n')
    output = bytearray()
    master, process = session('xterm-256color', home)
    try:
        read_for(master, output)
        assert finish(master, process, output) == 0
        assert b'48;5;17m' in output, 'colour of the bars'
        assert b'38;5;201m' in output, 'colour of the selected frame'
    finally:
        stop(master, process)


def keybindings(home):
    """The [keybindings] table chooses the keys, and the interface names them."""
    configure(home, '[keybindings]\nquit = "x"\nvolume_up = ["u", "Enter"]\nmute = []\ndevice = "d"\n')
    output = bytearray()
    master, process = session('xterm-256color', home)
    try:
        read_for(master, output)
        assert b' 50%' in output and b'[d] Auto' in output and b'[o]' not in output
        # the keys that are no longer bound do nothing, q included
        mark = len(output)
        os.write(master, b'+mq\x0c')
        read_for(master, output)
        assert process.poll() is None
        assert b' 55%' not in output[mark:] and b'MUTED' not in output[mark:]
        mark = len(output)
        os.write(master, b'u\x0c')
        read_for(master, output)
        assert b' 55%' in output[mark:]
        mark = len(output)
        os.write(master, b'\r\x0c')
        read_for(master, output)
        assert b' 60%' in output[mark:]
        mark = len(output)
        os.write(master, b'd\x0c')
        read_for(master, output)
        assert b'[d] Card' in output[mark:]
        # the keys left out of the file keep their default
        mark = len(output)
        os.write(master, b'2\x0c')
        read_for(master, output)
        assert b'Input / capture volume' in output[mark:]
        assert finish(master, process, output, b'x') == 0
    finally:
        stop(master, process)
    # a terminal that is too small names the key that quits
    output = bytearray()
    master, process = session('xterm-256color', home, 10, 40)
    try:
        read_for(master, output)
        assert b'Resize to 44x12; x quits' in output
        assert finish(master, process, output, b'x') == 0
    finally:
        stop(master, process)


def shortcuts(home):
    """F1 and ? open the shortcuts dialog; the same keys, Esc and its close button close it."""
    helper = os.path.join(os.path.dirname(os.path.abspath(MIXER)), 'test_help')
    cell = subprocess.run([helper, '--close', '24', '80'], capture_output=True, check=True).stdout.split()
    row, column = (int(number) + 1 for number in cell)
    click = f'\x1b[<0;{column};{row}M\x1b[<0;{column};{row}m'.encode()
    output = bytearray()
    master, process = session('xterm-256color', home)
    try:
        read_for(master, output)
        assert b'Keyboard shortcuts' not in output
        for opening, closing in ((b'?', b'\x1b'), (b'\x1bOP', b'?'), (b'?', b'\x1bOP'), (b'?', click), (b'?', b'q')):
            mark = len(output)
            os.write(master, opening + b'\x0c')
            read_for(master, output)
            shown = output[mark:]
            assert b'Keyboard shortcuts' in shown, opening
            for text in (b'F1 / ?', b'Show the shortcuts', b'Close the shortcuts', b'+ / Right', b'Volume up 5 %',
                         b'Ctrl+L', b'Tab', b'Switch pages', b'Space', b'Ext Spk checkbox', b'Quit'):
                assert text in shown, text
            # the keys go to the dialog: the volume does not move and q does not quit
            mark = len(output)
            os.write(master, b'+')
            read_for(master, output)
            assert b' 55%' not in output[mark:]
            mark = len(output)
            os.write(master, closing)
            read_for(master, output)
            os.write(master, b'\x0c')
            read_for(master, output)
            assert process.poll() is None, closing
            assert b'Keyboard shortcuts' not in output[mark:], closing
            assert b'Speaker' in output[mark:] and b' 50%' in output[mark:]
        # a click elsewhere leaves the dialog open
        elsewhere = f'\x1b[<0;{column - 6};{row + 3}M\x1b[<0;{column - 6};{row + 3}m'.encode()
        mark = len(output)
        os.write(master, b'?' + elsewhere + b'q')
        read_for(master, output)
        assert b'Keyboard shortcuts' in output[mark:]
        assert process.poll() is None, 'q closes the dialog that is still open'
        assert finish(master, process, output) == 0
    finally:
        stop(master, process)
    # the dialog follows the configuration
    configure(home, '[keybindings]\nhelp = "h"\nvolume_up = "u"\n')
    output = bytearray()
    master, process = session('vt100', home)
    try:
        read_for(master, output)
        os.write(master, b'?\x0c')
        read_for(master, output)
        assert b'Keyboard shortcuts' not in output
        mark = len(output)
        os.write(master, b'h\x0c')
        read_for(master, output)
        assert b'Keyboard shortcuts' in output[mark:] and b'Volume up 5 %' in output[mark:]
        assert b'+ / Right' not in output[mark:]
        mark = len(output)
        os.write(master, b'h\x0c')
        read_for(master, output)
        assert b'Keyboard shortcuts' not in output[mark:]
        assert finish(master, process, output) == 0
    finally:
        stop(master, process)


def click(row, column):
    return f'\x1b[<0;{column};{row}M\x1b[<0;{column};{row}m'.encode()


def application_outputs(home):
    """The select box of an application, by the keys and by the mouse."""
    configure(home, '[keybindings]\ndevice = "d"\n')
    output = bytearray()
    master, process = session('xterm-256color', home, 32, 80)

    def send(keys):
        """The whole screen, once the keys had their effect."""
        os.write(master, keys)
        read_for(master, output)
        mark = len(output)
        os.write(master, b'\x0c')
        read_for(master, output)
        return bytes(output[mark:])

    try:
        read_for(master, output)
        shown = send(b'2')
        assert b'[d] Card' in shown and b'[d] Output' not in shown
        # an application selected: the key is for it
        shown = send(b'\x1bOB' * 4)
        assert b'[d] Output' in shown and b'[d] Card' not in shown and b'Default' in shown
        assert b'Demo Speaker' not in shown
        shown = send(b'd')
        assert b'Demo Headset' in shown and b'Demo Speaker' in shown
        # Esc closes it and changes nothing; the keys go to the box, q included
        shown = send(b'\x1bOB\x1bOB\x1b')
        assert b'Demo Headset' not in shown and process.poll() is None
        shown = send(b'dq+')
        assert b'Demo Speaker' in shown and process.poll() is None
        shown = send(b'\x1bOB\x1bOB\r')
        assert b'Demo Headset' in shown and b'Demo Speaker' not in shown, 'the choice of Enter'
        shown = send(b'd\x1bOH ')
        assert b'Demo Headset' not in shown, 'the choice of Space'
        # the mouse: the box of the second application, which gets selected
        assert b'mpg123-2' in shown
        shown = send(click(28, 30))
        assert b'Demo Speaker' in shown
        shown = send(click(5, 30))
        assert b'Demo Speaker' not in shown, 'a click elsewhere closes it'
        shown = send(click(28, 30))
        assert b'Demo Speaker' in shown
        # the screen ends too soon below its row: it is drawn higher, its last option on row 30
        shown = send(click(30, 30))
        assert b'Demo Speaker' in shown and b'Demo Headset' not in shown, 'the choice of a click'
        # a volume key goes to the application again
        assert b' 95%' in send(b'-')
        assert finish(master, process, output) == 0
    finally:
        stop(master, process)
    # the smallest supported size
    output = bytearray()
    master, process = session('vt100', home, 12, 44)
    try:
        read_for(master, output)
        assert b'Demo Speaker' in send(b'2' + b'\x1bOB' * 4 + b'd')
        shown = send(b'\x1bOB\n')
        assert b'Card' in shown and b'Demo Speaker' not in shown
        assert finish(master, process, output) == 0
    finally:
        stop(master, process)


def invalid_configuration(home):
    """A file that is not valid stops the interface with a message."""
    configure(home, '[colours]\n')
    output = bytearray()
    master, process = session('xterm-256color', home)
    try:
        assert finish(master, process, output, b'') == 1
        assert b'Invalid configuration: ' in output
        assert b'config.toml: colours: unknown configuration table' in output
        assert b'Signal' not in output
    finally:
        stop(master, process)


def drive(term, home):
    master, process = session(term, home)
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
        # the status bar ends with the version, after the card, and does not carry it on the left
        version = subprocess.run([MIXER, '--version'], capture_output=True, check=True).stdout.split()[1]
        plain = re.sub(rb'\x1b\[[0-9;?]*[A-Za-z]|\x1b\(B|\x0f|\xee\x82[\xb0-\xb3]', b'', bytes(output))
        assert re.search(rb'demo hw:chtrt5645 +[<|]? *' + re.escape(version), plain), 'version after the card'
        assert b'v' + version not in plain
        assert re.search(rb'mixer-gpd[ >|]*' + re.escape(version), plain) is None
        # the header carries an icon, not a name
        assert (b'\xef\x80\xa8' if term == 'xterm-256color' else b'[v]') in output
        assert b'MIXER GPD' not in output
        # nor key hints, which the shortcuts dialog lists
        for text in (b'+/- volume', b'm mute', b'o output/input', b'q quit'):
            assert text not in output, text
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
        with tempfile.TemporaryDirectory() as directory:
            drive(terminal, directory)
    for check in (theme, keybindings, shortcuts, application_outputs, invalid_configuration):
        with tempfile.TemporaryDirectory() as directory:
            check(directory)
    print('ui: tabs, signal bars, gauges, keys, applications, their outputs, resize, configuration and shortcuts passed')
