/* huaxia-screen-test - Huaxia 2.16" 480x480 CO5300 AMOLED screen test.
 *
 * A standalone bring-up test: light the panel, cycle four test screens,
 * and report touch points. Verify the screen first, then port Pocket Tank.
 *
 * Hardware (H0216F002AMT003A V1 p.6, FUNCTION column):
 *   Panel  : Huaxia 2.16" 480x480 LTPS-AMOLED, CO5300, QSPI, RGB565
 *   QSPI   : D0=SDI(FPC16)->GPIO4, D1=DCX(FPC17)->GPIO5,
 *            D2=D(0)(FPC20)->GPIO6, D3=D(1)(FPC19)->GPIO7,
 *            SCLK=WRX SCL(FPC18)->GPIO38, CS=CSX(FPC15)->GPIO12,
 *            RST=RESET(FPC14, active low)->GPIO39, TE unused
 *   Touch  : CST9220, I2C 0x5A, INT(FPC2)->GPIO10, RST(FPC3)->GPIO11,
 *            SDA(FPC4)->GPIO1, SCL(FPC5)->GPIO2
 *   Power  : IOVCC 3.3V, VCI 3.3V, VBAT 3.7-4.5V (NOT 5V, NOT 3.3V),
 *            VCI_EN 3.3V, MTP PWR floating, MIPI lines unused
 *   MCU    : ESP32-S3 N16R8 (16MB Flash + 8MB octal PSRAM), DevKitC board
 *
 * Panel driver: the CO5300 takes the SH8601 init sequence (Waveshare
 * esp32_s3_touch_amoled_2_16 BSP, as used by pocket-tank's square build),
 * driven by the vendored espressif/esp_lcd_sh8601 component.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_sh8601.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "font_ascii.h"
#include "font_zh16.h"

static const char *TAG = "hx-test";

/* ---- pins (see header comment) ---- */
#define PIN_LCD_SCLK  38
#define PIN_LCD_D0    4    /* FPC 16 SDI  */
#define PIN_LCD_D1    5    /* FPC 17 DCX  */
#define PIN_LCD_D2    6    /* FPC 20 D(0) */
#define PIN_LCD_D3    7    /* FPC 19 D(1) */
#define PIN_LCD_CS    12   /* FPC 15 CSX  */
#define PIN_LCD_RST   39   /* FPC 14 RESET, active low */
#define PIN_TP_INT    10   /* FPC 2  */
#define PIN_TP_RST    11   /* FPC 3  */
#define PIN_TP_SDA    1    /* FPC 4  */
#define PIN_TP_SCL    2    /* FPC 5 */

#define PANEL_W 480
#define PANEL_H 480
#define MADCTL  0xA0       /* square's way up (Waveshare BSP) */
#define LCD_HOST SPI2_HOST
#define STRIPE_ROWS 32
#define STRIPE_BYTES (PANEL_W * STRIPE_ROWS * 2)

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static uint16_t *s_fb;              /* 480x480x2 in PSRAM */
static uint16_t *s_stripe;          /* one DMA stripe */

/* ---- CO5300 init, from Waveshare's BSP (esp32_s3_touch_amoled_2_16),
 * as used by pocket-tank's square (2.16, 480x480) build ---- */
static const sh8601_lcd_init_cmd_t s_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 120},
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0x00}, 1, 0},   /* dark till the first frame is in */
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4, 0},
    {0x36, (uint8_t[]){MADCTL}, 1, 0},
    {0x29, (uint8_t[]){0x00}, 0, 20},
};

/* a DCS command over the QSPI link, framed as the sh8601 driver frames its
 * own: <write opcode 0x02><cmd><00> in a 32-bit word */
static void dcs(uint8_t cmd, const uint8_t *param, size_t n) {
    if (s_io) esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (cmd << 8), param, n);
}

static bool panel_init(void) {
    const spi_bus_config_t spi = SH8601_PANEL_BUS_QSPI_CONFIG(
        PIN_LCD_SCLK, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3, STRIPE_BYTES);
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &spi, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t io_cfg = SH8601_PANEL_IO_QSPI_CONFIG(PIN_LCD_CS, NULL, NULL);
    io_cfg.pclk_hz = 80 * 1000 * 1000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &s_io));
    const sh8601_vendor_config_t vendor = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
        .flags.use_qspi_interface = 1,
    };
    const esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = (void *)&vendor,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(s_io, &pcfg, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, 0, 0));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    return true;
}

