#pragma once
//
// config.h
// --------
// Parâmetros CONFIGURÁVEIS do firmware do T-Deck, agrupados num só lugar.
// Ajuste aqui sem precisar caçar valores espalhados pelo código.
//
// (Pinos de hardware ficam em board.h / gps_task.h / lorawan_task.h, pois são
//  fixos da placa; aqui ficam só os parâmetros de comportamento.)
//

// ============================================================
// RELÓGIO (exibição na tela)
// ============================================================
// Fuso horário para MOSTRAR o relógio do GPS na tela, em horas relativas
// ao UTC. Brasília = -3. (Os dados enviados ao ThingSpeak continuam em UTC;
// isto afeta só o relógio exibido.)
#define CFG_TZ_OFFSET_HOURS            -3

// ============================================================
// RANGE TEST — cadência de medição e envio
// ============================================================

// Intervalo entre medições (PING->ACK) quando HÁ internet (ms).
#define CFG_MEAS_INTERVAL_ONLINE_MS    4000UL

// Intervalo entre medições quando SEM internet (ms). Maior = economiza
// buffer e bateria durante trechos offline.
#define CFG_MEAS_INTERVAL_OFFLINE_MS   16000UL

// Timeout de espera do ACK depois de transmitir o PING (ms).
// 0 = deixa a RadioLib calcular pelo SF (padrão). Aumente se, de longe, o
// ACK chegar tarde e aparecer "SEM ACK" indevidamente.
#define CFG_ACK_TIMEOUT_MS             0

// ============================================================
// PROTEÇÃO DE BATERIA (descarga profunda)
// ============================================================
// O T-Deck tem um interruptor FÍSICO que corta a energia; mas se ele ficar
// ligado com a bateria no limite (ex.: esquecido no transporte), a célula
// Li-Ion pode descarregar demais. Esta proteção faz o firmware dormir sozinho.
//
// Abaixo de CFG_VBAT_SLEEP_V (Volts), por CFG_VBAT_LOW_COUNT leituras seguidas
// (cada ~5s) e NÃO carregando, o T-Deck desliga o rádio e o trilho de energia
// dos periféricos e entra em deep sleep. A contagem evita dormir num pico de
// queda durante um TX.
//
// NÃO configuramos fonte de wake: só o CICLO DA CHAVE FÍSICA (OFF->ON) religa.
// Assim um toque acidental (ex.: na bolinha) durante o transporte NÃO acorda o
// aparelho — coerente com proteger a bateria de verdade.
//
// Ao religar a chave, o boot relê a bateria: se ainda estiver abaixo de
// CFG_VBAT_WAKE_V (histerese, maior que a de dormir), avisa "CARREGUE" e volta
// a dormir. Como o T-Deck não detecta o USB diretamente, é a própria subida da
// tensão ao carregar que permite religar.
//
// Observação de design: a TELA APAGADA (tecla B) é uso discreto, NÃO dispara
// sono. O único gatilho é a bateria crítica.
//
// 0 em CFG_VBAT_SLEEP_V desativa a proteção.
#define CFG_VBAT_SLEEP_V               3.20f   // dorme abaixo disto
#define CFG_VBAT_WAKE_V                3.40f   // só religa acima disto (histerese)
#define CFG_VBAT_LOW_COUNT             3       // leituras seguidas p/ confirmar

// ============================================================
// TELEMETRIA / ThingSpeak
// ============================================================

// Intervalo entre descargas (flush) do buffer para o ThingSpeak quando
// online (ms). O plano gratuito exige >= 15s entre updates/bulks.
#define CFG_FLUSH_INTERVAL_MS          16000UL

// Máximo de pontos por bulk-update. Free do ThingSpeak aceita até 960.
// Deixamos uma folga de segurança.
#define CFG_BULK_MAX_POINTS            900

// Tempo para tentar conectar ao WiFi no início (ms).
#define CFG_WIFI_CONNECT_TIMEOUT_MS    15000UL

// Intervalo entre tentativas de RECONEXÃO ativa quando o WiFi cai (ms).
// Sem isto, após perder o WiFi uma vez (ex.: hotspot sumiu), o ESP não
// voltava a conectar sozinho ao reaparecer.
#define CFG_WIFI_RETRY_MS              10000UL

// ============================================================
// BUFFER DE MEDIÇÕES (PSRAM, circular)
// ============================================================

// Capacidade do buffer circular (nº de medições). Cada medição ocupa
// ~48 bytes, então 10000 ~= 480 KB na PSRAM (que tem 8 MB). Ao encher,
// as medições MAIS ANTIGAS são descartadas.
#define CFG_BUFFER_CAPACITY            10000

