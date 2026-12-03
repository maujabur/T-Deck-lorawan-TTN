#pragma once
//
// secrets.example.h  (TEMPLATE — versionado no git)
// --------------------------------------------------
// Copie este arquivo para "secrets.h" (na MESMA pasta) e preencha com os
// seus valores reais. O "secrets.h" está no .gitignore e NUNCA deve ser
// commitado — ele guarda credenciais de WiFi e chaves de API.
//
//   cp src/common/secrets.example.h src/common/secrets.h
//
// Depois edite src/common/secrets.h com os valores reais.
//

// ---- WiFi (hotspot do celular, sem captive portal) ----
#define WIFI_SSID        "SEU_SSID_AQUI"
#define WIFI_PASSWORD    "SUA_SENHA_AQUI"
// Opcional: segunda rede (ex.: casa + hotspot). Sem conexão, o T-Deck alterna
// entre as duas a cada CFG_WIFI_RETRY_MS.
// #define WIFI_SSID_2      "OUTRO_SSID"
// #define WIFI_PASSWORD_2  "OUTRA_SENHA"

// ---- ThingSpeak ----
// Write API Key do seu canal (Channel -> API Keys -> Write API Key).
#define THINGSPEAK_WRITE_KEY   "SUA_WRITE_API_KEY_AQUI"
#define THINGSPEAK_CHANNEL_ID  0

// Opcional: canal PRÓPRIO para o mapa LoRaWAN (env t-deck-algar-wifi), para
// não misturar com o range test. Sem estas linhas, o mapa vai para o canal
// acima, com as linhas marcadas por field8 = 1.
// #define THINGSPEAK_MAP_WRITE_KEY   "SUA_WRITE_API_KEY_DO_CANAL_DO_MAPA"
// #define THINGSPEAK_MAP_CHANNEL_ID  0

// ---- LoRaWAN (OTAA) ----
// Credenciais do dispositivo na rede (TTN, Algar/Everynet, ...).
// Formato: DevEUI/JoinEUI como uint64, AppKey como 16 bytes (MSB first).
// Cada rede/dispositivo tem as suas; NAO reutilize chaves entre redes.
#define LORAWAN_JOIN_EUI  0x0000000000000000ULL
#define LORAWAN_DEV_EUI   0x0000000000000000ULL
#define LORAWAN_APP_KEY   { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
                            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }

// Sub-banda AU915 (1..8). 0 = scanner: alterna FSB2<->FSB1 ate dar join.
// Para a rede da operadora, use a sub-banda informada por ela.
#define LORAWAN_SUBBAND   0

// ---- LoRaWAN: rede Algar (Everynet) ----
// Usadas pelos environments *-algar (flag NETWORK_ALGAR). Cada dispositivo
// tem o seu DevEUI/AppKey, cadastrados na plataforma da Algar.
// Os valores zerados abaixo fazem o firmware parar com aviso no serial.
#define ALGAR_LORAWAN_SUBBAND   0   // 1..8 conforme a Algar; 0 = scanner FSB2<->FSB1

// Cada dispositivo usa o JoinEUI, DevEUI e AppKey EXATAMENTE como cadastrados no portal.
#define ALGAR_TDECK_JOIN_EUI    0x0000000000000000ULL
#define ALGAR_TDECK_DEV_EUI     0x0000000000000000ULL
#define ALGAR_TDECK_APP_KEY     { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }

#define ALGAR_HELTEC_JOIN_EUI   0x0000000000000000ULL
#define ALGAR_HELTEC_DEV_EUI    0x0000000000000000ULL
#define ALGAR_HELTEC_APP_KEY    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, \
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }
