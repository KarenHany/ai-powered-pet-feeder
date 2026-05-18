/*
 * Smart Pet Care System - ESP32-CAM v4
 *
 * Endpoints:
 *   GET  /capture   - takes photo + sends to AI server (used by main ESP32 pipeline)
 *   GET  /snapshot  - returns single JPEG to caller (used by dashboard fallback)
 *   GET  :81/stream - MJPEG live stream (used by dashboard live view)
 *   GET  /          - simple status page with stream link
 */

#include <WiFi.h>
#include <WebServer.h>
#include "esp_camera.h"
#include "esp_http_server.h"

// ==================== CONFIG ====================
const char* WIFI_SSID     = "AASTMT-Staff";          // <-- CHANGE if needed
const char* WIFI_PASSWORD = "Ca1rOc@mpu$2026";              // <-- CHANGE if needed
const char* SERVER_IP     = "172.24.149.33";         // <-- CHANGE to your laptop IP
const int   SERVER_PORT   = 8000;

// AI-Thinker ESP32-CAM pin map
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

WebServer server(80);
httpd_handle_t stream_httpd = NULL;

// ===== MJPEG stream =====
#define PART_BOUNDARY "123456789000000000000987654321"
static const char* _STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char* _STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char* _STREAM_PART = "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static esp_err_t stream_handler(httpd_req_t *req) {
  camera_fb_t* fb = NULL;
  esp_err_t res = ESP_OK;
  char part_buf[64];

  res = httpd_resp_set_type(req, _STREAM_CONTENT_TYPE);
  if (res != ESP_OK) return res;
  // Allow embedding from dashboard
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

  while (true) {
    fb = esp_camera_fb_get();
    if (!fb) {
      res = ESP_FAIL;
    } else {
      if (res == ESP_OK) {
        size_t hlen = snprintf(part_buf, 64, _STREAM_PART, fb->len);
        res = httpd_resp_send_chunk(req, part_buf, hlen);
      }
      if (res == ESP_OK) {
        res = httpd_resp_send_chunk(req, (const char*)fb->buf, fb->len);
      }
      if (res == ESP_OK) {
        res = httpd_resp_send_chunk(req, _STREAM_BOUNDARY, strlen(_STREAM_BOUNDARY));
      }
      esp_camera_fb_return(fb);
    }
    if (res != ESP_OK) break;
    // small delay to ease CPU/WiFi
    delay(30);
  }
  return res;
}

void startStreamServer() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = 81;
  config.ctrl_port = 32768;

  httpd_uri_t stream_uri = {
    .uri = "/stream",
    .method = HTTP_GET,
    .handler = stream_handler,
    .user_ctx = NULL
  };

  if (httpd_start(&stream_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(stream_httpd, &stream_uri);
    Serial.println("Stream server started on port 81");
  }
}

// ==================== SETUP ====================
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== ESP32-CAM v4 Booting ===");

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size   = FRAMESIZE_VGA;     // 640x480
  config.jpeg_quality = 12;
  config.fb_count     = psramFound() ? 2 : 1;
  config.grab_mode    = CAMERA_GRAB_LATEST;
  config.fb_location  = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;

  if (esp_camera_init(&config) != ESP_OK) {
    Serial.println("Camera init FAILED");
    while (1) delay(1000);
  }
  Serial.println("Camera OK");

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  WiFi.setSleep(false);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nCAM IP: " + WiFi.localIP().toString());
  Serial.println("Stream: http://" + WiFi.localIP().toString() + ":81/stream");
  Serial.println("Snapshot: http://" + WiFi.localIP().toString() + "/snapshot");

  server.on("/capture",  HTTP_GET, handleCapture);
  server.on("/snapshot", HTTP_GET, handleSnapshot);
  server.on("/",         HTTP_GET, handleRoot);
  server.begin();
  Serial.println("HTTP server on port 80");

  startStreamServer();
  Serial.println("=== Ready ===");
}

void loop() {
  server.handleClient();
}

// ==================== ENDPOINTS ====================

// /capture: take photo and POST to AI server (used by main ESP32)
void handleCapture() {
  Serial.println("/capture requested");
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    server.send(500, "text/plain", "capture failed");
    return;
  }

  WiFiClient client;
  if (client.connect(SERVER_IP, SERVER_PORT)) {
    String head = "POST /analyze HTTP/1.1\r\n";
    head += "Host: " + String(SERVER_IP) + "\r\n";
    head += "Content-Type: image/jpeg\r\n";
    head += "Content-Length: " + String(fb->len) + "\r\n\r\n";
    client.print(head);
    client.write(fb->buf, fb->len);
    client.stop();
    Serial.printf("Sent %d bytes to server\n", fb->len);
    server.send(200, "text/plain", "sent");
  } else {
    Serial.println("Server unreachable");
    server.send(502, "text/plain", "server down");
  }
  esp_camera_fb_return(fb);
}

// /snapshot: take photo and return directly to caller (used by dashboard)
void handleSnapshot() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    server.send(500, "text/plain", "capture failed");
    return;
  }
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send_P(200, "image/jpeg", (const char*)fb->buf, fb->len);
  esp_camera_fb_return(fb);
}

void handleRoot() {
  String ip = WiFi.localIP().toString();
  String html = "<!DOCTYPE html><html><head><title>ESP32-CAM</title></head>";
  html += "<body style='font-family:sans-serif;background:#222;color:#eee;padding:30px;text-align:center;'>";
  html += "<h1>ESP32-CAM Live</h1>";
  html += "<img src='http://" + ip + ":81/stream' style='max-width:100%;border-radius:8px;'>";
  html += "<p><a href='/snapshot' style='color:#4caf50;'>Single Snapshot</a></p>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}
