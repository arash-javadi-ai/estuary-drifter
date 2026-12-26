// Estuary Drifter: ESP32 water-monitoring node (Wokwi simulation).
// Potentiometers stand in for turbidity, salinity and chlorophyll sensors.
// Position is simulated. Anomaly detection is statistical, not a trained model.

#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Adafruit_NeoPixel.h>

const char* WIFI_SSID = "Wokwi-GUEST";
const char* BROKER = "broker.hivemq.com";                      // public: simulated data only
const char* TOPIC  = "estuary-drifter-demo-7f3a9c/node1/data";  // keep same as dashboard.html

const int PIN_TEMP = 4, PIN_LIGHT = 34, PIN_TURB = 35, PIN_SAL = 32, PIN_CHL = 33;
const int PIN_BUTTON = 14, PIN_OK = 25, PIN_ALERT = 26, PIN_BUZZ = 27;
const int PIN_RING = 13, PIN_STORY = 12, PIXELS = 16;

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
OneWire oneWire(PIN_TEMP);
DallasTemperature temps(&oneWire);
Adafruit_NeoPixel ring(PIXELS, PIN_RING, NEO_GRB + NEO_KHZ800);
WiFiClient net;
PubSubClient mqtt(net);

struct Reading {
  uint32_t seq, seconds;
  float temp, light, turb, sal, chl, score, lat, lon;
  uint8_t state;
};
enum State : uint8_t { LEARNING, NORMAL, WATCH, BLOOM, FAULT };
const char* STATE_NAME[] = { "LEARNING", "NORMAL", "WATCH", "BLOOM?", "FAULT" };

// Running mean and variance that slowly follow the environment.
struct Baseline {
  float mean = 0, var = 0;
  uint32_t n = 0;
  float z(float x, float minSd) const {
    return n < 2 ? 0 : (x - mean) / max(sqrtf(var), minSd);
  }
  void learn(float x) {
    float a = max(1.0f / ++n, 0.02f);
    float d = x - mean;
    mean += a * d;
    var = (1 - a) * (var + a * d * d);
  }
};
Baseline bTemp, bTurb, bSal, bChl;
const uint32_t WARMUP = 10;

// Store-and-forward buffer for when the link is down.
const int BUF = 120;
Reading buffer[BUF];
int head = 0, stored = 0;

bool linkCut = false;
bool story = true;          // scripted demo, toggled by the red button
uint32_t storyStart = 0;
float history[96];          // chlorophyll trace for the screen
int points = 0;
uint32_t seq = 0, lastSample = 0, lastSend = 0, lastRetry = 0;
Reading latest;

float median5(int pin) {
  int v[5];
  for (int i = 0; i < 5; i++) { v[i] = analogRead(pin); delay(2); }
  for (int i = 1; i < 5; i++)
    for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
  return v[2];
}

// Story mode adds a scripted storm, then a bloom, on top of the knob values.
void applyStory(Reading& r) {
  if (!story) return;
  uint32_t s = ((millis() - storyStart) / 1000) % 50;
  static uint32_t last = 999;
  if (s == 1 && last != s)  Serial.println("\n~~ Calm water. The drifter learns what is normal. ~~");
  if (s == 15 && last != s) Serial.println("\n~~ A storm arrives: fresh, muddy water floods the estuary. ~~");
  if (s == 30 && last != s) Serial.println("\n~~ Calm returns, nutrients remain... plankton start to bloom. ~~");
  last = s;
  if (s >= 15 && s < 23) { r.sal = max(r.sal - 4.0f, 0.0f); r.turb = min(r.turb + 40.0f, 95.0f); }
  if (s >= 30 && s < 42) { r.chl = min(r.chl + (s - 29) * 4.0f, 45.0f); }
}

