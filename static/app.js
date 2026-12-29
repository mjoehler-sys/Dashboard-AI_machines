let token = localStorage.getItem("dashboard_token") || "";
let hostsCache = [];
let currentHostId = null;
let refreshTimer = null;

const viewIds = ["login-view", "overview-view", "detail-view", "terminal-view"];

function showView(name) {
  for (const id of viewIds) {
    document.getElementById(id).hidden = id !== name + "-view";
  }
  document.getElementById("main-nav").hidden = name === "login";
}

async function api(path) {
  const response = await fetch(path, {
    headers: { Authorization: "Bearer " + token },
  });
  if (response.status === 401) {
    logout();
    throw new Error("unauthorized");
  }
  if (!response.ok) {
    throw new Error("HTTP " + response.status);
  }
  return response.json();
}

function formatPercent(value) {
  return value === null || value === undefined ? "–" : value.toFixed(1) + " %";
}

function formatBytes(value) {
  if (value === null || value === undefined) return "–";
  if (value < 1024) return value.toFixed(0) + " B/s";
  if (value < 1024 * 1024) return (value / 1024).toFixed(1) + " KB/s";
  return (value / (1024 * 1024)).toFixed(2) + " MB/s";
}

function formatKilobytes(value) {
  if (value === null || value === undefined) return "–";
  if (value < 1024 * 1024) return (value / 1024).toFixed(0) + " MB";
  return (value / (1024 * 1024)).toFixed(1) + " GB";
}

