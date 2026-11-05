/*
  Capacitive Soil Moisture Sensor + ESP32 -> Wi-Fi Access Point + Web Page
  -----------------------------------------------------------------------
  The ESP32 creates its own Wi-Fi network. Connect your phone/laptop to it
  and open  http://192.168.4.1  (a captive-portal redirect is also set up,
  so many phones open the page automatically).

  Wi-Fi name    : SoilMoisture-ESP32
  Wi-Fi password: 12345678          (change below; must be >= 8 chars)

  Wiring
    Sensor VCC  -> ESP32 3V3
    Sensor GND  -> ESP32 GND
    Sensor AOUT -> ESP32 GPIO34 (ADC1_CH6)

  Calibration (Sensor_Calibration.xlsx, 12-bit ADC @ 11 dB):
    ADC 1868 -> 3 %  (dry)   ...   ADC 945 -> 25 %  (wet)
    VMC = moisture% / 100 * 1.87
    Quadratic fit: VMC = 3.62732e-7*ADC^2 - 1.46383e-3*ADC + 1.53120  (R^2 0.987)
    Valid only for ADC 945..1868; outside this range the value is clamped
    and flagged on the page.

  Libraries: all built into the ESP32 Arduino core (WiFi, WebServer, DNSServer).
*/

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>

// ---------- Wi-Fi AP ----------
const char* AP_SSID = "SoilMoisture-ESP32";
const char* AP_PASS = "12345678";
const IPAddress AP_IP(192, 168, 4, 1);
const IPAddress AP_GW(192, 168, 4, 1);
const IPAddress AP_MASK(255, 255, 255, 0);

// ---------- Hardware ----------
const uint8_t  SENSOR_PIN    = 34;     // ADC1_CH6
const uint8_t  NUM_SAMPLES   = 16;     // readings averaged per update
const uint16_t SAMPLE_GAP_US = 500;
const uint32_t UPDATE_MS     = 500;    // how often the sensor is sampled

// ---------- Calibration ----------
const float ADC_DRY_CAL  = 1868.33f;   // ADC at 3 %  (driest point)
const float ADC_WET_CAL  = 945.0f;     // ADC at 25 % (wettest point)
const float BULK_DENSITY = 1.87f;

const float QA =  3.62732e-7f;
const float QB = -1.46383e-3f;
const float QC =  1.53120f;

const float LM = -0.000446240f;        // linear fallback (R^2 0.946)
const float LK =  0.849551f;
#define USE_QUADRATIC 1

// ---------- State ----------
WebServer server(80);
DNSServer dnsServer;

struct Reading {
  int   raw        = 0;
  float avg        = 0;
  float volts      = 0;
  float vmc        = 0;
  float moisture   = 0;
  bool  outOfRange = false;
} latest;

uint32_t lastUpdate = 0;

float vmcFromAdc(float x) {
#if USE_QUADRATIC
  return QA * x * x + QB * x + QC;
#else
  return LM * x + LK;
#endif
}

void updateSensor() {
  latest.raw = analogRead(SENSOR_PIN);

  uint32_t sum = 0;
  for (uint8_t i = 0; i < NUM_SAMPLES; i++) {
    sum += analogRead(SENSOR_PIN);
    delayMicroseconds(SAMPLE_GAP_US);
  }
  latest.avg   = (float)sum / NUM_SAMPLES;
  latest.volts = latest.avg * 3.3f / 4095.0f;

  latest.outOfRange = (latest.avg > ADC_DRY_CAL) || (latest.avg < ADC_WET_CAL);
  float x = constrain(latest.avg, ADC_WET_CAL, ADC_DRY_CAL);

  latest.vmc      = vmcFromAdc(x);
  latest.moisture = (latest.vmc / BULK_DENSITY) * 100.0f;
}

