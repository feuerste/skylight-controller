#include "web_portal.h"
#include "mesh_protocol.h"
#include "storage.h"

#include <WiFi.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <Update.h>
#include <ping/ping_sock.h>
#include <lwip/ip_addr.h>

static WebServer  server(80);
static AppConfig* g_cfg   = nullptr;
static LampState* g_state = nullptr;
static unsigned long wifi_disconnect_since = 0;
static bool          wifi_reconnect_tried  = false;

// Asynchronous gateway ICMP reachability probe (detects zombie Wi-Fi links)
static esp_ping_handle_t ping_hdl          = nullptr;
static volatile bool     ping_in_progress  = false;
static volatile bool     ping_finished     = false;
static volatile bool     ping_succeeded    = false;
static unsigned long     last_gw_probe_ms  = 0;
static uint8_t           gw_fail_count     = 0;

static void onPingSuccess(esp_ping_handle_t hdl, void* args) {
  ping_succeeded = true;
}

static void onPingEnd(esp_ping_handle_t hdl, void* args) {
  ping_finished = true;
}

static void startGatewayProbe() {
  if (ping_in_progress || ping_hdl != nullptr) return;
  IPAddress gw = WiFi.gatewayIP();
  if (gw == IPAddress(0, 0, 0, 0)) return;

  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  cfg.count       = 1;
  cfg.interval_ms = 1000;
  cfg.timeout_ms  = 1500;
  cfg.data_size   = 32;
  cfg.target_addr.type = IPADDR_TYPE_V4;
  ip4_addr_set_u32(ip_2_ip4(&cfg.target_addr), (uint32_t)gw);

  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = onPingSuccess;
  cbs.on_ping_end     = onPingEnd;

  ping_succeeded   = false;
  ping_finished    = false;
  ping_in_progress = true;

  if (esp_ping_new_session(&cfg, &cbs, &ping_hdl) == ESP_OK) {
    esp_ping_start(ping_hdl);
  } else {
    ping_hdl         = nullptr;
    ping_in_progress = false;
  }
}

static String htmlEscape(const String& s) {
  String out;
  out.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&')      out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else if (c == '\'') out += "&#39;";
    else out += c;
  }
  return out;
}

static String jsonEscape(const String& s) {
  String out;
  out.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out;
}

static bool checkAuth() {
  if (!g_cfg || g_cfg->auth_pass.length() == 0) return true;
  if (!server.authenticate("admin", g_cfg->auth_pass.c_str())) {
    server.requestAuthentication(BASIC_AUTH, "Skylight Controller");
    return false;
  }
  return true;
}