Reading sample() {
  Reading r;
  r.seq = ++seq;
  r.seconds = millis() / 1000;
  r.temp  = temps.getTempCByIndex(0);   // result of the previous request
  temps.requestTemperatures();          // does not block
  r.light = 100.0f * (4095 - median5(PIN_LIGHT)) / 4095;  // brighter = higher
  r.turb  = 100.0f * median5(PIN_TURB) / 4095;            // NTU (stand-in)
  r.sal   = 35.0f * median5(PIN_SAL) / 4095;              // PSU (stand-in)
  r.chl   = 50.0f * median5(PIN_CHL) / 4095;              // ug/L (stand-in)
  applyStory(r);
  float phase = r.seconds / 120.0f;                        // toy tidal drift
  r.lat = 51.4500f + 0.004f * sinf(phase);
  r.lon = -3.1650f + 0.006f * cosf(phase);

  bool fault = r.temp < -50 || r.turb > 99 || r.chl > 49.8f;  // lost or saturated sensor
  float zChl = bChl.z(r.chl, 1.0f);
  float zAny = max(max(fabsf(zChl), fabsf(bTemp.z(r.temp, 0.5f))),
                   max(fabsf(bTurb.z(r.turb, 3.0f)), fabsf(bSal.z(r.sal, 1.0f))));
  r.score = zAny;

  if (fault)                         r.state = FAULT;
  else if (bChl.n < WARMUP)          r.state = LEARNING;
  else if (zChl > 4 && r.light > 20) r.state = BLOOM;
  else if (zAny > 3)                 r.state = WATCH;
  else                               r.state = NORMAL;

  // Learn only from ordinary water, so an event does not become the new normal.
  if (r.state == LEARNING || r.state == NORMAL) {
    bTemp.learn(r.temp); bTurb.learn(r.turb); bSal.learn(r.sal); bChl.learn(r.chl);
  }
  return r;
}

// retain: the broker keeps the newest live reading, so a new viewer sees it at once.
bool publish(const Reading& r, bool retain) {
  char msg[320];
  snprintf(msg, sizeof(msg),
    "{\"seq\":%lu,\"t\":%lu,\"temp\":%.2f,\"light\":%.1f,\"turb\":%.1f,\"sal\":%.2f,"
    "\"chl\":%.2f,\"score\":%.2f,\"state\":\"%s\",\"lat\":%.5f,\"lon\":%.5f,\"queued\":%d}",
    (unsigned long)r.seq, (unsigned long)r.seconds, r.temp, r.light, r.turb, r.sal,
    r.chl, r.score, STATE_NAME[r.state], r.lat, r.lon, stored);
  return mqtt.publish(TOPIC, msg, retain);
}

void enqueue(const Reading& r) {
  buffer[(head + stored) % BUF] = r;
  if (stored < BUF) stored++;
  else head = (head + 1) % BUF;  // full: drop the oldest
}

void keepConnected() {
  if (linkCut) { if (mqtt.connected()) mqtt.disconnect(); return; }
  if (mqtt.connected() || millis() - lastRetry < 3000) return;
  lastRetry = millis();
  if (WiFi.status() != WL_CONNECTED) return;
  String id = "drifter-" + String((uint32_t)esp_random(), HEX);
  if (mqtt.connect(id.c_str())) {
    Serial.println("Cloud connected");
    lastSend = 0;   // report immediately
  }
}

// Screen: status, live chlorophyll trace, and plankton that multiply with it.
void draw(uint32_t frame) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2);
  oled.setCursor(0, 0);
  oled.print(STATE_NAME[latest.state]);
  oled.setTextSize(1);
  oled.setCursor(0, 17);
  oled.printf("Chl %.1f  S %.1f", latest.chl, latest.sal);
  for (int i = 1; i < points; i++)
    oled.drawLine(i - 1, 46 - min(history[i - 1], 45.0f) * 0.42f,
                  i, 46 - min(history[i], 45.0f) * 0.42f, SSD1306_WHITE);
  int count = constrain((int)(latest.chl / 2) + 3, 3, 24);
  for (int i = 0; i < count; i++) {
    int x = (i * 37 + frame * (1 + i % 3)) % 128;
    int y = 50 + (int)(3 * sinf(frame / 4.0f + i)) + (i % 3) * 3;
    if (i % 3 == 0) oled.drawCircle(x, y, 2, SSD1306_WHITE);
    else oled.drawLine(x, y, x + 3, y - (i % 2), SSD1306_WHITE);
  }
  oled.setCursor(98, 0);
  oled.print(mqtt.connected() ? "LIVE" : "OFF");
  if (stored) { oled.setCursor(98, 9); oled.print(stored); }
  oled.display();
}

