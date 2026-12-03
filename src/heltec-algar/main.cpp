//
// Heltec WiFi LoRa 32 V3 — nó LoRaWAN na rede Algar
// --------------------------------------------------
// Base do nó de monitoramento de energia / acionamento de relés. Por
// enquanto faz o JOIN OTAA (AU915, credenciais ALGAR_HELTEC_* do secrets.h)
// e mostra o estado no OLED e no serial.
//
// Energia (reaproveitada do heltec-gw: heltec_power + heltec_display):
//   - Botão PRG curto  -> liga/desliga o OLED.
//   - Botão PRG longo  -> deep sleep (rádio e OLED desligados). Outro clique
//                         acorda (a placa reinicia e refaz o join).
//   - Bateria abaixo de HCFG_VBAT_SLEEP_V -> deep sleep de proteção; só
//     religa acima de HCFG_VBAT_WAKE_V (histerese). Ver heltec_config.h.
//   - OLED apaga sozinho após HCFG_DISPLAY_TIMEOUT_MS sem uso do botão.
//
// O join roda no loop(), agendado por millis(), para o botão e a bateria
// continuarem respondendo entre as tentativas. Durante uma tentativa (~7 s,
// activateOTAA é bloqueante) o botão fica sem resposta.
//
// NÃO envia uplinks ainda: a cota do plano Algar é limitada; payload e
// periodicidade serão definidos com a arquitetura (ver TODO no loop()).
//
#include <Arduino.h>
#include <RadioLib.h>
#include <SPI.h>
#include <esp_sleep.h>
#include "heltec_board.h"     // pinagem do Heltec V3 (src/heltec-gw)
#include "heltec_config.h"    // energia, bateria, display
#include "heltec_power.h"     // botão, bateria, deep sleep
#include "heltec_display.h"   // OLED
#include "secrets.h"
#include <Preferences.h>      // antes do header abaixo (LDF do PlatformIO)
#include "lorawan_nonces.h"   // DevNonce persistente na flash (NVS)
#include "lorawan_band.h"       // AU915 com LDRO em DR0/DR1 (RadioLib 7.8.1)

#if !defined(ALGAR_HELTEC_DEV_EUI) || !defined(ALGAR_HELTEC_APP_KEY) || \
    !defined(ALGAR_HELTEC_JOIN_EUI) || !defined(ALGAR_LORAWAN_SUBBAND)
#error "secrets.h sem os campos ALGAR_* (veja secrets.example.h)"
#endif
static_assert(ALGAR_LORAWAN_SUBBAND >= 0 && ALGAR_LORAWAN_SUBBAND <= 8,
              "ALGAR_LORAWAN_SUBBAND deve estar entre 0 e 8");

static const uint32_t JOIN_RETRY_MS = 60000;   // espera entre tentativas de join
static const uint32_t BAT_PERIOD_MS = 5000;    // leitura de bateria / redesenho
static const RadioLibTime_t LW_SCAN_GUARD_MS = 40;  // folga das janelas RX

// ---- Uplink ----
// Cota do plano: até 4800 uplinks (período e escopo a confirmar com a Algar).
// 15 min = 96/dia, ~2900/mês.
static const uint32_t UPLINK_PERIOD_MS = 15UL * 60UL * 1000UL;
static const uint8_t  UPLINK_FPORT     = 1;
// Payload v1 (4 bytes, big-endian):
//   [0..1] tensão da bateria em mV (uint16)
//   [2..3] contador de uplinks desde o boot (uint16, recomeça no reinício)

static SX1262 radio = new Module(HELTEC_LORA_NSS, HELTEC_LORA_DIO1,
                                 HELTEC_LORA_RST, HELTEC_LORA_BUSY);
static LoRaWANNode* node = nullptr;

static const uint64_t joinEUI = ALGAR_HELTEC_JOIN_EUI;
static const uint64_t devEUI  = ALGAR_HELTEC_DEV_EUI;
static uint8_t appKey[] = ALGAR_HELTEC_APP_KEY;

// ---- Estado (para a tela e o agendador) ----
enum class NodeState : uint8_t { NO_CREDS, RADIO_ERROR, JOINING, WAITING, JOINED };
static NodeState state      = NodeState::JOINING;
static uint32_t  attempts   = 0;
static int16_t   lastCode   = 0;
static float     joinRssi   = 0.0f;
static float     joinSnr    = 0.0f;
static uint32_t  nextJoinMs = 0;
static float     battVolts  = 0.0f;
static uint8_t   subBand    = (ALGAR_LORAWAN_SUBBAND != 0) ? ALGAR_LORAWAN_SUBBAND : 2;
static uint16_t  upCount    = 0;      // uplinks enviados com sucesso
static int16_t   lastUpCode = 0;      // resultado do último uplink
static uint32_t  nextUpMs   = 0;
static const bool fixedSubBand = (ALGAR_LORAWAN_SUBBAND != 0);

