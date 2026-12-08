// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Arduino.h>

// Login/status page for the Claude usage screen. Embedded in the firmware so no LittleFS
// update is needed; it reuses the stylesheet and scripts already on the filesystem.
// clang-format off
static const char CLAUDE_PAGE_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="de">
<head>
<meta charset="UTF-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>Claude Usage</title>
<link rel="stylesheet" href="./css/pico.min.css" />
<link rel="stylesheet" href="./css/style.css" />
<script src="./js/alpinejs.min.js" defer></script>
<script src="./js/utils.js"></script>
<script src="./js/themeSwitcher.js"></script>
<script src="./js/main.js"></script>
<script>
function claudeHandler() {
  return {
    hasToken: !!localStorage.getItem("Authorization"), tokenRejected: false,
    s: null, url: "", code: "", scope: "user:profile", msg: "", busy: false, timer: null, layout: 0, pace: true, outline: false,
    colors: 0, color: "#d97757",
    previews: [
      "linear-gradient(90deg,#30c458,#ffb020 55%,#ff4038)",
      "linear-gradient(90deg,#288cff,#aa5ae6 50%,#ff3c46)",
      "linear-gradient(90deg,#414487,#2a788e 35%,#22a884 65%,#7ad151 85%,#fde725)",
      "linear-gradient(90deg,#31c65a 0 70%,#ffb221 70% 90%,#ff4539 90%)",
      "linear-gradient(90deg,#30c458,#ffb020 55%,#ff4038)",
    ],
    preview() { return this.colors === 5 ? this.color : this.previews[this.colors] || this.previews[0]; },
    bl: { brightness: 100, brightness_night: 20, brightness_auto: false, latitude: 51.16, longitude: 10.45 },
    async init() {
      if (!this.hasToken) return;
      await this.load();
      this.timer = setInterval(() => { if (!this.busy) this.load(); }, 15000);
    },
    async call(path, body) {
      const opts = body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) };
      const r = await apiFetch(path, opts);
      this.tokenRejected = r.status === 401;
      const j = await r.json().catch(() => ({}));
      if (!r.ok) throw new Error(j.message || ("HTTP " + r.status));
      return j;
    },
    async load() {
      try { this.s = await this.call("/api/v1/claude/status"); this.layout = this.s.layout || 0; this.pace = this.s.pace !== false; this.outline = !!this.s.outline;
        this.colors = this.s.colors || 0; if (this.s.color) this.color = this.s.color;
        for (const k of Object.keys(this.bl)) if (this.s[k] !== undefined) this.bl[k] = this.s[k]; }
      catch (e) { this.msg = "Status: " + e.message; }
    },
    async saveDisplay() {
      try { await this.call("/api/v1/claude/display", { layout: this.layout, pace: this.pace, outline: this.outline, colors: this.colors, color: this.color }); this.msg = "Anzeige gespeichert."; }
      catch (e) { this.msg = "Anzeige: " + e.message; }
    },
    async saveBrightness() {
      try { Object.assign(this.s, await this.call("/api/v1/claude/display", this.bl)); this.msg = "Helligkeit gespeichert."; }
      catch (e) { this.msg = "Helligkeit: " + e.message; }
    },
    async start() {
      this.busy = true; this.msg = "";
      try {
        const j = await this.call("/api/v1/claude/login/start", { scope: this.scope });
        this.url = j.url;
        window.open(j.url, "_blank", "noopener");
      } catch (e) { this.msg = e.message; }
      this.busy = false;
    },
    async finish() {
      this.busy = true; this.msg = "Pruefe Code (dauert einige Sekunden)...";
      try {
        await this.call("/api/v1/claude/login/finish", { code: this.code });
        // The device exchanges the code in the background; poll until it reports a result
        // First poll only after the device had time for the TLS exchange; open browser connections cost heap
        for (let i = 0; i < 20; i++) {
          await new Promise((r) => setTimeout(r, i === 0 ? 8000 : 3000));
          try { this.s = await this.call("/api/v1/claude/status"); } catch (e) { continue; }
          if (this.s.logged_in) { this.msg = "Angemeldet."; this.code = ""; this.url = ""; break; }
          if (this.s.login_error) { this.msg = "Fehler: " + this.s.login_error + " (bitte Login neu starten)"; break; }
        }
      } catch (e) { this.msg = "Fehler: " + e.message; }
      this.busy = false;
    },
    async refresh() {
      try { await this.call("/api/v1/claude/refresh", {}); this.msg = "Abruf angestossen."; setTimeout(() => this.load(), 6000); }
      catch (e) { this.msg = e.message; }
    },
    async logout() {
      if (!confirm("Token vom Geraet loeschen?")) return;
      try { await this.call("/api/v1/claude/logout", {}); this.msg = "Abgemeldet."; await this.load(); }
      catch (e) { this.msg = e.message; }
    },
    pct(l) { return l && l.valid ? Math.round(l.percent) + " %" : "-"; },
    clock(ts) { return ts ? new Date(ts * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" }) : "-"; },
    when(ts) { return ts ? new Date(ts * 1000).toLocaleString() : "-"; },
    get needsLogin() { return this.s && (!this.s.logged_in || this.s.state === "relogin_needed"); },
  };
}
</script>
</head>
<body>
<main class="container">
<header id="header-placeholder"></header>
<a href="./index.html" class="wifi-back-link">&larr; Back to Home</a>

