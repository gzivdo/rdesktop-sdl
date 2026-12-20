# SPDX-License-Identifier: GPL-3.0-or-later
"""Test both clients up to the first encrypted RDP PDU, using a private HOME."""
import os
from pathlib import Path
import socket
import ssl
import subprocess
import tempfile
import time

AUTO = ["-o", "auto-accept-cert=1"]
OFF = ["-o", "auto-accept-cert=0"]
PROMPT = b"Do you trust this certificate"


def certificate(home, name, expired=False):
    key, cert = home / (name + ".key"), home / (name + ".pem")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-days", "1", "-subj", "/CN=DESKTOP", "-keyout", key, "-out", cert],
                   stderr=subprocess.PIPE, check=True)
    if expired:
        subprocess.run(["openssl", "x509", "-in", cert, "-signkey", key,
                        "-days", "0", "-out", home / "expired.pem"], check=True)
        cert = home / "expired.pem"
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.maximum_version = ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.load_cert_chain(cert, key)
    if expired:
        time.sleep(1.1)  # Ensure the zero-day certificate is past notAfter.
    return ctx


def connect(binary, home, ctx, options, reply=None):
    env = dict(os.environ, HOME=str(home), SDL_VIDEO_DRIVER="dummy",
               SDL_RENDER_DRIVER="software", XDG_RUNTIME_DIR=str(home))
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        cmd = [binary, "-u", "test", "-r", "clipboard:off", *options,
               "127.0.0.1:" + str(listener.getsockname()[1])]
        with subprocess.Popen(cmd, stdin=subprocess.DEVNULL if reply is None else subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env) as client:
            try:
                if reply is not None:
                    client.stdin.write(reply)
                    client.stdin.flush()
                with listener.accept()[0] as peer:
                    peer.settimeout(5)
                    header = peer.recv(4, socket.MSG_WAITALL)
                    assert header[:2] == b"\x03\x00"
                    peer.recv(int.from_bytes(header[2:], "big") - 4, socket.MSG_WAITALL)
                    # X.224 Connection Confirm selecting PROTOCOL_SSL.
                    peer.sendall(bytes.fromhex("030000130ed000001234000200080001000000"))
                    try:
                        with ctx.wrap_socket(peer, server_side=True) as tls:
                            accepted = tls.recv(4).startswith(b"\x03\x00")
                    except (ssl.SSLError, ConnectionResetError):
                        accepted = False
                listener.close()
                log = client.communicate(timeout=5)[0]
                assert client.returncode >= 0, log
                return accepted, log
            finally:
                if client.poll() is None:
                    client.kill()


def check(binary):
    with tempfile.TemporaryDirectory() as root:
        home = Path(root)
        cache = home / ".local/share/rdesktop/certs/known_certs"
        first, second = certificate(home, "one"), certificate(home, "two")
        ok, log = connect(binary, home, first, [])
        assert not ok and PROMPT in log, log
        ok, log = connect(binary, home, first, AUTO)
        assert ok and PROMPT not in log and b"accepting new" in log, log
        saved = cache.read_bytes()
        assert saved
        ok, log = connect(binary, home, second, AUTO + OFF, b"no\n")
        assert not ok and PROMPT in log and cache.read_bytes() == saved, log
        ok, log = connect(binary, home, second, AUTO)
        assert ok and PROMPT not in log and b"accepting changed" in log, log
        assert cache.read_bytes() != saved
        saved = cache.read_bytes()
        ok, log = connect(binary, home, second, [])
        assert ok and PROMPT not in log and cache.read_bytes() == saved, log
        ok, log = connect(binary, home, certificate(home, "old", True), AUTO)
        assert not ok and PROMPT not in log and cache.read_bytes() == saved, log
        ok, log = connect(binary, home, certificate(home, "manual"), [], b"yes\n")
        assert ok and PROMPT in log and cache.read_bytes() != saved, log
        bad = subprocess.run([binary, "-o", "auto-accept-cert=2"], capture_output=True)
        assert bad.returncode > 0 and b"Expected -o auto-accept-cert" in bad.stderr
        print(binary, "certificate acceptance and key rotation PASS")


for program in ("./rdesktop-sdl", "./rdesktop"):
    check(program)
