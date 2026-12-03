#pragma once
//
// app_state.h
// ------------
// Estado compartilhado entre as Tasks do T-Deck (GPS, LoRaWAN e UI).
//
// REGRA DE OURO (anti Core Panic):
//   Nenhuma Task acessa os campos abaixo sem antes travar o mutex
//   `appStateMutex`. Use SEMPRE os helpers appStateLock()/appStateUnlock()
//   ou o escopo AppStateGuard. Isso evita corrida de dados / corrupção de
//   heap quando duas Tasks em cores diferentes tocam a mesma struct.
//
#include <Arduino.h>
#include <time.h>

// --------- Estado do scanner LoRaWAN ---------
enum class LoRaWANPhase : uint8_t {
  BOOT,          // inicializando rádio
  SCANNING,      // transmitindo join-request na sub-banda atual
  WAITING,       // janela de espera de 20s antes da próxima tentativa
  JOINED,        // conectado com sucesso na rede (TTN ou Algar)
  RADIO_ERROR    // rádio não inicializou
};

struct AppState {
  // ---- GPS (ATGM336H) ----
  bool     gpsFix        = false;   // true quando há posição válida
  double   latitude      = 0.0;
  double   longitude     = 0.0;
  double   altitude      = 0.0;
  uint32_t satellites    = 0;
  uint32_t gpsCharsSeen  = 0;       // diagnóstico: bytes NMEA recebidos
  time_t   gpsEpoch      = 0;       // horário UTC do GPS (0 = sem data/hora válida)
  uint32_t gpsAgeMs      = UINT32_MAX; // idade da posição (ms); MAX = nunca teve
  float    gpsHdop       = 99.9f;   // HDOP (precisão horizontal; menor = melhor)
  float    gpsSpeedKmh   = 0.0f;    // velocidade do GPS (km/h)

  // ---- Scanner LoRaWAN ----
  LoRaWANPhase phase     = LoRaWANPhase::BOOT;
  uint8_t  subBand       = 2;       // FSB atual (1 ou 2) na região AU915
  int16_t  lastRadioCode = 0;       // último código de retorno do RadioLib
  uint32_t joinAttempts  = 0;

  // ---- Mapeamento de cobertura (uplinks LoRaWAN, modo NETWORK_ALGAR) ----
  uint32_t mapUpOk       = 0;       // uplinks enviados com sucesso
  uint32_t mapUpFail     = 0;       // uplinks que falharam no envio
  int16_t  mapLastCode   = 0;       // código do último uplink
  uint32_t mapLastMs     = 0;       // millis() do último uplink (0 = nenhum)
  bool     mapLastFix    = false;   // o último uplink levava posição GPS?
  // LinkCheck (último pedido)
  uint32_t lcAsked       = 0;       // pedidos feitos
  uint32_t lcAnswered    = 0;       // respostas recebidas
  bool     lcLastOk      = false;   // o último pedido teve resposta?
  uint8_t  lcMargin      = 0;       // margem (dB) no melhor gateway
  uint8_t  lcGwCnt       = 0;       // gateways que ouviram
  float    lcDlRssi      = 0.0f;    // RSSI da resposta (downlink), medido aqui
  float    lcDlSnr       = 0.0f;    // SNR da resposta
  uint32_t lcLastMs      = 0;       // millis() do último pedido (0 = nenhum)
  bool     lcHasRange    = false;   // já houve ao menos uma resposta na sessão?
  uint8_t  lcBestMargin  = 0;       // melhor margem da sessão (dB)
  uint8_t  lcWorstMargin = 0;       // pior margem da sessão (dB)

  // ---- Bateria ----
  float    battVolts     = 0.0f;    // tensão da bateria em Volts
  uint8_t  battPercent   = 0;       // carga estimada 0-100%
  bool     battCharging  = false;   // true quando em USB/carga (V acima do max Li-Ion)

  // ---- Range test (modo TEST_LORA_RANGE) ----
  uint32_t rtSeq         = 0;       // contador de pings enviados
  uint32_t rtAcks        = 0;       // quantos ACKs recebidos
  bool     rtGotAck      = false;   // último ping teve ACK?
  int      rtRssiFwd     = 0;       // RSSI de IDA (medido pelo Heltec)
  float    rtSnrFwd      = 0.0f;    // SNR de IDA
  int      rtRssiRev     = 0;       // RSSI de VOLTA (medido pelo T-Deck no ACK)
  float    rtSnrRev      = 0.0f;    // SNR de VOLTA
  uint32_t rtLastAckMs   = 0;       // millis() do último ACK recebido
  uint32_t rtStaleMs     = 10000;   // idade do último ACK acima da qual a UI
                                    // mostra "SEM ACK". Ajustado pela loraTask
                                    // conforme a cadência (online x offline),
                                    // para não acusar perda só porque o loop
                                    // ficou mais lento offline.

  // ---- Telemetria WiFi/ThingSpeak (modo RANGE_TELEMETRY) ----
  bool     tsEnabled     = false;   // telemetria compilada/ativa neste firmware
  bool     wifiUp        = false;   // WiFi conectado agora
  uint8_t  tsLastStatus  = 0;       // 0=none, 1=ok, 2=fail (último POST)
  uint32_t tsPostCount   = 0;       // medições gravadas no ThingSpeak (acum.)
  uint32_t bufCount      = 0;       // medições no buffer aguardando envio
  bool     wifiReconnectReq = false;// usuário pediu reconexão (trackball)
  uint32_t wifiReconnectMs  = 0;    // millis() do pedido (p/ aviso na tela)

  // ---- Waypoints (marcas via teclado, modo range test) ----
  uint32_t wpCount       = 0;       // total de marcas registradas
  uint8_t  wpLastLabel   = 0;       // rótulo da última marca (0=genérica, 1-9)
  uint32_t wpLastMs      = 0;       // millis() da última marca (p/ aviso na tela)
  bool     wpPending     = false;   // marca aguardando envio pela telemetria

  // ---- Flag de "algo mudou" para a UI redesenhar só quando necessário ----
  volatile bool dirty    = true;
};

// Instância global única + mutex. Definidos em app_state.cpp
extern AppState     g_state;
extern SemaphoreHandle_t g_stateMutex;

// Cria o mutex. Chame uma vez no setup() ANTES de criar as Tasks.
void appStateInit();

// Helpers de trava. portMAX_DELAY => bloqueia até conseguir (seguro aqui
// porque as seções críticas são curtíssimas: apenas cópia de campos).
static inline void appStateLock()   { xSemaphoreTake(g_stateMutex, portMAX_DELAY); }
static inline void appStateUnlock() { xSemaphoreGive(g_stateMutex); }

// RAII: trava no construtor, destrava ao sair do escopo.
struct AppStateGuard {
  AppStateGuard()  { appStateLock(); }
  ~AppStateGuard() { appStateUnlock(); }
};
