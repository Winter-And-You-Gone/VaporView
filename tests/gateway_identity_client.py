"""Probe the bundled leaf with normal certificate and hostname checks, without installing trust."""
import base64
import hashlib
import http.client
import json
from ipaddress import ip_address
import os
from pathlib import Path
import socket
import ssl
import sys

certificate = ssl.PEM_cert_to_DER_cert(Path(sys.argv[1]).read_text("ascii"))
port = int(sys.argv[2])
trusted = ssl.create_default_context(cafile=sys.argv[1])

for hostname, context in [("127.0.0.1", ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)), ("wrong.invalid", trusted),
                          ("192.168.3.37", trusted)]:
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
            context.wrap_socket(raw, server_hostname=hostname).close()
    except ssl.SSLCertVerificationError:
        pass
    else:
        raise AssertionError(f"unexpected TLS trust for {hostname}")

for hostname in ("192.168.10.37", "10.0.0.254", "vaporview-ground"):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
        with trusted.wrap_socket(raw, server_hostname=hostname) as peer:
            assert peer.getpeercert(binary_form=True) == certificate
            names = peer.getpeercert()["subjectAltName"]

prefixes = ("192.168.0", "192.168.1", "192.168.2", "192.168.10", "192.168.31", "192.168.50", "192.168.100",
            "192.168.137", "10.0.0", "10.10.0", "172.16.0", "172.20.0")
expected = {f"{prefix}.{host}" for prefix in prefixes for host in range(1, 255)} | {"127.0.0.1", "::1"}
assert {str(ip_address(value)) for kind, value in names if kind == "IP Address"} == expected

for hostname in ("127.0.0.1", "localhost"):
    conn = http.client.HTTPSConnection(hostname, port, context=trusted, timeout=5)
    try:
        conn.connect()
        assert conn.sock.getpeercert(binary_form=True) == certificate
        conn.request("GET", "/api/v1/status")
        response = conn.getresponse()
        assert response.status == 200 and json.load(response)["linkConnected"] is False
    finally:
        conn.close()

conn = http.client.HTTPSConnection("127.0.0.1", port, context=trusted, timeout=5)
try:
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    conn.request("GET", "/api/v1/stream", headers={"Upgrade": "websocket", "Connection": "Upgrade",
                 "Sec-WebSocket-Version": "13", "Sec-WebSocket-Key": key})
    response = conn.getresponse()
    accept = hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()
    assert response.status == 101 and response.getheader("Sec-WebSocket-Accept") == base64.b64encode(accept).decode()
finally:
    conn.close()
