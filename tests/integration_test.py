#!/usr/bin/env python3
import base64
import json
import logging
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

import paramiko
import websockets

logging.getLogger("paramiko").setLevel(logging.CRITICAL)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARY = os.environ.get("DASHBOARD_BINARY", os.path.join(ROOT, "homelab-dashboard"))
SSH_PORT = 12222
HTTP_PORT = 18080
TOKEN = "integration-test-token"

checks = 0
failures = 0


def check(condition, label):
    global checks, failures
    checks += 1
    if condition:
        print(f"OK   {label}")
    else:
        failures += 1
        print(f"FEHLER {label}")


def execute_command(channel, command):
    try:
        data = b""
        channel.settimeout(15)
        while True:
            try:
                chunk = channel.recv(4096)
            except socket.timeout:
                break
            if not chunk:
                break
            data += chunk
        if command == b"sh -s":
            process = subprocess.run(
                ["sh", "-s"], input=data, capture_output=True, timeout=20
            )
            channel.sendall(process.stdout)
            channel.send_exit_status(0)
        else:
            channel.sendall(b"unknown command\n")
            channel.send_exit_status(1)
    except Exception as error:
        print(f"exec error: {error}")
    finally:
        try:
            channel.close()
        except Exception:
            pass


def serve_shell(channel):
    try:
        channel.sendall(b"TESTSHELLREADY\r\n")
        while True:
            data = channel.recv(1024)
            if not data:
                break
            channel.sendall(b"ECHO:" + data)
    except Exception:
        pass
    finally:
        try:
            channel.close()
        except Exception:
            pass


class TestSSHServer(paramiko.ServerInterface):
    def get_allowed_auths(self, username):
        return "publickey,password"

    def check_auth_password(self, username, password):
        if username == "test" and password == "test":
            return paramiko.AUTH_SUCCESSFUL
        return paramiko.AUTH_FAILED

    def check_auth_publickey(self, username, key):
        if username == "test":
            return paramiko.AUTH_SUCCESSFUL
        return paramiko.AUTH_FAILED

    def check_channel_request(self, kind, chanid):
        if kind == "session":
            return paramiko.OPEN_SUCCEEDED
        return paramiko.OPEN_FAILED_ADMINISTRATIVELY_PROHIBITED

    def check_channel_pty_request(self, channel, term, width, height,
                                  pixelwidth, pixelheight, modes):
        return True

    def check_channel_exec_request(self, channel, command):
        threading.Thread(target=execute_command, args=(channel, command), daemon=True).start()
        return True

    def check_channel_shell_request(self, channel):
        threading.Thread(target=serve_shell, args=(channel,), daemon=True).start()
        return True


def handle_client(client, host_key):
    try:
        transport = paramiko.Transport(client)
        transport.add_server_key(host_key)
        transport.start_server(server=TestSSHServer())
        while transport.is_active():
            time.sleep(0.2)
        transport.close()
    except paramiko.SSHException:
        pass
    except Exception as error:
        print(f"ssh client error: {error}")


