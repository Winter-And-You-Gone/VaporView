"""Generate the offline gateway identity once per checkout and stage it for deployment."""
from datetime import datetime, timezone
from ipaddress import IPv4Network
from pathlib import Path
import os
import shutil
import ssl
import subprocess
import sys
import tempfile


LAN_NETWORKS = (
    "192.168.0.0/24", "192.168.1.0/24", "192.168.2.0/24", "192.168.10.0/24",
    "192.168.31.0/24", "192.168.50.0/24", "192.168.100.0/24", "192.168.137.0/24",
    "10.0.0.0/24", "10.10.0.0/24", "172.16.0.0/24", "172.20.0.0/24",
)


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
    config = """[req]
distinguished_name=dn
x509_extensions=server
[dn]
[server]
basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature,keyEncipherment
extendedKeyUsage=serverAuth
subjectAltName=@names
[names]
DNS.1=localhost
DNS.2=vaporview-ground
IP.1=127.0.0.1
IP.2=::1
"""
    hosts = (ip for network in LAN_NETWORKS for ip in IPv4Network(network).hosts())
    config += "".join(f"IP.{index}={ip}\n" for index, ip in enumerate(hosts, start=3))
    with tempfile.TemporaryDirectory(prefix=".gateway-tls-", dir=directory.parent) as temp:
        pair = Path(temp) / "pair"
        pair.mkdir()
        subprocess.run([openssl, "req", "-x509", "-newkey", "rsa:3072", "-sha256", "-nodes", "-config", "-",
                        "-subj", "/CN=VaporView Offline Gateway", "-days", str((end - today).days),
                        "-keyout", "gateway.key", "-out", "gateway.crt"], cwd=pair, input=config.encode("ascii"), check=True)
        try:
            pair.rename(directory)
        except OSError:
            if not directory.is_dir():
                raise


def stage(cache, output):
    cache.mkdir(parents=True, exist_ok=True)
    # Keep earlier release identities intact when the bundled SAN profile changes.
    source = cache / "lan-v1"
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
