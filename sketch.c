/****************************************************
   ESP32-CAM Cloud Streamer
   Features:
   ✔ AP Mode with Captive Portal
   ✔ WiFi Credential Storage (EEPROM)
   ✔ Device ID (MAC-based)
   ✔ Dynamic Settings: Frame Size, Quality, FPS
   ✔ 10-second no-frame watchdog restart
   ✔ IO0 button → Force AP Setup
   ✔ WSS streaming to cloud relay (OnRender)
*****************************************************/

#include <WiFi.h>
#include <WiFiClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <WebSocketsClient.h>
#include "esp_camera.h"
#include "esp_wifi.h"

// ======================================================
// SETTINGS
// ======================================================
#define EEPROM_SIZE 200
#define WIFI_SSID_ADDR 0
#define WIFI_PASS_ADDR 50
#define SETTING_ADDR 120

#define IO0_PIN 0  // Button to force AP mode

// WebSocket Cloud Relay
WebSocketsClient ws;
const char* WS_HOST = "esp32cam-relay-server.onrender.com";
const int WS_PORT = 443;
const char* WS_PATH = "/ws";

// AP Mode
DNSServer dnsServer;
WebServer server(80);

// STATE
String deviceID;
String ssidStored = "";
String passStored = "";

bool forceAP = false;
bool wifiConnected = false;
bool streamingEnabled = true;  // Always streaming
unsigned long lastCheck = 0;

// Camera settings (defaults)
int frameSize = FRAMESIZE_QVGA;  // QVGA = 320x240
int jpegQuality = 12;
int fpsLimit = 15;  // 15 FPS as requested

// Watchdog
unsigned long lastFrameTime = 0;
unsigned long lastFrame = 0;

// ======================================================
// EEPROM READ/WRITE
// ======================================================
String readString(int addr, int maxLen) {
  String value = "";
  for (int i = 0; i < maxLen; i++) {
    char c = EEPROM.read(addr + i);
    if (c == 0) break;
    value += c;
  }
  return value;
}

void writeString(int addr, const String& value, int maxLen) {
  for (int i = 0; i < maxLen; i++) {
    if (i < value.length()) 
      EEPROM.write(addr + i, value[i]);
    else 
      EEPROM.write(addr + i, 0);
  }
}

// ======================================================
// CAPTIVE PORTAL HTML
// ======================================================
const char CONFIG_PAGE[] PROGMEM = R"====(
<!DOCTYPE html>
<html>
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>ESP32-CAM Setup</title>
<style>
* { margin:0; padding:0; box-sizing:border-box; }
body { 
  font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif;
  background: linear-gradient(135deg, #667eea 0%, #764ba2 100%);
  min-height: 100vh;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 20px;
}
.container {
  background: white;
  padding: 40px;
  border-radius: 20px;
  box-shadow: 0 20px 60px rgba(0,0,0,0.3);
  max-width: 400px;
  width: 100%;
}
h1 { 
  color: #333;
  text-align: center;
  margin-bottom: 10px;
  font-size: 24px;
}
.device-id {
  text-align: center;
  color: #666;
  font-size: 12px;
  margin-bottom: 30px;
  padding: 8px;
  background: #f0f0f0;
  border-radius: 8px;
  font-family: monospace;
}
label {
  display: block;
  color: #555;
  font-weight: 600;
  margin-bottom: 8px;
  font-size: 14px;
}
input, select {
  width: 100%;
  padding: 12px;
  margin-bottom: 20px;
  border: 2px solid #e0e0e0;
  border-radius: 10px;
  font-size: 14px;
  transition: border-color 0.3s;
}
input:focus, select:focus {
  outline: none;
  border-color: #667eea;
}
button {
  width: 100%;
  padding: 14px;
  background: #667eea;
  color: white;
  border: none;
  border-radius: 10px;
  font-size: 16px;
  font-weight: 600;
  cursor: pointer;
  transition: all 0.3s;
}
button:hover {
  background: #5568d3;
  transform: translateY(-2px);
  box-shadow: 0 5px 15px rgba(102, 126, 234, 0.4);
}
.info {
  margin-top: 20px;
  padding: 15px;
  background: #e8f4f8;
  border-left: 4px solid #2196F3;
  border-radius: 5px;
  font-size: 13px;
  color: #555;
}
</style>
</head>
<body>
<div class="container">
  <h1>📹 ESP32-CAM Setup</h1>
  <div class="device-id" id="deviceId">Device ID: Loading...</div>
  
  <form method="POST" action="/save">
    <label>WiFi Network</label>
    <input name="ssid" placeholder="Enter WiFi SSID" required>
    
    <label>WiFi Password</label>
    <input name="pass" type="password" placeholder="Enter WiFi Password">
    
    <label>Frame Size</label>
    <select name="fs">
      <option value="3">QQVGA (160×120)</option>
      <option value="5" selected>QVGA (320×240)</option>
      <option value="8">VGA (640×480)</option>
      <option value="10">SVGA (800×600)</option>
    </select>
    
    <label>JPEG Quality (Lower = Better)</label>
    <select name="q">
      <option value="5">5 (Best)</option>
      <option value="10">10 (High)</option>
      <option value="12" selected>12 (Good)</option>
      <option value="15">15 (Medium)</option>
      <option value="20">20 (Low)</option>
    </select>
    
    <label>Frame Rate (FPS)</label>
    <select name="fps">
      <option value="5">5 FPS</option>
      <option value="10">10 FPS</option>
      <option value="15" selected>15 FPS</option>
      <option value="20">20 FPS</option>
      <option value="25">25 FPS</option>
    </select>
    
    <button type="submit">💾 Save & Connect</button>
  </form>
  
  <div class="info">
    ℹ️ After saving, the camera will restart and connect to your WiFi network. 
    Use the Device ID above to view your stream.
  </div>
</div>

<script>
// Fetch and display device ID
fetch('/device-id')
  .then(r => r.text())
  .then(id => {
    document.getElementById('deviceId').textContent = 'Device ID: ' + id;
  });
</script>
</body>
</html>
)====";

