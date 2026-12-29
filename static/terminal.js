let terminal = null;
let terminalSocket = null;
let fitAddon = null;

function closeTerminal() {
  if (terminalSocket) {
    terminalSocket.close();
    terminalSocket = null;
  }
  if (terminal) {
    terminal.dispose();
    terminal = null;
  }
  fitAddon = null;
}

function sendResize(cols, rows) {
  if (!terminalSocket || terminalSocket.readyState !== WebSocket.OPEN || !terminal) {
    return;
  }
  terminalSocket.send(JSON.stringify({
    type: "resize",
    cols: cols || terminal.cols,
    rows: rows || terminal.rows,
  }));
}

function openTerminal(hostId, hostName) {
  closeTerminal();
  document.getElementById("terminal-title").textContent = hostName;
  const status = document.getElementById("terminal-status");
  status.textContent = "Verbinde …";
  const container = document.getElementById("terminal");
  container.innerHTML = "";
  terminal = new Terminal({ cursorBlink: true, fontSize: 14 });
  const FitAddonClass = window.FitAddon && window.FitAddon.FitAddon
    ? window.FitAddon.FitAddon
    : window.FitAddon;
  fitAddon = new FitAddonClass();
  terminal.loadAddon(fitAddon);
  terminal.open(container);
  fitAddon.fit();
  const protocol = location.protocol === "https:" ? "wss" : "ws";
  const url = protocol + "://" + location.host + "/ws/terminal/" +
    encodeURIComponent(hostId) + "?token=" + encodeURIComponent(token);
  terminalSocket = new WebSocket(url);
  terminalSocket.onopen = () => {
    status.textContent = "Verbunden";
    sendResize();
    terminal.focus();
  };
  terminalSocket.onclose = () => {
    status.textContent = "Getrennt";
  };
  terminalSocket.onerror = () => {
    status.textContent = "Verbindungsfehler";
  };
  terminalSocket.onmessage = (event) => {
    let message;
    try {
      message = JSON.parse(event.data);
    } catch (error) {
      return;
    }
    if (message.type === "output") {
      terminal.write(message.data);
    } else if (message.type === "error") {
      terminal.write("\r\nFehler: " + message.data + "\r\n");
      status.textContent = "Fehler";
    }
  };
  terminal.onData((data) => {
    if (terminalSocket && terminalSocket.readyState === WebSocket.OPEN) {
      terminalSocket.send(JSON.stringify({ type: "input", data: data }));
    }
  });
  terminal.onResize(({ cols, rows }) => sendResize(cols, rows));
}

window.addEventListener("resize", () => {
  if (fitAddon && terminal && !document.getElementById("terminal-view").hidden) {
    fitAddon.fit();
  }
});