// Light ring: a moving wave whose colour shows the state of the water.
void animateRing(uint32_t frame) {
  static const uint8_t colour[][3] = {
    {60, 60, 60}, {0, 90, 160}, {180, 120, 0}, {20, 220, 40}, {170, 0, 200}
  };
  for (int i = 0; i < PIXELS; i++) {
    float wave = 0.15f + 0.85f * powf(0.5f + 0.5f * sinf(frame / 2.0f - i * 0.8f), 2);
    const uint8_t* c = colour[latest.state];
    ring.setPixelColor(i, c[0] * wave, c[1] * wave, c[2] * wave);
  }
  ring.show();
}

void alarmOutputs() {
  bool alert = latest.state == BLOOM || latest.state == FAULT || latest.state == WATCH;
  digitalWrite(PIN_OK, !alert);
  digitalWrite(PIN_ALERT, alert);
  if (latest.state == BLOOM) tone(PIN_BUZZ, 1200, 150);
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_OK, OUTPUT);
  pinMode(PIN_ALERT, OUTPUT);
  pinMode(PIN_BUZZ, OUTPUT);
  if (!oled.begin(SSD1306_SWITCHCAPVCC, 0x3C)) Serial.println("OLED not found");
  temps.begin();
  pinMode(PIN_STORY, INPUT_PULLUP);
  ring.begin();
  WiFi.begin(WIFI_SSID, "", 6);
  mqtt.setServer(BROKER, 1883);
  mqtt.setBufferSize(384);
  mqtt.setKeepAlive(120);   // the simulator runs slower than real time
  temps.setWaitForConversion(false);
  temps.requestTemperatures();
  Serial.println("Estuary Drifter started. Blue = cut/restore link. Red = story mode on/off.");
  storyStart = millis();
}

void loop() {
  static bool wasUp = true;
  bool up = digitalRead(PIN_BUTTON);
  if (wasUp && !up) {
    linkCut = !linkCut;
    Serial.println(linkCut ? "Link cut (test)" : "Link restored");
    delay(30);
  }
  wasUp = up;

  static bool storyWasUp = true;
  bool storyUp = digitalRead(PIN_STORY);
  if (storyWasUp && !storyUp) {
    story = !story;
    storyStart = millis();
    Serial.println(story ? "Story mode on" : "Story mode off: use the knobs");
    delay(30);
  }
  storyWasUp = storyUp;

  static uint32_t lastFrame = 0, frame = 0;
  if (millis() - lastFrame >= 400) {
    lastFrame = millis();
    frame++;
    animateRing(frame);
    draw(frame);
  }

  keepConnected();
  mqtt.loop();

  if (millis() - lastSample >= 1000) {
    lastSample = millis();
    State before = (State)latest.state;
    latest = sample();
    // Edge decision: send often during events, rarely in quiet water.
    uint32_t every = latest.state == NORMAL ? 2000 : 1000;
    if (latest.state != before || millis() - lastSend >= every) {
      lastSend = millis();
      if (!mqtt.connected() || !publish(latest, stored == 0)) enqueue(latest);
      Serial.printf("#%lu %s temp=%.1f sal=%.1f chl=%.1f turb=%.0f z=%.1f queued=%d\n",
        (unsigned long)latest.seq, STATE_NAME[latest.state], latest.temp, latest.sal,
        latest.chl, latest.turb, latest.score, stored);
    }
    if (points == 96) { memmove(history, history + 1, 95 * sizeof(float)); points--; }
    history[points++] = latest.chl;
    alarmOutputs();
  }

  // Send buffered readings, oldest first, one per pass.
  if (stored > 0 && mqtt.connected() && publish(buffer[head], false)) {
    head = (head + 1) % BUF;
    stored--;
    delay(50);
  }
}
