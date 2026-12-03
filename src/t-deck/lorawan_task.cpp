#include "lorawan_task.h"
#include "app_state.h"
#include "board.h"
#include "screen_ui.h"
#include "secrets.h"            // credenciais LoRaWAN (TTN ou Algar)
#include <Preferences.h>        // antes do header abaixo (LDF do PlatformIO)
#include "lorawan_nonces.h"     // DevNonce persistente na flash (NVS)
#include "lorawan_band.h"       // AU915 com LDRO em DR0/DR1 (RadioLib 7.8.1)

// Seleção da rede em tempo de build: NETWORK_ALGAR (env t-deck-algar) usa as
// credenciais ALGAR_*; sem a flag, usa as da TTN (LORAWAN_*).
#ifdef NETWORK_ALGAR
  #if !defined(ALGAR_TDECK_DEV_EUI) || !defined(ALGAR_TDECK_APP_KEY) || \
      !defined(ALGAR_TDECK_JOIN_EUI) || !defined(ALGAR_LORAWAN_SUBBAND)
    #error "secrets.h sem os campos ALGAR_* (veja secrets.example.h)"
  #endif
  #define NET_NAME      "Algar"
  #define NET_JOIN_EUI  ALGAR_TDECK_JOIN_EUI
  #define NET_DEV_EUI   ALGAR_TDECK_DEV_EUI
  #define NET_APP_KEY   ALGAR_TDECK_APP_KEY
  #define NET_SUBBAND   ALGAR_LORAWAN_SUBBAND
#else
  #ifndef LORAWAN_SUBBAND       // secrets.h antigo sem o campo: mantém o scanner
  #define LORAWAN_SUBBAND 0
  #endif
  #define NET_NAME      "TTN"
  #define NET_JOIN_EUI  LORAWAN_JOIN_EUI
  #define NET_DEV_EUI   LORAWAN_DEV_EUI
  #define NET_APP_KEY   LORAWAN_APP_KEY
  #define NET_SUBBAND   LORAWAN_SUBBAND
#endif
#include <SPI.h>
#include <math.h>

// Ambos os modos de teste usam LoRa cru com os mesmos parâmetros do Heltec.
#if defined(TEST_LORA_TX) || defined(TEST_LORA_RANGE)
#define LORA_RAW_TEST 1
#include "lora_test_params.h"   // parâmetros de rádio compartilhados c/ Heltec
#endif
#if defined(TEST_LORA_RANGE) || defined(NETWORK_ALGAR)
#include "config.h"             // parâmetros configuráveis (intervalos, buffer, mapa)
#endif
#ifdef TEST_LORA_RANGE
#include "range_proto.h"        // protocolo PING/ACK
#include "measurement_buffer.h" // buffer circular na PSRAM
#endif
#if defined(RANGE_TELEMETRY) || defined(MAP_TELEMETRY)
#include "telemetry.h"          // upload WiFi -> ThingSpeak (bulk)
#include "measurement_buffer.h" // buffer circular na PSRAM
#endif

// ---- Hardware do rádio (privado deste módulo) ----
// No T-Deck o display e o rádio compartilham os MESMOS pinos SPI (40/41/38).
// Para não haver disputa pela matriz de pinos do ESP32-S3, o rádio usa a
// MESMA instância SPIClass (HSPI) do display, criada tardiamente em
// loraInit() (depois de screenInit()). O acesso é serializado por g_spiMutex.
static Module* radioModule = nullptr;
static SX1262* radioPtr    = nullptr;
#define radio (*radioPtr)

// Na RadioLib 6.6.0 a sub-banda é fixada no CONSTRUTOR do LoRaWANNode e não
// existe método begin()/selectSubBand(). Para rotacionar FSB precisamos
// recriar o nó. Fazemos isso só a cada 20s (não a cada iteração do loop,
// como no código antigo que estourava a pilha) usando um ponteiro estático.
static LoRaWANNode* node = nullptr;