static const char HTML_TEMPLATE[] PROGMEM = R"rawliteral(<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Philips Skylight Controller</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--text:#f8fafc;--muted:#94a3b8;--border:#334155;--accent:#3b82f6;--green:#22c55e;--red:#ef4444;}
body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;background:var(--bg);color:var(--text);max-width:540px;margin:24px auto;padding:16px;line-height:1.5;}
.card{background:var(--card);border:1px solid var(--border);border-radius:14px;padding:20px;margin-bottom:20px;box-shadow:0 4px 12px rgba(0,0,0,0.3);}
h1,h3{margin:0 0 12px 0;font-weight:600;}
.badge{display:inline-block;padding:6px 16px;border-radius:999px;font-weight:700;font-size:15px;color:#fff;margin:8px 0;}
.badge-on{background:var(--green);box-shadow:0 0 12px rgba(34,197,94,0.4);}
.badge-off{background:#475569;}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin:12px 0;}
.grid-3{display:grid;grid-template-columns:1fr 1fr 1fr;gap:8px;margin:12px 0;}
.btn{display:block;padding:12px 14px;border:none;border-radius:10px;font-size:14px;font-weight:600;cursor:pointer;color:#fff;text-align:center;text-decoration:none;transition:all 0.15s ease;box-sizing:border-box;}
.btn:hover{filter:brightness(1.1);transform:translateY(-1px);}
.b-pwr{background:var(--accent);grid-column:span 2;padding:15px;font-size:16px;}
.b-dim{background:#0284c7;}.b-scn{background:#6366f1;}
.b-pair{background:var(--red);font-size:15px;padding:14px;margin-top:8px;}
.b-save{background:var(--green);width:100%;font-size:15px;margin-top:12px;}
.b-ota{background:#475569;width:100%;font-size:14px;margin-top:10px;}
input,select{width:100%;padding:10px;background:#0f172a;border:1px solid var(--border);border-radius:8px;color:#fff;box-sizing:border-box;margin-top:4px;margin-bottom:12px;font-size:14px;}
input[type=checkbox]{width:auto;margin-right:8px;}
label{font-size:13px;color:var(--muted);font-weight:500;display:block;}
.meta{font-size:13px;color:var(--muted);margin:4px 0;}
.pair-box{border:1px dashed var(--red);border-radius:12px;padding:16px;margin-top:8px;background:rgba(239,68,68,0.06);}
</style></head><body>
<div class="card" style="text-align:center;">
  <h1>Philips Skylight</h1>
  <p class="meta">Shelly i4 Gen4 (ESP32-C6) &bull; BLE Mesh</p>
  <div><span id="pwr-badge" class="badge %%BADGE_CLS%%">%%BADGE_TXT%%</span></div>
  <p class="meta"><b>Active Scene:</b> <span id="scn-txt">%%SCENE_NAME%% (%%SCENE_ID%%)</span></p>
  <p class="meta"><b>Last Activity:</b> <span id="act-txt">%%LAST_ACTION%%</span></p>
</div>
<div class="card">
  <h3>Direct Control</h3>
  <div class="grid">
    <button id="pwr-btn" type="button" onclick="sendCmd('action=toggle')" class="btn b-pwr">%%PWR_BTN%%</button>
    <button type="button" onclick="sendCmd('action=dimup')" class="btn b-dim">&#9650; Brightness Up</button>
    <button type="button" onclick="sendCmd('action=dimdown')" class="btn b-dim">&#9660; Brightness Down</button>
  </div>
  <label style="margin-top:16px;">Select Scene:</label>
  <div class="grid-3">
    <button type="button" onclick="sendCmd('action=scene&amp;id=1')" class="btn b-scn">Refresh (1)</button>
    <button type="button" onclick="sendCmd('action=scene&amp;id=2')" class="btn b-scn">Energize (2)</button>
    <button type="button" onclick="sendCmd('action=scene&amp;id=3')" class="btn b-scn">Focus (3)</button>
    <button type="button" onclick="sendCmd('action=scene&amp;id=4')" class="btn b-scn">Relax (4)</button>
    <button type="button" onclick="sendCmd('action=scene&amp;id=5')" class="btn b-scn">Rest (5)</button>
    <button type="button" onclick="sendCmd('action=scene&amp;id=6')" class="btn b-scn">Auto Rhythm</button>
  </div>
</div>
<div class="card">
  <h3>Pairing Wizard</h3>
  <div class="pair-box">
    <p class="meta" style="color:#fca5a5;"><b>1.</b> Power-cycle the Skylight panel (mains switch/breaker off, wait 5s, on).<br><b>2.</b> Within 15 seconds, trigger the pairing burst below:</p>
    <button id="pair-btn" type="button" onclick="runPair(this)" class="btn b-pair" style="width:100%;">Transmit 10s Pairing Burst</button>
  </div>
</div>
<div class="card">
  <h3>Settings &amp; Configuration</h3>
  <form method="POST" action="/settings">
    <label>Switch Input Type:</label>
    <select name="swmode">
      <option value="1"%%SEL_LATCH%%>Latching Rocker Switch (Standard-Wippe)</option>
      <option value="0"%%SEL_MOM%%>Momentary Push-Button (Taster)</option>
    </select>
    <label>Wi-Fi Network (SSID):</label>
    <input type="text" name="ssid" value="%%SSID%%" required>
    <label>Wi-Fi Password (leave blank to keep current):</label>
    <input type="password" name="pass" placeholder="(unchanged)">
    <label>Web &amp; OTA Admin Password (leave blank to keep current):</label>
    <input type="password" name="webpass" placeholder="%%WEBPASS_HINT%%">
    <label style="margin-bottom:12px;"><input type="checkbox" name="clear_webpass" value="1">Disable Web &amp; OTA password protection</label>
    <input type="submit" class="btn b-save" value="Save Settings &amp; Reboot">
  </form>
</div>
<div class="card">
  <h3>OTA Firmware Update</h3>
  <form method="POST" action="/update" enctype="multipart/form-data">
    <input type="file" name="update" accept=".bin" required><br>
    <input type="submit" class="btn b-ota" value="Upload &amp; Flash Firmware">
  </form>
</div>
<script>
async function sendCmd(q){
  const r=await fetch('/cmd?'+q,{method:'POST'});
  if(!r.ok)return;
  const d=await r.json();
  const b=document.getElementById('pwr-badge');
  b.className='badge '+(d.power?'badge-on':'badge-off');
  b.textContent=d.power?'LIGHT IS ON':'LIGHT IS OFF';
  document.getElementById('pwr-btn').textContent=d.power?'Turn Light Off':'Turn Light On';
  document.getElementById('scn-txt').textContent=d.scene_name+' ('+d.scene+')';
  document.getElementById('act-txt').textContent=d.last_action;
}
async function runPair(btn){
  btn.disabled=true;
  btn.textContent='Transmitting 10s Pairing Burst...';
  try{await sendCmd('action=pair');}finally{
    btn.disabled=false;
    btn.textContent='Transmit 10s Pairing Burst';
  }
}
</script></body></html>)rawliteral";

static String renderDashboard() {
  String html = FPSTR(HTML_TEMPLATE);
  html.replace("%%BADGE_CLS%%",  g_state->power_on ? "badge-on" : "badge-off");
  html.replace("%%BADGE_TXT%%",  g_state->power_on ? "LIGHT IS ON" : "LIGHT IS OFF");
  html.replace("%%SCENE_NAME%%", getSceneName(g_state->scene));
  html.replace("%%SCENE_ID%%",   String(g_state->scene));
  html.replace("%%LAST_ACTION%%", htmlEscape(g_state->last_action));
  html.replace("%%PWR_BTN%%",    g_state->power_on ? "Turn Light Off" : "Turn Light On");
  html.replace("%%SEL_LATCH%%",  g_cfg->switch_mode == SWITCH_MODE_LATCHING ? " selected" : "");
  html.replace("%%SEL_MOM%%",    g_cfg->switch_mode == SWITCH_MODE_MOMENTARY ? " selected" : "");
  html.replace("%%SSID%%",       htmlEscape(g_cfg->ssid));
  html.replace("%%WEBPASS_HINT%%", g_cfg->auth_pass.length() > 0 ? "(password active, enter to change)" : "Leave blank to keep disabled");
  return html;
}

static String buildStatusJson() {
  String json = "{";
  json += "\"power\":" + String(g_state->power_on ? "true" : "false") + ",";
  json += "\"scene\":" + String(g_state->scene) + ",";
  json += "\"scene_name\":\"" + String(getSceneName(g_state->scene)) + "\",";
  json += "\"switch_mode\":" + String(g_cfg->switch_mode) + ",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
  json += "\"last_action\":\"" + jsonEscape(g_state->last_action) + "\"";
  json += "}";
  return json;
}

static void startWiFi() {
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false); // Disable modem sleep for 24/7 mains-powered reliability alongside BLE

  if (g_cfg->ssid.length() > 0) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(g_cfg->ssid.c_str(), g_cfg->wifi_pass.c_str());
    Serial.printf("[WIFI] Connecting to '%s'...\n", g_cfg->ssid.c_str());

    unsigned long start_w = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start_w < 12000)) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[WIFI] Connected! IP: %s, RSSI: %d dBm\n",
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
      return;
    }

    Serial.println("[WIFI] Connection pending! Enabling dual AP+STA recovery mode...");
    WiFi.mode(WIFI_AP_STA);
  } else {
    Serial.println("[WIFI] No Wi-Fi credentials found! Launching setup Access Point 'Skylight-Setup'...");
    WiFi.mode(WIFI_AP);
  }

  WiFi.softAP("Skylight-Setup", "skylight123");
  Serial.printf("[WIFI] Setup/Recovery AP active! IP: %s\n", WiFi.softAPIP().toString().c_str());
}

