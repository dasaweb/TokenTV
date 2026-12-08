// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Arduino.h>

// Wi-Fi page with up to three saved networks. Embedded in the firmware so no LittleFS update is needed; it
// replaces the upstream data/web/wifi.html and reuses the stylesheet and scripts already on the filesystem.
// clang-format off
static const char WIFI_PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="de">
<head>
<meta charset="UTF-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>WLAN</title>
<link rel="stylesheet" href="./css/pico.min.css" />
<link rel="stylesheet" href="./css/style.css" />
<script src="./js/alpinejs.min.js" defer></script>
<script src="./js/utils.js"></script>
<script src="./js/themeSwitcher.js"></script>
<script src="./js/main.js"></script>
<script>
function wifiPage() {
  return {
    hasToken: !!localStorage.getItem("Authorization"), tokenRejected: false,
    saved: [], max: 3, connected: "", nearby: [], scanned: false, scanning: false, busy: false,
    ssid: "", password: "", showPassword: false, msg: "",
    async init() { if (this.hasToken) await this.load(); },
    async call(path, body) {
      const opts = body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) };
      const r = await apiFetch(path, opts);
      this.tokenRejected = r.status === 401;
      const j = await r.json().catch(() => ({}));
      if (!r.ok || j.status === "error") throw new Error(this.text(j.message) || ("HTTP " + r.status));
      return j;
    },
    text(m) {
      return { "saved network list full": "Schon " + this.max + " Netze gespeichert. Erst eins entfernen.",
        "failed to connect": "Verbindung fehlgeschlagen (Passwort oder Empfang pruefen).",
        "password must be empty or 8..64 characters": "Das Passwort muss 8 bis 64 Zeichen lang sein (leer bei offenen Netzen).",
        "ssid must be 1..32 bytes": "Der Netzname darf hoechstens 32 Zeichen lang sein." }[m] || m;
    },
    apply(j) { this.saved = j.networks || []; this.max = j.max || 3; this.connected = j.connected || ""; },
    async load() {
      try { this.apply(await this.call("/api/v1/wifi/saved")); } catch (e) { this.msg = "Laden: " + e.message; }
    },
    async scan() {
      this.scanning = true; this.msg = "";
      try {
        const r = await apiFetch("/api/v1/wifi/scan");
        this.tokenRejected = r.status === 401;
        if (!r.ok) throw new Error("HTTP " + r.status);
        const list = await r.json();
        // Older firmware lists an SSID once per access point; keep the strongest
        const best = {};
        for (const n of Array.isArray(list) ? list : []) {
          if (n.ssid && (!best[n.ssid] || n.rssi > best[n.ssid].rssi)) best[n.ssid] = n;
        }
        this.nearby = Object.values(best).sort((a, b) => b.rssi - a.rssi);
        this.scanned = true;
      } catch (e) { this.msg = "Suche fehlgeschlagen: " + e.message; }
      this.scanning = false;
    },
    rssiOf(ssid) { const n = this.nearby.find((x) => x.ssid === ssid); return n ? n.rssi : null; },
    bars(rssi) { return rssi > -55 ? "▮▮▮▮" : rssi > -65 ? "▮▮▮▯" : rssi > -75 ? "▮▮▯▯" : "▮▯▯▯"; },
    isSaved(ssid) { return this.saved.some((n) => n.ssid === ssid); },
    get full() { return this.saved.length >= this.max && !this.isSaved(this.ssid); },
    pick(ssid) {
      this.ssid = ssid; this.password = ""; this.msg = "";
      setTimeout(() => { const el = document.getElementById("wifi-pass"); if (el) el.focus(); }, 50);
    },
    async save() {
      this.busy = true; this.msg = "";
      try {
        this.apply(await this.call("/api/v1/wifi/saved", { ssid: this.ssid, password: this.password }));
        this.msg = "„" + this.ssid + "“ gespeichert."; this.ssid = ""; this.password = "";
      } catch (e) { this.msg = e.message; }
      this.busy = false;
    },
    async connect() {
      if (this.connected && this.connected !== this.ssid &&
          !confirm("Das Geraet wechselt jetzt von „" + this.connected + "“ zu „" + this.ssid + "“. Diese Seite ist danach evtl. nicht mehr erreichbar, die neue IP steht auf dem Display. Weiter?")) return;
      this.busy = true; this.msg = "Verbinde (kann bis zu 50 Sekunden dauern)...";
      try {
        const j = await this.call("/api/v1/wifi/connect", { ssid: this.ssid, password: this.password });
        this.msg = "Verbunden mit „" + this.ssid + "“, IP " + (j.ip || "?") + ".";
        this.ssid = ""; this.password = "";
        await this.load();
      } catch (e) {
        this.msg = e.message === "Failed to fetch" || e.message === "Load failed"
          ? "Keine Antwort mehr. Das Geraet hat vermutlich das Netz gewechselt, die IP steht auf dem Display."
          : e.message;
      }
      this.busy = false;
    },
    async forget(ssid) {
      const warn = ssid === this.connected ? " Die aktuelle Verbindung bleibt bis zum naechsten Neustart bestehen." : "";
      if (!confirm("„" + ssid + "“ entfernen?" + warn)) return;
      try { this.apply(await this.call("/api/v1/wifi/forget", { ssid })); this.msg = "„" + ssid + "“ entfernt."; }
      catch (e) { this.msg = e.message; }
    },
  };
}
</script>
</head>
<body>
<main class="container">
<header id="header-placeholder"></header>
<a href="./index.html" class="wifi-back-link">&larr; Back to Home</a>

