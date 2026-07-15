#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

#include "config.h"
#include "wavenis_radio.h"
#include "wavenis_decoder.h"

// ---------------------------------------------------------------------------
// ESP32 + CC1101 Wavenis 868 discovery reader.
//
// DISCOVERY-phase firmware. Wavenis is a proprietary FHSS baseband, so instead
// of a packet stack we drive the CC1101 directly and observe energy / raw
// symbols. A serial command console drives two discovery modes:
//   scan / listen  - find where/when the meter transmits (RSSI)
//   capture        - RSSI-gated raw GDO0 edges + live bit-sliced hex, for
//                    offline/on-device baseband analysis
// See wavenis_868_technical_reference.md for the full picture, and type `help`.
//
// Networking is non-blocking and self-healing (WiFi auto-reconnect, bounded
// MQTT backoff, OTA). MQTT is optional and only carries diagnostics for now.
// It is gated off while CAPTURE is active so it cannot disturb edge timing.
// ---------------------------------------------------------------------------

static WiFiClient wifiClient;
static PubSubClient mqtt(wifiClient);

static unsigned long lastNetCheck = 0;
static unsigned long lastWifiBegin = 0;
static unsigned long lastMqttAttempt = 0;
static bool wifiWasConnected = false;
static bool otaStarted = false;

// WiFi and MQTT are optional: an empty WIFI_SSID / MQTT_HOST in secrets.h
// disables that subsystem entirely (pure serial-only operation). MQTT also
// needs WiFi, so it is implicitly off when WiFi is disabled.
static inline bool wifiEnabled() { return WIFI_SSID[0] != '\0'; }
static inline bool mqttEnabled() { return wifiEnabled() && MQTT_HOST[0] != '\0'; }

// Latest burst detection, mirrored to MQTT diagnostics.
static float lastBurstFreq = 0.0f;
static int   lastBurstRssi = 0;
static bool  haveBurst = false;

// --- OTA -------------------------------------------------------------------

static void startOTA() {
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() { Serial.println("[ota] update starting"); });
  ArduinoOTA.onEnd([]() { Serial.println("\n[ota] update complete"); });
  ArduinoOTA.onProgress([](unsigned int p, unsigned int t) {
    Serial.printf("[ota] %u%%\r", (t ? (p * 100u / t) : 0));
  });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("[ota] error %u\n", e); });
  ArduinoOTA.begin();
  otaStarted = true;
  Serial.printf("[ota] ready as %s\n", OTA_HOSTNAME);
}

// --- WiFi (non-blocking, self-healing) -------------------------------------