// (Re)cria o nó na sub-banda desejada. Seguro: ocorre no máximo a cada 20s.
static void rebuildNode(uint8_t subBand) {
  if (node != nullptr) {
    delete node;
    node = nullptr;
  }
  node = new LoRaWANNode(&radio, au915Band(), subBand);
#ifdef CFG_LW_SCAN_GUARD_MS
  node->scanGuard = CFG_LW_SCAN_GUARD_MS;   // janelas RX mais tolerantes (config.h)
#endif
}

// ---- Credenciais LoRaWAN (definidas em src/common/secrets.h, nao versionado) ----
static uint64_t joinEUI = NET_JOIN_EUI;
static uint64_t devEUI  = NET_DEV_EUI;
static uint8_t  appKey[] = NET_APP_KEY;
// Em LoRaWAN 1.0.x o nwkKey é o mesmo appKey. Mantemos separado por clareza.
static uint8_t* nwkKey = appKey;

// Publica a fase atual no estado compartilhado e marca a UI como suja.
static void publishPhase(LoRaWANPhase phase, uint8_t subBand,
                         int16_t code, uint32_t attempts) {
  AppStateGuard guard;
  g_state.phase         = phase;
  g_state.subBand       = subBand;
  g_state.lastRadioCode = code;
  g_state.joinAttempts  = attempts;
  g_state.dirty         = true;
}