// ---------- Web page ----------
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Soil Moisture</title>
<style>
  :root{--bg:#f4f6f3;--card:#fff;--ink:#1d2a1f;--mute:#6b7a6e;--line:#dfe5dc;--accent:#2f7d4f;--warn:#b26a00}
  @media (prefers-color-scheme:dark){:root{--bg:#121714;--card:#1b231e;--ink:#e6efe8;--mute:#93a399;--line:#2b362f;--accent:#5cc287;--warn:#e0a040}}
  *{box-sizing:border-box}
  body{margin:0;padding:16px;background:var(--bg);color:var(--ink);font:16px/1.4 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
  .wrap{max-width:560px;margin:0 auto}
  h1{font-size:1.15rem;margin:4px 0 14px;font-weight:600}
  .card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px;margin-bottom:12px}
  .big{font-size:3rem;font-weight:700;line-height:1;color:var(--accent)}
  .big small{font-size:1.2rem;color:var(--mute);font-weight:500}
  .bar{height:12px;background:var(--line);border-radius:6px;overflow:hidden;margin-top:12px}
  .bar>i{display:block;height:100%;width:0;background:var(--accent);transition:width .4s}
  .grid{display:grid;grid-template-columns:1fr 1fr;gap:12px}
  .k{font-size:.78rem;color:var(--mute);text-transform:uppercase;letter-spacing:.04em}
  .v{font-size:1.6rem;font-weight:600;font-variant-numeric:tabular-nums}
  .status{font-size:.85rem;color:var(--mute);margin-top:8px}
  .status.bad{color:var(--warn)}
  canvas{width:100%;height:150px;display:block}
  .rec{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap}
  .badge{font-size:.8rem;padding:3px 10px;border-radius:99px;background:var(--line);color:var(--mute);font-weight:600}
  .badge.on{background:var(--accent);color:var(--bg)}
  .badge.pause{background:var(--warn);color:var(--bg)}
  .btns{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-top:12px}
  button{font:inherit;font-weight:600;padding:11px 8px;border-radius:10px;border:1px solid var(--line);background:var(--card);color:var(--ink);cursor:pointer}
  button.primary{background:var(--accent);border-color:var(--accent);color:var(--bg)}
  button:disabled{opacity:.4;cursor:not-allowed}
  .row2{display:flex;align-items:center;justify-content:space-between;gap:8px;margin-top:12px;font-size:.85rem;color:var(--mute)}
  select{font:inherit;padding:6px 8px;border-radius:8px;border:1px solid var(--line);background:var(--card);color:var(--ink)}
  .linkbtn{background:none;border:none;color:var(--mute);text-decoration:underline;padding:0;font-weight:500}
  table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums;font-size:.85rem;margin-top:8px}
  th{text-align:right;color:var(--mute);font-weight:600;font-size:.72rem;text-transform:uppercase;letter-spacing:.04em;padding:6px 4px;border-bottom:1px solid var(--line)}
  td{text-align:right;padding:6px 4px;border-bottom:1px solid var(--line)}
  th:first-child,td:first-child{text-align:left}
  td.empty{text-align:center;color:var(--mute);padding:16px 0}
  tr.bad td{color:var(--warn)}
  .foot{font-size:.78rem;color:var(--mute);text-align:center;margin-top:8px}
</style>
</head>
<body>
<div class="wrap">
  <h1>Soil Moisture &mdash; ESP32</h1>

  <div class="card">
    <div class="k">Moisture</div>
    <div class="big"><span id="moist">--</span><small> %</small></div>
    <div class="bar"><i id="bar"></i></div>
    <div class="status" id="status">Connecting&hellip;</div>
  </div>

  <div class="grid">
    <div class="card"><div class="k">Raw ADC</div><div class="v" id="raw">--</div></div>
    <div class="card"><div class="k">Average ADC</div><div class="v" id="avg">--</div></div>
    <div class="card"><div class="k">Voltage</div><div class="v"><span id="volts">--</span> V</div></div>
    <div class="card"><div class="k">VMC</div><div class="v" id="vmc">--</div></div>
  </div>

  <div class="card">
    <div class="rec">
      <div class="k">Data logging</div>
      <span class="badge" id="badge">Idle</span>
    </div>
    <div class="btns">
      <button class="primary" id="bStart">Start</button>
      <button id="bPause" disabled>Pause</button>
      <button id="bSave" disabled>Save CSV</button>
    </div>
    <div class="row2">
      <label>Interval <select id="interval">
        <option value="0.5">0.5 s</option><option value="1" selected>1 s</option>
        <option value="2">2 s</option><option value="5">5 s</option>
        <option value="10">10 s</option><option value="30">30 s</option>
      </select></label>
      <span><span id="count">0</span> samples &middot; <button class="linkbtn" id="bClear">Clear</button></span>
    </div>
  </div>

  <div class="card">
    <div class="k">Average ADC &mdash; last 2 minutes</div>
    <canvas id="chart" width="520" height="150"></canvas>
  </div>

  <div class="card">
    <div class="k">Last 10 readings</div>
    <table>
      <thead><tr><th>#</th><th>Time</th><th>Raw</th><th>Avg</th><th>Moist %</th></tr></thead>
      <tbody id="tbody"><tr><td class="empty" colspan="5">Press Start to record readings</td></tr></tbody>
    </table>
  </div>

  <div class="foot">Calibrated range: ADC 945 (25 %) &ndash; 1868 (3 %). Lower ADC = wetter.</div>
</div>

<script>
const $ = id => document.getElementById(id);
const hist = [];            // average ADC history
const MAX = 240;            // 240 points * 0.5 s = 2 min

function draw(){
  const c = $('chart'), g = c.getContext('2d');
  const W = c.width, H = c.height;
  g.clearRect(0,0,W,H);
  if (hist.length < 2) return;
  const style = getComputedStyle(document.documentElement);
  const accent = style.getPropertyValue('--accent').trim();
  const line = style.getPropertyValue('--line').trim();
  const mute = style.getPropertyValue('--mute').trim();
  let lo = Math.min(...hist), hi = Math.max(...hist);
  if (hi - lo < 20) { const m = (hi+lo)/2; lo = m-10; hi = m+10; }
  const pad = 4;
  g.strokeStyle = line; g.lineWidth = 1;
  for (let i=0;i<=3;i++){ const y = pad + (H-2*pad)*i/3; g.beginPath(); g.moveTo(0,y); g.lineTo(W,y); g.stroke(); }
  g.strokeStyle = accent; g.lineWidth = 2; g.beginPath();
  hist.forEach((v,i)=>{
    const x = i/(MAX-1)*W + (W - (hist.length-1)/(MAX-1)*W);
    const y = H - pad - (v-lo)/(hi-lo)*(H-2*pad);
    i ? g.lineTo(x,y) : g.moveTo(x,y);
  });
  g.stroke();
  g.fillStyle = mute; g.font = '11px system-ui';
  g.fillText(Math.round(hi), 4, 12);
  g.fillText(Math.round(lo), 4, H-6);
}

async function tick(){
  try{
    const r = await fetch('/data', {cache:'no-store'});
    const d = await r.json();
    last = d;
    $('moist').textContent = d.moisture.toFixed(1);
    $('raw').textContent   = d.raw;
    $('avg').textContent   = d.avg.toFixed(1);
    $('volts').textContent = d.volts.toFixed(3);
    $('vmc').textContent   = d.vmc.toFixed(3);
    $('bar').style.width   = Math.max(0, Math.min(100, d.moisture/25*100)) + '%';
    const s = $('status');
    s.textContent = d.outOfRange ? 'Outside calibrated range — value clamped' : 'Within calibrated range';
    s.className = 'status' + (d.outOfRange ? ' bad' : '');
    hist.push(d.avg); if (hist.length > MAX) hist.shift();
    draw();
  }catch(e){
    $('status').textContent = 'Connection lost — retrying…';
    $('status').className = 'status bad';
  }
}
/* ---------- Recording (runs in the browser; nothing is stored on the ESP32) ---------- */
const rows = [];            // recorded samples
let last = null;            // newest reading from the ESP32
let recTimer = null;        // interval handle while recording
let t0 = null;              // time of first recorded sample
const p2 = n => String(n).padStart(2,'0');
const stamp = d => d.getFullYear()+'-'+p2(d.getMonth()+1)+'-'+p2(d.getDate())+' '+p2(d.getHours())+':'+p2(d.getMinutes())+':'+p2(d.getSeconds());

function record(){
  if (!last) return;
  const now = new Date();
  if (t0 === null) t0 = now;
  rows.push({
    i: rows.length + 1, time: stamp(now), el: ((now - t0)/1000).toFixed(1),
    raw: last.raw, avg: last.avg, volts: last.volts, vmc: last.vmc,
    moist: last.moisture, status: last.outOfRange ? 'out_of_range' : 'ok'
  });
  render();
}

function render(){
  const rec = recTimer !== null;
  const b = $('badge');
  b.textContent = rec ? 'Recording' : (rows.length ? 'Paused' : 'Idle');
  b.className = 'badge' + (rec ? ' on' : (rows.length ? ' pause' : ''));
  $('bStart').disabled = rec;
  $('bStart').textContent = rows.length && !rec ? 'Resume' : 'Start';
  $('bPause').disabled = !rec;
  $('bSave').disabled = rows.length === 0;
  $('interval').disabled = rec;
  $('count').textContent = rows.length;

  const tb = $('tbody');
  if (!rows.length) {
    tb.innerHTML = '<tr><td class="empty" colspan="5">Press Start to record readings</td></tr>';
    return;
  }
  tb.innerHTML = rows.slice(-10).reverse().map(r =>
    '<tr' + (r.status !== 'ok' ? ' class="bad"' : '') + '><td>' + r.i + '</td><td>' + r.time.slice(11) +
    '</td><td>' + r.raw + '</td><td>' + r.avg.toFixed(1) + '</td><td>' + r.moist.toFixed(1) + '</td></tr>'
  ).join('');
}

function startRec(){
  if (recTimer !== null) return;
  record();
  recTimer = setInterval(record, parseFloat($('interval').value) * 1000);
  render();
}
function pauseRec(){
  if (recTimer === null) return;
  clearInterval(recTimer); recTimer = null;
  render();
}
function saveCsv(){
  if (!rows.length) return;
  const head = 'sample,timestamp,elapsed_s,raw_adc,avg_adc,voltage_v,vmc,moisture_pct,status';
  const body = rows.map(r => [r.i, r.time, r.el, r.raw, r.avg.toFixed(1), r.volts.toFixed(3),
                              r.vmc.toFixed(4), r.moist.toFixed(2), r.status].join(','));
  const blob = new Blob([head + '\n' + body.join('\n') + '\n'], {type:'text/csv'});
  const n = new Date();
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'soil_moisture_' + n.getFullYear() + p2(n.getMonth()+1) + p2(n.getDate()) + '_' + p2(n.getHours()) + p2(n.getMinutes()) + p2(n.getSeconds()) + '.csv';
  document.body.appendChild(a); a.click(); a.remove();
  setTimeout(() => URL.revokeObjectURL(a.href), 2000);
}
function clearRec(){
  if (rows.length && !confirm('Delete all ' + rows.length + ' recorded samples?')) return;
  pauseRec(); rows.length = 0; t0 = null; render();
}
$('bStart').onclick = startRec;
$('bPause').onclick = pauseRec;
$('bSave').onclick = saveCsv;
$('bClear').onclick = clearRec;

render();
tick(); setInterval(tick, 500);
</script>
</body>
</html>
)rawliteral";

// ---------- Handlers ----------
void handleRoot() {
  server.sendHeader("Cache-Control", "no-store");
  server.send_P(200, "text/html", INDEX_HTML);
}

void handleData() {
  char json[200];
  snprintf(json, sizeof(json),
           "{\"raw\":%d,\"avg\":%.1f,\"volts\":%.3f,\"vmc\":%.4f,\"moisture\":%.2f,\"outOfRange\":%s}",
           latest.raw, latest.avg, latest.volts, latest.vmc, latest.moisture,
           latest.outOfRange ? "true" : "false");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

// Captive portal: send any unknown URL to the main page
void handleNotFound() {
  server.sendHeader("Location", String("http://") + AP_IP.toString() + "/", true);
  server.send(302, "text/plain", "");
}

void setup() {
  Serial.begin(115200);
  delay(300);

  analogReadResolution(12);
  analogSetPinAttenuation(SENSOR_PIN, ADC_11db);
  pinMode(SENSOR_PIN, INPUT);
  updateSensor();

  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(AP_IP, AP_GW, AP_MASK);
  if (!WiFi.softAP(AP_SSID, AP_PASS)) {
    Serial.println(F("Failed to start access point"));
  }

  dnsServer.start(53, "*", AP_IP);

  server.on("/", handleRoot);
  server.on("/data", handleData);
  server.onNotFound(handleNotFound);
  server.begin();

  Serial.println();
  Serial.printf("Wi-Fi AP : %s  (password: %s)\n", AP_SSID, AP_PASS);
  Serial.printf("Open     : http://%s\n", WiFi.softAPIP().toString().c_str());
}

void loop() {
  dnsServer.processNextRequest();
  server.handleClient();

  if (millis() - lastUpdate >= UPDATE_MS) {
    lastUpdate = millis();
    updateSensor();
    Serial.printf("RAW ADC: %4d | AVG: %7.1f | Moisture: %5.1f %%%s\n",
                  latest.raw, latest.avg, latest.moisture,
                  latest.outOfRange ? " (out of cal range)" : "");
  }
}