<section x-data="claudeHandler()" x-init="init()">
  <h2>Claude Usage</h2>

  <template x-if="!hasToken || tokenRejected">
    <p>Das Geraet lehnt den API-Token dieses Browsers ab oder es ist keiner gespeichert. Bitte den aktuellen
      Token auf der <a href="./token.html">Token-Seite</a> eintragen und speichern.</p>
  </template>

  <template x-if="s">
    <article>
      <p><strong>Status:</strong> <span x-text="s.state"></span>
        <span x-show="s.error" x-text="' – ' + s.error"></span></p>
      <p><strong>5 Stunden:</strong> <span x-text="pct(s.session)"></span>,
        Reset <span x-text="when(s.session.resets_at)"></span></p>
      <p><strong>Woche:</strong> <span x-text="pct(s.weekly)"></span>,
        Reset <span x-text="when(s.weekly.resets_at)"></span></p>
      <p><small>Zuletzt abgerufen: <span x-text="when(s.fetched_at)"></span> ·
        Heap frei: <span x-text="s.free_heap"></span> B (Block <span x-text="s.max_free_block"></span> B)</small></p>
      <div x-show="s.logged_in" style="display:flex;gap:1em;flex-wrap:wrap">
        <button type="button" class="secondary" @click="refresh()">Jetzt abrufen</button>
        <button type="button" class="contrast" @click="logout()">Abmelden</button>
      </div>
    </article>
  </template>

  <template x-if="s">
    <article>
      <label for="claude-layout"><strong>Layout auf dem Display</strong></label>
      <select id="claude-layout" x-model.number="layout" @change="saveDisplay()">
        <option value="0">Ringe</option>
        <option value="1">Balken</option>
      </select>
      <label>
        <input type="checkbox" role="switch" x-model="pace" @change="saveDisplay()" />
        Zeit-Markierung anzeigen
      </label>
      <label x-show="layout === 1">
        <input type="checkbox" role="switch" x-model="outline" @change="saveDisplay()" />
        Balken-Karten nur umrandet (schwarzer Hintergrund, mehr Kontrast)
      </label>
      <label for="claude-colors"><strong>Farben der Anzeige</strong></label>
      <select id="claude-colors" x-model.number="colors" @change="saveDisplay()">
        <option value="0">Verlauf Gruen &rarr; Gelb &rarr; Rot</option>
        <option value="1">Verlauf Blau &rarr; Violett &rarr; Rot</option>
        <option value="2">Verlauf Viridis (Blau &rarr; Gruen &rarr; Gelb)</option>
        <option value="3">Ampel in Stufen (ab 70 % gelb, ab 90 % rot)</option>
        <option value="4">Einfarbig nach Fuellstand (Gruen &rarr; Rot)</option>
        <option value="5">Einfarbig, eigene Farbe</option>
      </select>
      <div style="height:12px;border-radius:4px;margin:-0.5em 0 1em" :style="{ background: preview() }"></div>
      <label x-show="colors === 5">Eigene Farbe
        <input type="color" x-model="color" @change="saveDisplay()" style="height:2.5em;padding:0.2em" />
      </label>
      <small x-show="colors <= 2">Die Farbe laeuft entlang der Anzeige: ein voller Ring oder Balken endet beim
        letzten Ton.</small>
      <small x-show="colors === 4">Die ganze Anzeige nimmt die Farbe ihres aktuellen Werts an.</small>
      <small>Der weisse Strich zeigt, wie viel Zeit des Fensters (5 Stunden bzw. Woche) schon vergangen ist.
        Liegt der Verbrauch dahinter, bist du langsamer als gleichmaessig verteilt. Bei den Balken steht
        zusaetzlich die Reserve darunter.</small>
    </article>
  </template>

  <template x-if="s">
    <article>
      <label for="bl-day"><strong x-text="bl.brightness_auto ? 'Helligkeit tagsueber' : 'Helligkeit'"></strong>
        <span x-text="bl.brightness + ' %'"></span></label>
      <input id="bl-day" type="range" min="0" max="100" step="5" x-model.number="bl.brightness" @change="saveBrightness()" />
      <label>
        <input type="checkbox" role="switch" x-model="bl.brightness_auto" @change="saveBrightness()" />
        Nachts abdunkeln (nach Sonnenauf- und -untergang)
      </label>
      <div x-show="bl.brightness_auto">
        <label for="bl-night">Helligkeit nachts <span x-text="bl.brightness_night + ' %'"></span></label>
        <input id="bl-night" type="range" min="0" max="100" step="5" x-model.number="bl.brightness_night" @change="saveBrightness()" />
        <div class="grid">
          <label>Breitengrad <input type="number" step="0.01" min="-90" max="90" x-model.number="bl.latitude" @change="saveBrightness()" /></label>
          <label>Laengengrad <input type="number" step="0.01" min="-180" max="180" x-model.number="bl.longitude" @change="saveBrightness()" /></label>
        </div>
        <small>Sonnenaufgang <span x-text="clock(s.sunrise)"></span>, Sonnenuntergang <span x-text="clock(s.sunset)"></span>,
          aktuell <span x-text="s.brightness_now + ' %'"></span>. In der Daemmerung (Sonne zwischen 6&deg; unter und
          6&deg; ueber dem Horizont) wird stufenlos uebergeblendet. Koordinaten z. B. aus einer Karten-App,
          Osten und Norden positiv.</small>
      </div>
      <small x-show="bl.brightness === 0 || (bl.brightness_auto && bl.brightness_night === 0)">0 % schaltet die
        Hintergrundbeleuchtung ganz aus.</small>
    </article>
  </template>

  <template x-if="needsLogin">
    <article>
      <h3>Mit Claude anmelden</h3>
      <p>Das Geraet meldet sich mit einem eigenen OAuth-Login an (unabhaengig von Claude Code auf deinem Rechner).</p>
      <p><strong>1.</strong> Login starten, im neuen Tab bei Claude anmelden und autorisieren.</p>
      <button type="button" @click="start()" :disabled="busy">Login starten</button>
      <p x-show="url"><small>Falls kein Tab aufging: <a :href="url" target="_blank" rel="noopener">Login-Link oeffnen</a></small></p>
      <p><strong>2.</strong> Den angezeigten Code (Format <code>code#state</code>) hier einfuegen:</p>
      <input type="text" x-model="code" placeholder="Code einfuegen" autocomplete="off" />
      <button type="button" @click="finish()" :disabled="busy || !code">Code bestaetigen</button>
      <details>
        <summary>Erweitert</summary>
        <label>OAuth-Scope <input type="text" x-model="scope" /></label>
        <small>Standard ist <code>user:profile</code>. Falls der Abruf mit HTTP 403 scheitert:
          <code>user:profile user:inference</code> verwenden.</small>
      </details>
    </article>
  </template>

  <p x-text="msg"></p>
</section>

<footer id="footer-placeholder"></footer>
</main>
</body>
</html>
)HTML";
// clang-format on
