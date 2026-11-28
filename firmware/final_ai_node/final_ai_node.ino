// ============================================================
//  AI-BASED SMART SENSOR NODE (Group 2) - FINAL SKETCH (LM35 + IR version)
//  Needs model.h (made by train_model.py) in the SAME folder.
//
//  FreeRTOS layout:
//    loop()     (core 1) : sampling + AI inference + LM35 + IR RPM + OLED
//    webTask    (core 0) : web dashboard
//    alarmTask  (core 0) : LED + buzzer patterns
//  Shared data is protected by a mutex.
// ============================================================
#include <WiFi.h>
#include <WebServer.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "model.h"          // trained Random Forest (predictClass, CLASS_NAMES)

// ================= PINS =================
#define I2C_SDA_PIN    25
#define I2C_SCL_PIN    26
#define LM35_ADC_PIN   34      // LM35 Vout pin (ADC1, input only)
#define IR_PIN         14      // IR sensor OUT pin (RPM measurement)
#define ALARM_LED_PIN  27
#define BUZZER_PIN     33

// ================= OLED =================
#define SCREEN_WIDTH   128
#define SCREEN_HEIGHT  64

// ================= FEATURES (must match data_logger.ino) =================
#define N              128
#define ZC_THRESH      0.05f

// ================= SETTINGS =================
#define OVERHEAT_C     60.0    // above this = Overheating (critical)
#define TEMP_MAX_VALID 120.0   // above this = LM35 wiring fault
#define HIST           5       // majority vote over the last 5 windows
#define MARKS_PER_REV  1       // number of marks (tape pieces) on the shaft

const char* ap_ssid = "Industrial-Sensor-G2";
const char* ap_pass = "12345678";

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
WebServer server(80);

bool oledOK = false;
bool mpuOK  = false;
byte mpuAddr = 0x68;
unsigned long lastRetry = 0;

float xs[N], ys[N], zs[N];

struct AxisStats { float rms; float kurt; float peak; int crossings; };

// ================= SHARED DATA =================
struct Telemetry {
  char  condition[24];
  int   alert;          // 0 normal, 1 warning, 2 critical
  int   health;
  float x, y, z, vib, temp, conf;
  bool  tempOk;
  int   infUs;
  int   rpm;
};
Telemetry T = {"Starting", 0, 100, 0, 0, 0, 0, 0, 0, true, 0};
SemaphoreHandle_t dataMutex;
volatile int gAlert = 0;

// ================= IR RPM COUNTER =================
volatile unsigned long pulseCount = 0;
volatile unsigned long lastPulseUs = 0;

void IRAM_ATTR onIrPulse() {
  unsigned long now = micros();
  if (now - lastPulseUs > 1000) {      // ignore pulses closer than 1 ms (noise)
    pulseCount++;
    lastPulseUs = now;
  }
}