function formatUptime(seconds) {
  if (seconds === null || seconds === undefined) return "–";
  const days = Math.floor(seconds / 86400);
  const hours = Math.floor((seconds % 86400) / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  if (days > 0) return days + " Tage, " + hours + " Std.";
  if (hours > 0) return hours + " Std., " + minutes + " Min.";
  return minutes + " Min.";
}

function meterClass(value) {
  if (value === null || value === undefined) return "";
  if (value >= 90) return "bad";
  if (value >= 70) return "warn";
  return "";
}

function meterHtml(label, value) {
  const percent = value === null || value === undefined ? 0 : Math.min(100, value);
  return (
    '<div class="meter"><div class="meter-label"><span>' + label + "</span><span>" +
    formatPercent(value) + '</span></div><div class="meter-bar"><div class="meter-fill ' +
    meterClass(value) + '" style="width:' + percent + '%"></div></div></div>'
  );
}

function drawSparkline(canvas, data) {
  const context = canvas.getContext("2d");
  const width = canvas.width = canvas.clientWidth * 2;
  const height = canvas.height = canvas.clientHeight * 2;
  context.clearRect(0, 0, width, height);
  const values = (data || []).filter((v) => v !== null && v !== undefined);
  if (values.length < 2) return;
  context.strokeStyle = "#4cc2ff";
  context.lineWidth = 2;
  context.beginPath();
  values.forEach((value, index) => {
    const x = (index / (values.length - 1)) * width;
    const y = height - (Math.min(100, Math.max(0, value)) / 100) * height;
    if (index === 0) context.moveTo(x, y);
    else context.lineTo(x, y);
  });
  context.stroke();
}

function statusDot(status) {
  return '<span class="status-dot status-' + status + '"></span>';
}

function escapeHtml(text) {
  const div = document.createElement("div");
  div.textContent = text == null ? "" : String(text);
  return div.innerHTML;
}

function renderOverview() {
  const grid = document.getElementById("hosts-grid");
  document.getElementById("no-hosts").hidden = hostsCache.length > 0;
  grid.innerHTML = "";
  for (const host of hostsCache) {
    const card = document.createElement("div");
    card.className = "panel host-card";
    const m = host.metrics || {};
    card.innerHTML =
      "<h3>" + statusDot(host.status) + escapeHtml(host.name) + "</h3>" +
      '<p class="muted">' + escapeHtml(host.host) + ":" + host.port + "</p>" +
      (host.error ? '<p class="error">' + escapeHtml(host.error) + "</p>" : "") +
      meterHtml("CPU", m.cpu_percent) +
      meterHtml("Arbeitsspeicher", m.mem_percent) +
      meterHtml("Festplatte", m.disk_use_percent) +
      '<canvas class="sparkline"></canvas>';
    card.addEventListener("click", () => openDetail(host.id));
    grid.appendChild(card);
    drawSparkline(card.querySelector("canvas"), host.history ? host.history.cpu : []);
  }
}

async function refreshHosts() {
  if (!token) return;
  try {
    const data = await api("/api/hosts");
    hostsCache = data.hosts;
    if (!document.getElementById("overview-view").hidden) {
      renderOverview();
    }
    if (!document.getElementById("detail-view").hidden && currentHostId) {
      renderDetail();
    }
  } catch (error) {
    if (error.message !== "unauthorized") console.error(error);
  }
}

function detailItem(label, value) {
  return '<div class="detail-item"><div class="label">' + label +
    '</div><div class="value">' + escapeHtml(value) + "</div></div>";
}

function renderDetail() {
  const host = hostsCache.find((h) => h.id === currentHostId);
  if (!host) return;
  const m = host.metrics || {};
  document.getElementById("detail-name").textContent = host.name;
  document.getElementById("detail-subtitle").textContent =
    host.host + ":" + host.port + (m.os ? " · " + m.os : "") +
    (m.hostname ? " · " + m.hostname : "");
  let html = "";
  if (host.error) {
    html += '<p class="error">' + escapeHtml(host.error) + "</p>";
  }
  html += '<div class="detail-grid">' +
    detailItem("Status", host.status) +
    detailItem("CPU", formatPercent(m.cpu_percent)) +
    detailItem("Arbeitsspeicher", formatPercent(m.mem_percent) +
      (m.mem_total_kb != null ? " von " + formatKilobytes(m.mem_total_kb) : "")) +
    detailItem("Festplatte", formatPercent(m.disk_use_percent) +
      (m.disk_total_kb != null ? " von " + formatKilobytes(m.disk_total_kb) : "")) +
    detailItem("Load (1/5/15 Min.)",
      (m.load1 ?? "–") + " / " + (m.load5 ?? "–") + " / " + (m.load15 ?? "–")) +
    detailItem("Laufzeit", formatUptime(m.uptime_seconds)) +
    "</div>";
  html += meterHtml("CPU", m.cpu_percent) + meterHtml("Arbeitsspeicher", m.mem_percent);
  html += '<canvas class="sparkline" id="detail-sparkline"></canvas>';
  if (m.net && m.net.length > 0) {
    html += "<h3>Netzwerk</h3><table><tr><th>Schnittstelle</th><th>Empfangen</th><th>Gesendet</th></tr>";
    for (const entry of m.net) {
      html += "<tr><td>" + escapeHtml(entry.interface) + "</td><td>" +
        formatBytes(entry.rx_rate) + "</td><td>" + formatBytes(entry.tx_rate) + "</td></tr>";
    }
    html += "</table>";
  }
  document.getElementById("detail-body").innerHTML = html;
  drawSparkline(document.getElementById("detail-sparkline"), host.history ? host.history.cpu : []);
}

function openDetail(hostId) {
  currentHostId = hostId;
  showView("detail");
  renderDetail();
}

function logout() {
  token = "";
  localStorage.removeItem("dashboard_token");
  hostsCache = [];
  if (refreshTimer) {
    clearInterval(refreshTimer);
    refreshTimer = null;
  }
  closeTerminal();
  showView("login");
}

document.getElementById("login-form").addEventListener("submit", async (event) => {
  event.preventDefault();
  token = document.getElementById("token-input").value.trim();
  try {
    const data = await api("/api/hosts");
    localStorage.setItem("dashboard_token", token);
    hostsCache = data.hosts;
    document.getElementById("login-error").hidden = true;
    showView("overview");
    renderOverview();
    if (!refreshTimer) {
      refreshTimer = setInterval(refreshHosts, 5000);
    }
  } catch (error) {
    document.getElementById("login-error").hidden = false;
  }
});

document.getElementById("logout-button").addEventListener("click", logout);
document.getElementById("nav-overview").addEventListener("click", () => showView("overview"));
document.getElementById("detail-back").addEventListener("click", () => showView("overview"));
document.getElementById("terminal-back").addEventListener("click", () => {
  closeTerminal();
  showView("detail");
});
document.getElementById("open-terminal").addEventListener("click", () => {
  const host = hostsCache.find((h) => h.id === currentHostId);
  showView("terminal");
  openTerminal(currentHostId, host ? host.name : currentHostId);
});

if (token) {
  showView("overview");
  refreshHosts();
  refreshTimer = setInterval(refreshHosts, 5000);
} else {
  showView("login");
}