// ======================================================
// START CAPTIVE PORTAL (AP MODE)
// ======================================================
void startAP() {
  Serial.println("\n>> Starting AP Mode");
  
  WiFi.mode(WIFI_AP);
  String apName = "ESP32CAM-" + deviceID.substring(0, 6);
  WiFi.softAP(apName.c_str(), "12345678");
  
  Serial.println("AP Name: " + apName);
  Serial.println("AP Password: 12345678");
  Serial.println("AP IP: " + WiFi.softAPIP().toString());
  
  // DNS server for captive portal
  dnsServer.start(53, "*", WiFi.softAPIP());
  
  // Serve config page
  server.on("/", []() {
    server.send_P(200, "text/html", CONFIG_PAGE);
  });
  
  // Serve device ID
  server.on("/device-id", []() {
    server.send(200, "text/plain", deviceID);
  });
  
  // Save settings
  server.on("/save", []() {
    String ssid = server.arg("ssid");
    String pass = server.arg("pass");
    int fs = server.arg("fs").toInt();
    int q = server.arg("q").toInt();
    int fps = server.arg("fps").toInt();
    
    // Validate
    if (ssid.length() == 0) {
      server.send(400, "text/plain", "SSID required!");
      return;
    }
    
    // Save to EEPROM
    writeString(WIFI_SSID_ADDR, ssid, 50);
    writeString(WIFI_PASS_ADDR, pass, 50);
    EEPROM.write(SETTING_ADDR, fs);
    EEPROM.write(SETTING_ADDR + 1, q);
    EEPROM.write(SETTING_ADDR + 2, fps);
    EEPROM.commit();
    
    Serial.println("\n✓ Settings saved!");
    Serial.println("SSID: " + ssid);
    Serial.println("Frame Size: " + String(fs));
    Serial.println("Quality: " + String(q));
    Serial.println("FPS: " + String(fps));
    
    server.send(200, "text/html", 
      "<html><body style='font-family:Arial;text-align:center;padding:50px;'>"
      "<h2>✓ Saved!</h2><p>Restarting camera...</p>"
      "<p>Connect your device back to your WiFi network.</p></body></html>");
    
    delay(2000);
    ESP.restart();
  });
  
  server.begin();
}

// ======================================================
// CAMERA INIT
// ======================================================
void startCamera() {
  Serial.println("\n>> Initializing Camera");
  
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  
  // AI-Thinker ESP32-CAM pins
  config.pin_d0 = 5;
  config.pin_d1 = 18;
  config.pin_d2 = 19;
  config.pin_d3 = 21;
  config.pin_d4 = 36;
  config.pin_d5 = 39;
  config.pin_d6 = 34;
  config.pin_d7 = 35;
  config.pin_xclk = 0;
  config.pin_pclk = 22;
  config.pin_vsync = 25;
  config.pin_href = 23;
  config.pin_sscb_sda = 26;
  config.pin_sscb_scl = 27;
  config.pin_pwdn = 32;
  config.pin_reset = -1;
  
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  
  config.frame_size = (framesize_t)frameSize;
  config.jpeg_quality = jpegQuality;
  config.fb_count = 1;
  
  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("✗ Camera init failed: 0x%x\n", err);
    delay(2000);
    ESP.restart();
  }
  
  Serial.println("✓ Camera initialized");
  Serial.printf("  Frame Size: %d\n", frameSize);
  Serial.printf("  JPEG Quality: %d\n", jpegQuality);
  Serial.printf("  FPS Limit: %d\n", fpsLimit);
}

