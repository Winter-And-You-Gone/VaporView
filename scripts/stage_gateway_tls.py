"""Generate the offline gateway identity once per checkout and stage it for deployment."""
from datetime import datetime, timezone
from pathlib import Path
import os
import shutil
import ssl
import subprocess
import sys
import tempfile


def issue(directory):
    openssl = shutil.which("openssl")
    if not openssl and os.name == "nt" and (git := shutil.which("git")):
        candidate = Path(git).resolve().parents[1] / "usr/bin/openssl.exe"
        if candidate.is_file():
            openssl = str(candidate)
    if not openssl:
        raise SystemExit("Initial gateway certificate issuance requires OpenSSL on the build machine.")
    today = datetime.now(timezone.utc).date()
    try:
        end = today.replace(year=today.year + 10)
    except ValueError:  # February 29
        end = today.replace(year=today.year + 10, day=28)
    config = b"""[req]
distinguished_name=dn
x509_extensions=server
[dn]
[server]
basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=DNS:localhost,DNS:vaporview-ground,IP:127.0.0.1,IP:::1,IP:192.168.1.5,IP:192.168.1.20
"""
    with tempfile.TemporaryDirectory(prefix=".gateway-tls-", dir=directory.parent) as temp:
        pair = Path(temp) / "pair"
        pair.mkdir()
        subprocess.run([openssl, "req", "-x509", "-newkey", "rsa:3072", "-sha256", "-nodes", "-config", "-",
                        "-subj", "/CN=VaporView Offline Gateway", "-days", str((end - today).days),
                        "-keyout", "gateway.key", "-out", "gateway.crt"], cwd=pair, input=config, check=True)
        try:
            pair.rename(directory)
        except OSError:
            if not directory.is_dir():
                raise


def stage(source, output):
    if not source.exists():
        issue(source)
    # A partial or mismatched pair is a release error. Keep the existing identity intact.
    ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER).load_cert_chain(source / "gateway.crt", source / "gateway.key")
    output.mkdir(parents=True, exist_ok=True)
    for name in ("gateway.crt", "gateway.key"):
        target = output / name
        if not target.is_file() or target.read_bytes() != (source / name).read_bytes():
            shutil.copyfile(source / name, target)


if __name__ == "__main__":
    stage(Path(sys.argv[1]), Path(sys.argv[2]))
