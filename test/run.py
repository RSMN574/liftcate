#!/usr/bin/env python3
"""Regression tests: boots liftcate in the ESP8266 core's host emulator and types each
test/cases/<name>.txt into telnet, then compares the screen with test/cases/<name>.out.

  python3 test/run.py BIN [name...]        run (BIN = .../tests/host/bin/liftcate/liftcate)
  python3 test/run.py BIN --update [name]  write the .out files from this run

Case files: one command per line, optionally "seconds|command" to wait longer for the output.
Files in test/cases/files/ are uploaded to /root first. The emulator's ports are shifted by 7000
(telnet 7023, web 7080, ssh 7022), so no root is needed and a real sshd on port 22 is no problem.
Every case starts from a freshly formatted flash.
"""
import os, re, socket, subprocess, sys, tempfile, time, base64, urllib.request

SHIFT = 7000
HERE = os.path.dirname(os.path.abspath(__file__))
CASES = os.path.join(HERE, 'cases')


def normalize(t):
    t = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', t).replace('\r', '')
    t = re.sub(r'liftcate \d+\.\d+\.\d+', 'liftcate X.Y.Z', t)
    t = re.sub(r'\d{4}-\d\d-\d\d \d\d:\d\d:\d\d', '<time>', t)
    t = re.sub(r'\+\d+s\b', '<time>', t)
    t = re.sub(r'pid \d+', 'pid N', t)
    t = re.sub(r'\[\d+\]', '[N]', t)
    t = re.sub(r'real\t[0-9.]+s', 'real\t<t>', t)
    t = re.sub(r'\b\d+ ?ms\b', '<ms>', t)
    return '\n'.join(l.rstrip() for l in t.split('\n')).strip() + '\n'


def wait_port(port, secs):
    end = time.time() + secs
    while time.time() < end:
        try:
            socket.create_connection(('127.0.0.1', port), timeout=1).close()
            return True
        except OSError:
            time.sleep(0.3)
    return False


def upload(path, data):
    req = urllib.request.Request('http://127.0.0.1:%d/api/save?p=' % (80 + SHIFT) + path, data=data, method='POST')
    req.add_header('Authorization', 'Basic ' + base64.b64encode(b'root:liftcate').decode())
    urllib.request.urlopen(req, timeout=10).read()


def session(lines):
    s = socket.create_connection(('127.0.0.1', 23 + SHIFT), timeout=3)
    out = b''

    def rd(t):
        nonlocal out
        end = time.time() + t
        s.settimeout(0.1)
        while time.time() < end:
            try:
                d = s.recv(4096)
                if not d:
                    return
                out += d
            except socket.timeout:
                pass
    rd(1)
    for line in lines:
        if not line or line.startswith('##'):
            continue
        t = 0.6
        m = re.match(r'^([0-9.]+)\|(.*)$', line)
        if m:
            t, line = float(m.group(1)), m.group(2)
        try:
            s.sendall(b'\x03' if line == '^C' else line.encode() + b'\r\n')
        except OSError as e:
            out += ('\n[[send failed: %s]]' % e).encode()
            break
        rd(t)
    rd(1)
    s.close()
    out = re.sub(rb'\xff[\xfb-\xfe].', b'', out)   # telnet negotiation
    return out.decode('utf8', 'replace')


def run_case(binary, name):
    bindir = os.path.dirname(binary)
    for f in os.listdir(bindir):        # a fresh flash for every case
        if '-littlefs' in f or '-spiffs' in f:
            os.remove(os.path.join(bindir, f))
    if wait_port(23 + SHIFT, 0.5):
        return 'port %d is busy' % (23 + SHIFT) + ': is another emulator running?\n'
    work = tempfile.mkdtemp()
    log = open(os.path.join(work, 'serial.log'), 'wb')

    def start():
        return subprocess.Popen([binary, '-f', '-s', str(SHIFT)], cwd=work, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)

    def stop(p):
        p.terminate()  # the emulator saves the flash file when it exits
        try:
            p.wait(5)
        except subprocess.TimeoutExpired:
            p.kill()
    # first boot formats the flash; telnetd is off by default, so turn it on and boot again
    p = start()
    if not wait_port(80 + SHIFT, 30):
        stop(p)
        return 'emulator did not start:\n' + open(os.path.join(work, 'serial.log'), errors='replace').read()[-2000:]
    time.sleep(1)
    upload('/etc/services.conf', b'disabled=ftpd vncd\n')
    stop(p)
    p = start()
    try:
        if not wait_port(23 + SHIFT, 30) or not wait_port(80 + SHIFT, 10):
            return 'emulator did not start:\n' + open(os.path.join(work, 'serial.log'), errors='replace').read()[-2000:]
        time.sleep(1)
        files = os.path.join(CASES, 'files')
        if os.path.isdir(files):
            for f in sorted(os.listdir(files)):
                upload('/root/' + f, open(os.path.join(files, f), 'rb').read())
        lines = open(os.path.join(CASES, name + '.txt')).read().split('\n')
        return normalize(session(lines))
    finally:
        stop(p)


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    binary = os.path.abspath(args.pop(0))
    update = '--update' in args
    names = [a for a in args if not a.startswith('--')] or sorted(
        f[:-4] for f in os.listdir(CASES) if f.endswith('.txt'))
    failed = 0
    for n in names:
        got = run_case(binary, n)
        exp_path = os.path.join(CASES, n + '.out')
        if update:
            open(exp_path, 'w').write(got)
            print('updated', n)
            continue
        exp = open(exp_path).read() if os.path.exists(exp_path) else ''
        if got == exp:
            print('ok  ', n)
        else:
            failed += 1
            print('FAIL', n)
            import difflib
            sys.stdout.writelines(difflib.unified_diff(exp.splitlines(True), got.splitlines(True), 'expected', 'got'))
    print('%d of %d failed' % (failed, len(names)) if failed else 'all %d passed' % len(names))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
