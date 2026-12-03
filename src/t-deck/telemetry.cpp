#include "telemetry.h"
#include "config.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <time.h>
#include "secrets.h"   // WIFI_SSID, WIFI_PASSWORD, THINGSPEAK_WRITE_KEY, THINGSPEAK_CHANNEL_ID

// Canal de destino. O mapa LoRaWAN pode ir para um canal próprio
// (THINGSPEAK_MAP_* no secrets.h), para não misturar com o range test; sem
// eles, usa o canal principal (as linhas do mapa vêm marcadas com field8=1).
#if defined(MAP_TELEMETRY) && defined(THINGSPEAK_MAP_CHANNEL_ID) && defined(THINGSPEAK_MAP_WRITE_KEY)
  #define TS_CHANNEL_ID  THINGSPEAK_MAP_CHANNEL_ID
  #define TS_WRITE_KEY   THINGSPEAK_MAP_WRITE_KEY
#else
  #define TS_CHANNEL_ID  THINGSPEAK_CHANNEL_ID
  #define TS_WRITE_KEY   THINGSPEAK_WRITE_KEY
#endif

// Controle do intervalo mínimo entre bulks (plano gratuito: >= 15s).
static uint32_t lastPostMs = 0;

// Status para a UI.
static uint32_t     postOkCount = 0;   // total de MEDIÇÕES gravadas (não de POSTs)
static TsPostStatus lastStatus  = TsPostStatus::NONE;

// Controle da reconexão ativa do WiFi.
static uint32_t lastWifiTryMs = 0;

uint32_t     telemetryPostCount()  { return postOkCount; }
TsPostStatus telemetryLastStatus() { return lastStatus; }

// Redes WiFi aceitas: a principal e, opcionalmente, uma segunda
// (WIFI_SSID_2/WIFI_PASSWORD_2 no secrets.h), ex.: casa + hotspot do celular.
// Sem conexão, as tentativas alternam entre elas.
struct WifiNet { const char* ssid; const char* pass; };
static const WifiNet kNets[] = {
  { WIFI_SSID, WIFI_PASSWORD },
#if defined(WIFI_SSID_2) && defined(WIFI_PASSWORD_2)
  { WIFI_SSID_2, WIFI_PASSWORD_2 },
#endif
};
static const size_t kNumNets = sizeof(kNets) / sizeof(kNets[0]);
static size_t netIdx = 0;   // rede da tentativa atual

static void beginNet(size_t i) {
  netIdx = i % kNumNets;
  WiFi.disconnect();
  WiFi.mode(WIFI_STA);
  WiFi.begin(kNets[netIdx].ssid, kNets[netIdx].pass);
  Serial.printf("[WiFi] Tentando \"%s\"...\n", kNets[netIdx].ssid);
}

bool telemetryBegin() {
  // Divide o tempo de conexão inicial entre as redes.
  const uint32_t perNet = CFG_WIFI_CONNECT_TIMEOUT_MS / kNumNets;
  for (size_t i = 0; i < kNumNets; i++) {
    beginNet(i);
    uint32_t until = millis() + perNet;
    while (WiFi.status() != WL_CONNECTED && millis() < until) {
      delay(250);
    }
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[WiFi] Conectado em \"%s\". IP: %s\n", kNets[netIdx].ssid,
                    WiFi.localIP().toString().c_str());
      lastWifiTryMs = millis();
      return true;
    }
  }
  Serial.println("[WiFi] Falhou (segue bufferizando).");
  lastWifiTryMs = millis();
  return false;
}

bool telemetryWifiUp() {
  return WiFi.status() == WL_CONNECTED;
}

void telemetryForceReconnect() {
  Serial.println("[WiFi] Reconexao forcada pelo usuario.");
  WiFi.disconnect(true);        // derruba e esquece a sessão atual
  delay(50);
  beginNet(netIdx);             // recomeça pela rede atual
  lastWifiTryMs = millis();
}

void telemetryEnsureWifi() {
  if (WiFi.status() == WL_CONNECTED) return;   // tudo certo

  // Caiu: a cada CFG_WIFI_RETRY_MS refaz um WiFi.begin() de verdade (mais
  // robusto que o reconnect() passivo, que não voltava após o AP sumir),
  // alternando entre as redes configuradas.
  uint32_t now = millis();
  if (now - lastWifiTryMs >= CFG_WIFI_RETRY_MS) {
    lastWifiTryMs = now;
    Serial.println("[WiFi] Sem conexao, tentando reconectar...");
    beginNet(netIdx + 1);
  }
}

