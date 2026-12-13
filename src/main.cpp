// SD card diagnostics for Waveshare ESP32-S3-GEEK.
//
// The stock USBArmyKnife build reports "no SD card" on this board even though the
// official Waveshare example reads the same slot. This sketch isolates the cause:
// it replays SD.begin() at several SPI clock rates with the sdspi driver log turned
// up to DEBUG, so the serial output shows exactly where the handshake stops
// (no response from card / card init failed / mount failed).
//
// Results are printed to USB CDC and mirrored on the 1.14" panel. Pressing BOOT
// re-runs the probe, so the card can be re-seated without a power cycle.

#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <esp_log.h>
#include <LovyanGFX.hpp>

// ---------------------------------------------------------------- panel
class LGFX_Panel : public lgfx::LGFX_Device
{
    lgfx::Panel_ST7789 _panel_instance;
    lgfx::Bus_SPI _bus_instance;
    lgfx::Light_PWM _light_instance;

public:
    LGFX_Panel(void)
    {
        {
            auto cfg = _bus_instance.config();
            cfg.spi_mode = 0;
            cfg.freq_write = 27000000;
            cfg.freq_read = 16000000;
            cfg.pin_sclk = DISPLAY_SCLK;
            cfg.pin_mosi = DISPLAY_MOSI;
            cfg.pin_miso = DISPLAY_MISO;
            cfg.pin_dc = DISPLAY_DC;
            cfg.spi_host = SPI3_HOST;
            cfg.spi_3wire = true;
            cfg.use_lock = false;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }
        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs = DISPLAY_CS;
            cfg.pin_rst = DISPLAY_RST;
            cfg.pin_busy = DISPLAY_BUSY;
            cfg.panel_width = DISPLAY_HEIGHT;
            cfg.panel_height = DISPLAY_WIDTH;
            cfg.offset_rotation = 1;
            cfg.readable = true;
            cfg.invert = true;
            cfg.rgb_order = false;
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            cfg.offset_x = 52;
            cfg.offset_y = 40;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits = 1;
            _panel_instance.config(cfg);
        }
        {
            auto cfg = _light_instance.config();
            cfg.pin_bl = DISPLAY_LEDA;
            cfg.invert = true;
            cfg.freq = 12000;
            cfg.pwm_channel = 7;
            _light_instance.config(cfg);
            _panel_instance.setLight(&_light_instance);
        }
        setPanel(&_panel_instance);
    }
};

static LGFX_Panel lcd;
static bool lcdReady = false;

// ---------------------------------------------------------------- screen buffer
static const int MAX_LINES = 15;
static String g_lines[MAX_LINES];
static int g_count = 0;

static void pushLine(const String &s)
{
    if (g_count < MAX_LINES)
    {
        g_lines[g_count++] = s;
    }
    else
    {
        for (int i = 1; i < MAX_LINES; i++) g_lines[i - 1] = g_lines[i];
        g_lines[MAX_LINES - 1] = s;
    }
}

static void redraw()
{
    if (!lcdReady) return;
    lcd.fillScreen(TFT_BLACK);
    lcd.setTextColor(TFT_CYAN, TFT_BLACK);
    lcd.setCursor(2, 2);
    lcd.println("SD DIAG / GEEK");
    lcd.drawFastHLine(0, 12, lcd.width(), TFT_DARKGREY);
    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    int y = 16;
    for (int i = 0; i < g_count; i++)
    {
        // Colour the verdict lines so a photo of the screen is enough to diagnose.
        if (g_lines[i].startsWith("RESULT:"))
            lcd.setTextColor(TFT_GREEN, TFT_BLACK);
        else if (g_lines[i].startsWith("  -> FAIL"))
            lcd.setTextColor(TFT_RED, TFT_BLACK);
        else if (g_lines[i].startsWith("  -> OK"))
            lcd.setTextColor(TFT_GREEN, TFT_BLACK);
        else
            lcd.setTextColor(TFT_WHITE, TFT_BLACK);
        lcd.setCursor(2, y);
        lcd.print(g_lines[i]);
        y += 8;
        if (y > 128) break;
    }
    lcd.setTextColor(TFT_ORANGE, TFT_BLACK);
    lcd.setCursor(2, 126);
    lcd.print("BOOT=RETRY");
}

static void say(const String &s)
{
    Serial.println(s);
    pushLine(s);
    redraw();
}

// ---------------------------------------------------------------- log routing
// ESP_LOG goes to UART0 by default; forward it to USB CDC so the host sees it.
static int logToSerial(const char *fmt, va_list args)
{
    char buf[256];
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    if (n > 0 && Serial)
        Serial.write(reinterpret_cast<const uint8_t *>(buf), n);
    return n;
}