static void maintainWifi() {
  wl_status_t st = WiFi.status();

  if (st == WL_CONNECTED) {
    if (!wifiWasConnected) {
      Serial.printf("[wifi] connected, ip=%s rssi=%d\n",
                    WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
      wifiWasConnected = true;
      if (!otaStarted) startOTA();   // OTA/mDNS needs an active connection
    }
    return;
  }

  if (wifiWasConnected) {
    Serial.println("[wifi] connection lost");
    wifiWasConnected = false;
  }

  // Down for a while: force a re-begin (covers AP restarts after the core's
  // auto-reconnect has given up).
  unsigned long now = millis();
  if (now - lastWifiBegin >= WIFI_REBEGIN_MS) {
    Serial.println("[wifi] forcing reconnect...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWifiBegin = now;
  }
}

// --- Home Assistant MQTT discovery (diagnostics only in this phase) ---------

static void addSensor(JsonObject cmps, const char *objectId, const char *name,
                      const char *valueTemplate, const char *unit,
                      const char *deviceClass) {
  char uid[64];
  snprintf(uid, sizeof(uid), "%s_%s", HA_DEVICE_ID, objectId);
  JsonObject c = cmps[objectId].to<JsonObject>();
  c["platform"] = "sensor";
  c["unique_id"] = uid;
  c["object_id"] = uid;
  c["name"] = name;
  c["value_template"] = valueTemplate;
  if (unit) c["unit_of_measurement"] = unit;
  if (deviceClass) c["device_class"] = deviceClass;
  c["entity_category"] = "diagnostic";
}

static void publishDiscovery() {
  JsonDocument doc;

  JsonObject dev = doc["device"].to<JsonObject>();
  dev["identifiers"].to<JsonArray>().add(HA_DEVICE_ID);
  dev["name"] = HA_DEVICE_NAME;
  dev["manufacturer"] = HA_MANUFACTURER;
  dev["model"] = HA_MODEL;

  doc["origin"]["name"] = MQTT_CLIENT_ID;
  doc["state_topic"] = MQTT_DIAG_TOPIC;
  doc["availability_topic"] = MQTT_AVAIL_TOPIC;

  JsonObject cmps = doc["components"].to<JsonObject>();
  addSensor(cmps, "mode", "Reader mode", "{{ value_json.mode }}", nullptr, nullptr);
  addSensor(cmps, "last_burst_freq", "Last burst frequency",
            "{{ value_json.last_burst_freq }}", "MHz", "frequency");
  addSensor(cmps, "last_burst_rssi", "Last burst RSSI",
            "{{ value_json.last_burst_rssi }}", "dBm", "signal_strength");

  char topic[96];
  snprintf(topic, sizeof(topic), "homeassistant/device/%s/config", HA_DEVICE_ID);
  char payload[1536];
  size_t n = serializeJson(doc, payload, sizeof(payload));
  if (!mqtt.publish(topic, (const uint8_t *)payload, n, true)) {
    Serial.println("[mqtt] discovery publish FAILED (buffer too small?)");
  }
}

static const char *modeName() {
  switch (radio.mode()) {
    case RadioMode::SCAN:    return "scan";
    case RadioMode::LISTEN:  return "listen";
    case RadioMode::CAPTURE: return "capture";
    case RadioMode::HUNT:    return "hunt";
    default:                 return "idle";
  }
}

static void publishDiag() {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["mode"] = modeName();
  if (haveBurst) {
    doc["last_burst_freq"] = lastBurstFreq;
    doc["last_burst_rssi"] = lastBurstRssi;
  }
  char payload[256];
  size_t n = serializeJson(doc, payload, sizeof(payload));
  mqtt.publish(MQTT_DIAG_TOPIC, (const uint8_t *)payload, n, false);
}

static void maintainMqtt() {
  if (mqtt.connected()) return;
  if (WiFi.status() != WL_CONNECTED) return;   // no WiFi -> skip, never blocks

  unsigned long now = millis();
  if (now - lastMqttAttempt < MQTT_RETRY_INTERVAL_MS) return;
  lastMqttAttempt = now;

  Serial.printf("[mqtt] connecting %s:%d ...\n", MQTT_HOST, (int)MQTT_PORT);
  if (mqtt.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASS,
                   MQTT_AVAIL_TOPIC, 0, true, "offline")) {
    Serial.println("[mqtt] connected");
    mqtt.publish(MQTT_AVAIL_TOPIC, "online", true);
    publishDiscovery();
    publishDiag();
  } else {
    Serial.printf("[mqtt] connect failed, rc=%d (retry in %lus)\n",
                  mqtt.state(), MQTT_RETRY_INTERVAL_MS / 1000);
  }
}

// Forwarded from the radio's scan burst detector (poll context, safe to publish).
static void onBurst(float freqMHz, int rssiDbm, int floorDbm) {
  lastBurstFreq = freqMHz;
  lastBurstRssi = rssiDbm;
  haveBurst = true;
  publishDiag();
}

// --- serial command console ------------------------------------------------

static void printHelp() {
  Serial.println(F(
    "\nWavenis 868 discovery console:\n"
    "  scan [fStart fEnd step]        RSSI-sweep a band (MHz MHz kHz); no args = config grid\n"
    "  listen <freqMHz>               park on one channel, stream the RSSI envelope\n"
    "  capture <freqMHz> [maxBursts]  async raw mode, RSSI-gated to bursts:\n"
    "                                   'E <dt_us> <level>' raw GDO0 edges\n"
    "                                   'H <hex...>'         bit-sliced bytes (rate hypothesis)\n"
    "                                 maxBursts>0 auto-stops after that many bursts\n"
    "  hunt [fStart fEnd step] [maxBursts]\n"
    "                                 scan + capture fused: sweeps like scan, freezes and\n"
    "                                 captures like capture on burst detect, then resumes\n"
    "  stop                           stop the active mode (radio idle)\n"
    "  status                         show chip/mode/radio config\n"
    "  regs                           dump CC1101 registers\n"
    "  log                            print the in-RAM burst log (this session)\n"
    "  log flash                      print the LittleFS-persisted burst log\n"
    "  log clear                      erase the LittleFS burst log\n"
    "  set dev <kHz>                  FSK deviation\n"
    "  set bw  <kHz>                  RX bandwidth\n"
    "  set rate <ksps>                data/symbol rate\n"
    "  set mod <0..4>                 0=2-FSK 1=GFSK 2=OOK 3=4-FSK 4=MSK\n"
    "  set margin <dB>                RSSI margin above noise floor that counts as a burst\n"
    "  set invert <on|off>            flip GDO0 polarity before bit-slicing\n"
    "  set code <nrz|manchester|diffmanchester>  line-coding hypothesis for the bit-slicer\n"
    "  set order <msb|lsb>            bit order used to pack bits into bytes\n"
    "  set cs <on|off>                hardware carrier-sense (GDO2) as an extra burst trigger\n"
    "  set edges <on|off>             print raw 'E'/'P' edge lines (off cuts serial volume)\n"
    "  set verbose <on|off>           toggle heartbeat/floor-table chatter\n"
    "  help                           this text\n"
    "Radio params are hypotheses - measure and adjust. See the reference doc.\n"));
}

static void handleCommand(char *line) {
  char *cmd = strtok(line, " \t");
  if (!cmd) return;

  if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
    printHelp();
  } else if (!strcmp(cmd, "status")) {
    radio.printStatus();
  } else if (!strcmp(cmd, "regs")) {
    radio.dumpRegisters();
  } else if (!strcmp(cmd, "stop")) {
    radio.stop();
  } else if (!strcmp(cmd, "scan")) {
    char *a = strtok(nullptr, " \t");
    if (!a) {
      radio.startScan(WAVENIS_SCAN_FSTART_MHZ, WAVENIS_SCAN_FEND_MHZ,
                      WAVENIS_SCAN_STEP_KHZ);
    } else {
      char *b = strtok(nullptr, " \t");
      char *c = strtok(nullptr, " \t");
      if (!b || !c) { Serial.println("usage: scan <fStart> <fEnd> <stepKHz>"); return; }
      radio.startScan(atof(a), atof(b), atof(c));
    }
  } else if (!strcmp(cmd, "listen")) {
    char *a = strtok(nullptr, " \t");
    radio.startListen(a ? atof(a) : WAVENIS_DEFAULT_FREQ_MHZ);
  } else if (!strcmp(cmd, "capture")) {
    char *a = strtok(nullptr, " \t");
    char *b = strtok(nullptr, " \t");
    radio.startCapture(a ? atof(a) : WAVENIS_DEFAULT_FREQ_MHZ, b ? atoi(b) : 0);
  } else if (!strcmp(cmd, "hunt")) {
    char *a = strtok(nullptr, " \t");
    if (!a) {
      radio.startHunt(WAVENIS_SCAN_FSTART_MHZ, WAVENIS_SCAN_FEND_MHZ,
                      WAVENIS_SCAN_STEP_KHZ, 0);
    } else {
      char *b = strtok(nullptr, " \t");
      char *c = strtok(nullptr, " \t");
      if (!b || !c) { Serial.println("usage: hunt <fStart> <fEnd> <stepKHz> [maxBursts]"); return; }
      char *d = strtok(nullptr, " \t");
      radio.startHunt(atof(a), atof(b), atof(c), d ? atoi(d) : 0);
    }
  } else if (!strcmp(cmd, "log")) {
    char *a = strtok(nullptr, " \t");
    if (!a) radio.printBurstLog();
    else if (!strcmp(a, "flash")) radio.dumpFlashLog();
    else if (!strcmp(a, "clear")) radio.clearFlashLog();
    else Serial.println("usage: log [flash|clear]");
  } else if (!strcmp(cmd, "set")) {
    char *what = strtok(nullptr, " \t");
    char *val  = strtok(nullptr, " \t");
    if (!what || !val) {
      Serial.println("usage: set <dev|bw|rate|mod|margin|invert|code|order|cs|edges|verbose> <value>");
      return;
    }
    if      (!strcmp(what, "dev"))     radio.setDeviationKHz(atof(val));
    else if (!strcmp(what, "bw"))      radio.setRxBwKHz(atof(val));
    else if (!strcmp(what, "rate"))    radio.setDataRateKsps(atof(val));
    else if (!strcmp(what, "mod"))     radio.setModulation((uint8_t)atoi(val));
    else if (!strcmp(what, "margin"))  radio.setBurstMarginDb(atoi(val));
    else if (!strcmp(what, "invert"))  radio.setBitInvert(!strcmp(val, "on") || !strcmp(val, "1"));
    else if (!strcmp(what, "cs"))      radio.setCarrierSense(!strcmp(val, "on") || !strcmp(val, "1"));
    else if (!strcmp(what, "edges"))   radio.setPrintEdges(!strcmp(val, "on") || !strcmp(val, "1"));
    else if (!strcmp(what, "verbose")) radio.setVerbose(!strcmp(val, "on") || !strcmp(val, "1"));
    else if (!strcmp(what, "code")) {
      if      (!strcmp(val, "nrz"))            radio.setLineCode(LineCode::NRZ);
      else if (!strcmp(val, "manchester"))     radio.setLineCode(LineCode::MANCHESTER);
      else if (!strcmp(val, "diffmanchester")) radio.setLineCode(LineCode::DIFF_MANCHESTER);
      else Serial.println("usage: set code <nrz|manchester|diffmanchester>");
    }
    else if (!strcmp(what, "order")) {
      if      (!strcmp(val, "msb")) radio.setBitOrder(BitOrder::MSB_FIRST);
      else if (!strcmp(val, "lsb")) radio.setBitOrder(BitOrder::LSB_FIRST);
      else Serial.println("usage: set order <msb|lsb>");
    }
    else Serial.println("unknown parameter (dev|bw|rate|mod|margin|invert|code|order|cs|edges|verbose)");
  } else {
    Serial.printf("unknown command '%s' (type help)\n", cmd);
  }
}

