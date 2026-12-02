#include "heltec_display.h"
#include "heltec_board.h"
#include "heltec_config.h"
#include <Wire.h>
#include <string.h>

#define OLED_W 128
#define OLED_H 64

Adafruit_SSD1306 display(OLED_W, OLED_H, &Wire, HELTEC_OLED_RST);

static bool     panelOn        = true;
static uint32_t lastActivityMs = 0;

bool displayInit() {
  // Liga o trilho Vext (ativo em LOW) para alimentar o OLED.
  pinMode(HELTEC_VEXT, OUTPUT);
  digitalWrite(HELTEC_VEXT, LOW);
  delay(50);
  // Pulso de reset do OLED.
  pinMode(HELTEC_OLED_RST, OUTPUT);
  digitalWrite(HELTEC_OLED_RST, LOW);
  delay(20);
  digitalWrite(HELTEC_OLED_RST, HIGH);
  delay(20);

  Wire.begin(HELTEC_OLED_SDA, HELTEC_OLED_SCL);
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) return false;
  display.setRotation(HCFG_DISPLAY_ROTATION);   // retrato para o case em pé
  panelOn = true;
  lastActivityMs = millis();
  return true;
}

void displayPrintCentered(const char* line, int16_t y) {
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(line, 0, y, &x1, &y1, &w, &h);
  int16_t x = ((int16_t)display.width() - (int16_t)w) / 2;
  if (x < 0) x = 0;
  display.setCursor(x, y);
  display.print(line);
}

void displayPrintRight(int16_t y, const char* txt) {
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(txt, 0, y, &x1, &y1, &w, &h);
  display.setCursor(display.width() - w, y);
  display.print(txt);
}

// Quebra a mensagem por espaços (uma palavra por linha) e centraliza cada
// linha: em retrato (64px) "SCREEN OFF" não cabe numa linha só.
void displayFlash(const char* msg, uint16_t ms) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  // Fonte pela MAIOR palavra: se não couber em fonte 2 (~12px/char), usa 1.
  char tmp[32];
  strncpy(tmp, msg, sizeof(tmp) - 1);
  tmp[sizeof(tmp) - 1] = '\0';

  int nLines = 1, maxWord = 0, cur = 0;
  for (char* p = tmp; ; p++) {
    if (*p == ' ' || *p == '\0') {
      if (cur > maxWord) maxWord = cur;
      cur = 0;
      if (*p == ' ') nLines++;
      if (*p == '\0') break;
    } else cur++;
  }
  uint8_t sz = (maxWord * 12 <= (int)display.width()) ? 2 : 1;
  display.setTextSize(sz);
  const int16_t lineH = (sz == 2) ? 18 : 10;

  int16_t y = ((int16_t)display.height() - nLines * lineH) / 2;
  if (y < 0) y = 0;

  strncpy(tmp, msg, sizeof(tmp) - 1);   // strtok consome; recarrega
  tmp[sizeof(tmp) - 1] = '\0';
  char* tok = strtok(tmp, " ");
  while (tok) {
    displayPrintCentered(tok, y);
    y += lineH;
    tok = strtok(nullptr, " ");
  }

  display.display();
  delay(ms);
  display.setTextSize(1);
}

void displayPanel(bool on) {
  display.ssd1306_command(on ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF);
  panelOn = on;
  if (on) lastActivityMs = millis();
}

bool displayIsOn() { return panelOn; }

void displayTouch() { lastActivityMs = millis(); }

bool displayIdleExpired() {
  return panelOn && HCFG_DISPLAY_TIMEOUT_MS > 0 &&
         (millis() - lastActivityMs > HCFG_DISPLAY_TIMEOUT_MS);
}