static const char* stateText() {
  switch (state) {
    case NodeState::NO_CREDS:    return "SEM CHAVE";
    case NodeState::RADIO_ERROR: return "ERRO RADIO";
    case NodeState::JOINING:     return "Join...";
    case NodeState::WAITING:     return "Aguardando";
    case NodeState::JOINED:      return "CONECTADO";
  }
  return "";
}

// Tela de status em RETRATO (64x128, ~10 caracteres por linha).
static void drawScreen() {
  if (!displayIsOn()) return;
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  const int16_t W = display.width();
  const int16_t H = display.height();
  char buf[16];

  display.setCursor(0, 0);
  display.print("LoRaWAN");
  display.setCursor(0, 9);
  snprintf(buf, sizeof(buf), "Algar FSB%u", subBand);
  display.print(buf);
  display.drawFastHLine(0, 19, W, SSD1306_WHITE);

  display.setCursor(0, 23);
  display.print(stateText());

  display.setCursor(0, 35);
  display.print("Tent");
  snprintf(buf, sizeof(buf), "%lu", (unsigned long)attempts);
  displayPrintRight(35, buf);

  if (state == NodeState::JOINED) {
    // RSSI/SNR: do join accept ou do último downlink recebido.
    display.setCursor(0, 47);
    display.print("RSSI");
    snprintf(buf, sizeof(buf), "%.0f", joinRssi);
    displayPrintRight(47, buf);
    display.setCursor(0, 59);
    display.print("SNR");
    snprintf(buf, sizeof(buf), "%.1f", joinSnr);
    displayPrintRight(59, buf);

    display.setCursor(0, 71);
    display.print("Up");
    snprintf(buf, sizeof(buf), "%u", upCount);
    displayPrintRight(71, buf);
    if (lastUpCode < 0) {
      display.setCursor(0, 83);
      display.print("ErrUp");
      snprintf(buf, sizeof(buf), "%d", lastUpCode);
      displayPrintRight(83, buf);
    } else {
      uint32_t now = millis();
      uint32_t left = (int32_t)(nextUpMs - now) > 0 ? (nextUpMs - now) / 1000 : 0;
      display.setCursor(0, 83);
      display.print("Prox");
      snprintf(buf, sizeof(buf), "%lum%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
      displayPrintRight(83, buf);
    }
  } else if (lastCode != 0) {
    display.setCursor(0, 47);
    display.print("Cod");
    snprintf(buf, sizeof(buf), "%d", lastCode);
    displayPrintRight(47, buf);
    if (state == NodeState::WAITING) {
      uint32_t now = millis();
      uint32_t left = (int32_t)(nextJoinMs - now) > 0 ? (nextJoinMs - now) / 1000 : 0;
      display.setCursor(0, 59);
      display.print("Prox");
      snprintf(buf, sizeof(buf), "%lus", (unsigned long)left);
      displayPrintRight(59, buf);
    }
  }

  display.drawFastHLine(0, H - 12, W, SSD1306_WHITE);
  display.setCursor(0, H - 8);
  display.print("Bat");
  if (battVolts > 0.1f) snprintf(buf, sizeof(buf), "%.2fV", battVolts);
  else                  snprintf(buf, sizeof(buf), "--");
  displayPrintRight(H - 8, buf);
  display.display();
}

// Desliga rádio e OLED e entra em deep sleep. Não retorna (wake = reboot).
[[noreturn]] static void sleepNow(const char* msg1, const char* msg2 = nullptr) {
  display.ssd1306_command(SSD1306_DISPLAYON);   // feedback mesmo com tela apagada
  displayFlash(msg1, HCFG_FLASH_MS);
  if (msg2) displayFlash(msg2, HCFG_FLASH_MS);
  display.clearDisplay(); display.display();
  radio.sleep();
  powerDeepSleep();
  for (;;) {}   // powerDeepSleep() não retorna
}

static void readBattery() {
  battVolts = powerReadBattery();
}

// Uma tentativa de join (bloqueante, ~7 s). Agenda a próxima se falhar.
static void joinAttempt() {
  attempts++;
  state = NodeState::JOINING;
  drawScreen();
  Serial.printf("[Heltec-Algar] Join na FSB %u (tentativa %lu)\n",
                subBand, (unsigned long)attempts);

  // Na RadioLib 6.6 a sub-banda é fixada no construtor, então o nó só é
  // recriado quando ela muda. beginOTAA() zera o DevNonce: recriar a cada
  // tentativa repetiria DevNonce=0, que a rede descarta (anti-replay).
  static uint8_t builtSubBand = 0;
  if (node == nullptr || builtSubBand != subBand) {
    delete node;
    node = new LoRaWANNode(&radio, au915Band(), subBand);
    // Folga das janelas RX (padrão 10 ms): com 10 ms as placas perdiam a
    // maioria dos join accepts. Ver CFG_LW_SCAN_GUARD_MS no config.h do T-Deck.
    node->scanGuard = LW_SCAN_GUARD_MS;
    node->beginOTAA(joinEUI, devEUI, appKey, appKey);   // 1.0.x: nwkKey = appKey
    lwNoncesRestore(*node, devEUI);   // retoma o DevNonce de antes do reinício
    builtSubBand = subBand;
  }

  uint32_t t0 = millis();
  int16_t js = node->activateOTAA();
  uint32_t dt = millis() - t0;
  lwNoncesSave(*node, devEUI);        // grava o DevNonce já consumido
  lastCode = js;

  if (js == RADIOLIB_LORAWAN_NEW_SESSION ||
      js == RADIOLIB_LORAWAN_SESSION_RESTORED) {
    // O join accept foi o último pacote recebido: RSSI/SNR são do enlace.
    joinRssi = radio.getRSSI();
    joinSnr  = radio.getSNR();
    state = NodeState::JOINED;
    // RadioLib 7 aplica o limite de 400 ms no ar do AU915 a cada sessão; a
    // rede Everynet (LA915) não tem esse limite, e SF12 passa de 1 s no ar.
    node->setDwellTime(false);
    nextUpMs = millis();   // primeiro uplink logo após o join (valida o caminho)
    Serial.printf("[Heltec-Algar] Conectado na rede Algar! "
                  "RSSI=%.1f dBm SNR=%.1f dB (%u ms)\n",
                  joinRssi, joinSnr, (unsigned)dt);
  } else {
    // -1116 (RADIOLIB_ERR_NO_JOIN_ACCEPT): join request enviado, sem join accept.
    Serial.printf("[Heltec-Algar] Sem join (cod %d%s) em %u ms\n", js,
                  js == RADIOLIB_ERR_NO_JOIN_ACCEPT ? " = sem join accept" : "",
                  (unsigned)dt);
    if (!fixedSubBand) subBand = (subBand == 2) ? 1 : 2;
    state = NodeState::WAITING;
    nextJoinMs = millis() + JOIN_RETRY_MS;
  }
  drawScreen();
}

// Envia um uplink não-confirmado e escuta RX1/RX2 (bloqueante, ~6-7 s).
// Retorno 0 é o NORMAL: uplink enviado, sem downlink (RadioLib 7).
static void sendUplink() {
  uint16_t mv = (battVolts > 0.0f) ? (uint16_t)lroundf(battVolts * 1000.0f) : 0;
  uint16_t cnt = upCount + 1;
  uint8_t up[4] = { (uint8_t)(mv >> 8), (uint8_t)mv, (uint8_t)(cnt >> 8), (uint8_t)cnt };

  uint8_t down[64];
  size_t  downLen = 0;
  LoRaWANEvent_t evUp, evDown;
  int16_t st = node->sendReceive(up, sizeof(up), UPLINK_FPORT, down, &downLen,
                                 false, &evUp, &evDown);
  lastUpCode = st;
  nextUpMs = millis() + UPLINK_PERIOD_MS;

  // RadioLib 7: 0 = enviado sem downlink, > 0 = enviado e chegou downlink
  // (nº da janela), < 0 = erro no envio.
  if (st >= 0) {
    upCount = cnt;
    Serial.printf("[Heltec-Algar] Uplink #%u enviado: fCnt=%lu DR%u %.1f MHz, bat=%u mV\n",
                  upCount, (unsigned long)node->getFCntUp(), evUp.datarate, evUp.freq, mv);
    if (st > 0) {
      // Downlink recebido (ex.: comando, ou só MAC commands com downLen = 0).
      joinRssi = radio.getRSSI();
      joinSnr  = radio.getSNR();
      Serial.printf("[Heltec-Algar] Downlink: porta %u, %u bytes, RSSI=%.1f SNR=%.1f:",
                    evDown.fPort, (unsigned)downLen, joinRssi, joinSnr);
      for (size_t i = 0; i < downLen; i++) Serial.printf(" %02X", down[i]);
      Serial.println();
    }
  } else {
    Serial.printf("[Heltec-Algar] Uplink falhou (cod %d)\n", st);
  }
  drawScreen();
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n[Heltec-Algar] Iniciando");

  // 1) OLED (liga o Vext). Segue sem tela se não responder.
  if (!displayInit()) {
    Serial.println("[Heltec-Algar] OLED SSD1306 nao encontrado (0x3C)!");
  } else if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1) {
    displayFlash("WAKE", HCFG_FLASH_MS);
  }

  // 2) Botão + bateria. Se acordou com a bateria ainda fraca, volta a dormir
  //    (histerese) em vez de ligar só para desligar de novo.
  powerInit();
  readBattery();
  if (powerBatteryTooLowToWake(battVolts)) {
    Serial.printf("[PWR] Bateria fraca ao ligar (%.2f V) -> deep sleep.\n", battVolts);
    sleepNow("BATERIA FRACA", "CARREGUE");
  }

  // 3) Credenciais e rádio. Em caso de erro a placa NÃO trava: o loop segue
  //    atendendo o botão e a bateria, e a tela mostra o motivo.
  if (devEUI == 0) {
    Serial.println("[Heltec-Algar] ALGAR_HELTEC_DEV_EUI nao preenchido em secrets.h");
    state = NodeState::NO_CREDS;
  } else {
    SPI.begin(HELTEC_LORA_SCK, HELTEC_LORA_MISO, HELTEC_LORA_MOSI, HELTEC_LORA_NSS);
    // Frequência/SF/BW/sync são reconfigurados pelo LoRaWANNode; o que
    // importa aqui é a tensão do TCXO (último parâmetro).
    int16_t st = radio.begin(915.0, 125.0, 9, 7, RADIOLIB_SX126X_SYNC_WORD_PRIVATE,
                             10, 8, HELTEC_LORA_TCXO_V);
    Serial.printf("[Heltec-Algar] radio.begin TCXO %.1f V: %d\n", HELTEC_LORA_TCXO_V, st);
    if (st != RADIOLIB_ERR_NONE) {
      Serial.printf("[Heltec-Algar] radio.begin falhou: %d\n", st);
      lastCode = st;
      state = NodeState::RADIO_ERROR;
    } else {
      state = NodeState::WAITING;
      nextJoinMs = millis();   // primeira tentativa já no primeiro loop
    }
  }
  displayTouch();
  drawScreen();
}

