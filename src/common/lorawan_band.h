#pragma once
//
// lorawan_band.h
// --------------
// Plano AU915 da RadioLib 7.8.1 com o LDRO (Low Data Rate Optimize) ligado
// em DR0 (SF12/125 kHz) e DR1 (SF11/125 kHz).
//
// Por quê: na tabela AU915 da 7.8.1 esses DRs estão com ldrOptimize = false.
// O SX1262 liga o LDRO sozinho nessas taxas (o certo), mas a RadioLib calcula
// o tempo no ar pela tabela e espera o fim da transmissão com só 10 ms de
// folga: em alguns tamanhos de quadro o pacote dura símbolos a mais que o
// calculado e o uplink falha com -5 (RADIOLIB_ERR_TX_TIMEOUT).
//
// Corrigido no upstream em "[LoRaWAN] Enable LDRO for AU915 DR0/1 (#1911)",
// que só entrou na RadioLib 8.0.0. REMOVER este arquivo ao migrar para 8.x
// (e usar &AU915 direto).
//
#include <RadioLib.h>

static inline const LoRaWANBand_t* au915Band() {
  static LoRaWANBand_t band = AU915;      // cópia (o original é const)
  static bool patched = false;
  if (!patched) {
    band.dataRates[0].pc.lora.ldrOptimize = true;   // DR0: SF12/125
    band.dataRates[1].pc.lora.ldrOptimize = true;   // DR1: SF11/125
    patched = true;
  }
  return &band;
}