// ======================================================
// WEBSOCKET EVENTS
// ======================================================
void wsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch(type) {
    case WStype_DISCONNECTED:
      Serial.println("[WS] Disconnected");
      break;
      
    case WStype_CONNECTED:
      Serial.println("[WS] ✓ Connected to server!");
      Serial.printf("[WS] Streaming as Device ID: %s\n", deviceID.c_str());
      break;
      
    case WStype_TEXT:
      Serial.printf("[WS] Message: %s\n", payload);
      break;
      
    case WStype_ERROR:
      Serial.println("[WS] ✗ Error occurred");
      break;
  }
}

// ======================================================
// SETUP
// ======================================================
void setup() {
  Serial.begin(115200);
  delay(100);
  
  Serial.println("\n\n=================================");
  Serial.println("   ESP32-CAM Cloud Streamer");
  Serial.println("=================================\n");
  
  EEPROM.begin(EEPROM_SIZE);
  
  // Check if IO0 button is pressed (force AP mode)
  pinMode(IO0_PIN, INPUT_PULLUP);
  delay(100);
  if (digitalRead(IO0_PIN) == LOW) {
    Serial.println(">> Button pressed - Forcing AP Mode");
    forceAP = true;
  }
  
  // Get MAC address for Device ID
  WiFi.mode(WIFI_STA);
  delay(50);
  
  uint8_t mac[6];
  esp_wifi_get_mac(WIFI_IF_STA, mac);
  
  char idBuf[13];
  sprintf(idBuf, "%02X%02X%02X%02X%02X%02X",
          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  
  deviceID = String(idBuf);
  Serial.println("Device ID: " + deviceID);
  Serial.println();
  
  // Load saved settings
  ssidStored = readString(WIFI_SSID_ADDR, 50);
  passStored = readString(WIFI_PASS_ADDR, 50);
  
  byte savedFS = EEPROM.read(SETTING_ADDR);
  byte savedQ = EEPROM.read(SETTING_ADDR + 1);
  byte savedFPS = EEPROM.read(SETTING_ADDR + 2);
  
  // Use saved settings if valid, otherwise use defaults
  if (savedFS > 0 && savedFS < 20) frameSize = savedFS;
  if (savedQ > 0 && savedQ < 64) jpegQuality = savedQ;
  if (savedFPS > 0 && savedFPS < 30) fpsLimit = savedFPS;
  
  // Start AP mode if no WiFi credentials or button pressed
  if (ssidStored == "" || forceAP) {
    startAP();
    return;
  }
  
  // Connect to WiFi
  Serial.println(">> Connecting to WiFi");
  Serial.println("SSID: " + ssidStored);
  
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssidStored.c_str(), passStored.c_str());
  
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(300);
    Serial.print(".");
    
    if (millis() - start > 20000) {  // 20 second timeout
      Serial.println("\n✗ WiFi connection failed - Starting AP Mode");
      startAP();
      return;
    }
  }
  
  Serial.println("\n✓ WiFi Connected!");
  Serial.println("IP Address: " + WiFi.localIP().toString());
  Serial.println("Signal Strength: " + String(WiFi.RSSI()) + " dBm");
  
  // Initialize camera
  startCamera();
  
  // Connect to WebSocket server
  Serial.println("\n>> Connecting to Cloud Server");
  Serial.println("Host: " + String(WS_HOST));
  
  String fullPath = String(WS_PATH) + "?id=" + deviceID;
  ws.beginSSL(WS_HOST, WS_PORT, fullPath);
  ws.onEvent(wsEvent);
  ws.setReconnectInterval(5000);  // Reconnect every 5 seconds if disconnected
  
  Serial.println("\n✓ Setup Complete!");
  Serial.println("=================================\n");
}

// ======================================================
// LOOP
// ======================================================
void loop() {
  // Handle AP Mode
  if (WiFi.getMode() == WIFI_AP) {
    dnsServer.processNextRequest();
    server.handleClient();
    return;
  }
  
  // Handle WebSocket
  ws.loop();
  
  // Only stream if connected
  if (!ws.isConnected()) {
    return;
  }
  
  // FPS limiting
  if (millis() - lastFrame < (1000 / fpsLimit)) {
    return;
  }
  lastFrame = millis();
  
  // Capture frame
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("[CAM] ✗ Frame capture failed");
    return;
  }
  
  // Send frame via WebSocket
  ws.sendBIN(fb->buf, fb->len);
  esp_camera_fb_return(fb);
  
  lastFrameTime = millis();
  
  // Watchdog - restart if no frames for 10 seconds
  if (millis() - lastFrameTime > 10000) {
    Serial.println("\n[WATCHDOG] No frame for 10s - Restarting...");
    delay(200);
    ESP.restart();
  }
}