bool telemetryCanFlush() {
  return (lastPostMs == 0) || (millis() - lastPostMs >= CFG_FLUSH_INTERVAL_MS);
}

// Converte epoch UTC -> "YYYY-MM-DD HH:MM:SS +0000" (ISO aceito pelo TS).
static String isoUtc(time_t ts) {
  struct tm t;
  gmtime_r(&ts, &t);
  char b[32];
  snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d +0000",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
           t.tm_hour, t.tm_min, t.tm_sec);
  return String(b);
}

uint32_t telemetryBulkFlush(const Measurement* items, uint32_t n) {
  if (n == 0 || items == nullptr) return 0;
  if (WiFi.status() != WL_CONNECTED) { WiFi.reconnect(); return 0; }
  if (!telemetryCanFlush()) return 0;          // respeita janela de 15s
  if (n > CFG_BULK_MAX_POINTS) n = CFG_BULK_MAX_POINTS;

  // Monta o corpo JSON do bulk-update manualmente (sem libs externas).
  // { "write_api_key":"...", "updates":[ {created_at,field1..8,latitude,longitude}, ... ] }
  String body;
  body.reserve(n * 160 + 64);
  body += "{\"write_api_key\":\"";
  body += TS_WRITE_KEY;
  body += "\",\"updates\":[";

  for (uint32_t i = 0; i < n; i++) {
    const Measurement& m = items[i];
    if (i) body += ",";
    body += "{\"created_at\":\"";
    body += isoUtc(m.ts);
    if (m.kind == 1) {
      // Mapa LoRaWAN: field5 = fCnt, field6 = sessão, field8 = 1 (marca o
      // tipo da linha). Com LinkCheck: field1 = margem (dB), field2 = nº de
      // gateways (0 = pediu e não veio resposta), field3/4 = RSSI/SNR da
      // resposta. Sem LinkCheck neste uplink, field1..4 ficam vazios.
      body += "\"";
      if (m.lcGw > 0) {
        body += ",\"field1\":" + String(m.lcMargin);
        body += ",\"field2\":" + String(m.lcGw);
        body += ",\"field3\":" + String(m.dlRssi);
        body += ",\"field4\":" + String(m.dlSnr, 1);
      } else if (m.lcGw == 0) {
        body += ",\"field2\":0";
      }
      body += ",\"field5\":" + String(m.seq);
      body += ",\"field6\":"  + String(m.acks);
      body += ",\"field8\":1";
      body += ",\"latitude\":"  + String(m.lat, 6);
      body += ",\"longitude\":" + String(m.lon, 6);
      body += "}";
      continue;
    }
    // RSSI/SNR só têm significado COM ACK. Sem ACK, OMITIMOS field1..4: assim
    // field1 (rssi_ida) fica VAZIO no canal e serve de indicador de "sem sinal"
    // para a web — sem gastar um campo dedicado.
    if (m.gotAck) {
      body += "\",\"field1\":" + String(m.rssiFwd);
      body += ",\"field2\":"  + String(m.snrFwd, 1);
      body += ",\"field3\":"  + String(m.rssiRev);
      body += ",\"field4\":"  + String(m.snrRev, 1);
      body += ",\"field5\":"  + String(m.seq);
    } else {
      body += "\",\"field5\":" + String(m.seq);
    }
    body += ",\"field6\":"  + String(m.acks);
    if (m.wpLabel >= 0) body += ",\"field7\":" + String(m.wpLabel);
    body += ",\"latitude\":"  + String(m.lat, 6);
    body += ",\"longitude\":" + String(m.lon, 6);
    body += "}";
  }
  body += "]}";

  String url = "http://api.thingspeak.com/channels/";
  url += String((unsigned long)TS_CHANNEL_ID);
  url += "/bulk_update.json";

  HTTPClient http;
  http.begin(url);
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  String resp = (code > 0) ? http.getString() : String();
  http.end();

  lastPostMs = millis();

  // Sucesso: resposta contém "success":true.
  if (code == 202 || code == 200 || resp.indexOf("\"success\":true") >= 0) {
    postOkCount += n;
    lastStatus = TsPostStatus::OK;
    Serial.printf("[TS] BULK ok: %lu medicoes (HTTP %d)\n", (unsigned long)n, code);
    return n;
  }

  lastStatus = TsPostStatus::FAIL;
  Serial.printf("[TS] BULK falhou (HTTP %d): %s\n", code, resp.c_str());
  return 0;
}
