# Homelab Dashboard

Eine kleine Web-Anwendung in **C**, mit der du alle deine Rechner an einem Ort siehst:
Auslastung von CPU, Arbeitsspeicher, Festplatte und Netzwerk, Load und Laufzeit –
abgefragt über **SSH** – plus ein **Web-Terminal** pro Rechner direkt im Browser.

## Funktionen

- Übersichtskarten für alle konfigurierten Rechner mit Status-Ampel, Ping-Latenz und Verlaufskurve
- Komponenten-Namen statt generischer Beschriftungen: Prozessormodell (z. B. „Intel Core i7-9700“) und RAM-Größe (z. B. „16 GB RAM“) als Labels, die Prozent-Auslastung bleibt daneben sichtbar
- Rechner direkt im Web-Interface hinzufügen und entfernen – sofort aktiv und in `hosts.conf` gespeichert
- Detailansicht pro Rechner: CPU, RAM, Festplatte, Load, Laufzeit, Netzwerk-Raten
- Web-Terminal (SSH-Shell im Browser, inkl. Fenstergrößen-Anpassung)
- Anmeldung über ein Token, Host-Schlüssel-Prüfung über `known_hosts`
- Keine Cloud, keine externen CDN-Abhängigkeiten: alles läuft auf deinem eigenen Rechner

## Voraussetzungen

- Auf dem **Dashboard-Rechner**: Linux, C-Compiler, `make`, libssh2 und OpenSSL
- Auf den **überwachten Rechnern**: Linux mit SSH-Server (die Metriken stammen aus `/proc`)

Debian/Ubuntu:

```bash
sudo apt install build-essential libssh2-1-dev libssl-dev
```

Fedora:

```bash
sudo dnf install gcc make libssh2-devel openssl-devel
```

## Bauen und testen

```bash
make          # erzeugt das Programm ./homelab-dashboard
make test     # Unit-Tests für Metrik-Berechnung und Konfiguration
```

## Rechner vorbereiten

Auf jedem Rechner, den du überwachen möchtest:

1. SSH-Server muss laufen (bei den meisten Linux-Systemen bereits aktiv).
2. Vom Dashboard-Rechner aus **einmalig** verbinden, damit der Host-Schlüssel
   in `~/.ssh/known_hosts` gespeichert wird:

   ```bash
   ssh admin@192.168.1.10     # Benutzer und Adresse anpassen, mit "yes" bestätigen
   ```

3. Damit kein Passwort nötig ist, SSH-Schlüssel hinterlegen:

   ```bash
   ssh-copy-id admin@192.168.1.10
   ```

## Konfiguration

```bash
cp hosts.example.conf hosts.conf
```

Dann `hosts.conf` öffnen und die Adressen, Benutzer und Schlüsselpfade eintragen:

```ini
poll_interval = 5        # Abfrageintervall in Sekunden
ssh_timeout = 8          # Timeout pro SSH-Verbindung in Sekunden
history_size = 60        # Anzahl der Verlaufs-Messwerte

[host home-server]       # frei wählbare ID
name = Home Server       # Anzeigename
address = 192.168.1.10   # IP-Adresse oder Hostname
port = 22
user = admin
key_file = ~/.ssh/id_ed25519
```

Pro Rechner ein eigener `[host ...]`-Block. Statt `key_file` kann auch `password = ...`
verwendet werden (nicht empfohlen) – ohne beides wird der SSH-Agent versucht.

**Wichtig:** `hosts.conf` enthält deine Zugangsdaten und ist über `.gitignore`
vom Versionskontroll-System ausgeschlossen. Nicht hochladen oder teilen.

## Ping und Rechner-Verwaltung im Web-Interface

- **Ping:** Die angezeigte Latenz in Millisekunden misst den TCP-Verbindungsaufbau
  zum SSH-Port des Rechners. Das funktioniert ohne Administrator-Rechte (kein ICMP
  nötig) und liefert auch dann einen Wert, wenn der SSH-Login selbst fehlschlägt.
- **Hinzufügen:** In der Übersicht auf „＋ Rechner hinzufügen“ klicken und die
  Zugangsdaten eintragen. Der Rechner wird sofort ohne Neustart überwacht.
