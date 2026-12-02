#pragma once
//
// lorawan_nonces.h
// ----------------
// Persiste o DevNonce do LoRaWAN na flash (NVS) entre reinícios.
//
// Por quê: a RadioLib 6.6 mantém o DevNonce só na RAM e o zera a cada
// beginOTAA()/reinício. A rede Everynet (LoRaWAN 1.0.4) descarta em silêncio
// join requests com DevNonce já usado, e o dispositivo só vê -1116 até
// ultrapassar o maior valor já visto.
//
// Limitação da RadioLib 6.6: o buffer só é aceito de volta depois que este
// dispositivo fez ao menos UM join com sucesso (antes disso ele não tem
// cabeçalho válido e setBufferNonces() o descarta).
//
// Desgaste da flash: grava ~20 bytes só a cada TENTATIVA DE JOIN (não a cada
// uplink), e só se o conteúdo mudou. O NVS do ESP32 distribui as gravações
// pelas páginas da partição, então o desgaste é desprezível.
//
// Uso:  node->beginOTAA(...);  lwNoncesRestore(*node, devEUI);
//       node->activateOTAA();  lwNoncesSave(*node, devEUI);
//
// IMPORTANTE: quem inclui este header precisa incluir <Preferences.h> no
// .cpp antes (o LDF do PlatformIO só acha a biblioteca assim).
//
#include <Arduino.h>
#include <Preferences.h>
#include <RadioLib.h>
#include <string.h>

#define LW_NONCES_NS      "lwnonce"
#define LW_NONCES_KEY_BUF "buf"
#define LW_NONCES_KEY_EUI "eui"

// Restaura o DevNonce salvo, se for do MESMO DevEUI. (A RadioLib 6.6 não
// detecta troca de chaves, então guardamos o DevEUI junto e conferimos.)
static inline void lwNoncesRestore(LoRaWANNode& node, uint64_t devEUI) {
  Preferences prefs;
  if (!prefs.begin(LW_NONCES_NS, true)) return;   // namespace ainda não existe
  uint8_t buf[RADIOLIB_LORAWAN_NONCES_BUF_SIZE];
  uint64_t savedEUI = prefs.getULong64(LW_NONCES_KEY_EUI, 0);
  size_t n = prefs.getBytes(LW_NONCES_KEY_BUF, buf, sizeof(buf));
  prefs.end();

  if (n != sizeof(buf)) {
    Serial.println("[LoRaWAN] DevNonce: nada salvo na flash (comeca do 0)");
    return;
  }
  if (savedEUI != devEUI) {
    Serial.println("[LoRaWAN] DevNonce: salvo para outro DevEUI, ignorado");
    return;
  }
  int16_t st = node.setBufferNonces(buf);
  if (st == RADIOLIB_ERR_NONE) {
    // A RadioLib grava os campos do buffer em little-endian.
    uint16_t dn = buf[RADIOLIB_LORAWAN_NONCES_DEV_NONCE] |
                  ((uint16_t)buf[RADIOLIB_LORAWAN_NONCES_DEV_NONCE + 1] << 8);
    Serial.printf("[LoRaWAN] DevNonce restaurado da flash: %u\n", dn);
  } else {
    // Normal antes do primeiro join com sucesso deste dispositivo.
    Serial.printf("[LoRaWAN] DevNonce salvo descartado (st=%d), comeca do 0\n", st);
  }
}

// Salva o buffer atual depois de cada tentativa de join. Só grava se mudou.
static inline void lwNoncesSave(LoRaWANNode& node, uint64_t devEUI) {
  uint8_t* cur = node.getBufferNonces();
  Preferences prefs;
  if (!prefs.begin(LW_NONCES_NS, false)) return;
  uint8_t old[RADIOLIB_LORAWAN_NONCES_BUF_SIZE];
  size_t n = prefs.getBytes(LW_NONCES_KEY_BUF, old, sizeof(old));
  bool same = (n == sizeof(old)) &&
              (memcmp(old, cur, sizeof(old)) == 0) &&
              (prefs.getULong64(LW_NONCES_KEY_EUI, 0) == devEUI);
  if (!same) {
    prefs.putULong64(LW_NONCES_KEY_EUI, devEUI);
    prefs.putBytes(LW_NONCES_KEY_BUF, cur, RADIOLIB_LORAWAN_NONCES_BUF_SIZE);
  }
  prefs.end();
}