/* ---- framebuffer drawing (RGB565) ---- */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void fb_fill(uint16_t c) {
    for (int i = 0; i < PANEL_W * PANEL_H; i++) s_fb[i] = c;
}

static void fb_px(int x, int y, uint16_t c) {
    if (x < 0 || x >= PANEL_W || y < 0 || y >= PANEL_H) return;
    s_fb[y * PANEL_W + x] = c;
}

static void fb_rect(int x, int y, int w, int h, uint16_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > PANEL_W) w = PANEL_W - x;
    if (y + h > PANEL_H) h = PANEL_H - y;
    for (int r = 0; r < h; r++)
        for (int k = 0; k < w; k++) s_fb[(y + r) * PANEL_W + x + k] = c;
}

static void fb_circle(int cx, int cy, int r, uint16_t c) {
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++)
            if (x * x + y * y <= r * r) fb_px(cx + x, cy + y, c);
}

static void fb_ring(int cx, int cy, int r0, int r1, uint16_t c) {
    for (int y = -r1; y <= r1; y++)
        for (int x = -r1; x <= r1; x++) {
            int d = x * x + y * y;
            if (d >= r0 * r0 && d <= r1 * r1) fb_px(cx + x, cy + y, c);
        }
}

static uint32_t utf8_decode(const char **pp) {
    const unsigned char *s = (const unsigned char *)*pp;
    uint32_t cp;
    int n;
    if (s[0] < 0x80) { cp = s[0]; n = 1; }
    else if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) { cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); n = 2; }
    else if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) { cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); n = 3; }
    else if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) { cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); n = 4; }
    else { cp = 0xFFFD; n = 1; }
    *pp += n;
    return cp;
}

/* ASCII 5x7 at scale: 6*scale per char, 7*scale tall */
static int text_w_ascii(const char *s, int scale) {
    int w = 0;
    for (const char *p = s; *p; p++) w += 6 * scale;
    return w ? w - scale : 0;
}

static void draw_ascii(int x, int y, int scale, uint16_t c, const char *s) {
    for (const char *p = s; *p; p++) {
        const uint8_t *g = ascii_glyph(*p);
        if (g)
            for (int r = 0; r < 7; r++)
                for (int k = 0; k < 5; k++)
                    if (g[r] & (0x10 >> k))
                        fb_rect(x + k * scale, y + r * scale, scale, scale, c);
        x += 6 * scale;
    }
}

/* Chinese 16x16 at scale: 16*scale per char, 16*scale tall */
static int text_w_zh(const char *s, int scale) {
    int w = 0;
    for (const char *p = s; *p;) {
        (void)utf8_decode(&p);
        w += 16 * scale;
    }
    return w ? w - scale : 0;
}

static void draw_zh(int x, int y, int scale, uint16_t c, const char *s) {
    for (const char *p = s; *p;) {
        uint32_t cp = utf8_decode(&p);
        const uint16_t *g = zh16_glyph(cp);
        if (g)
            for (int r = 0; r < 16; r++)
                for (int k = 0; k < 16; k++)
                    if (g[r] & (0x8000u >> k))
                        fb_rect(x + k * scale, y + r * scale, scale, scale, c);
        x += 16 * scale;
    }
}

static void fb_flush(void) {
    for (int y0 = 0; y0 < PANEL_H; y0 += STRIPE_ROWS) {
        int n = PANEL_H - y0 < STRIPE_ROWS ? PANEL_H - y0 : STRIPE_ROWS;
        memcpy(s_stripe, s_fb + y0 * PANEL_W, (size_t)PANEL_W * n * 2);
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, y0, PANEL_W, y0 + n, s_stripe));
    }
}

/* ---- test screens ---- */
static void hsv2rgb(float h, uint8_t *r, uint8_t *g, uint8_t *b) {
    /* h in [0,360), s=v=1 */
    float c = 1.0f, x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    float rf = 0, gf = 0, bf = 0;
    if (h < 60) { rf = c; gf = x; }
    else if (h < 120) { rf = x; gf = c; }
    else if (h < 180) { gf = c; bf = x; }
    else if (h < 240) { gf = x; bf = c; }
    else if (h < 300) { rf = x; bf = c; }
    else { rf = c; bf = x; }
    *r = (uint8_t)(rf * 255); *g = (uint8_t)(gf * 255); *b = (uint8_t)(bf * 255);
}