void initWebPortal(AppConfig* cfg, LampState* state) {
  g_cfg   = cfg;
  g_state = state;

  startWiFi();

  ArduinoOTA.setHostname("skylight-controller");
  if (g_cfg->auth_pass.length() > 0) {
    ArduinoOTA.setPassword(g_cfg->auth_pass.c_str());
  }
  ArduinoOTA.begin();

  server.on("/", HTTP_GET, []() {
    if (!checkAuth()) return;
    server.send(200, "text/html", renderDashboard());
  });

  server.on("/api/status", HTTP_GET, []() {
    if (!checkAuth()) return;
    server.send(200, "application/json", buildStatusJson());
  });

  server.on("/cmd", HTTP_POST, []() {
    if (!checkAuth()) return;
    String act = server.arg("action");
    bool valid = true;
    if (act == "toggle")       sendToggle();
    else if (act == "dimup")   sendDim(true);
    else if (act == "dimdown") sendDim(false);
    else if (act == "pair")    sendPairingBurst();
    else if (act == "scene") {
      int id = server.arg("id").toInt();
      if (id >= 1 && id <= 6) sendScene(id);
      else valid = false;
    } else {
      valid = false;
    }

    if (!valid) {
      server.send(400, "application/json", "{\"error\":\"Invalid command or scene id\"}");
      return;
    }
    server.send(200, "application/json", buildStatusJson());
  });

  server.on("/settings", HTTP_POST, []() {
    if (!checkAuth()) return;

    g_cfg->switch_mode = server.arg("swmode").toInt();
    String new_ssid    = server.arg("ssid");
    String new_pass    = server.arg("pass");
    String new_webpass = server.arg("webpass");

    if (new_ssid.length() > 0)    g_cfg->ssid      = new_ssid;
    if (new_pass.length() > 0)    g_cfg->wifi_pass = new_pass;
    if (server.arg("clear_webpass") == "1") {
      g_cfg->auth_pass = "";
    } else if (new_webpass.length() > 0) {
      g_cfg->auth_pass = new_webpass;
    }

    saveStorageConfig(*g_cfg);

    server.send(200, "text/html",
      "<html><body style='font-family:sans-serif;text-align:center;padding:50px;'>"
      "<h2>Settings Saved!</h2><p>Rebooting controller now...</p>"
      "<script>setTimeout(function(){window.location.href='/';}, 5000);</script></body></html>");
    delay(500);
    ESP.restart();
  });

  server.on("/update", HTTP_POST, []() {
    if (!checkAuth()) return;
    server.sendHeader("Connection", "close");
    server.send(200, "text/plain",
                Update.hasError() ? "OTA UPDATE FAILED" : "OTA UPDATE SUCCESSFUL! Rebooting...");
    delay(500);
    ESP.restart();
  }, []() {
    if (g_cfg->auth_pass.length() > 0 && !server.authenticate("admin", g_cfg->auth_pass.c_str())) {
      return;
    }
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      Serial.printf("[WEB-OTA] Starting upload: %s\n", upload.filename.c_str());
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_END) {
      if (Update.end(true)) Serial.printf("[WEB-OTA] Success: %u bytes written.\n", upload.totalSize);
      else Update.printError(Serial);
    }
  });

  server.begin();
  Serial.println("[WEB] Server & OTA initialized.");
}