// ================= DASHBOARD =================
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>AI Smart Sensor Node - Group 2</title>
  <style>
    body { font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; background: #0f172a; color: #f8fafc; margin: 0; padding: 20px; }
    .container { max-width: 650px; margin: 0 auto; background: #1e293b; border-radius: 12px; padding: 24px; box-shadow: 0 10px 25px rgba(0,0,0,0.5); }
    h2 { margin-top: 0; color: #38bdf8; text-align: center; }
    .subtitle { text-align: center; color: #94a3b8; font-size: 14px; margin-bottom: 20px; }
    .status-box { padding: 16px; border-radius: 8px; text-align: center; font-size: 22px; font-weight: bold; margin-bottom: 20px; }
    .status-normal { background: #065f46; color: #34d399; border: 1px solid #10b981; }
    .status-warning { background: #854d0e; color: #fde047; border: 1px solid #facc15; }
    .status-critical { background: #991b1b; color: #fca5a5; border: 1px solid #ef4444; }
    .grid { display: grid; grid-template-columns: repeat(2, 1fr); gap: 14px; }
    .card { background: #334155; padding: 14px; border-radius: 8px; text-align: center; }
    .label { font-size: 13px; color: #cbd5e1; text-transform: uppercase; letter-spacing: 0.5px; }
    .value { font-size: 24px; font-weight: bold; margin-top: 6px; color: #ffffff; }
    .footer { text-align: center; margin-top: 20px; font-size: 12px; color: #64748b; }
  </style>
</head>
<body>
  <div class="container">
    <h2>AI Vibration Sensor Node</h2>
    <div class="subtitle">On-device Random Forest &bull; Zero-Cloud Autonomous Mode</div>
    <div id="statusBox" class="status-box status-normal">
      AI DIAGNOSIS: <span id="condition">INITIALIZING...</span>
    </div>
    <div class="grid">
      <div class="card"><div class="label">Health Score</div><div class="value"><span id="score">--</span>%</div></div>
      <div class="card"><div class="label">AI Confidence</div><div class="value"><span id="conf">--</span>%</div></div>
      <div class="card"><div class="label">Vibration (RMS)</div><div class="value"><span id="vib">--</span> m/s&sup2;</div></div>
      <div class="card"><div class="label">Temperature</div><div class="value"><span id="temp">--</span> &deg;C</div></div>
      <div class="card"><div class="label">X Axis</div><div class="value"><span id="x">--</span> m/s&sup2;</div></div>
      <div class="card"><div class="label">Y Axis</div><div class="value"><span id="y">--</span> m/s&sup2;</div></div>
      <div class="card"><div class="label">Z Axis</div><div class="value"><span id="z">--</span> m/s&sup2;</div></div>
      <div class="card"><div class="label">Inference Time</div><div class="value"><span id="inf">--</span> &micro;s</div></div>
      <div class="card" style="grid-column: span 2;"><div class="label">Shaft Speed (IR sensor)</div><div class="value"><span id="rpm">--</span> RPM</div></div>
    </div>
    <div class="footer">ESP32 Edge AI Node &bull; FreeRTOS &bull; Auto-refresh 500ms</div>
  </div>
  <script>
    setInterval(() => {
      fetch('/telemetry')
        .then(res => res.json())
        .then(d => {
          document.getElementById('condition').innerText = d.condition;
          document.getElementById('score').innerText = d.health;
          document.getElementById('conf').innerText  = d.conf.toFixed(0);
          document.getElementById('vib').innerText   = d.vib.toFixed(2);
          document.getElementById('x').innerText     = d.x.toFixed(2);
          document.getElementById('y').innerText     = d.y.toFixed(2);
          document.getElementById('z').innerText     = d.z.toFixed(2);
          document.getElementById('inf').innerText   = d.inf;
          document.getElementById('rpm').innerText   = d.rpm;
          document.getElementById('temp').innerText  = d.tempOk ? d.temp.toFixed(1) : "ERR";
          const box = document.getElementById('statusBox');
          box.className = 'status-box';
          if (d.alert === "CRITICAL") box.classList.add('status-critical');
          else if (d.alert === "WARNING") box.classList.add('status-warning');
          else box.classList.add('status-normal');
        })
        .catch(e => console.error(e));
    }, 500);
  </script>
</body>
</html>
)rawliteral";

void handleRoot() {
  server.send_P(200, "text/html", index_html);
}

void handleTelemetry() {
  Telemetry c;
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  c = T;
  xSemaphoreGive(dataMutex);

  const char* alertStr = (c.alert == 2) ? "CRITICAL" : (c.alert == 1) ? "WARNING" : "NORMAL";
  char buf[360];
  snprintf(buf, sizeof(buf),
           "{\"condition\":\"%s\",\"alert\":\"%s\",\"health\":%d,\"conf\":%.0f,"
           "\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"vib\":%.2f,\"temp\":%.1f,"
           "\"tempOk\":%s,\"inf\":%d,\"rpm\":%d}",
           c.condition, alertStr, c.health, c.conf, c.x, c.y, c.z, c.vib, c.temp,
           c.tempOk ? "true" : "false", c.infUs, c.rpm);
  server.send(200, "application/json", buf);
}

// ================= FREERTOS TASKS (core 0) =================
void webTask(void *pv) {
  for (;;) {
    server.handleClient();
    vTaskDelay(2 / portTICK_PERIOD_MS);
  }
}

// WARNING = one short beep per second, CRITICAL = fast continuous beeping
void alarmTask(void *pv) {
  for (;;) {
    int a = gAlert;
    unsigned long now = millis();
    bool buz = false;
    if (a == 2)      buz = ((now / 150) % 2) == 0;
    else if (a == 1) buz = (now % 1000) < 200;
    digitalWrite(ALARM_LED_PIN, a > 0 ? HIGH : LOW);
    digitalWrite(BUZZER_PIN, buz ? HIGH : LOW);
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

// ================= MPU-6050 (raw registers) =================
bool mpuWrite(byte addr, byte reg, byte val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool initMPU() {
  for (byte addr = 0x68; addr <= 0x69; addr++) {
    if (!mpuWrite(addr, 0x6B, 0x00)) continue;
    delay(50);
    mpuWrite(addr, 0x1A, 0x00);
    mpuWrite(addr, 0x1C, 0x08);        // +-4g
    mpuAddr = addr;
    return true;
  }
  return false;
}

bool readAccel(float &x, float &y, float &z) {
  Wire.beginTransmission(mpuAddr);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)mpuAddr, 6) != 6) return false;
  int16_t rx = (Wire.read() << 8) | Wire.read();
  int16_t ry = (Wire.read() << 8) | Wire.read();
  int16_t rz = (Wire.read() << 8) | Wire.read();
  const float k = 9.80665f / 8192.0f;
  x = rx * k; y = ry * k; z = rz * k;
  return true;
}

// Try a read up to 3 times, so one glitch on the I2C wires does not lose the window
bool readAccelRetry(float &x, float &y, float &z) {
  for (int a = 0; a < 3; a++) {
    if (readAccel(x, y, z)) return true;
  }
  return false;
}

// ================= FEATURE EXTRACTION (same as data_logger.ino) =================
AxisStats analyse(float *a) {
  double mean = 0;
  for (int i = 0; i < N; i++) mean += a[i];
  mean /= N;

  double m2 = 0, m4 = 0;
  float peak = 0;
  int crossings = 0;
  int state = 0;
  for (int i = 0; i < N; i++) {
    float d = a[i] - mean;
    m2 += d * d;
    m4 += (double)d * d * d * d;
    if (fabs(d) > peak) peak = fabs(d);
    if (d > ZC_THRESH)       { if (state == -1) crossings++; state = 1; }
    else if (d < -ZC_THRESH) { if (state == 1)  crossings++; state = -1; }
  }
  m2 /= N; m4 /= N;

  AxisStats s;
  s.rms = sqrt(m2);
  s.kurt = (m2 > 1e-6) ? (m4 / (m2 * m2)) : 3.0;
  s.peak = peak;
  s.crossings = crossings;
  return s;
}

// ================= HELPERS =================
void classToState(int c, char *name, int &alert, int &health) {
  const char *raw = CLASS_NAMES[c];
  strncpy(name, raw, 23);
  name[23] = '\0';
  if (name[0] >= 'a' && name[0] <= 'z') name[0] -= 32;     // capitalise first letter
  if (strcmp(raw, "imbalance") == 0)      { alert = 1; health = 60; }
  else if (strcmp(raw, "looseness") == 0) { alert = 1; health = 65; }
  else                                    { alert = 0; health = 100; }
}

void drawOled(const Telemetry &c, bool mpuFound) {
  if (!oledOK) return;
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("AI VIB NODE G2");
  display.drawLine(0, 9, 127, 9, SSD1306_WHITE);

  display.setCursor(0, 12);
  display.printf("State: %s", c.condition);
  display.setCursor(0, 22);
  display.printf("Conf:%.0f%% Health:%d", c.conf, c.health);
  display.setCursor(0, 32);
  if (mpuFound) display.printf("X:%.1f Y:%.1f Z:%.1f", c.x, c.y, c.z);
  else          display.print("MPU NOT FOUND");
  display.setCursor(0, 42);
  display.printf("Vib:%.2f RPM:%d", c.vib, c.rpm);

  display.drawLine(0, 52, 127, 52, SSD1306_WHITE);
  display.setCursor(0, 55);
  if (c.tempOk) display.printf("Temp: %.1f C", c.temp);
  else          display.print("Temp: SENSOR ERR");
  display.display();
}

// ================= SETUP =================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n[SYSTEM] Booting AI Smart Sensor Node...");

  pinMode(ALARM_LED_PIN, OUTPUT);
  pinMode(IR_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(IR_PIN), onIrPulse, FALLING);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(ALARM_LED_PIN, HIGH);
  digitalWrite(BUZZER_PIN, HIGH);
  delay(300);
  digitalWrite(ALARM_LED_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);

  analogReadResolution(12);
  analogSetPinAttenuation(LM35_ADC_PIN, ADC_11db);

  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  Wire.setClock(400000);
  Wire.setTimeOut(50);

  oledOK = display.begin(SSD1306_SWITCHCAPVCC, 0x3C) || display.begin(SSD1306_SWITCHCAPVCC, 0x3D);
  if (oledOK) {
    display.setTextColor(SSD1306_WHITE);
    display.clearDisplay();
    display.setTextSize(1);
    display.setCursor(10, 25);
    display.println("AI Node Starting...");
    display.display();
  }
  Serial.println(oledOK ? "[INFO] OLED OK." : "[WARN] OLED not found.");

  mpuOK = initMPU();
  Serial.println(mpuOK ? "[INFO] MPU-6050 OK." : "[WARN] MPU-6050 not found.");

  Serial.print("[INFO] Model classes: ");
  for (int i = 0; i < NUM_CLASSES; i++) { Serial.print(CLASS_NAMES[i]); Serial.print(" "); }
  Serial.println();

  dataMutex = xSemaphoreCreateMutex();

  WiFi.softAP(ap_ssid, ap_pass);
  Serial.print("[INFO] Dashboard: http://");
  Serial.println(WiFi.softAPIP());
  server.on("/", HTTP_GET, handleRoot);
  server.on("/telemetry", HTTP_GET, handleTelemetry);
  server.begin();

  xTaskCreatePinnedToCore(webTask,   "web",   8192, NULL, 1, NULL, 0);
  xTaskCreatePinnedToCore(alarmTask, "alarm", 4096, NULL, 2, NULL, 0);
  Serial.println("[INFO] FreeRTOS tasks started.\n");
}

// ================= LOOP (core 1): sampling + AI + OLED =================
void loop() {
  static int histCls[HIST];
  static float histConf[HIST];
  static int histCount = 0, histIdx = 0;
  static int mpuFailCount = 0;          // consecutive failed windows

  // --- LM35 temperature (averaged + smoothed, because the ADC is noisy) ---
  long mvSum = 0;
  for (int i = 0; i < 64; i++) mvSum += analogReadMilliVolts(LM35_ADC_PIN);
  float rawTemp = (mvSum / 64.0) / 10.0;          // LM35: 10 mV per deg C
  static float tempSmooth = rawTemp;
  tempSmooth = 0.9f * tempSmooth + 0.1f * rawTemp;
  float tempC = tempSmooth;
  bool tempOk = (tempC >= -5.0 && tempC <= TEMP_MAX_VALID);

  bool haveWindow = false;
  float f[8] = {0};
  float windowDur = 0.1f;          // real duration of the sampling window (seconds)
  float mx = 0, my = 0, mz = 0, rmsTotal = 0;

  // --- sample one window and extract the 8 features ---
  if (mpuOK) {
    bool ok = true;
    unsigned long tStart = micros();
    for (int i = 0; i < N; i++) {
      if (!readAccelRetry(xs[i], ys[i], zs[i])) { ok = false; break; }
    }
    windowDur = (micros() - tStart) / 1e6f;
    if (ok) {
      mpuFailCount = 0;
      double sx = 0, sy = 0, sz = 0;
      for (int i = 0; i < N; i++) { sx += xs[i]; sy += ys[i]; sz += zs[i]; }
      mx = sx / N; my = sy / N; mz = sz / N;
      haveWindow = true;
    } else {
      // One failed window is not a lost sensor: re-initialise it straight away and
      // keep showing the last good values. Only give up after 5 failures in a row.
      mpuFailCount++;
      Serial.printf("[WARN] MPU read failed (%d in a row) - re-initialising.\n", mpuFailCount);
      initMPU();
      if (mpuFailCount >= 5) mpuOK = false;
    }
  } else if (millis() - lastRetry > 500) {
    lastRetry = millis();
    if (initMPU()) mpuOK = true;
    if (!oledOK && (display.begin(SSD1306_SWITCHCAPVCC, 0x3C) || display.begin(SSD1306_SWITCHCAPVCC, 0x3D))) {
      oledOK = true;
      display.setTextColor(SSD1306_WHITE);
    }
  }

  // --- RPM from the IR sensor (updated every 500 ms) ---
  static int rpmValue = 0;
  static unsigned long lastRpmCalc = 0;
  unsigned long nowMs = millis();
  if (nowMs - lastRpmCalc >= 500) {
    noInterrupts();
    unsigned long count = pulseCount;
    pulseCount = 0;
    interrupts();
    float elapsedS = (nowMs - lastRpmCalc) / 1000.0f;
    rpmValue = (int)((count / elapsedS) * 60.0f / MARKS_PER_REV);
    lastRpmCalc = nowMs;
  }

  Telemetry c;
  xSemaphoreTake(dataMutex, portMAX_DELAY);
  c = T;
  xSemaphoreGive(dataMutex);

  c.temp = tempC;
  c.tempOk = tempOk;

  if (haveWindow) { c.x = mx; c.y = my; c.z = mz; }   // keep last good values if a window failed
  c.rpm = rpmValue;

  // ---- inference ----
  int cls = 0;
  float conf = 0;
  if (haveWindow) {
    AxisStats sX = analyse(xs), sY = analyse(ys), sZ = analyse(zs);
    rmsTotal = sqrt(sX.rms * sX.rms + sY.rms * sY.rms + sZ.rms * sZ.rms);
    float peak  = max(sX.peak, max(sY.peak, sZ.peak));
    float crest = (rmsTotal > 0.01f) ? (peak / rmsTotal) : 0.0f;
    float kurt  = (sX.kurt + sY.kurt + sZ.kurt) / 3.0f;
    float zcrHz = ((sX.crossings + sY.crossings + sZ.crossings) / 3.0f) / (2.0f * windowDur);

    f[0] = sX.rms; f[1] = sY.rms; f[2] = sZ.rms; f[3] = rmsTotal;
    f[4] = peak;   f[5] = crest;  f[6] = kurt;   f[7] = zcrHz;

    unsigned long t0 = micros();
    cls = predictClass(f, &conf);
    c.infUs = (int)(micros() - t0);

    // majority vote over the last HIST windows (stops flickering)
    histCls[histIdx] = cls;
    histConf[histIdx] = conf;
    histIdx = (histIdx + 1) % HIST;
    if (histCount < HIST) histCount++;

    int votes[NUM_CLASSES] = {0};
    for (int i = 0; i < histCount; i++) votes[histCls[i]]++;
    int best = cls;
    for (int k = 0; k < NUM_CLASSES; k++) if (votes[k] > votes[best]) best = k;
    float cs = 0; int cn = 0;
    for (int i = 0; i < histCount; i++) if (histCls[i] == best) { cs += histConf[i]; cn++; }
    cls = best;
    conf = (cn > 0) ? cs / cn : conf;

    classToState(cls, c.condition, c.alert, c.health);
    c.conf = conf * 100.0f;
    c.vib = rmsTotal;
  } else if (!mpuOK) {
    strcpy(c.condition, "No MPU");
    c.alert = 0; c.health = 0; c.conf = 0; c.vib = 0;
  }

  // ---- safety rule on top of the AI: overheating ----
  if (tempOk && tempC > OVERHEAT_C) {
    strcpy(c.condition, "Overheating");
    c.alert = 2;
    c.health = 30;
  }

  xSemaphoreTake(dataMutex, portMAX_DELAY);
  T = c;
  xSemaphoreGive(dataMutex);
  gAlert = c.alert;

  drawOled(c, mpuOK);

  Serial.printf("State: %-12s | Conf: %3.0f%% | rms: %5.2f | crest: %4.1f | kurt: %4.1f | zcr: %6.1f | Temp: %4.1f C | Inf: %d us | RPM: %d\n",
                c.condition, c.conf, f[3], f[5], f[6], f[7], tempC, c.infUs, c.rpm);
}