#ifdef NETWORK_ALGAR
// ============================================================
// Mapeamento de cobertura: uplinks com a posição do GPS
// ============================================================
// Payload v1 (12 bytes, big-endian), porta CFG_MAP_FPORT:
//   [0]     flags: bit0 = posição GPS atual; bits 4-7 = versão (1)
//   [1..4]  latitude  * 1e6 (int32; 0 sem GPS)
//   [5..8]  longitude * 1e6 (int32; 0 sem GPS)
//   [9..10] bateria em mV (uint16)
//   [11]    satélites (uint8)
// O contador de quadros (counter_up no portal) numera os uplinks: um número
// faltando no portal = uplink enviado e não recebido (sem cobertura).
static void putI32(uint8_t* p, int32_t v) {
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

// Distância aproximada em metros (equiretangular; ótima para centenas de m).
static double distM(double lat1, double lon1, double lat2, double lon2) {
  const double R = 6371000.0, d2r = M_PI / 180.0;
  double x = (lon2 - lon1) * d2r * cos((lat1 + lat2) * 0.5 * d2r);
  double y = (lat2 - lat1) * d2r;
  return sqrt(x * x + y * y) * R;
}

[[noreturn]] static void mapperLoop() {
  {
    SpiBusGuard busGuard;
    // RadioLib 7 aplica o limite de 400 ms no ar do AU915 a cada sessão; a
    // rede Everynet (LA915) não tem esse limite, e SF12 passa de 1 s no ar.
    node->setDwellTime(false);
    node->setADR(false);
    int16_t st = node->setDatarate(CFG_MAP_DR);
    Serial.printf("[MAP] ADR off, DR%u (st=%d)\n", CFG_MAP_DR, st);
  }

  uint32_t lastSentMs = 0;
  bool     sentAny    = false;
  uint32_t lcCounter  = 0;   // uplinks com GPS desde o join (cadência do LinkCheck)
  bool     havePos    = false;
  double   lastLat = 0, lastLon = 0;

#ifdef MAP_TELEMETRY
  // Registro local de cada uplink ENVIADO (com posição) -> ThingSpeak pelo
  // hotspot. Cruzando com o portal (o que CHEGOU), os uplinks que faltam
  // viram pontos sem cobertura no mapa. Sem internet, fica no buffer.
  bufferInit();
  telemetryBegin();   // tenta o WiFi por até ~15 s; se falhar, segue bufferizando
  // Id da sessão = DevNonce usado neste join (próximo valor - 1). Agrupa os
  // fCnt de cada sessão, já que o fCnt volta a 0 a cada join.
  uint32_t sessionId;
  {
    uint8_t* nb = node->getBufferNonces();
    uint16_t next = nb[RADIOLIB_LORAWAN_NONCES_DEV_NONCE] |
                    ((uint16_t)nb[RADIOLIB_LORAWAN_NONCES_DEV_NONCE + 1] << 8);
    sessionId = next ? (uint32_t)(next - 1) : 0;
  }
  Serial.printf("[MAP] Telemetria ThingSpeak ligada (sessao %lu)\n", (unsigned long)sessionId);
#endif

  for (;;) {
    bool fix; uint32_t age, sats; double lat, lon; float batt; time_t epoch;
    float hdop, speedKmh;
    {
      AppStateGuard guard;
      hdop = g_state.gpsHdop; speedKmh = g_state.gpsSpeedKmh;
      fix  = g_state.gpsFix;     age = g_state.gpsAgeMs;  sats = g_state.satellites;
      lat  = g_state.latitude;   lon = g_state.longitude; batt = g_state.battVolts;
      epoch = g_state.gpsEpoch;
    }
    (void)epoch;
    bool fresh = fix && age < CFG_MAP_GPS_MAX_AGE_MS;
    uint32_t now   = millis();
    uint32_t since = sentAny ? (now - lastSentMs) : UINT32_MAX;

    bool due;
    if (fresh) {
      double moved = havePos ? distM(lastLat, lastLon, lat, lon) : 1e9;
      // "Andando" só com fix bom E velocidade real: parado, a posição oscila
      // dezenas de metros e geraria uplinks à toa.
      bool moving = hdop <= CFG_MAP_MAX_HDOP && speedKmh >= CFG_MAP_MIN_SPEED_KMH;
      due = (moving && since >= CFG_MAP_MIN_INTERVAL_MS && moved >= CFG_MAP_MIN_DIST_M) ||
            since >= CFG_MAP_IDLE_INTERVAL_MS;
    } else {
      due = since >= CFG_MAP_NOFIX_INTERVAL_MS;
    }

    if (due) {
      uint8_t up[12];
      up[0] = (uint8_t)((1 << 4) | (fresh ? 0x01 : 0x00));
      putI32(&up[1], fresh ? (int32_t)lround(lat * 1e6) : 0);
      putI32(&up[5], fresh ? (int32_t)lround(lon * 1e6) : 0);
      uint16_t mv = (batt > 0.0f) ? (uint16_t)lroundf(batt * 1000.0f) : 0;
      up[9]  = (uint8_t)(mv >> 8); up[10] = (uint8_t)mv;
      up[11] = (uint8_t)(sats > 255 ? 255 : sats);

      uint8_t down[64]; size_t downLen = 0;
      LoRaWANEvent_t evUp, evDown;
      int16_t st;
      // LinkCheck. Com GPS: o 1º e depois 1 a cada CFG_MAP_LINKCHECK_EVERY
      // (vale para o mapa). Sem GPS: em todo sinal de vida, se
      // CFG_MAP_LINKCHECK_NOFIX (não entra no mapa, mas a tela mostra o sinal
      // da Algar onde o aparelho estiver, ex.: ponto de instalação).
      bool askLc = false;
      if (CFG_MAP_LINKCHECK_EVERY > 0) {
        if (fresh) {
          askLc = (lcCounter % CFG_MAP_LINKCHECK_EVERY) == 0;
          lcCounter++;
        } else {
          askLc = CFG_MAP_LINKCHECK_NOFIX;
        }
      }
      bool lcOk = false; uint8_t lcMargin = 0, lcGw = 0;
      float dlRssi = 0, dlSnr = 0;
      {
        // Bloqueante (TX + janelas RX1/RX2, alguns segundos); a tela congela
        // durante o envio porque divide o barramento SPI com o rádio.
        SpiBusGuard busGuard;
        digitalWrite(BOARD_TFT_CS,    HIGH);
        digitalWrite(BOARD_SDCARD_CS, HIGH);
        if (askLc) node->sendMacCommandReq(RADIOLIB_LORAWAN_MAC_LINK_CHECK);
        st = node->sendReceive(up, sizeof(up), CFG_MAP_FPORT, down, &downLen,
                               false, &evUp, &evDown);
        if (st > 0) {
          // RadioLib 7: st > 0 = janela (1/2) em que chegou um downlink; o
          // RSSI/SNR medidos aqui são da resposta da rede.
          dlRssi = radio.getRSSI();
          dlSnr  = radio.getSNR();
        }
        if (askLc) lcOk = (node->getMacLinkCheckAns(&lcMargin, &lcGw) == RADIOLIB_ERR_NONE);
      }
      // RadioLib 7: 0 = enviado sem downlink, > 0 = enviado e chegou downlink
      // (nº da janela), < 0 = erro no envio.
      bool ok = (st >= 0);
      // RadioLib 7: evUp.fCnt já é o contador do PRÓXIMO uplink; o deste é
      // getFCntUp() (= counter_up no portal).
      uint32_t fCnt = node->getFCntUp();
      if (askLc && ok) {
        if (lcOk) {
          Serial.printf("[MAP] LinkCheck: margem %u dB, %u gateway(s); resposta RSSI=%.0f SNR=%.1f\n",
                        lcMargin, lcGw, dlRssi, dlSnr);
        } else {
          Serial.println("[MAP] LinkCheck: sem resposta (uplink nao ouvido ou resposta perdida)");
        }
        AppStateGuard guard;
        g_state.lcAsked++;
        if (lcOk) {
          g_state.lcAnswered++;
          // Melhor/pior margem da sessão (resumo do trajeto).
          if (!g_state.lcHasRange) {
            g_state.lcBestMargin = g_state.lcWorstMargin = lcMargin;
            g_state.lcHasRange = true;
          } else {
            if (lcMargin > g_state.lcBestMargin)  g_state.lcBestMargin  = lcMargin;
            if (lcMargin < g_state.lcWorstMargin) g_state.lcWorstMargin = lcMargin;
          }
        }
        g_state.lcLastOk = lcOk;
        g_state.lcMargin = lcMargin;
        g_state.lcGwCnt  = lcGw;
        g_state.lcDlRssi = dlRssi;
        g_state.lcDlSnr  = dlSnr;
        g_state.lcLastMs = millis();
      }
      lastSentMs = millis();
      sentAny = true;
      if (fresh) { lastLat = lat; lastLon = lon; havePos = true; }

      if (ok) {
        Serial.printf("[MAP] Uplink fCnt=%lu DR%u %.1f MHz %s lat=%.6f lon=%.6f sats=%u bat=%u mV\n",
                      (unsigned long)fCnt, evUp.datarate, evUp.freq,
                      fresh ? "GPS" : "SEM-GPS", fresh ? lat : 0.0, fresh ? lon : 0.0,
                      (unsigned)sats, mv);
        if (st > 0) {
          Serial.printf("[MAP] Downlink (RX%d) porta %u, %u bytes\n", st, evDown.fPort, (unsigned)downLen);
        }
      } else {
        Serial.printf("[MAP] Uplink falhou (cod %d)\n", st);
      }
      {
        AppStateGuard guard;
        if (ok) g_state.mapUpOk++; else g_state.mapUpFail++;
        g_state.mapLastCode = st;
        g_state.mapLastMs   = lastSentMs;
        g_state.mapLastFix  = fresh;
        g_state.dirty       = true;
      }
#ifdef MAP_TELEMETRY
      // Só registra o que foi de fato transmitido e tem posição + hora do GPS
      // (o bulk-update do ThingSpeak precisa do horário absoluto).
      if (ok && fresh && epoch > 0) {
        Measurement m;
        m.kind = 1;
        m.ts = epoch;
        m.seq = fCnt;
        m.acks = sessionId;
        m.rssiFwd = 0; m.snrFwd = 0; m.rssiRev = 0; m.snrRev = 0;
        m.wpLabel = -1;
        m.gotAck = false;
        m.lat = lat; m.lon = lon;
        if (askLc) {
          m.lcGw = lcOk ? (int8_t)(lcGw > 127 ? 127 : (lcGw ? lcGw : 1)) : 0;
          m.lcMargin = lcMargin;
          m.dlRssi = (int16_t)lroundf(dlRssi);
          m.dlSnr = dlSnr;
        }
        bufferPush(m);
        Serial.printf("[MAP] Registrado p/ ThingSpeak: fCnt=%lu (buffer %lu)\n",
                      (unsigned long)fCnt, (unsigned long)bufferCount());
      } else if (ok && fresh) {
        Serial.printf("[MAP] NAO registrado fCnt=%lu: GPS sem data/hora (epoch=0)\n",
                      (unsigned long)fCnt);
      }
#endif
    }

#ifdef MAP_TELEMETRY
    telemetryEnsureWifi();
    if (telemetryWifiUp() && telemetryCanFlush() && bufferCount() > 0) {
      static Measurement batch[CFG_MAP_BULK_MAX_POINTS];
      uint32_t n = bufferPeek(batch, CFG_MAP_BULK_MAX_POINTS);
      uint32_t sent = telemetryBulkFlush(batch, n);
      if (sent > 0) bufferPopFront(sent);   // só remove o que foi gravado
    }
    {
      AppStateGuard guard;
      bool changed = g_state.wifiUp != telemetryWifiUp() ||
                     g_state.tsPostCount != telemetryPostCount() ||
                     g_state.bufCount != bufferCount();
      g_state.tsEnabled    = true;
      g_state.wifiUp       = telemetryWifiUp();
      g_state.tsLastStatus = (uint8_t)telemetryLastStatus();
      g_state.tsPostCount  = telemetryPostCount();
      g_state.bufCount     = bufferCount();
      if (changed) g_state.dirty = true;
    }
#endif
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
#endif // NETWORK_ALGAR

int16_t loraInit() {
  // Cria o Module usando a MESMA instância SPI (HSPI) do display.
  // Precisa ser chamado DEPOIS de screenInit().
  radioModule = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY,
                           screenGetSPI());
  radioPtr = new SX1262(radioModule);

  // Inicializa o rádio sob a trava do bus, com os outros CS desselecionados.
  SpiBusGuard busGuard;
  digitalWrite(BOARD_TFT_CS,    HIGH);
  digitalWrite(BOARD_SDCARD_CS, HIGH);

#ifdef LORA_RAW_TEST
  // MODO DE TESTE: LoRa cru nos mesmos parâmetros do receptor Heltec.
  int16_t state = radio.begin(LORATEST_FREQ, LORATEST_BW, LORATEST_SF,
                              LORATEST_CR, LORATEST_SYNC, LORATEST_TXPOWER,
                              LORATEST_PREAMBLE, LORA_TCXO_V);
#else
  // Frequência/SF/BW/sync são reconfigurados pelo LoRaWANNode; o que importa
  // aqui é a tensão do TCXO (último parâmetro).
  int16_t state = radio.begin(915.0, 125.0, 9, 7, RADIOLIB_SX126X_SYNC_WORD_PRIVATE,
                              10, 8, LORA_TCXO_V);
#endif
  Serial.printf("[LoRaWAN] radio.begin TCXO %.1f V: %d\n", LORA_TCXO_V, state);
  return state;
}

void loraSleep() {
  if (radioPtr == nullptr) return;   // rádio não inicializou: nada a fazer
  SpiBusGuard busGuard;
  digitalWrite(BOARD_TFT_CS,    HIGH);
  digitalWrite(BOARD_SDCARD_CS, HIGH);
  radio.sleep();
}

void loraTask(void* pvParameters) {
  (void)pvParameters;

#ifdef TEST_LORA_RANGE
  // ===== MODO RANGE TEST BIDIRECIONAL =====
  // T-Deck transmite PING, troca para RX e espera o ACK do Heltec. O ACK traz
  // o RSSI/SNR de IDA (medido pelo Heltec); o RSSI/SNR de VOLTA é medido aqui.
  // Mostra tudo na tela para teste de alcance a pé, sem TTN nem internet.
  bufferInit();   // aloca o buffer circular na PSRAM
#ifdef RANGE_TELEMETRY
  // Opcional: conecta no WiFi. Se falhar, o range test continua e as
  // medições vão para o buffer até a internet voltar.
  telemetryBegin();
#endif

  uint32_t seq = 0;
  for (;;) {
    seq++;
    char ping[24];
    rangeMakePing(ping, sizeof(ping), seq);

    // Cadência de medição desta iteração: mais rápida online, mais lenta
    // offline. Calculada no topo para também derivar o limiar de "SEM ACK".
#ifdef RANGE_TELEMETRY
    uint32_t waitMs = telemetryWifiUp() ? CFG_MEAS_INTERVAL_ONLINE_MS
                                        : CFG_MEAS_INTERVAL_OFFLINE_MS;
#else
    uint32_t waitMs = CFG_MEAS_INTERVAL_ONLINE_MS;
#endif
    // A tela mostra "SEM ACK" quando o último ACK passa deste limiar. Usamos
    // ~2,25x a cadência: cobre um ping perdido com folga, sem acusar perda só
    // porque offline o loop é mais lento (16s > 10s fixos de antes).
    uint32_t staleMs = waitMs * 2 + waitMs / 4;

    bool  gotAck   = false;
    int   rssiFwd  = 0;      // IDA (vem no ACK)
    float snrFwd   = 0.0f;
    int   rssiRev  = 0;      // VOLTA (medido aqui no ACK)
    float snrRev   = 0.0f;
    int16_t rxSt   = 0;      // motivo da (não) recepção, para diagnóstico

    {
      SpiBusGuard busGuard;
      digitalWrite(BOARD_TFT_CS,    HIGH);
      digitalWrite(BOARD_SDCARD_CS, HIGH);

      int16_t txSt = radio.transmit(ping);          // 1) transmite o PING
      if (txSt == RADIOLIB_ERR_NONE) {
        String resp;
        rxSt = radio.receive(resp, CFG_ACK_TIMEOUT_MS);  // 2) ACK
        if (rxSt == RADIOLIB_ERR_NONE) {
          uint32_t ackSeq = 0;
          if (rangeParseAck(resp.c_str(), &ackSeq, &rssiFwd, &snrFwd) &&
              ackSeq == seq) {
            gotAck  = true;
            rssiRev = (int)lround(radio.getRSSI());
            snrRev  = radio.getSNR();
          }
        }
      }
    }

    // Diagnóstico do motivo quando NÃO houve ACK, para distinguir:
    //   TIMEOUT     -> silêncio (nada chegou: alcance/obstrução)
    //   CRC_MISMATCH-> chegou corrompido (INTERFERÊNCIA de RF, ex.: no carro)
    //   outro       -> seq trocado / ruído
    if (!gotAck) {
      const char* why = (rxSt == RADIOLIB_ERR_RX_TIMEOUT)   ? "timeout(silencio)"
                      : (rxSt == RADIOLIB_ERR_CRC_MISMATCH) ? "CRC(interferencia)"
                                                            : "outro";
      Serial.printf("[RANGE] seq=%lu SEM ACK (%s, rx=%d)\n",
                    (unsigned long)seq, why, rxSt);
    }

    // Lê estado de GPS/waypoint e publica a medição para a UI.
    bool     fix; double lat, lon; time_t epoch;
    uint32_t acks; bool wpPending; uint8_t wpLabel; uint32_t wpCount;
    {
      AppStateGuard guard;
      g_state.rtSeq    = seq;
      g_state.rtGotAck = gotAck;
      if (gotAck) {
        g_state.rtAcks++;
        g_state.rtRssiFwd = rssiFwd; g_state.rtSnrFwd = snrFwd;
        g_state.rtRssiRev = rssiRev; g_state.rtSnrRev = snrRev;
        g_state.rtLastAckMs = millis();
      }
      g_state.phase = gotAck ? LoRaWANPhase::JOINED : LoRaWANPhase::WAITING;
      g_state.rtStaleMs = staleMs;   // limiar de "SEM ACK" conforme a cadência
      g_state.dirty = true;

      fix   = g_state.gpsFix;  lat = g_state.latitude; lon = g_state.longitude;
      epoch = g_state.gpsEpoch; acks = g_state.rtAcks;
      wpPending = g_state.wpPending; wpLabel = g_state.wpLastLabel;
      wpCount = g_state.wpCount;
      g_state.wpPending = false;   // consome a marca pendente (vai no buffer)
    }

    Serial.printf("[RANGE] seq=%lu ack=%d IDA %d/%.1f VOLTA %d/%.1f%s\n",
                  (unsigned long)seq, gotAck ? 1 : 0, rssiFwd, snrFwd,
                  rssiRev, snrRev, wpPending ? "  [MARCA]" : "");

    // Bufferiza a medição SÓ se houver ACK + FIX de posição + hora GPS válida.
    // O GPS trava a HORA antes do fix de posição 3D; sem fix, lat/lon seria
    // (0,0) ("Null Island") e poluiria o mapa. Então exigimos fix de verdade.
    // Bufferiza COM OU SEM ACK (o que importa agora é o mapa de cobertura):
    // pontos sem ACK vão com gotAck=0 e a web os pinta como "sem sinal".
    if (fix && epoch > 0) {
      Measurement m;
      m.ts = epoch; m.rssiFwd = rssiFwd; m.snrFwd = snrFwd;
      m.rssiRev = rssiRev; m.snrRev = snrRev;
      m.seq = seq; m.acks = acks;
      m.wpLabel = wpPending ? (int16_t)wpLabel : (int16_t)-1;
      m.gotAck = gotAck;
      m.lat = lat; m.lon = lon;
      bufferPush(m);
    } else {
      // Sem fix/hora de GPS não dá para posicionar no mapa: não bufferiza.
      Serial.printf("[RANGE] nao bufferizado (sem %s) -> aguardando GPS\n",
                    !fix ? "fix de posicao" : "hora GPS");
    }

#ifdef RANGE_TELEMETRY
    // Mantém o WiFi vivo: se caiu, tenta reconectar ativamente (periódico).
    telemetryEnsureWifi();

    // Descarrega o buffer em bulk quando online e a janela permitir. Mesmo
    // caminho serve para o escoamento online (a cada 16s) e para esvaziar o
    // acúmulo offline quando a internet volta.
    if (telemetryWifiUp() && telemetryCanFlush() && bufferCount() > 0) {
      static Measurement batch[CFG_BULK_MAX_POINTS];
      uint32_t n = bufferPeek(batch, CFG_BULK_MAX_POINTS);
      uint32_t sent = telemetryBulkFlush(batch, n);
      if (sent > 0) bufferPopFront(sent);   // só remove o que foi gravado
    }

    // Status para a UI (inclui tamanho do buffer).
    {
      AppStateGuard guard;
      g_state.tsEnabled    = true;
      g_state.wifiUp       = telemetryWifiUp();
      g_state.tsLastStatus = (uint8_t)telemetryLastStatus();
      g_state.tsPostCount  = telemetryPostCount();
      g_state.bufCount     = bufferCount();
      g_state.dirty        = true;
    }
#endif

    // Aguarda até a próxima medição (cadência calculada no topo do loop).
    vTaskDelay(pdMS_TO_TICKS(waitMs));
  }
#endif

#ifdef TEST_LORA_TX
  // ===== MODO DE TESTE PONTO-A-PONTO =====
  // Transmite um "ping" periódico em LoRa cru para o receptor Heltec validar
  // o rádio do T-Deck. NÃO faz LoRaWAN. Reutiliza a UI para mostrar o status.
  uint32_t pingCount = 0;
  for (;;) {
    pingCount++;
    char msg[32];
    snprintf(msg, sizeof(msg), "T-DECK PING %lu", (unsigned long)pingCount);

    int16_t txState;
    {
      SpiBusGuard busGuard;
      digitalWrite(BOARD_TFT_CS,    HIGH);
      digitalWrite(BOARD_SDCARD_CS, HIGH);
      txState = radio.transmit(msg);
      // Volta a config de TX (transmit deixa o rádio em standby).
    }

    Serial.printf("[TEST-TX] enviado \"%s\" (cod %d)\n", msg, txState);

    // Mostra na tela via estado compartilhado (reusa campos existentes).
    {
      AppStateGuard guard;
      g_state.phase         = (txState == RADIOLIB_ERR_NONE)
                              ? LoRaWANPhase::SCANNING : LoRaWANPhase::RADIO_ERROR;
      g_state.lastRadioCode = txState;
      g_state.joinAttempts  = pingCount;
      g_state.dirty         = true;
    }

    // Transmite a cada ~3s. Não-bloqueante (cede CPU para UI/GPS).
    vTaskDelay(pdMS_TO_TICKS(3000));
  }
#endif

  // Obs.: a checagem de rádio ausente é feita no main.cpp via loraInit();
  // se o rádio não subiu, esta Task nem chega a ser criada.
  // NET_SUBBAND (secrets.h): 1..8 = sub-banda fixa; 0 = scanner que
  // alterna FSB2<->FSB1 (começando pela 2, padrão TTN Brasil).
  static_assert(NET_SUBBAND >= 0 && NET_SUBBAND <= 8,
                "sub-banda LoRaWAN deve estar entre 0 e 8");
  const bool fixedSubBand = (NET_SUBBAND != 0);
  uint8_t  subBand  = fixedSubBand ? NET_SUBBAND : 2;

#ifdef NETWORK_ALGAR
  // Credenciais ainda zeradas: não adianta tentar join (e gastaria cota).
  if (devEUI == 0) {
    Serial.println("[LoRaWAN] ALGAR_TDECK_DEV_EUI nao preenchido em secrets.h");
    publishPhase(LoRaWANPhase::RADIO_ERROR, subBand, -1, 0);
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
  }
#endif
  uint32_t attempts = 0;

  for (;;) {
    attempts++;
    publishPhase(LoRaWANPhase::SCANNING, subBand, 0, attempts);
    Serial.printf("[LoRaWAN] Join na FSB %u (tentativa %u)\n", subBand, attempts);

    // (Re)cria o nó SÓ quando a sub-banda muda. beginOTAA() zera o DevNonce
    // da RadioLib 6.6; recriar a cada tentativa repetia sempre DevNonce=0, e
    // redes LoRaWAN 1.0.4 (Everynet) descartam join request com DevNonce já
    // usado (anti-replay). Mantendo o nó, cada tentativa usa DevNonce+1.
    static uint8_t builtSubBand = 0;
    if (node == nullptr || builtSubBand != subBand) {
      rebuildNode(subBand);
      node->beginOTAA(joinEUI, devEUI, nwkKey, appKey);
      lwNoncesRestore(*node, devEUI);   // retoma o DevNonce de antes do reinício
      builtSubBand = subBand;
    }

    // activateOTAA é bloqueante (janelas RX) e usa o barramento SPI, que é
    // compartilhado com o display. Travamos o bus durante a transação para
    // a UI Task não corromper os dados do rádio (e vice-versa).
    int16_t joinState;
    {
      SpiBusGuard busGuard;
      digitalWrite(BOARD_TFT_CS,    HIGH);  // desseleciona display
      digitalWrite(BOARD_SDCARD_CS, HIGH);  // desseleciona SD
      joinState = node->activateOTAA();
    }
    lwNoncesSave(*node, devEUI);        // grava o DevNonce já consumido

    if (joinState == RADIOLIB_LORAWAN_NEW_SESSION ||
        joinState == RADIOLIB_LORAWAN_SESSION_RESTORED) {
      Serial.println("[LoRaWAN] Conectado na rede " NET_NAME "!");
      publishPhase(LoRaWANPhase::JOINED, subBand, joinState, attempts);

#ifdef NETWORK_ALGAR
      mapperLoop();   // uplinks de mapeamento; não retorna
#endif
      // Sucesso (TTN): a Task dorme indefinidamente de forma cooperativa.
      for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
      }
    }

    // Falhou: mostra e, se não houver sub-banda fixa, rotaciona.
    Serial.printf("[LoRaWAN] Sem join na FSB %u (cod %d)\n", subBand, joinState);
    if (!fixedSubBand) subBand = (subBand == 2) ? 1 : 2;
    publishPhase(LoRaWANPhase::WAITING, subBand, joinState, attempts);

    // Janela de espera de 20s NÃO-BLOQUEANTE: cede a CPU para as outras
    // Tasks (UI/GPS) durante toda a espera.
    vTaskDelay(pdMS_TO_TICKS(SCAN_INTERVAL_MS));
  }
}