def start_ssh_server(host_key):
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", SSH_PORT))
    listener.listen(50)

    def loop():
        while True:
            try:
                client, _ = listener.accept()
            except OSError:
                return
            threading.Thread(target=handle_client, args=(client, host_key), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()
    return listener


def http_request(path, token=None, method="GET", payload=None):
    data = json.dumps(payload).encode() if payload is not None else None
    request = urllib.request.Request(
        f"http://127.0.0.1:{HTTP_PORT}{path}", data=data, method=method
    )
    if token:
        request.add_header("Authorization", f"Bearer {token}")
    if data is not None:
        request.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(request, timeout=15) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as error:
        return error.code, error.read()


def http_get(path, token=None):
    return http_request(path, token=token)


async def terminal_test():
    uri = f"ws://127.0.0.1:{HTTP_PORT}/ws/terminal/testbox?token={TOKEN}"
    async with websockets.connect(uri, open_timeout=10) as websocket:
        received = ""
        for _ in range(30):
            message = json.loads(await websocket.recv())
            if message.get("type") == "output":
                received += message["data"]
                if "TESTSHELLREADY" in received:
                    break
        check("TESTSHELLREADY" in received, "Web-Terminal: Shell-Begruessung empfangen")
        await websocket.send(json.dumps({"type": "input", "data": "hello\n"}))
        received = ""
        for _ in range(30):
            message = json.loads(await websocket.recv())
            if message.get("type") == "output":
                received += message["data"]
                if "ECHO:hello" in received:
                    break
        check("ECHO:hello" in received, "Web-Terminal: Eingabe wird an SSH weitergereicht")
        await websocket.send(json.dumps({"type": "resize", "cols": 120, "rows": 40}))
        await websocket.send(json.dumps({"type": "input", "data": "bye\n"}))
        received = ""
        for _ in range(30):
            message = json.loads(await websocket.recv())
            if message.get("type") == "output":
                received += message["data"]
                if "ECHO:bye" in received:
                    break
        check("ECHO:bye" in received, "Web-Terminal: Resize und weitere Eingaben funktionieren")


async def terminal_rejected(path):
    try:
        async with websockets.connect(
            f"ws://127.0.0.1:{HTTP_PORT}{path}", open_timeout=5
        ):
            return False
    except Exception:
        return True


def main():
    if not os.path.exists(BINARY):
        print("Binary fehlt, bitte zuerst 'make' ausfuehren")
        return 1
    host_key = paramiko.RSAKey.generate(2048)
    client_key = paramiko.RSAKey.generate(2048)
    listener = start_ssh_server(host_key)
    temporary = tempfile.mkdtemp(prefix="dashboard-integration-")
    known_hosts = os.path.join(temporary, "known_hosts")
    with open(known_hosts, "w") as file:
        key_base64 = base64.b64encode(host_key.asbytes()).decode()
        file.write(f"[127.0.0.1]:{SSH_PORT} ssh-rsa {key_base64}\n")
    key_path = os.path.join(temporary, "client_key")
    client_key.write_private_key_file(key_path)
    config_path = os.path.join(temporary, "hosts.conf")
    with open(config_path, "w") as file:
        file.write(
            "poll_interval = 1\n"
            "ssh_timeout = 5\n"
            "history_size = 10\n"
            f"known_hosts = {known_hosts}\n"
            "[host testbox]\n"
            "name = Test Rechner\n"
            "address = 127.0.0.1\n"
            f"port = {SSH_PORT}\n"
            "user = test\n"
            f"key_file = {key_path}\n"
        )
    environment = dict(os.environ)
    environment.update(
        DASHBOARD_CONFIG=config_path,
        DASHBOARD_TOKEN=TOKEN,
        DASHBOARD_PORT=str(HTTP_PORT),
        DASHBOARD_HOST="127.0.0.1",
    )
    process = subprocess.Popen(
        [BINARY], cwd=ROOT, env=environment,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    try:
        ready = False
        for _ in range(50):
            try:
                status, body = http_get("/")
                if status == 200:
                    ready = True
                    break
            except Exception:
                pass
            time.sleep(0.2)
        check(ready, "HTTP-Server erreichbar")
        if not ready:
            print(process.stdout.read())
            return 1
        status, body = http_get("/")
        check(b"Homelab Dashboard" in body, "Startseite wird ausgeliefert")
        status, _ = http_get("/static/app.js")
        check(status == 200, "Statische Dateien werden ausgeliefert")
        status, _ = http_get("/static/../hosts.conf")
        check(status == 400, "Path Traversal wird blockiert")
        status, _ = http_get("/api/hosts")
        check(status == 401, "API ohne Token wird abgelehnt (401)")
        status, _ = http_get("/api/hosts", token="falsch")
        check(status == 401, "API mit falschem Token wird abgelehnt (401)")

        hosts = None
        for _ in range(40):
            status, body = http_get("/api/hosts", token=TOKEN)
            if status == 200:
                data = json.loads(body)
                if data["hosts"] and data["hosts"][0]["status"] == "online":
                    hosts = data["hosts"]
                    if (data["hosts"][0]["metrics"].get("cpu_percent") is not None):
                        break
            time.sleep(0.5)
        check(hosts is not None, "SSH-Monitoring: Host wird als online gemeldet")
        if hosts is None:
            status, body = http_get("/api/hosts", token=TOKEN)
            print(body.decode())
            return 1
        host = hosts[0]
        metrics = host["metrics"]
        check(host["id"] == "testbox" and host["name"] == "Test Rechner",
              "Host-Stammdaten korrekt")
        check(len(metrics.get("hostname", "")) > 0, "Hostname ueber SSH empfangen")
        check(len(metrics.get("cpu_model", "")) > 0, "CPU-Modellname ueber SSH empfangen")
        check(metrics.get("mem_total_kb", 0) > 0, "Arbeitsspeicher erkannt")
        check(metrics.get("cpu_percent") is not None, "CPU-Auslastung berechnet")
        check(len(metrics.get("net", [])) > 0, "Netzwerk-Schnittstellen erkannt")
        check(len(host["history"]["cpu"]) > 0, "Verlauf wird gespeichert")
        check(host.get("ping_ms") is not None and host["ping_ms"] >= 0,
              "Ping-Latenz wird gemessen")

        status, body = http_get("/api/hosts/testbox", token=TOKEN)
        check(status == 200 and json.loads(body)["id"] == "testbox",
              "Einzelne Host-Abfrage funktioniert")
        status, _ = http_get("/api/hosts/gibt-es-nicht", token=TOKEN)
        check(status == 404, "Unbekannter Host liefert 404")

        new_host = {
            "id": "testbox2",
            "name": "Zweiter Testrechner",
            "address": "127.0.0.1",
            "port": SSH_PORT,
            "user": "test",
            "key_file": key_path,
        }
        status, _ = http_request("/api/hosts", method="POST", payload=new_host)
        check(status == 401, "Hinzufuegen ohne Token wird abgelehnt")
        status, _ = http_request("/api/hosts/testbox", method="DELETE")
        check(status == 401, "Loeschen ohne Token wird abgelehnt")
        status, body = http_request("/api/hosts", token=TOKEN, method="POST",
                                    payload=new_host)
        check(status == 201, "Rechner ueber die API hinzufuegen")
        status, _ = http_request("/api/hosts", token=TOKEN, method="POST",
                                 payload=new_host)
        check(status == 409, "Doppelte ID wird abgelehnt")
        invalid_host = {"id": "kaputt", "user": "test"}
        status, _ = http_request("/api/hosts", token=TOKEN, method="POST",
                                 payload=invalid_host)
        check(status == 400, "Pflichtfelder werden geprueft")
        invalid_id = dict(new_host, id="ungueltig/../id")
        status, _ = http_request("/api/hosts", token=TOKEN, method="POST",
                                 payload=invalid_id)
        check(status == 400, "Ungueltige ID wird abgelehnt")

        second_online = False
        for _ in range(40):
            status, body = http_request("/api/hosts", token=TOKEN)
            hosts = json.loads(body)["hosts"]
            second = next((h for h in hosts if h["id"] == "testbox2"), None)
            if (second and second["status"] == "online"
                    and second["metrics"].get("cpu_percent") is not None
                    and second.get("ping_ms") is not None):
                second_online = True
                break
            time.sleep(0.5)
        check(second_online, "Neuer Rechner wird ohne Neustart ueberwacht (inkl. Ping)")
        with open(config_path) as file:
            check("[host testbox2]" in file.read(),
                  "Hinzufuegen wird in hosts.conf gespeichert")

        status, _ = http_request("/api/hosts/testbox2", token=TOKEN, method="DELETE")
        check(status == 200, "Rechner ueber die API loeschen")
        status, body = http_request("/api/hosts", token=TOKEN)
        check(all(h["id"] != "testbox2" for h in json.loads(body)["hosts"]),
              "Geloeschter Rechner verschwindet aus der Liste")
        with open(config_path) as file:
            check("[host testbox2]" not in file.read(),
                  "Loeschen wird in hosts.conf gespeichert")
        status, _ = http_request("/api/hosts/testbox2", token=TOKEN, method="DELETE")
        check(status == 404, "Loeschen eines unbekannten Rechners liefert 404")

        import asyncio
        asyncio.run(terminal_test())
        rejected = asyncio.run(terminal_rejected("/ws/terminal/testbox?token=falsch"))
        check(rejected, "Web-Terminal mit falschem Token wird abgelehnt")
        rejected = asyncio.run(terminal_rejected(f"/ws/terminal/unknown?token={TOKEN}"))
        check(rejected, "Web-Terminal mit unbekanntem Host wird abgelehnt")
    finally:
        process.terminate()
        try:
            output = process.communicate(timeout=5)[0]
        except subprocess.TimeoutExpired:
            process.kill()
            output = process.communicate()[0]
        listener.close()
    check("AddressSanitizer" not in output and "runtime error:" not in output,
          "Keine Sanitizer-Befunde")
    print(f"\n{checks} Checks, {failures} Fehler")
    if failures:
        print("\nDashboard-Ausgabe:\n" + output)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
