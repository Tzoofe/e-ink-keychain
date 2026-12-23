#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <GxEPD2_BW.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>
#include "secrets.h"
#include "page.h"

// E-paper wiring (all on free header pins GPIO 4-9)
constexpr int EPD_SCK  = 4;
constexpr int EPD_MOSI = 5;
constexpr int EPD_CS   = 6;
constexpr int EPD_DC   = 7;
constexpr int EPD_RST  = 8;
constexpr int EPD_BUSY = 9;

// If the image is garbled or offset, swap GxEPD2_213_B74 for GxEPD2_213_BN (both places).
GxEPD2_BW<GxEPD2_213_B74, GxEPD2_213_B74::HEIGHT> display(
    GxEPD2_213_B74(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));

// Frame format, matching page.h: 250x122, 32 bytes per row, MSB first, bit 1 = black.
constexpr int IMG_W = 250;
constexpr int IMG_H = 122;
constexpr size_t FRAME_BYTES = ((IMG_W + 7) / 8) * IMG_H;  // 3904
constexpr size_t HEADER_BYTES = 6;                          // "EPA1" + uint16 count
constexpr int FULL_REFRESH_EVERY = 30;  // full refresh now and then to clear ghosting

WebServer server(80);
String address;
bool apMode = false;

size_t maxFrames = 0;
uint8_t* rxBuf = nullptr;     // incoming upload
size_t rxCap = 0, rxLen = 0;
bool rxOverflow = false;
uint8_t* frameBuf = nullptr;  // frames being shown
uint16_t* frameDelay = nullptr;
size_t frameCount = 0, currentFrame = 0;
int framesSinceFull = 0;
bool playing = false;
uint32_t nextFrameAt = 0;

bool allocBuffers() {
  const bool psram = psramFound();
  maxFrames = psram ? 300 : 20;
  rxCap = HEADER_BYTES + maxFrames * (2 + FRAME_BYTES);
  rxBuf = (uint8_t*)(psram ? ps_malloc(rxCap) : malloc(rxCap));
  frameBuf = (uint8_t*)(psram ? ps_malloc(maxFrames * FRAME_BYTES) : malloc(maxFrames * FRAME_BYTES));
  frameDelay = (uint16_t*)malloc(maxFrames * sizeof(uint16_t));
  Serial.printf("[mem] PSRAM %s, room for %u frames\n", psram ? "found" : "NOT found", (unsigned)maxFrames);
  return rxBuf && frameBuf && frameDelay;
}

void drawFrame(const uint8_t* bits, bool full) {
  if (full) display.setFullWindow();
  else display.setPartialWindow(0, 0, display.width(), display.height());
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    display.drawBitmap(0, 0, bits, IMG_W, IMG_H, GxEPD_BLACK);
  } while (display.nextPage());
}

void drawAddressScreen() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);
    display.drawRect(0, 0, display.width(), display.height(), GxEPD_BLACK);
    display.setFont(&FreeMonoBold9pt7b);
    display.setCursor(8, 20);
    display.print("Upload images at");
    display.setFont(&FreeMonoBold12pt7b);
    display.setCursor(8, 50);
    display.print(address);
    display.setFont(&FreeMonoBold9pt7b);
    if (apMode) {
      display.setCursor(8, 80);
      display.print("WiFi: " AP_SSID);
      display.setCursor(8, 102);
      display.print("Pass: " AP_PASSWORD);
    } else {
      display.setCursor(8, 80);
      display.print("or epaper.local");
    }
  } while (display.nextPage());
  display.hibernate();
}

void startWifi() {
  if (strlen(WIFI_SSID) > 0) {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("epaper");
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    Serial.printf("[wifi] connecting to %s", WIFI_SSID);
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) {
      delay(500);
      Serial.print('.');
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      address = WiFi.localIP().toString();
      return;
    }
    Serial.println("[wifi] could not connect, starting access point");
  }
  // Radio check: if the board can hear other networks, the antenna works.
  WiFi.mode(WIFI_STA);
  const int found = WiFi.scanNetworks();
  int bestRssi = -127;
  for (int i = 0; i < found; i++) bestRssi = max(bestRssi, (int)WiFi.RSSI(i));
  Serial.printf("[wifi] scan: %d networks nearby, strongest %d dBm\n", found, bestRssi);
  WiFi.scanDelete();

  apMode = true;
  WiFi.mode(WIFI_AP);
  const bool ok = WiFi.softAP(AP_SSID, AP_PASSWORD, 6);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // lower power: fixes invisible APs on some S3 boards
  Serial.printf("[wifi] softAP %s, channel %d, tx power %d (quarter-dBm), MAC %s\n",
                ok ? "started" : "FAILED", WiFi.channel(), (int)WiFi.getTxPower(),
                WiFi.softAPmacAddress().c_str());
  address = WiFi.softAPIP().toString();
}