- **Entfernen:** In der Detailansicht des Rechners auf „Rechner entfernen“ klicken.
- Beide Änderungen werden sofort in `hosts.conf` geschrieben und bleiben nach einem
  Neustart erhalten. Die Datei wird dabei neu erzeugt: Eigene Kommentare gehen
  verloren, die Einstellungen selbst bleiben erhalten.

Zugehörige API-Endpunkte (jeweils mit Bearer-Token):
`POST /api/hosts` mit JSON (`id`, `address`, `user` sind Pflicht, optional `name`,
`port`, `key_file`, `password`) und `DELETE /api/hosts/<id>`.

## Starten

```bash
./homelab-dashboard
```

Beim ersten Start ohne Token wird eines generiert und ausgegeben:

```
DASHBOARD_TOKEN nicht gesetzt, generiertes Token: <langer-zufälliger-text>
Dashboard läuft auf http://127.0.0.1:8000 (2 Rechner konfiguriert)
```

Dieses Token im Browser auf der Anmeldeseite eingeben. Alternativ selbst festlegen:

```bash
DASHBOARD_TOKEN='mein-geheimes-token' ./homelab-dashboard
```

Danach im Browser `http://127.0.0.1:8000` öffnen.

### Umgebungsvariablen

| Variable | Standard | Bedeutung |
| --- | --- | --- |
| `DASHBOARD_CONFIG` | `hosts.conf` | Pfad zur Konfiguration |
| `DASHBOARD_TOKEN` | zufällig generiert | Anmelde-Token |
| `DASHBOARD_HOST` | `127.0.0.1` | Adresse, an die der Server bindet |
| `DASHBOARD_PORT` | `8000` | Port |
| `DASHBOARD_KNOWN_HOSTS` | `~/.ssh/known_hosts` | Datei mit den Host-Schlüsseln |
| `DASHBOARD_STATIC` | `static` | Verzeichnis der Web-Dateien |
| `DASHBOARD_SCRIPT` | `scripts/host_metrics.sh` | Skript für die Metrik-Abfrage |

Die Befehle aus dem Repository-Hauptverzeichnis ausführen, damit die relativen
Pfade (`static`, `scripts`) gefunden werden.

## Sicherheitshinweise

- Der Server bindet standardmäßig nur an **127.0.0.1** (nur dieser Rechner).
  Das so lassen, wenn nur du lokalen Zugriff brauchst.
- **Nicht direkt ins Internet stellen.** Für Zugriff von anderen Geräten im Netz:
  einen Reverse Proxy mit HTTPS und eigener Authentifizierung davor schalten
  (z. B. Caddy oder nginx) und `DASHBOARD_HOST` entsprechend setzen.
- Das Token und die `hosts.conf` geheim halten.
- Die Host-Schlüssel-Prüfung ist bewusst Pflicht: Wenn ein Rechner meldet
  „Host-Schlüssel unbekannt" oder „stimmt nicht überein", zuerst per `ssh`
  verbinden und den Schlüssel prüfen, statt die Prüfung zu umgehen.
- Wer das Token besitzt, kann Rechner hinzufügen und entfernen sowie über das
  Web-Terminal eine Shell mit den Rechten des konfigurierten SSH-Benutzers öffnen.
  Token daher wie ein Passwort behandeln.

## Integrationstest (optional)

Der Integrationstest startet einen echten SSH-Testserver und ein echtes
Dashboard und prüft Monitoring, API, Absicherung und Web-Terminal:

```bash
make
python3 -m venv .venv
.venv/bin/pip install paramiko websockets
.venv/bin/python tests/integration_test.py
```

## Projektstruktur

```
src/            C-Quellcode (HTTP-Server, WebSocket, SSH, Poller, Metriken)
static/         Web-Frontend (HTML/CSS/JavaScript, xterm.js lokal eingebunden)
scripts/        Shell-Skript, das auf den überwachten Rechnern die Metriken liefert
tests/          Unit-Tests (C) und Integrationstest (Python)
vendor/         cJSON (MIT-Lizenz, siehe vendor/LICENSE-cJSON.txt)
```

Eingebundene Drittanbieter-Bibliotheken: cJSON (MIT) und xterm.js inkl. Fit-Addon
(MIT, Lizenzen unter `static/vendor/xterm/`). libssh2 und OpenSSL werden als
Systembibliotheken gelinkt.