static void pollSerialConsole() {
  static char buf[96];
  static size_t len = 0;
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\r') continue;
    if (ch == '\n') {
      buf[len] = '\0';
      if (len > 0) handleCommand(buf);
      len = 0;
    } else if (len < sizeof(buf) - 1) {
      buf[len++] = ch;
    }
  }
}

// --- setup / loop ----------------------------------------------------------

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n[wavenis] ESP32 + CC1101 Wavenis 868 discovery reader");

  if (wifiEnabled()) {
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  } else {
    Serial.println("[wifi] disabled (empty WIFI_SSID) - serial-only mode");
  }

  if (mqttEnabled()) {
    mqtt.setServer(MQTT_HOST, MQTT_PORT);
    mqtt.setBufferSize(2048);        // HA device-discovery payload
    mqtt.setKeepAlive(MQTT_KEEPALIVE_S);
    mqtt.setSocketTimeout(MQTT_SOCKET_TIMEOUT_S);
  } else {
    Serial.println("[mqtt] disabled (empty MQTT_HOST or no WiFi)");
  }

  Serial.printf("[cc1101] init (MOSI=%d MISO=%d SCK=%d CS=%d GDO0=%d GDO2=%d)\n",
                CC1101_MOSI, CC1101_MISO, CC1101_SCK, CC1101_CS,
                CC1101_GDO0, CC1101_GDO2);
  if (radio.begin()) {
    Serial.println("[cc1101] init OK");
  } else {
    Serial.println("[cc1101] init FAILED - check wiring (CS/GDO0/GDO2) and 3.3V power");
  }
  radio.setBurstCallback(onBurst);

  printHelp();
}

void loop() {
  // Radio mode advancement is always serviced (drives scan/listen/capture).
  radio.poll();
  pollSerialConsole();

  // Protect capture edge-timing: skip networking work while capturing.
  if (radio.captureActive()) return;

  if (!wifiEnabled()) return;        // serial-only build: no networking at all

  unsigned long now = millis();
  if (now - lastNetCheck >= NET_CHECK_INTERVAL_MS) {
    lastNetCheck = now;
    maintainWifi();
    if (mqttEnabled()) maintainMqtt();
  }
  if (otaStarted) ArduinoOTA.handle();
  if (mqttEnabled()) mqtt.loop();
}