void onUploadChunk() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    rxLen = 0;
    rxOverflow = false;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (rxLen + up.currentSize > rxCap) {
      rxOverflow = true;
    } else {
      memcpy(rxBuf + rxLen, up.buf, up.currentSize);
      rxLen += up.currentSize;
    }
  }
}

void onUploadDone() {
  if (rxOverflow) {
    server.send(413, "text/plain", "Too large: max " + String(maxFrames) + " frames");
    return;
  }
  if (rxLen < HEADER_BYTES || memcmp(rxBuf, "EPA1", 4) != 0) {
    server.send(400, "text/plain", "Bad data");
    return;
  }
  const size_t n = rxBuf[4] | (rxBuf[5] << 8);
  if (n == 0 || n > maxFrames || rxLen != HEADER_BYTES + n * 2 + n * FRAME_BYTES) {
    server.send(400, "text/plain", "Bad frame count or size");
    return;
  }
  for (size_t i = 0; i < n; i++) {
    frameDelay[i] = rxBuf[HEADER_BYTES + 2 * i] | (rxBuf[HEADER_BYTES + 2 * i + 1] << 8);
  }
  memcpy(frameBuf, rxBuf + HEADER_BYTES + 2 * n, n * FRAME_BYTES);
  frameCount = n;

  server.send(200, "text/plain", n == 1 ? String("Showing image") : "Playing " + String(n) + " frames");
  Serial.printf("[web] received %u frame(s)\n", (unsigned)n);

  drawFrame(frameBuf, true);
  framesSinceFull = 0;
  if (n == 1) {
    playing = false;
    display.hibernate();  // e-paper keeps the image with no power
  } else {
    playing = true;
    currentFrame = 1;
    nextFrameAt = millis() + frameDelay[0];
  }
}

void onStop() {
  playing = false;
  display.hibernate();
  server.send(200, "text/plain", "Animation stopped");
  Serial.println("[web] animation stopped");
}

void setup() {
  Serial.begin(115200);
  delay(1500);  // give the USB CDC port time to come up
  Serial.println("\n[epd] boot");

  if (!allocBuffers()) Serial.println("[mem] buffer allocation FAILED");

  SPI.begin(EPD_SCK, -1, EPD_MOSI, EPD_CS);
  display.init(115200, true, 2, false);
  display.setRotation(1);  // landscape: 250 x 122

  startWifi();
  MDNS.begin("epaper");
  Serial.printf("[wifi] %s, open http://%s\n", apMode ? "access point " AP_SSID : "connected", address.c_str());

  server.on("/", HTTP_GET, [] { server.send(200, "text/html", PAGE); });
  server.on("/upload", HTTP_POST, onUploadDone, onUploadChunk);
  server.on("/stop", HTTP_POST, onStop);
  server.begin();

  drawAddressScreen();
  Serial.println("[epd] ready");
}

void loop() {
  server.handleClient();

  static uint32_t lastStatus = 0;
  if (millis() - lastStatus > 10000) {
    lastStatus = millis();
    if (apMode) Serial.printf("[wifi] AP up, %d client(s) connected\n", WiFi.softAPgetStationNum());
    else Serial.printf("[wifi] %s, RSSI %d dBm\n", WiFi.isConnected() ? "connected" : "DISCONNECTED", WiFi.RSSI());
  }

  if (playing && (int32_t)(millis() - nextFrameAt) >= 0) {
    const bool full = ++framesSinceFull >= FULL_REFRESH_EVERY;
    if (full) framesSinceFull = 0;
    const uint32_t start = millis();
    drawFrame(frameBuf + currentFrame * FRAME_BYTES, full);
    nextFrameAt = start + frameDelay[currentFrame];
    currentFrame = (currentFrame + 1) % frameCount;
  }
}