static const char *s_names[] = { "COLOR BARS", "RGB CYCLE", "GRAYSCALE", "RAINBOW + HELLO" };
static const uint16_t s_rgb_colors[] = { 0xF800, 0x07E0, 0x001F }; /* red, green, blue */
static const char *s_rgb_names[] = { "RED", "GREEN", "BLUE" };
static int s_rgb_idx;

static void render_screen(int idx) {
    switch (idx) {
    case 0: { /* red / green / blue / white vertical bars */
        const uint16_t bars[4] = { rgb565(255, 0, 0), rgb565(0, 255, 0), rgb565(0, 0, 255), rgb565(255, 255, 255) };
        for (int i = 0; i < 4; i++) fb_rect(i * 120, 0, 120, PANEL_H, bars[i]);
        break;
    }
    case 1: /* solid red / green / blue, rotating each visit */
        fb_fill(s_rgb_colors[s_rgb_idx]);
        break;
    case 2: { /* horizontal black -> white gradient */
        for (int x = 0; x < PANEL_W; x++) {
            uint8_t v = (uint8_t)(x * 255 / (PANEL_W - 1));
            uint16_t c = rgb565(v, v, v);
            for (int y = 0; y < PANEL_H; y++) s_fb[y * PANEL_W + x] = c;
        }
        break;
    }
    case 3: { /* rainbow gradient + HELLO 480 + Chinese */
        for (int x = 0; x < PANEL_W; x++) {
            uint8_t r, g, b;
            hsv2rgb(x * 360.0f / PANEL_W, &r, &g, &b);
            uint16_t c = rgb565(r, g, b);
            for (int y = 0; y < PANEL_H; y++) s_fb[y * PANEL_W + x] = c;
        }
        const char *hello = "HELLO 480";
        int hw = text_w_ascii(hello, 6);
        draw_ascii((PANEL_W - hw) / 2, 190, 6, rgb565(255, 255, 255), hello);
        const char *zh = "你好华夏屏测试";
        int zw = text_w_zh(zh, 2);
        draw_zh((PANEL_W - zw) / 2, 260, 2, rgb565(255, 255, 255), zh);
        break;
    }
    default:
        fb_fill(0);
        break;
    }
}

/* ---- touch: CST9220 (same family/protocol as the CST9217 in pocket-tank).
 * Read command D0 00, ten bytes back, then ack D0 00 AB. Byte 6 = AB marks
 * a real report, byte 5 the finger count, first finger 06 in its low nibble:
 * x = b1:b3.hi, y = b2:b3.lo, 12 bits each, panel px. Square mirror = 5
 * (swap axes, then mirror x), as fitted on the Waveshare 2.16 square. */
#define TP_ADDR 0x5A
static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_tp;
static bool s_tp_ok;

static bool touch_init(void) {
    gpio_config_t rst = { .pin_bit_mask = 1ULL << PIN_TP_RST, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&rst);
    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_config_t int_cfg = { .pin_bit_mask = 1ULL << PIN_TP_INT, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_DISABLE };
    gpio_config(&int_cfg);

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_TP_SDA,
        .scl_io_num = PIN_TP_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &s_i2c) != ESP_OK) {
        ESP_LOGW(TAG, "touch: I2C bus failed");
        return false;
    }
    if (i2c_master_probe(s_i2c, TP_ADDR, 50) != ESP_OK) {
        ESP_LOGW(TAG, "touch: CST9220 NOT FOUND at 0x5A (check wiring/power) - continuing without touch");
        return false;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TP_ADDR,
        .scl_speed_hz = 400000,
        .flags.disable_ack_check = 1,   /* it NACKs a read now and then while it scans */
    };
    if (i2c_master_bus_add_device(s_i2c, &dev_cfg, &s_tp) != ESP_OK) return false;
    ESP_LOGI(TAG, "touch: CST9220 found at 0x5A");
    return true;
}