void handleWebPortal() {
  ArduinoOTA.handle();
  server.handleClient();

  if (!g_cfg || g_cfg->ssid.length() == 0) return;

  unsigned long now = millis();

  // Handle completed gateway ICMP probe
  if (ping_in_progress && ping_finished) {
    if (ping_hdl) {
      esp_ping_stop(ping_hdl);
      esp_ping_delete_session(ping_hdl);
      ping_hdl = nullptr;
    }
    ping_in_progress = false;

    if (ping_succeeded) {
      gw_fail_count = 0;
    } else {
      gw_fail_count++;
      Serial.printf("[WIFI] Watchdog: Gateway unreachable (%u/4)\n", gw_fail_count);
      if (gw_fail_count == 2) {
        Serial.println("[WIFI] Watchdog: Reconnecting Wi-Fi...");
        WiFi.reconnect();
      } else if (gw_fail_count >= 4) {
        Serial.println("[WIFI] Watchdog: Gateway unreachable 4x, rebooting controller...");
        ESP.restart();
      }
    }
  }

  // Trigger periodic gateway probe every 2 minutes while connected
  if (WiFi.status() == WL_CONNECTED) {
    wifi_disconnect_since = 0;
    wifi_reconnect_tried  = false;
    if (now - last_gw_probe_ms >= 120000) {
      last_gw_probe_ms = now;
      startGatewayProbe();
    }
  } else {
    if (wifi_disconnect_since == 0) {
      wifi_disconnect_since = now;
    } else if (!wifi_reconnect_tried && (now - wifi_disconnect_since >= 60000)) {
      wifi_reconnect_tried = true;
      Serial.println("[WIFI] Watchdog: Disconnected for 60s, attempting reconnect...");
      WiFi.reconnect();
    } else if (now - wifi_disconnect_since >= 180000) {
      Serial.println("[WIFI] Watchdog: Disconnected for 3m, rebooting controller...");
      ESP.restart();
    }
  }
}