// ============================================================
// MAPEAMENTO DE COBERTURA LoRaWAN (env t-deck-algar)
// ============================================================
// Depois do join, o T-Deck manda uplinks com a posição do GPS. O portal da
// operadora registra cada uplink recebido com RSSI/SNR por gateway; cruzando
// com a posição do payload, sai o mapa. Uplink que não aparece no portal =
// ponto sem cobertura (o contador do payload mostra as lacunas).
//
// Cadência (cada uplink consome cota do plano):
//   - COM GPS: envia se passou CFG_MAP_MIN_INTERVAL_MS E andou pelo menos
//     CFG_MAP_MIN_DIST_M desde o último envio; parado, só a cada
//     CFG_MAP_IDLE_INTERVAL_MS. Carro a 50 km/h -> 1 uplink a cada 30 s.
//   - SEM GPS: só um "sinal de vida" a cada CFG_MAP_NOFIX_INTERVAL_MS (valida
//     o enlace na bancada sem gastar cota).
#define CFG_MAP_MIN_INTERVAL_MS        30000UL
#define CFG_MAP_MIN_DIST_M             100.0
#define CFG_MAP_IDLE_INTERVAL_MS       (5UL * 60UL * 1000UL)
#define CFG_MAP_NOFIX_INTERVAL_MS      (10UL * 60UL * 1000UL)

// Filtro de movimento: a regra "andou CFG_MAP_MIN_DIST_M" só vale com fix de
// qualidade (HDOP até CFG_MAP_MAX_HDOP) E velocidade do GPS de pelo menos
// CFG_MAP_MIN_SPEED_KMH. Parado (ou GPS ruim), só o envio de
// CFG_MAP_IDLE_INTERVAL_MS. Sem isto, a oscilação do GPS parado (dezenas de m
// dentro de casa) disparava uplinks a cada 1-2 min.
#define CFG_MAP_MAX_HDOP               2.5f
#define CFG_MAP_MIN_SPEED_KMH          3.0f

// Posição mais velha que isto (ms) conta como "sem GPS".
#define CFG_MAP_GPS_MAX_AGE_MS         5000UL

// Datarate FIXO dos uplinks de mapeamento, com ADR desligado: o ADR atrapalha
// num aparelho em movimento, e uma taxa fixa deixa os pontos comparáveis.
// AU915: DR0 = SF12 (maior alcance, ~1.5 s no ar), DR2 = SF10, DR5 = SF7.
#define CFG_MAP_DR                     0

// Porta LoRaWAN dos uplinks de mapeamento.
#define CFG_MAP_FPORT                  2

// LinkCheck: a cada N uplinks COM GPS (o 1º incluído), o T-Deck pede à rede
// "como você me ouviu?". A resposta (um DOWNLINK) traz a margem em dB acima
// do limite de demodulação no melhor gateway e quantos gateways ouviram; o
// T-Deck mede ainda o RSSI/SNR da própria resposta. Aparece na tela e vai ao
// ThingSpeak. Cada resposta gasta 1 downlink da cota (bem menor que a de
// uplinks). 0 desliga. Com 5 e 1 uplink a cada 30 s: ~24 downlinks/hora.
#define CFG_MAP_LINKCHECK_EVERY        5

// Pede LinkCheck também nos sinais de vida SEM GPS (a cada
// CFG_MAP_NOFIX_INTERVAL_MS). Não entra no mapa (sem posição), mas a tela
// mostra o sinal da Algar onde o T-Deck estiver: útil como instrumento para
// escolher onde instalar os nós. Custa 1 downlink por sinal de vida. 0 desliga.
#define CFG_MAP_LINKCHECK_NOFIX        1

// Folga das janelas de recepção (ms) da RadioLib 7 (LoRaWANNode::scanGuard,
// padrão 10). A janela abre scanGuard/2 antes do previsto e dura o mínimo
// para captar o preâmbulo + scanGuard. Com 10 ms o T-Deck perdia a maioria
// dos join accepts (o portal mostrava join_response para tentativas que
// falharam aqui). Maior = mais tolerância de tempo, um pouco mais de consumo.
#define CFG_LW_SCAN_GUARD_MS           40

// env t-deck-algar-wifi: máximo de pontos por bulk ao ThingSpeak. Menor que o
// do range test (o mapa gera ~1 ponto a cada 30 s) para economizar RAM.
#define CFG_MAP_BULK_MAX_POINTS        120

// ============================================================
// Observações
// ============================================================
// - Só medições COM horário de GPS válido entram no buffer (precisam de
//   timestamp absoluto para o bulk-update). Sem fix, a medição ainda conta
//   em seq/acks, mas não é enviada ao mapa.
// - Range test, telemetria e buffer só valem nos modos TEST_LORA_RANGE;
//   o mapeamento LoRaWAN só no env t-deck-algar (NETWORK_ALGAR).
