#pragma once
//
// lorawan_nonces.h
// ----------------
// Persiste o buffer de nonces do LoRaWAN (DevNonce/JoinNonce) na flash (NVS)
// entre reinícios. RadioLib 7.x.
//
// Por quê: a rede Everynet (LoRaWAN 1.0.4) descarta em silêncio join requests
// com DevNonce já usado. Sem persistência, cada reinício recomeçaria do 0 e
// perderia tentativas de join até passar do maior valor já visto pela rede.
//
// Formatos na NVS (namespace "lwnonce"):
//   "buf7" = buffer da RadioLib 7.x (RADIOLIB_LORAWAN_NONCES_BUF_SIZE bytes)
//   "buf"  = buffer LEGADO da RadioLib 6.6 (16 bytes, DevNonce no byte 8,
//            little-endian). Lido uma vez para migrar o contador.
//   "eui"  = DevEUI dono do buffer (troca de credenciais => descarta)
//
// Desgaste da flash: grava ~14 bytes só a cada TENTATIVA DE JOIN (não a cada
// uplink), e só se o conteúdo mudou.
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

#define LW_NONCES_NS        "lwnonce"
#define LW_NONCES_KEY_BUF7  "buf7"
#define LW_NONCES_KEY_LEG   "buf"
#define LW_NONCES_KEY_EUI   "eui"
#define LW_NONCES_LEG_SIZE  16    // RadioLib 6.6
#define LW_NONCES_LEG_DN    8     // offset do DevNonce no buffer da 6.6

static inline uint16_t lwReadLe16(const uint8_t* p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

// Coloca um DevNonce no buffer interno da RadioLib 7.x. getBufferNonces()
// devolve o buffer interno com o cabeçalho (versão, modo, plano, checksum
// das chaves) já preenchido e recalcula a assinatura a cada chamada.
static inline int16_t lwInjectDevNonce(LoRaWANNode& node, uint16_t devNonce) {
  uint8_t* internal = node.getBufferNonces();
  internal[RADIOLIB_LORAWAN_NONCES_DEV_NONCE]     = (uint8_t)(devNonce & 0xFF);
  internal[RADIOLIB_LORAWAN_NONCES_DEV_NONCE + 1] = (uint8_t)(devNonce >> 8);
  uint8_t copy[RADIOLIB_LORAWAN_NONCES_BUF_SIZE];
  memcpy(copy, node.getBufferNonces(), sizeof(copy));   // assinatura nova
  return node.setBufferNonces(copy);
}

// Restaura o DevNonce salvo, se for do MESMO DevEUI.
static inline void lwNoncesRestore(LoRaWANNode& node, uint64_t devEUI) {
  Preferences prefs;
  if (!prefs.begin(LW_NONCES_NS, true)) {          // namespace ainda não existe
    Serial.println("[LoRaWAN] DevNonce: nada salvo na flash (comeca do 0)");
    return;
  }
  uint64_t savedEUI = prefs.getULong64(LW_NONCES_KEY_EUI, 0);
  uint8_t buf7[RADIOLIB_LORAWAN_NONCES_BUF_SIZE];
  uint8_t leg[LW_NONCES_LEG_SIZE];
  size_t n7  = prefs.isKey(LW_NONCES_KEY_BUF7) ? prefs.getBytes(LW_NONCES_KEY_BUF7, buf7, sizeof(buf7)) : 0;
  size_t nLg = prefs.isKey(LW_NONCES_KEY_LEG)  ? prefs.getBytes(LW_NONCES_KEY_LEG, leg, sizeof(leg)) : 0;
  prefs.end();

  if (savedEUI != devEUI) {
    Serial.println("[LoRaWAN] DevNonce: salvo para outro DevEUI, ignorado");
    return;
  }
  if (n7 == sizeof(buf7)) {
    int16_t st = node.setBufferNonces(buf7);
    if (st == RADIOLIB_ERR_NONE) {
      Serial.printf("[LoRaWAN] DevNonce restaurado da flash: %u\n",
                    lwReadLe16(&buf7[RADIOLIB_LORAWAN_NONCES_DEV_NONCE]));
      return;
    }
    Serial.printf("[LoRaWAN] DevNonce salvo descartado (st=%d)\n", st);
  }
  if (nLg == sizeof(leg)) {
    // Migração 6.6 -> 7.x: só o contador interessa.
    uint16_t dn = lwReadLe16(&leg[LW_NONCES_LEG_DN]);
    int16_t st = lwInjectDevNonce(node, dn);
    Serial.printf("[LoRaWAN] DevNonce migrado do formato antigo: %u (st=%d)\n", dn, st);
    return;
  }
  Serial.println("[LoRaWAN] DevNonce: nada salvo na flash (comeca do 0)");
}

// Salva o buffer atual depois de cada tentativa de join. Só grava se mudou.
static inline void lwNoncesSave(LoRaWANNode& node, uint64_t devEUI) {
  const uint8_t* cur = node.getBufferNonces();
  Preferences prefs;
  if (!prefs.begin(LW_NONCES_NS, false)) return;
  uint8_t old[RADIOLIB_LORAWAN_NONCES_BUF_SIZE];
  size_t n = prefs.isKey(LW_NONCES_KEY_BUF7) ? prefs.getBytes(LW_NONCES_KEY_BUF7, old, sizeof(old)) : 0;
  bool same = (n == sizeof(old)) &&
              (memcmp(old, cur, sizeof(old)) == 0) &&
              (prefs.getULong64(LW_NONCES_KEY_EUI, 0) == devEUI);
  if (!same) {
    prefs.putULong64(LW_NONCES_KEY_EUI, devEUI);
    prefs.putBytes(LW_NONCES_KEY_BUF7, cur, RADIOLIB_LORAWAN_NONCES_BUF_SIZE);
  }
  prefs.end();
}
