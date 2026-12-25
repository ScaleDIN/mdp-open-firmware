"""Control an MDP-P906 through an MDP-M01 with the open firmware, over USB.

  python m01.py                 list the serial ports that may be an M01
  python m01.py COM7            show what it reports (changes nothing)

As a module:

  from m01 import M01
  with M01('COM7') as m:
      m.control()                       # the PC takes over
      m.set(5.0, 0.5)                   # volts, amps
      m.output(True)
      m.wait(1)                         # not time.sleep(): this keeps the M01 informed
      print(m.measure())                # (volts, amps)
                                        # leaving the block switches the output off

Needs pyserial: python -m pip install pyserial
Commands and safety rules: m01fw/docs/usb-remote.md
"""
import sys
import time

VID, PID = 0x16C0, 0x05E1       # shared by many hobby devices: *IDN? tells them apart


class M01Error(Exception):
    """The M01 answered ERR, or not at all. `code` is its number (0: no answer)."""
    def __init__(self, code, text):
        super().__init__(text)
        self.code = code


class M01:
    def __init__(self, port, timeout=5):
        """port: a name such as 'COM7' or '/dev/ttyACM0', or an open serial object."""
        if isinstance(port, str):
            import serial
            port = serial.Serial(port, 115200, timeout=timeout)     # the speed has no effect
        self.port = port
        self.port.reset_input_buffer()
        self.idn = self.ask('*IDN?')
        if 'MDP-M01' not in self.idn:
            self.port.close()
            raise M01Error(0, 'That is not an M01 with the open firmware. It answered: ' + self.idn[:80])

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        """Switch off if the PC is in control, and close the port."""
        try:
            self.ask('REMOTE OFF')
        finally:
            self.port.close()           # closing it also makes the M01 switch off

    def ask(self, command):
        """Send one command, return its one-line answer."""
        self.port.write((command + '\n').encode('ascii'))
        line = self.port.readline()
        if not line.endswith(b'\n'):
            raise M01Error(0, 'No answer to ' + command)
        text = line.decode('ascii', 'replace').strip()
        if text.startswith('ERR '):
            _, code, why = text.split(' ', 2)
            raise M01Error(int(code), '%s: %s' % (command, why))
        return text

    def control(self, seconds=3):
        """Take control. The M01 switches off if it hears nothing for this long."""
        self.ask('REMOTE ON %g' % seconds)

    def set(self, volts, amps):
        self.ask('VOLT %.3f' % volts)
        self.ask('CURR %.3f' % amps)

    def output(self, on):
        self.ask('OUTP ON' if on else 'OUTP OFF')

    def measure(self):
        v, a = self.ask('MEAS?').split(',')
        return float(v), float(a)

    def status(self):
        """Everything STAT? reports, as a dict: numbers as float, 'out' as text."""
        d = dict(x.split('=', 1) for x in self.ask('STAT?').split())
        return {k: v if k == 'out' else float(v) for k, v in d.items()}

    def guarded(self):
        """True if the P906 itself switches off when the M01 loses power or the link.
        Needs P906 firmware 3.01PD6; give it a second after control()."""
        return self.status().get('watch') == 1

    def wait(self, seconds):
        """Wait, and keep telling the M01 that the PC is still there."""
        end = time.monotonic() + seconds
        while True:
            self.ask('PING')
            left = end - time.monotonic()
            if left <= 0:
                return
            time.sleep(min(left, 0.5))


def main():
    if len(sys.argv) != 2 or sys.argv[1].startswith('-'):
        from serial.tools import list_ports
        found = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (VID, PID)]
        print('Possible M01 ports: ' + ', '.join(found) if found else 'No M01 found.')
        print('Use: python m01.py PORT')
        return
    m = M01(sys.argv[1])
    try:
        print(m.idn)
        for k, v in m.status().items():
            print('  %-7s %s' % (k, v))
        print('  input   ' + m.ask('INPUT?'))
    finally:
        m.port.close()


if __name__ == '__main__':
    main()
