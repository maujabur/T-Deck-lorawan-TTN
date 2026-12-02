#pragma once
//
// heltec_display.h
// ----------------
// OLED SSD1306 do Heltec V3: energia (Vext), init, flashes de feedback,
// liga/desliga do painel e auto-sleep por inatividade. Compartilhado pelos
// firmwares heltec-gw e heltec-algar; o DESENHO da tela de status fica em
// cada main.cpp (cada firmware mostra coisas diferentes).
//
#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// Instância única do OLED (o desenho de cada firmware usa direto).
extern Adafruit_SSD1306 display;

// Liga o Vext, reseta e inicializa o OLED na rotação de HCFG_DISPLAY_ROTATION.
// Retorna false se o SSD1306 não respondeu (o firmware segue sem tela).
bool displayInit();

// Texto centralizado horizontalmente na linha y.
void displayPrintCentered(const char* line, int16_t y);

// Texto alinhado à direita na linha y.
void displayPrintRight(int16_t y, const char* txt);

// Mensagem rápida de feedback (uma palavra por linha, centralizada). Bloqueia
// por 'ms'. Deixa o tamanho de texto em 1 ao terminar.
void displayFlash(const char* msg, uint16_t ms);

// Liga/desliga o PAINEL (comando ao controlador; não mexe no Vext, então o
// rádio segue funcionando). Ligar também conta como atividade.
void displayPanel(bool on);
bool displayIsOn();

// Marca atividade do usuário (reinicia a contagem do auto-sleep).
void displayTouch();

// true se o painel está ligado e passou HCFG_DISPLAY_TIMEOUT_MS sem atividade.
bool displayIdleExpired();
