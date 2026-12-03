#pragma once
//
// measurement_buffer.h
// --------------------
// Buffer circular de medições do range test, alocado na PSRAM (8 MB no
// T-Deck). Guarda cada medição com timestamp UTC (do GPS) para que, ao
// reconectar, possam ser enviadas em lote (bulk-update) ao ThingSpeak com
// o horário correto — reconstruindo a trilha no tempo certo.
//
// Circular: quando enche (CFG_BUFFER_CAPACITY), descarta a MAIS ANTIGA.
//
#include <Arduino.h>
#include <time.h>

// Uma medição do range test pronta para virar uma linha no ThingSpeak.
struct Measurement {
  time_t   ts;         // horário UTC (epoch) da medição, vindo do GPS
  int16_t  rssiFwd;    // field1
  float    snrFwd;     // field2
  int16_t  rssiRev;    // field3
  float    snrRev;     // field4
  uint32_t seq;        // field5
  uint32_t acks;       // field6
  int16_t  wpLabel;    // field7 (-1 = não é waypoint)
  bool     gotAck;     // teve ACK? Quando false, RSSI/SNR não têm significado
                       // e o envio OMITE field1..4 -> field1 vazio no canal
                       // vira o indicador de "sem sinal" para a web.
  double   lat;        // latitude
  double   lon;        // longitude

  // Tipo da linha:
  //   0 = range test (campos acima como descritos)
  //   1 = mapa LoRaWAN (env t-deck-algar-wifi): um uplink ENVIADO pela rede
  //       da operadora. seq = fCnt do uplink, acks = id da sessão (DevNonce do
  //       join), RSSI/SNR vazios (o aparelho não sabe se o uplink chegou;
  //       isso se cruza com o portal da operadora pelo horário + fCnt).
  uint8_t  kind = 0;

  // Só kind 1: resultado do LinkCheck pedido neste uplink.
  //   lcGw = -1 não pedido | 0 pedido e sem resposta | >0 gateways que ouviram
  int8_t   lcGw = -1;
  uint8_t  lcMargin = 0;    // margem (dB) no melhor gateway
  int16_t  dlRssi = 0;      // RSSI da resposta (downlink)
  float    dlSnr = 0.0f;    // SNR da resposta
};

// Inicializa o buffer na PSRAM. Retorna true se conseguiu alocar.
// Chame uma vez no setup() do modo range.
bool bufferInit();

// Adiciona uma medição. Se cheio, descarta a mais antiga (circular).
void bufferPush(const Measurement& m);

// Quantidade atual de medições no buffer.
uint32_t bufferCount();

// Capacidade total.
uint32_t bufferCapacity();

// Copia até maxOut medições MAIS ANTIGAS para out[], SEM removê-las ainda
// (peek). Retorna quantas copiou. Use antes de enviar um lote; só remova
// com bufferPopFront() após o envio bem-sucedido.
uint32_t bufferPeek(Measurement* out, uint32_t maxOut);

// Remove as 'n' medições mais antigas (após envio confirmado).
void bufferPopFront(uint32_t n);

// Esvazia o buffer.
void bufferClear();