<section x-data="wifiPage()" x-init="init()">
  <h2>WLAN</h2>

  <article x-show="!hasToken || tokenRejected">
    <p><strong>Kein gueltiges API-Token im Browser.</strong> Bitte zuerst auf der Seite
      <a href="./token.html">API Token</a> das Token des Geraets eintragen und speichern.</p>
  </article>

  <article>
    <h3>Gespeicherte Netze <small x-text="'(' + saved.length + ' von ' + max + ')'"></small></h3>
    <table>
      <tbody>
        <template x-for="n in saved" :key="n.ssid">
          <tr>
            <td><strong x-text="n.ssid"></strong>
              <small x-show="n.ssid === connected"> &middot; verbunden</small>
              <small x-show="n.ssid !== connected && scanned && rssiOf(n.ssid) !== null" x-text="' \u00B7 in Reichweite, ' + rssiOf(n.ssid) + ' dBm'"></small>
              <small x-show="n.ssid !== connected && scanned && rssiOf(n.ssid) === null"> &middot; nicht in Reichweite</small>
              <small x-show="n.open"> &middot; offen</small></td>
            <td style="text-align:right"><button type="button" class="secondary outline" @click="forget(n.ssid)">Entfernen</button></td>
          </tr>
        </template>
        <tr x-show="saved.length === 0"><td><em>Noch kein Netz gespeichert.</em></td></tr>
      </tbody>
    </table>
    <small>Beim Start verbindet sich das Geraet mit dem staerksten gespeicherten Netz in Reichweite. Klappt
      keins, oeffnet es den Access Point <code>GeekMagic</code> zum Einrichten.</small>
  </article>

  <article>
    <h3>Netz hinzufuegen</h3>
    <form @submit.prevent="save()">
      <label for="wifi-ssid">Netzname (SSID)</label>
      <input id="wifi-ssid" type="text" x-model="ssid" autocomplete="off" maxlength="32" />
      <label for="wifi-pass">Passwort</label>
      <div class="password-row">
        <input id="wifi-pass" :type="showPassword ? 'text' : 'password'" x-model="password" autocomplete="new-password" maxlength="64" />
        <button type="button" class="eye-btn" @click="showPassword = !showPassword" aria-label="Passwort zeigen"
          x-text="showPassword ? '◉' : '○'"></button>
      </div>
      <small x-show="isSaved(ssid)">Dieses Netz ist schon gespeichert, das Passwort wird ersetzt.</small>
      <small x-show="full">Schon <span x-text="max"></span> Netze gespeichert. Erst eins entfernen.</small>
      <div class="action-row" style="display:flex;gap:1em;flex-wrap:wrap">
        <button type="submit" :disabled="busy || !ssid || full">Speichern</button>
        <button type="button" class="secondary" @click="connect()" :disabled="busy || !ssid || full">Speichern &amp; jetzt verbinden</button>
      </div>
      <small><strong>Speichern</strong> merkt sich das Netz fuer spaeter, z. B. fuer einen anderen Ort.
        <strong>Jetzt verbinden</strong> wechselt sofort und speichert das Netz nur, wenn die Verbindung klappt.</small>
    </form>
  </article>

  <article>
    <h3>Netze in der Naehe</h3>
    <button type="button" class="secondary" @click="scan()" :disabled="scanning"
      x-text="scanning ? 'Suche...' : 'Netze suchen'"></button>
    <table x-show="scanned">
      <tbody>
        <template x-for="n in nearby" :key="n.ssid">
          <tr>
            <td><strong x-text="n.ssid"></strong> <small x-show="isSaved(n.ssid)">&middot; gespeichert</small></td>
            <td><span x-text="n.rssi + ' dBm'"></span> <span x-text="bars(n.rssi)"></span></td>
            <td style="text-align:right"><button type="button" class="outline" @click="pick(n.ssid)">Uebernehmen</button></td>
          </tr>
        </template>
        <tr x-show="nearby.length === 0"><td><em>Keine Netze gefunden.</em></td></tr>
      </tbody>
    </table>
  </article>

  <p x-text="msg"></p>
</section>

<footer id="footer-placeholder"></footer>
</main>
</body>
</html>
)HTML";
// clang-format on