void loop() {
  // ---- Botão PRG ----
  BtnEvent be = powerPollButton();
  if (be == BtnEvent::SHORT) {
    // Mesma sequência do heltec-gw: feedback e depois apaga / acende e redesenha.
    if (displayIsOn()) {
      displayFlash("SCREEN OFF", HCFG_FLASH_MS);
      displayPanel(false);
    } else {
      displayPanel(true);
      displayFlash("SCREEN ON", HCFG_FLASH_MS);
      displayTouch();
      drawScreen();
    }
    Serial.printf("[PWR] OLED %s\n", displayIsOn() ? "ligado" : "desligado");
  } else if (be == BtnEvent::LONG) {
    Serial.println("[PWR] Deep sleep pelo botao.");
    sleepNow("SLEEP");
  }

  // ---- Join (agendado) ----
  if (state == NodeState::WAITING && (int32_t)(millis() - nextJoinMs) >= 0) {
    joinAttempt();
  }
  // ---- Uplink periódico ----
  // TODO: trocar o payload pelos dados de energia; tratar downlink (relés).
  if (state == NodeState::JOINED && (int32_t)(millis() - nextUpMs) >= 0) {
    sendUplink();
  }

  // ---- Bateria + redesenho periódico ----
  static uint32_t lastBatMs = 0;
  if (millis() - lastBatMs > BAT_PERIOD_MS) {
    lastBatMs = millis();
    readBattery();
    Serial.printf("[BAT] %.2f V\n", battVolts);
    if (powerBatteryLowConfirmed(battVolts)) {
      Serial.printf("[PWR] Bateria fraca (%.2f V) -> deep sleep de protecao.\n", battVolts);
      sleepNow("BATERIA FRACA", "CARREGUE");
    }
    drawScreen();
  }

  // ---- Auto-sleep do OLED por inatividade ----
  if (displayIdleExpired()) {
    displayFlash("SCREEN OFF", HCFG_FLASH_MS);
    displayPanel(false);
    Serial.println("[PWR] OLED dormiu por inatividade (botao religa).");
  }

  delay(5);
}