// ---------------------------------------------------------------- probe
static const uint32_t FREQS[] = {400000, 1000000, 2000000, 4000000, 10000000, 20000000};
static const int FREQ_COUNT = sizeof(FREQS) / sizeof(FREQS[0]);

// freq == 0 means "call SD.begin() the way USBArmyKnife does", i.e. library default.
// vendorSeq reproduces USBArmyKnife exactly: no pinMode()/CS drive before the bus
// is initialised, only an INPUT_PULLUP on MISO. That difference is the hypothesis
// under test, so it must be selectable rather than always improved on.
static bool probeAt(const char *tag, uint32_t freq, bool vendorSeq)
{
    SD.end();
    SPI.end();
    delay(40);

    if (!vendorSeq)
    {
        pinMode(SD_CS_PIN, OUTPUT);
        digitalWrite(SD_CS_PIN, HIGH);
    }
    pinMode(SD_MISO_PIN, INPUT_PULLUP);
    SPI.begin(SD_SCLK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);
    delay(10);

    bool ok = (freq == 0)
                  ? SD.begin(SD_CS_PIN)
                  : SD.begin(SD_CS_PIN, SPI, freq, "/sd", 5, false);

    String line = String(tag) + (ok ? " OK" : " FAIL");
    if (ok)
    {
        uint8_t t = SD.cardType();
        const char *n = t == CARD_MMC ? "MMC" : t == CARD_SD ? "SDSC"
                        : t == CARD_SDHC ? "SDHC" : t == CARD_NONE ? "NONE" : "?";
        line += String(" ") + n + " " + String((unsigned long)(SD.cardSize() / (1024ULL * 1024ULL))) + "MB";
    }
    say(line);
    return ok;
}

static void listRoot()
{
    File root = SD.open("/");
    if (!root)
    {
        say("  root open failed");
        return;
    }
    int shown = 0;
    File f = root.openNextFile();
    while (f && shown < 3)
    {
        say(String("  ") + (f.isDirectory() ? "D " : "F ") + f.name() + " " + String((unsigned long)f.size()));
        f = root.openNextFile();
        shown++;
    }
    root.close();
}

static void runDiag()
{
    g_count = 0;
    say(String("--- run #") + String(millis() / 1000) + "s ---");

    pinMode(SD_CS_PIN, INPUT);
    pinMode(SD_MISO_PIN, INPUT);
    delay(2);
    say(String("idle CS=") + digitalRead(SD_CS_PIN) + " MISO=" + digitalRead(SD_MISO_PIN));

    // A: byte-for-byte the USBArmyKnife sequence, library default clock (4 MHz).
    bool vendorOk = probeAt("A mknife 4M", 0, true);
    // B: identical clock, but CS is driven high before the bus starts.
    bool csOk = probeAt("B cs-high 4M", 4000000, false);
    // C: clock sweep, CS driven high.
    for (int i = 0; i < FREQ_COUNT; i++)
    {
        char tag[24];
        snprintf(tag, sizeof(tag), "C %lukHz", (unsigned long)(FREQS[i] / 1000));
        probeAt(tag, FREQS[i], false);
    }

    if (vendorOk)
        say("RESULT: vendor seq works");
    else if (csOk)
        say("RESULT: fails only without CS high -> pin/CS init bug");
    else
        say("RESULT: 4MHz fails, see C rows");

    if (probeAt("D final 1M", 1000000, false))
        listRoot();
}

// ---------------------------------------------------------------- setup/loop
void setup()
{
    Serial.begin(115200);
    uint32_t t0 = millis();
    while (!Serial && millis() - t0 < 4000) delay(10);

    esp_log_set_vprintf(logToSerial);
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("sdspi", ESP_LOG_DEBUG);
    esp_log_level_set("sdmmc", ESP_LOG_DEBUG);
    esp_log_level_set("vfs", ESP_LOG_DEBUG);
    esp_log_level_set("SD", ESP_LOG_DEBUG);

    Serial.println();
    Serial.println(F("=== GEEK SD diagnostics ==="));

    lcd.init();
    lcd.setRotation(1);
    lcd.setBrightness(180);
    lcd.setTextSize(1);
    lcd.setFont(&fonts::Font0);  // lgfx_fonts.hpp does `using namespace fonts` globally
    lcdReady = true;

    pinMode(BTN_PIN, INPUT_PULLUP);

    runDiag();
}

void loop()
{
    // Re-run periodically so re-seating the card is picked up without a reboot,
    // and keep repeating so a late serial attach still sees the verdict.
    static uint32_t lastRun = millis();
    static bool lastBtn = true;

    bool btn = digitalRead(BTN_PIN);
    if (lastBtn && !btn)
    {
        delay(30);
        runDiag();
        lastRun = millis();
    }
    lastBtn = btn;

    if (millis() - lastRun > 20000)
    {
        runDiag();
        lastRun = millis();
    }

    delay(20);
}