/* one poll: true while a finger is down, coordinates in panel px */
static bool touch_read(uint16_t *x, uint16_t *y) {
    static const uint8_t cmd[2] = { 0xD0, 0x00 }, ack[3] = { 0xD0, 0x00, 0xAB };
    static uint16_t lx, ly;
    uint8_t d[10] = { 0 };
    if (i2c_master_transmit_receive(s_tp, cmd, 2, d, sizeof d, 20) != ESP_OK) return false;
    i2c_master_transmit(s_tp, ack, 3, 20);
    bool finger = d[6] == 0xAB && (d[5] & 0x7F) && (d[0] & 0x0F) == 0x06;
    if (!finger) return false;
    int rx = (d[1] << 4) | (d[3] >> 4), ry = (d[2] << 4) | (d[3] & 0x0F);
    if (rx > PANEL_W - 1) rx = PANEL_W - 1;
    if (ry > PANEL_H - 1) ry = PANEL_H - 1;
    /* square mirror 5: swap axes, then mirror x */
    { int tmp = rx; rx = ry; ry = tmp; }
    lx = (uint16_t)(PANEL_W - 1 - rx);
    ly = (uint16_t)ry;
    *x = lx; *y = ly;
    return true;
}

void app_main(void) {
    ESP_LOGI(TAG, "huaxia-screen-test: Huaxia 2.16\" CO5300 480x480 AMOLED bring-up");
    ESP_LOGI(TAG, "QSPI: CS=%d SCLK=%d D0=%d(SDI) D1=%d(DCX) D2=%d(D0) D3=%d(D1) RST=%d (80MHz, RGB565)",
             PIN_LCD_CS, PIN_LCD_SCLK, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3, PIN_LCD_RST);
    ESP_LOGI(TAG, "touch: CST9220 I2C 0x5A, INT=%d RST=%d SDA=%d SCL=%d",
             PIN_TP_INT, PIN_TP_RST, PIN_TP_SDA, PIN_TP_SCL);

    s_fb = heap_caps_malloc((size_t)PANEL_W * PANEL_H * 2, MALLOC_CAP_SPIRAM);
    if (!s_fb) {
        ESP_LOGE(TAG, "no PSRAM for the framebuffer - halt");
        return;
    }
    s_stripe = heap_caps_malloc(STRIPE_BYTES, MALLOC_CAP_DMA);
    if (!s_stripe) {
        ESP_LOGE(TAG, "no DMA RAM for the stripe buffer - halt");
        return;
    }

    if (!panel_init()) {
        ESP_LOGE(TAG, "panel init failed - halt");
        return;
    }
    s_tp_ok = touch_init();

    /* first frame, then light the panel (init leaves brightness at 0) */
    render_screen(0);
    fb_flush();
    uint8_t bright = 0xFF;
    dcs(0x51, &bright, 1);
    ESP_LOGI(TAG, "panel up: 480x480 CO5300, brightness 0xFF, touch %s",
             s_tp_ok ? "CST9220 found" : "not found (display only)");

    int screen = 0;
    bool was_down = false;
    uint16_t last_x = 0, last_y = 0;
    for (;;) {
        render_screen(screen);
        fb_flush();
        if (screen == 1) {
            ESP_LOGI(TAG, "screen %d: %s (%s)", screen, s_names[screen], s_rgb_names[s_rgb_idx]);
            s_rgb_idx = (s_rgb_idx + 1) % 3;
        } else {
            ESP_LOGI(TAG, "screen %d: %s", screen, s_names[screen]);
        }

        /* 2 s on this screen, polling touch every 20 ms */
        for (int t = 0; t < 100; t++) {
            vTaskDelay(pdMS_TO_TICKS(20));
            if (!s_tp_ok) continue;
            uint16_t x, y;
            bool down = touch_read(&x, &y);
            if (down) {
                int dx = (int)x - (int)last_x, dy = (int)y - (int)last_y;
                if (!was_down || dx * dx + dy * dy > 64) {
                    ESP_LOGI(TAG, "touch: x=%d y=%d", x, y);
                    render_screen(screen);
                    fb_circle(x, y, 12, rgb565(255, 255, 255));
                    fb_ring(x, y, 12, 15, rgb565(0, 0, 0));
                    fb_flush();
                    last_x = x; last_y = y;
                }
                was_down = true;
            } else if (was_down) {
                ESP_LOGI(TAG, "touch: released");
                render_screen(screen);   /* erase the circle */
                fb_flush();
                was_down = false;
            }
        }
        screen = (screen + 1) % 4;
    }
}
