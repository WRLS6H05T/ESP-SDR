/* Cyber Deck Plus on-device mini UI (ESP32-S3, Core: ESP32 1.0).
 *
 * Standalone SDR display that needs no host browser:
 *   - ST7789 240x320 panel over SPI2 (landscape 320x240), SPI DMA strips
 *   - FFT of the receiver's raw burst capture, spectrum trace + waterfall
 *   - Controls: Core front keys, keyboard (2x AW9523), gamepad (2x TCA9555) on I2C
 * Radio access goes through sdr_local_api.h, shared with the serial protocol.
 * Large UI buffers live in PSRAM (see UI_MEM_CAPS); only small state is static. */
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "sdr_local_api.h"

/* ---- Board wiring --------------------------------------------------------- */
#define LCD_SPI_HOST       SPI2_HOST
#define LCD_GPIO_SCLK      11
#define LCD_GPIO_MOSI      13
#define LCD_GPIO_DC        12
#define LCD_GPIO_CS        45
#define LCD_GPIO_RST       10
#define LCD_GPIO_BL        14
#define LCD_PIXEL_HZ       40000000

#define I2C_GPIO_SCL       1
#define I2C_GPIO_SDA       2
#define I2C_SPEED_HZ       100000 /* conservative: long FPC to keyboard/gamepad */

/* Core: AW9523 @0x59 carries the buttons (P0), RGB LED (P1_0..2) and the
 * touch reset CTP_RESET (P1_3, released when high). */
#define AW_CORE_ADDR       0x59
/* Core: AW9523 @0x58 collects the peripheral interrupt lines. Its power-on
 * state drives all pins low, so it is set to inputs before touch is released. */
#define AW_AGG_ADDR        0x58
/* Keyboard halves: AW9523 @0x5A (left) and @0x5B (right) */
#define AW_KB_L_ADDR       0x5A
#define AW_KB_R_ADDR       0x5B
/* Gamepad halves: TCA9555 @0x22 (left) and @0x26 (right) */
#define TCA_GP_L_ADDR      0x22
#define TCA_GP_R_ADDR      0x26
/* Touch controller: FT6636 (FT6x36 family) at 0x38 */
#define TOUCH_ADDR         0x38

/* ---- Screen layout (320 x 240 landscape) --------------------------------- */
#define TOP_H              16
#define SPEC_Y             TOP_H
#define SPEC_H             96
#define HELP_H             16
#define STRIP_ROWS         8

/* ---- FFT and spectrum scaling -------------------------------------------- */
#define FFT_N              1024
#define UI_CAPTURE_N       (FFT_N * 8) /* 8192 raw IQ samples per frame */
#define UI_FLOOR_DB        (-100.0f)
#define UI_RANGE_DB        (80.0f) /* top of plot = -20 dBFS */

#define FRAME_MS           120
#define POLL_MS            30
#define RADIO_WAIT_MS      2000 /* max wait for the shared radio lock */

/* ---- Colours (RGB565) ----------------------------------------------------- */
#define COL_BG             0x1904 /* #182126 */
#define COL_GRID           0x29C8 /* #2a3a42 */
#define COL_TRACE          0x364C /* #37c964 */
#define COL_SPEC_FILL      0x1183 /* dark green under trace */
#define COL_TEXT           0xEF7E /* #e8eef0 */
#define COL_DIM            0x8CF4 /* #8f9ca2 */
#define COL_ORANGE         0xFD87 /* #ffb03c */
#define COL_HELP_BG        0x08C4 /* #0d1a20 */

/* ---- I2C ------------------------------------------------------------------ */
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_core, s_agg, s_kb_l, s_kb_r, s_gp_l, s_gp_r, s_touch;
static bool s_has_core, s_has_agg, s_has_kb_l, s_has_kb_r, s_has_gp_l, s_has_gp_r, s_has_touch;
static int s_bus_err; /* esp_err_t from i2c_new_master_bus, 0 = OK */

static bool i2c_add(uint8_t addr, i2c_master_dev_handle_t *dev) {
    if (!s_bus) return false;
    if (i2c_master_probe(s_bus, addr, 30) != ESP_OK) return false;
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    return i2c_master_bus_add_device(s_bus, &cfg, dev) == ESP_OK;
}

static bool i2c_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(dev, b, sizeof(b), 20) == ESP_OK;
}

/* Register read as two transactions (write pointer, then read), the sequence
 * the Attaky driver uses. The expanders answer reliably this way. */
static bool i2c_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *val) {
    if (i2c_master_transmit(dev, &reg, 1, 20) != ESP_OK) return false;
    return i2c_master_receive(dev, val, 1, 20) == ESP_OK;
}

static bool i2c_read_buf(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len) {
    return i2c_master_transmit_receive(dev, &reg, 1, buf, len, 20) == ESP_OK;
}

/* ---- Display (ST7789) ----------------------------------------------------- */
static esp_lcd_panel_handle_t s_panel;
/* Current layout: 320 x 240 landscape (0) or 240 x 320 portrait (90). */
static int ui_w = 320, ui_h = 240;
static int wf_y = 112, wf_max_h = 112, help_y = 224;
static bool ui_flip; /* true = 90 degree portrait; loaded from NVS before display_init */
static SemaphoreHandle_t s_lcd_done;
static uint16_t *s_strip; /* 320 * STRIP_ROWS, DMA capable */

static void layout_update(void) {
    ui_w = ui_flip ? 240 : 320;
    ui_h = ui_flip ? 320 : 240;
    wf_y = SPEC_Y + SPEC_H;
    help_y = ui_h - HELP_H;
    wf_max_h = help_y - wf_y;
}
static int kp_top_y(void);
static int kp_row_h(void);
static int kp_sep_x(int c);
static void render_menu(void);
void local_ui_calibrate(void);

static bool lcd_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx) {
    (void)io;
    (void)edata;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_lcd_done, &woken);
    return woken == pdTRUE;
}

static bool display_init(void) {
    s_lcd_done = xSemaphoreCreateBinary();
    s_strip = heap_caps_malloc(320 * STRIP_ROWS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_lcd_done || !s_strip) return false;

    spi_bus_config_t buscfg = {
        .mosi_io_num = LCD_GPIO_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = LCD_GPIO_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 320 * STRIP_ROWS * sizeof(uint16_t),
    };
    if (spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) return false;

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = LCD_GPIO_CS,
        .dc_gpio_num = LCD_GPIO_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PIXEL_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = lcd_trans_done,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_cfg, &io) != ESP_OK) return false;

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_GPIO_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_st7789(io, &panel_cfg, &s_panel) != ESP_OK) return false;

    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    if (ui_flip) {
        /* 90 degrees: panel in native portrait (240 x 320). */
        esp_lcd_panel_swap_xy(s_panel, false);
        esp_lcd_panel_mirror(s_panel, false, false);
    } else {
        esp_lcd_panel_swap_xy(s_panel, true);
        esp_lcd_panel_mirror(s_panel, false, true);
    }
    esp_lcd_panel_set_gap(s_panel, 0, 0);
    esp_lcd_panel_disp_on_off(s_panel, true);
    return true;
}

static void push_strip(int y0, int rows) {
    esp_lcd_panel_draw_bitmap(s_panel, 0, y0, ui_w, y0 + rows, s_strip);
    xSemaphoreTake(s_lcd_done, portMAX_DELAY);
}

/* ---- 5x7 font (ASCII 32..90, column major, bit 0 = top row) --------------- */
static const uint8_t font5x7[59][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, /*   */
    {0x00, 0x00, 0x5F, 0x00, 0x00}, /* ! */
    {0x00, 0x07, 0x00, 0x07, 0x00}, /* " */
    {0x14, 0x7F, 0x14, 0x7F, 0x14}, /* # */
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, /* $ */
    {0x23, 0x13, 0x08, 0x64, 0x62}, /* % */
    {0x36, 0x49, 0x55, 0x22, 0x50}, /* & */
    {0x00, 0x05, 0x03, 0x00, 0x00}, /* ' */
    {0x00, 0x1C, 0x22, 0x41, 0x00}, /* ( */
    {0x00, 0x41, 0x22, 0x1C, 0x00}, /* ) */
    {0x14, 0x08, 0x3E, 0x08, 0x14}, /* * */
    {0x08, 0x08, 0x3E, 0x08, 0x08}, /* + */
    {0x00, 0x50, 0x30, 0x00, 0x00}, /* , */
    {0x08, 0x08, 0x08, 0x08, 0x08}, /* - */
    {0x00, 0x60, 0x60, 0x00, 0x00}, /* . */
    {0x20, 0x10, 0x08, 0x04, 0x02}, /* / */
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
    {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
    {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
    {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
    {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
    {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
    {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
    {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
    {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 9 */
    {0x00, 0x36, 0x36, 0x00, 0x00}, /* : */
    {0x00, 0x56, 0x36, 0x00, 0x00}, /* ; */
    {0x08, 0x14, 0x22, 0x41, 0x00}, /* < */
    {0x14, 0x14, 0x14, 0x14, 0x14}, /* = */
    {0x00, 0x41, 0x22, 0x14, 0x08}, /* > */
    {0x02, 0x01, 0x51, 0x09, 0x06}, /* ? */
    {0x32, 0x49, 0x79, 0x41, 0x3E}, /* @ */
    {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* A */
    {0x7F, 0x49, 0x49, 0x49, 0x36}, /* B */
    {0x3E, 0x41, 0x41, 0x41, 0x22}, /* C */
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* D */
    {0x7F, 0x49, 0x49, 0x49, 0x41}, /* E */
    {0x7F, 0x09, 0x09, 0x09, 0x01}, /* F */
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* G */
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* H */
    {0x00, 0x41, 0x7F, 0x41, 0x00}, /* I */
    {0x20, 0x40, 0x41, 0x3F, 0x01}, /* J */
    {0x7F, 0x08, 0x14, 0x22, 0x41}, /* K */
    {0x7F, 0x40, 0x40, 0x40, 0x40}, /* L */
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* M */
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* N */
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* O */
    {0x7F, 0x09, 0x09, 0x09, 0x06}, /* P */
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* Q */
    {0x7F, 0x09, 0x19, 0x29, 0x46}, /* R */
    {0x46, 0x49, 0x49, 0x49, 0x31}, /* S */
    {0x01, 0x01, 0x7F, 0x01, 0x01}, /* T */
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* U */
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* V */
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* W */
    {0x63, 0x14, 0x08, 0x14, 0x63}, /* X */
    {0x07, 0x08, 0x70, 0x08, 0x07}, /* Y */
    {0x61, 0x51, 0x49, 0x45, 0x43}, /* Z */
};

/* Draw text into a strip buffer. strip_y is the first screen row in buf. */
static void draw_text(uint16_t *buf, int strip_y, int rows, int x, int y, const char *s, int scale, uint16_t color) {
    uint16_t pix = __builtin_bswap16(color);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c < 32 || c > 90) c = '?';
        const uint8_t *g = font5x7[c - 32];
        for (int col = 0; col < 5; col++) {
            uint8_t bits = g[col];
            for (int row = 0; row < 7; row++) {
                if (!(bits & (1u << row))) continue;
                for (int sy = 0; sy < scale; sy++) {
                    for (int sx = 0; sx < scale; sx++) {
                        int px = x + col * scale + sx;
                        int py = y + row * scale + sy;
                        if (px < 0 || px >= ui_w || py < strip_y || py >= strip_y + rows) continue;
                        buf[(py - strip_y) * ui_w + px] = pix;
                    }
                }
            }
        }
        x += 6 * scale;
    }
}

/* ---- UI state ------------------------------------------------------------- */
static const uint8_t rate_codes[3] = {0, 1, 6}; /* 80, 40, 16 MS/s */
static const unsigned rate_span[3] = {80, 40, 16};

static unsigned ui_freq = 2412;
static unsigned ui_rate_idx;
static bool ui_paused;
static bool ui_manual;
static unsigned ui_gain = 40;
static unsigned ui_gain_max = 90;
static volatile bool ui_dirty = true;

/* The UI keeps its large buffers in PSRAM (the 8 MB octal PSRAM of the Core's
 * N16R8 module). Internal SRAM is almost full with the ESP-SDR static data and
 * the RF ring banks, so these must not live in .bss. */
#define UI_MEM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
static void *ui_alloc(size_t size) {
    void *p = heap_caps_malloc(size, UI_MEM_CAPS);
    if (!p) p = heap_caps_malloc(size, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    return p;
}

static uint8_t *wf_hist;  /* wf_h rows x ui_w colour indices, row 0 = newest */
static int wf_h, wf_cap;
static uint16_t *wf_lut;  /* 256-entry waterfall colour table */
static float *col_db;     /* dBFS per display column, last good frame */

/* Frequency entry: digit keys type a frequency, Enter sets it.
 * ui_keypad draws an on-screen number pad; ui_editing is also set while the
 * keyboard types a frequency without the pad. */
static bool ui_editing;
static bool ui_keypad;
static int kp_row, kp_col; /* number pad cursor (D-pad / buttons can drive it) */
/* Extra settings menu (web page options) and its display options. */
static bool ui_menu;
static int menu_sel;
static bool ui_dc_fill, ui_avg, ui_maxhold;
/* Screen orientation: false = normal (0), true = turned 180 degrees.
 * Stored in NVS (namespace uical, key "flip"). The touch map flips too. */
#define MENU_ROWS          10
#define MENU_Y0            18
#define MENU_RH            22
#define MENU_AUDIO_ROW     5
#define MENU_VOL_ROW       6
#define MENU_ROT_ROW       7
#define MENU_CAL_ROW       8
#define MENU_CLOSE_ROW     9
static char ui_edit[6];
static int ui_edit_len;
static bool ui_shift; /* keyboard Shift key is held (left half R3C0) */

/* Touch state (FT6636). Raw coordinates are controller-native: the panel is
 * 240 x 320 portrait; the UI is 320 x 240 landscape. */
static bool touch_down, touch_scroll, touch_moved, touch_tap_tune;
static int touch_last_sx, touch_start_sx, touch_start_freq, touch_scroll_acc;
static int touch_last_tx, touch_last_ty, touch_last_sx, touch_last_sy;
static int touch_vel;      /* swipe speed while dragging, in 1/16 px per poll */
static int touch_mom;      /* flick scroll after release, in 1/16 px per poll */
static int touch_mom_frac; /* leftover fraction of the flick step */

/* Counters for the UIDBG diagnostic command. */
static uint32_t dbg_seen_core, dbg_seen_kbl, dbg_seen_kbr, dbg_seen_gpl, dbg_seen_gpr, dbg_seen_touch;
static int dbg_last_act;

/* Read the first touch point: TD_STATUS + P1_XH/XL/YH/YL at 0x02..0x06. */
static bool touch_read_raw(int *tx, int *ty, bool *down) {
    if (!s_has_touch || !s_touch) return false;
    uint8_t b[5];
    if (!i2c_read_buf(s_touch, 0x02, b, 5)) return false;
    unsigned n = b[0] & 0x0F;
    unsigned ev = b[1] >> 6;
    *tx = (int)(((unsigned)(b[1] & 0x0F) << 8) | b[2]);
    *ty = (int)(((unsigned)(b[3] & 0x0F) << 8) | b[4]);
    *down = (n >= 1 && n <= 2 && ev != 1 && ev != 3);
    return true;
}

/* Touch calibration. The FT6636 reports the panel's native portrait frame:
 * tx = short side (0..239), ty = long side (0..319). The UI turns that frame
 * into landscape: screen x comes from ty and screen y from tx. A 3-point
 * calibration (orange boxes at the top-left, top-right and bottom-right)
 * fits a full affine map from raw (tx, ty) to the panel's long axis P
 * (0..319) and short axis Q (0..239):
 *   P = (tx*ap + ty*bp + cp) / CAL_FP   (landscape screen x)
 *   Q = (tx*aq + ty*bq + cq) / CAL_FP   (landscape screen y)
 * That measures swap, direction, scale and offset. Stored in NVS (uical). */
#define CAL_FP 4096
#define CAL_BOX 48 /* calibration target size in screen pixels */
/* Defaults: P = ty, Q = tx (the Cyber Deck Plus orientation). */
static int cal_ap = 0, cal_bp = CAL_FP, cal_cp = 0;
static int cal_aq = CAL_FP, cal_bq = 0, cal_cq = 0;
static int cal_x_flip = 1, cal_y_flip = 0; /* for UIDBG display */
static bool ui_calibrating;
static int cal_step;             /* 0 = top-left, 1 = top-right, 2 = bottom-right */
static int cal_err;              /* 1 = last taps did not fit, retry */
static int cal_tx[3], cal_ty[3]; /* raw readings of the three taps */
#define CAL_NS "uical"

static int cal_eval(int tx, int ty, int a, int b, int c) {
    long long v = ((long long)tx * a + (long long)ty * b + c + CAL_FP / 2) / CAL_FP;
    if (v < -1000000) v = -1000000;
    if (v > 1000000) v = 1000000;
    return (int)v;
}

static void cal_load(void) {
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(CAL_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t ap, bp, cp, aq, bq, cq;
        if (nvs_get_i32(h, "ap", &ap) == ESP_OK && nvs_get_i32(h, "bp", &bp) == ESP_OK &&
            nvs_get_i32(h, "cp", &cp) == ESP_OK && nvs_get_i32(h, "aq", &aq) == ESP_OK &&
            nvs_get_i32(h, "bq", &bq) == ESP_OK && nvs_get_i32(h, "cq", &cq) == ESP_OK) {
            cal_ap = (int)ap;
            cal_bp = (int)bp;
            cal_cp = (int)cp;
            cal_aq = (int)aq;
            cal_bq = (int)bq;
            cal_cq = (int)cq;
        }
        if (nvs_get_u8(h, "orient", &v) == ESP_OK && (v & 0xF0) == 0xA0) {
            cal_x_flip = (v >> 1) & 1;
            cal_y_flip = v & 1;
        }
        uint8_t f = 0;
        if (nvs_get_u8(h, "flip", &f) == ESP_OK && f != 0) ui_flip = true;
        nvs_close(h);
    }
    /* No stored 3-point calibration (new flash, merged image or store
     * install): use the defaults above, which work on the Cyber Deck Plus.
     * Send TOUCHCAL on serial or use the menu row CALIBRATE to redo it. */
}

static void flip_save(void) {
    nvs_handle_t h;
    if (nvs_open(CAL_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "flip", ui_flip ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void cal_save(void) {
    nvs_handle_t h;
    if (nvs_open(CAL_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "ap", cal_ap);
        nvs_set_i32(h, "bp", cal_bp);
        nvs_set_i32(h, "cp", cal_cp);
        nvs_set_i32(h, "aq", cal_aq);
        nvs_set_i32(h, "bq", cal_bq);
        nvs_set_i32(h, "cq", cal_cq);
        uint8_t v = (uint8_t)(0xA0 | ((cal_x_flip & 1) << 1) | (cal_y_flip & 1));
        nvs_set_u8(h, "orient", v);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Panel target (P, Q) for the centre of the orange box for step 0..2 in the
 * current layout. */
static void cal_target(int step, int *p, int *q) {
    int csx = (step == 0) ? CAL_BOX / 2 : ui_w - CAL_BOX / 2;
    int csy = (step == 2) ? ui_h - CAL_BOX / 2 : CAL_BOX / 2;
    if (ui_flip) {
        *p = csx * 319 / 239;
        *q = (319 - csy) * 239 / 319;
    } else {
        *p = csx;
        *q = csy;
    }
}

/* Map controller coordinates to screen pixels. Raw frame: tx = short side
 * (0..239), ty = long side (0..319). Landscape: screen x = P, y = Q. */
static void touch_map(int tx, int ty, int *sx, int *sy) {
    int x = 0, y = 0;
    int P = cal_eval(tx, ty, cal_ap, cal_bp, cal_cp); /* long panel axis 0..319 */
    int Q = cal_eval(tx, ty, cal_aq, cal_bq, cal_cq); /* short panel axis 0..239 */
    if (P < 0) P = 0;
    if (P > 319) P = 319;
    if (Q < 0) Q = 0;
    if (Q > 239) Q = 239;
    if (ui_flip) {
        /* 90 degree portrait: P runs down the screen, Q runs left. */
        x = (P * 239 + 159) / 319;
        y = 319 - (Q * 319 + 119) / 239;
    } else {
        /* Landscape: P = screen x, Q = screen y. */
        x = P;
        y = Q;
    }
    if (x < 0) x = 0;
    if (x > ui_w - 1) x = ui_w - 1;
    if (y < 0) y = 0;
    if (y > ui_h - 1) y = ui_h - 1;
    *sx = x;
    *sy = y;
}

static bool ui_have_frame; /* false until the first good FFT after a clear */
static void clear_wf(void) {
    if (wf_hist) memset(wf_hist, 0, (size_t)wf_h * ui_w);
    ui_have_frame = false;
}

static void build_wf_lut(void) {
    static const uint8_t stops[8][3] = {
        {3, 8, 23},     {18, 31, 81},   {38, 63, 153},  {30, 139, 181},
        {66, 213, 174}, {217, 237, 103}, {255, 162, 61}, {255, 244, 228},
    };
    for (int i = 0; i < 256; i++) {
        float pos = (float)i * 7.0f / 255.0f;
        int seg = (int)pos;
        if (seg > 6) seg = 6;
        float t = pos - (float)seg;
        unsigned r = (unsigned)(stops[seg][0] + (stops[seg + 1][0] - stops[seg][0]) * t);
        unsigned g = (unsigned)(stops[seg][1] + (stops[seg + 1][1] - stops[seg][1]) * t);
        unsigned b = (unsigned)(stops[seg][2] + (stops[seg + 1][2] - stops[seg][2]) * t);
        wf_lut[i] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
}

/* ---- FFT ------------------------------------------------------------------ */
static float *fft_re, *fft_im, *hann, *fft_accum;
static float *tw_re, *tw_im;
static uint32_t *ui_iq; /* copy of one capture, in PSRAM (radio lock is free during FFT) */
static float win_sum;

static void fft_init(void) {
    const float pi2 = 6.28318530717958647692f;
    for (int i = 0; i < FFT_N; i++) {
        hann[i] = 0.5f - 0.5f * cosf(pi2 * (float)i / (float)(FFT_N - 1));
        win_sum += hann[i];
    }
    for (int k = 0; k < FFT_N / 2; k++) {
        float a = -pi2 * (float)k / (float)FFT_N;
        tw_re[k] = cosf(a);
        tw_im[k] = sinf(a);
    }
}

static void fft_run(void) {
    for (int i = 1, j = 0; i < FFT_N; i++) {
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = fft_re[i];
            fft_re[i] = fft_re[j];
            fft_re[j] = t;
            t = fft_im[i];
            fft_im[i] = fft_im[j];
            fft_im[j] = t;
        }
    }
    for (int len = 2; len <= FFT_N; len <<= 1) {
        int half = len >> 1, step = FFT_N / len;
        for (int i = 0; i < FFT_N; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = tw_re[k * step], wi = tw_im[k * step];
                int a = i + k, b = a + half;
                float tr = wr * fft_re[b] - wi * fft_im[b];
                float ti = wr * fft_im[b] + wi * fft_re[b];
                fft_re[b] = fft_re[a] - tr;
                fft_im[b] = fft_im[a] - ti;
                fft_re[a] += tr;
                fft_im[a] += ti;
            }
        }
    }
}

/* Audio output state and the live audio view, used before the audio code. */
#define AUD_IQ_BUF      16384u /* packed IQ words for the on-screen 250 kHz view */
static bool ui_audio; /* settings row AUDIO is ON */
static int ui_vol = 7; /* speaker volume 0..10 (0..100 %) */
static uint32_t *a_iq; /* PSRAM ring of packed IQ10 words (audio view) */
static volatile uint32_t a_iq_wr;

/* While audio is ON the receiver is busy with the audio channel. The display
 * then shows a live 250 kHz spectrum around the tuned frequency, built from
 * the same filtered I/Q pairs that feed the demodulator. */
static bool audio_view_active(void) {
    return ui_audio && sdr_local_audio_active();
}

/* Capture UI_CAPTURE_N raw words, FFT them and fill col_db[]. */
static bool capture_frame(void) {
    sdr_local_gain_t g;
    unsigned f;
    int rc = SDR_LOCAL_OK;
    if (audio_view_active()) {
        g.manual = ui_manual;
        g.code = ui_gain;
        g.maximum = ui_gain_max;
        f = ui_freq;
        /* Take the newest UI_CAPTURE_N words, kept 256 words behind the writer. */
        uint32_t w = a_iq_wr;
        bool ok = a_iq && w >= (uint32_t)UI_CAPTURE_N + 256u;
        uint32_t end = w - 256u;
        for (int j = 0; j < UI_CAPTURE_N; j++) {
            uint32_t k = end - (uint32_t)UI_CAPTURE_N + (uint32_t)j;
            ui_iq[j] = ok ? a_iq[k & (AUD_IQ_BUF - 1u)] : 0u;
        }
    } else {
        if (!sdr_local_lock(300)) return false;
        sdr_local_get_gain(&g);
        f = sdr_local_get_frequency();
        uint32_t elapsed_us = 0;
        rc = sdr_local_capture(UI_CAPTURE_N, rate_codes[ui_rate_idx], &elapsed_us);
        if (rc == SDR_LOCAL_OK) memcpy(ui_iq, sdr_local_iq(), UI_CAPTURE_N * sizeof(uint32_t));
        sdr_local_unlock();
        if (rc != SDR_LOCAL_OK) return false;
    }
    const uint32_t *iq = ui_iq;
    memset(fft_accum, 0, FFT_N * sizeof(float));
    const int blocks = UI_CAPTURE_N / FFT_N;
    for (int b = 0; b < blocks; b++) {
        const uint32_t *p = iq + b * FFT_N;
        float mi = 0.0f, mq = 0.0f;
        for (int j = 0; j < FFT_N; j++) {
            uint32_t w = p[j];
            int ii = (int)(w << 22) >> 22;       /* bits 0..9: signed I */
            int qn = (int)(w << 12) >> 22;       /* bits 10..19: signed -Q */
            float fi = (float)ii * (1.0f / 512.0f);
            float fq = (float)(-qn) * (1.0f / 512.0f);
            mi += fi;
            mq += fq;
            fft_re[j] = fi;
            fft_im[j] = fq;
        }
        mi /= (float)FFT_N;
        mq /= (float)FFT_N;
        for (int j = 0; j < FFT_N; j++) {
            fft_re[j] = (fft_re[j] - mi) * hann[j];
            fft_im[j] = (fft_im[j] - mq) * hann[j];
        }
        fft_run();
        for (int j = 0; j < FFT_N; j++) fft_accum[j] += fft_re[j] * fft_re[j] + fft_im[j] * fft_im[j];
    }

    ui_manual = g.manual;
    ui_gain = g.code;
    ui_gain_max = g.maximum;
    (void)ui_gain_max;
    if (f != ui_freq) {
        ui_freq = f;
        clear_wf();
        ui_dirty = true;
    }

    const float inv_norm = 1.0f / (win_sum * win_sum * (float)blocks);
    for (int x = 0; x < ui_w; x++) {
        int b0 = x * FFT_N / ui_w;
        int b1 = (x + 1) * FFT_N / ui_w;
        if (b1 <= b0) b1 = b0 + 1;
        float maxp = 0.0f;
        for (int bin = b0; bin < b1; bin++) {
            int idx = (bin + FFT_N / 2) % FFT_N; /* -fs/2 .. +fs/2 left to right */
            if (ui_dc_fill && idx == 0) continue; /* hide the 0 Hz DC spike */
            float p = fft_accum[idx];
            if (p > maxp) maxp = p;
        }
        float db = 10.0f * log10f(maxp * inv_norm + 1e-14f);
        if (ui_avg && ui_have_frame) db = col_db[x] * 0.65f + db * 0.35f;
        if (ui_maxhold && ui_have_frame && col_db[x] > db) db = col_db[x];
        if (db < UI_FLOOR_DB) db = UI_FLOOR_DB;
        if (db > UI_FLOOR_DB + UI_RANGE_DB) db = UI_FLOOR_DB + UI_RANGE_DB;
        col_db[x] = db;
    }
    ui_have_frame = true;
    return true;
}

static void push_wf_row(void) {
    if (!wf_hist || wf_h <= 0) return;
    if (wf_h > 1) memmove(wf_hist + ui_w, wf_hist, (size_t)(wf_h - 1) * ui_w);
    for (int x = 0; x < ui_w; x++) {
        int idx = (int)((col_db[x] - UI_FLOOR_DB) * (255.0f / UI_RANGE_DB));
        if (idx < 0) idx = 0;
        if (idx > 255) idx = 255;
        wf_hist[x] = (uint8_t)idx;
    }
}

/* ---- Audio output (Media I/O NS4168 I2S speaker amp) ----------------------
 * The Media I/O module (Media Junior) carries an NS4168 mono Class-D amp on
 * I2S: BCLK IO17, SDATA IO18, LRCLK IO21 (Attaky docs: Expand: Media I/O 1.0).
 * NS4168 takes standard Philips I2S, 8..96 kHz, 16-bit; it plays one channel
 * (picked by its CTRL pin), so the same mono sample goes into L and R.
 * Core 1 runs the continuous IQ capture (250 kS/s), FM-demodulates it and
 * writes 48 kHz mono samples into a PSRAM ring. A core 0 task feeds I2S. */
#define AUD_GPIO_BCLK   17
#define AUD_GPIO_WS     21
#define AUD_GPIO_DOUT   18
#define AUD_SR          48000
#define AUD_BUF         16384u /* mono samples in the PSRAM ring (power of 2) */
#define AUD_RATE_CODE   6u     /* 16 MS/s */
#define AUD_DEC         64u    /* 16 MS/s / 64 = 250 kS/s complex */
#define AUD_IQ_STEP     (48000.0f / 247500.0f) /* measured filtered pair rate */
static i2s_chan_handle_t s_i2s_tx;
static int16_t *a_pcm;
static volatile uint32_t a_head, a_tail;
volatile uint32_t ui_audio_pairs;
unsigned local_ui_audio_pairs(void) { return ui_audio_pairs; }

/* Demodulator state, touched only by core 1 (audio sink). */
static int32_t aud_pi, aud_pq;
static bool aud_have;
static float aud_dc, aud_lp1, aud_lp2, aud_phi;
static float aud_step = 48000.0f / 247500.0f; /* resample step, adapted to the real pair rate */
static int64_t aud_t0;
static uint32_t aud_n0;

static inline void aud_memw(void) { __asm__ volatile("memw" ::: "memory"); }

/* Fast atan2 approximation (error about 0.01 rad). */
IRAM_ATTR static float aud_atan2(float y, float x) {
    float ax = fabsf(x), ay = fabsf(y);
    float a = ax > ay ? ay / (ax + 1e-20f) : ax / (ay + 1e-20f);
    float z = a * a;
    float r = ((-0.0464964749f * z + 0.15931422f) * z - 0.327622764f) * z * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0.0f) r = 3.14159274f - r;
    if (y < 0.0f) r = -r;
    return r;
}

/* Called on core 1 for every filtered IQ pair (250 kS/s, 16-bit).
 * FM discriminator: phase step between samples, then DC block, 10 kHz low
 * pass and 250 kS/s -> 48 kHz linear interpolation into the PCM ring. */
IRAM_ATTR void local_ui_audio_sink(int32_t i, int32_t q) {
    ui_audio_pairs++;
    /* Track the real filtered pair rate (it moves a little with UI load) so
     * the 48 kHz output keeps pace with the I2S clock. */
    if ((ui_audio_pairs & 0x7FFu) == 0u) {
        int64_t t = esp_timer_get_time();
        if (aud_n0 && t > aud_t0 + 2000) {
            float r = (float)(ui_audio_pairs - aud_n0) * 1000000.0f / (float)(t - aud_t0);
            if (r > 100000.0f && r < 400000.0f) aud_step = (float)AUD_SR / r;
        }
        aud_t0 = t;
        aud_n0 = ui_audio_pairs;
    }
    /* Pack the filtered pair (IQ10, bits 0..9 I, 10..19 -Q) for the live
     * 250 kHz spectrum and waterfall on the deck screen. */
    if (a_iq) {
        int32_t i10 = i >> 6, q10 = (-q) >> 6;
        if (i10 > 511) i10 = 511;
        if (i10 < -512) i10 = -512;
        if (q10 > 511) q10 = 511;
        if (q10 < -512) q10 = -512;
        uint32_t w = ((uint32_t)i10 & 0x3FFu) | (((uint32_t)q10 & 0x3FFu) << 10);
        uint32_t wi = a_iq_wr;
        a_iq[wi & (AUD_IQ_BUF - 1u)] = w;
        aud_memw();
        a_iq_wr = wi + 1u;
    }
    if (!aud_have) {
        aud_pi = i;
        aud_pq = q;
        aud_have = true;
        return;
    }
    float fi = (float)i, fq = (float)q;
    float pi = (float)aud_pi, pq = (float)aud_pq;
    aud_pi = i;
    aud_pq = q;
    float cross = fi * pq - fq * pi;
    float dot = fi * pi + fq * pq;
    float ang = aud_atan2(cross, dot);
    /* DC blocker (~30 Hz at 250 kS/s). */
    aud_dc += (ang - aud_dc) * 0.00075f;
    ang -= aud_dc;
    /* Two one-pole low passes (~10 kHz at 250 kS/s). */
    aud_lp1 += (ang - aud_lp1) * 0.22f;
    aud_lp2 += (aud_lp1 - aud_lp2) * 0.22f;
    aud_phi += aud_step;
    if (aud_phi >= 1.0f) {
        aud_phi -= 1.0f;
        float v = aud_lp1 + (aud_lp2 - aud_lp1) * (1.0f - aud_phi);
        float smp = v * 7000.0f;
        if (smp > 32000.0f) smp = 32000.0f;
        if (smp < -32000.0f) smp = -32000.0f;
        uint32_t h = a_head, n = (h + 1u) & (AUD_BUF - 1u);
        if (a_pcm && n != a_tail) {
            a_pcm[h] = (int16_t)smp;
            aud_memw();
            a_head = n;
        }
    }
}

/* Start audio capture; caller holds the radio lock. */
static bool audio_begin_locked(void) {
    if (!a_pcm) return false;
    a_head = a_tail = 0;
    a_iq_wr = 0;
    aud_have = false;
    aud_dc = aud_lp1 = aud_lp2 = aud_phi = 0.0f;
    aud_step = 48000.0f / 247500.0f;
    aud_t0 = 0;
    aud_n0 = 0;
    aud_memw();
    return sdr_local_audio_start();
}

/* Start or stop audio from the UI (no radio lock held). */
static void audio_set(bool on) {
    if (on == ui_audio) return;
    if (on) {
        bool ok = false;
        if (sdr_local_lock(RADIO_WAIT_MS)) {
            ok = audio_begin_locked();
            sdr_local_unlock();
        }
        ui_audio = ok;
    } else {
        if (sdr_local_lock(RADIO_WAIT_MS)) {
            sdr_local_audio_stop();
            sdr_local_unlock();
        }
        ui_audio = false;
    }
    ui_dirty = true;
}

bool local_ui_audio_toggle(void) {
    audio_set(!ui_audio);
    return ui_audio;
}
bool local_ui_audio_on(void) {
    return ui_audio;
}

static bool audio_i2s_init(void) {
    if (s_i2s_tx) return true;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true;
    if (i2s_new_channel(&chan_cfg, &s_i2s_tx, NULL) != ESP_OK) return false;
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUD_SR),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg =
            {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = (gpio_num_t)AUD_GPIO_BCLK,
                .ws = (gpio_num_t)AUD_GPIO_WS,
                .dout = (gpio_num_t)AUD_GPIO_DOUT,
                .din = I2S_GPIO_UNUSED,
            },
    };
    if (i2s_channel_init_std_mode(s_i2s_tx, &std_cfg) != ESP_OK || i2s_channel_enable(s_i2s_tx) != ESP_OK) {
        if (s_i2s_tx) i2s_del_channel(s_i2s_tx);
        s_i2s_tx = NULL;
        return false;
    }
    return true;
}

/* Core 0 audio output task: 48 kHz 16-bit stereo frames to the NS4168. */
static void audio_task(void *arg) {
    (void)arg;
    int16_t out[2 * 240];
    for (;;) {
        if (!ui_audio) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (!audio_i2s_init()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        uint32_t t = a_tail, h = a_head;
        uint32_t avail = (h - t) & (AUD_BUF - 1u);
        size_t n = avail > 240u ? 240u : avail;
        if (n == 0) {
            memset(out, 0, sizeof(out));
            n = 240;
        } else {
            for (uint32_t k = 0; k < n; k++) {
                /* Software volume: 0..10 steps of 10 %. */
                int32_t v = (int32_t)a_pcm[(t + k) & (AUD_BUF - 1u)] * ui_vol / 10;
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                out[2 * k] = (int16_t)v;
                out[2 * k + 1] = (int16_t)v;
            }
            aud_memw();
            a_tail = (t + n) & (AUD_BUF - 1u);
        }
        size_t wrote = 0;
        esp_err_t we = i2s_channel_write(s_i2s_tx, out, n * 4u, &wrote, pdMS_TO_TICKS(100));
        if (we != ESP_OK || wrote == 0) vTaskDelay(pdMS_TO_TICKS(2)); /* never spin */
    }
}

/* ---- Controls ------------------------------------------------------------- */
enum {
    ACT_NONE = 0,
    ACT_TUNE_DN, ACT_TUNE_UP, ACT_TUNE_DN10, ACT_TUNE_UP10,
    ACT_GAIN_DN, ACT_GAIN_UP, ACT_GAIN_DN10, ACT_GAIN_UP10,
    ACT_AGC, ACT_RATE, ACT_PAUSE, ACT_CLEAR, ACT_PRESET,
    ACT_BACKSPACE, ACT_ENTER, ACT_KEYPAD, ACT_MENU,
    ACT_DIGIT = 20, /* 20..29 = digit 0..9 */
};

/* Core front keys (AW9523 P0): P00 Down, P01 Left, P02 Enter, P03 Right,
 * P04 Up, P05 L1, P06 R1, P07 Power short press (opens the number pad). */
static const uint8_t core_map[8] = {
    ACT_GAIN_DN, ACT_TUNE_DN, ACT_AGC, ACT_TUNE_UP, ACT_GAIN_UP, ACT_RATE, ACT_PAUSE, ACT_KEYPAD,
};
/* Core top-edge Boot button (GPIO38, active low): opens the settings menu,
 * the same job as gamepad L2. */
#define BOOT_GPIO 38
/* Gamepad left (TCA9555): P00 Select/FN_L1 (opens the number pad), P01 Option,
 * P02 Down, P03 Right, P04 Left, P05 Up, P06 L1, P07 L2 (opens the settings
 * menu). Active low. */
static const uint8_t gp_l_map[8] = {
    ACT_KEYPAD, ACT_NONE, ACT_GAIN_DN, ACT_TUNE_UP, ACT_TUNE_DN, ACT_GAIN_UP, ACT_TUNE_DN10, ACT_MENU,
};
/* Gamepad right (TCA9555): P00 R2, P01 R1, P02 X, P03 A, P04 B, P05 Y,
 * P06 FN_R2, P07 FN_R1. Active low. */
static const uint8_t gp_r_map[8] = {
    ACT_GAIN_UP10, ACT_TUNE_UP10, ACT_PAUSE, ACT_AGC, ACT_RATE, ACT_CLEAR, ACT_NONE, ACT_NONE,
};
/* Keyboard left rows x cols (row * 5 + col), extra tasks:
 * R0 1 2 3 4 5 / R1 Q W E R T / R2 A S D F G / R3 Shift Z X C V /
 * R4 Language Tab Alt , Space
 * Digits type a frequency; Enter sets it; Delete edits it.
 * Shift + , . Z X = 10x steps. C clears the waterfall. */
static const uint8_t kb_l_map[25] = {
    /* R0 */ ACT_DIGIT + 1, ACT_DIGIT + 2, ACT_DIGIT + 3, ACT_DIGIT + 4, ACT_DIGIT + 5,
    /* R1 */ ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE,
    /* R2 */ ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE,
    /* R3 */ ACT_NONE, ACT_GAIN_DN, ACT_GAIN_UP, ACT_CLEAR, ACT_NONE,
    /* R4 */ ACT_NONE, ACT_RATE, ACT_NONE, ACT_TUNE_DN, ACT_AGC,
};
/* Keyboard right rows x cols:
 * R0 6 7 8 9 0 / R1 Y U I O P / R2 H J K L Delete /
 * R3 B N M - Enter / R4 - . Mic # Fn */
static const uint8_t kb_r_map[25] = {
    /* R0 */ ACT_DIGIT + 6, ACT_DIGIT + 7, ACT_DIGIT + 8, ACT_DIGIT + 9, ACT_DIGIT + 0,
    /* R1 */ ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE,
    /* R2 */ ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE, ACT_BACKSPACE,
    /* R3 */ ACT_NONE, ACT_NONE, ACT_NONE, ACT_NONE, ACT_ENTER,
    /* R4 */ ACT_NONE, ACT_TUNE_UP, ACT_NONE, ACT_PRESET, ACT_NONE,
};

static uint32_t prev_core, prev_gp_l, prev_gp_r, prev_kb_l, prev_kb_r;
static int prev_boot = 1;

/* Radio actions wait for the shared radio lock instead of giving up after a
 * few milliseconds: the serial task can hold it during a burst. */
static void tune_mhz(int f) {
    if (f < 100) f = 100;
    if (f > 6000) f = 6000;
    if ((unsigned)f == ui_freq) return;
    if (!sdr_local_lock(RADIO_WAIT_MS)) return;
    bool aud = ui_audio;
    if (aud) sdr_local_audio_stop();
    sdr_local_set_frequency((unsigned)f);
    ui_freq = sdr_local_get_frequency();
    if (aud && !audio_begin_locked()) ui_audio = false;
    sdr_local_unlock();
    if ((unsigned)f == ui_freq) {
        clear_wf();
        ui_dirty = true;
    }
}

static void gain_step(int delta) {
    if (!sdr_local_lock(RADIO_WAIT_MS)) return;
    bool aud = ui_audio;
    if (aud) sdr_local_audio_stop();
    sdr_local_gain_t g;
    sdr_local_get_gain(&g);
    int code = (g.manual ? (int)g.code : (int)ui_gain) + delta;
    if (code < 0) code = 0;
    if (code > (int)g.maximum) code = (int)g.maximum;
    sdr_local_set_gain(1, (unsigned)code);
    sdr_local_get_gain(&g);
    ui_manual = g.manual;
    ui_gain = g.code;
    ui_gain_max = g.maximum;
    if (aud && !audio_begin_locked()) ui_audio = false;
    sdr_local_unlock();
    ui_dirty = true;
}

static void agc_toggle(void) {
    if (!sdr_local_lock(RADIO_WAIT_MS)) return;
    bool aud = ui_audio;
    if (aud) sdr_local_audio_stop();
    sdr_local_gain_t g;
    sdr_local_get_gain(&g);
    if (g.manual)
        sdr_local_set_gain(0, 0);
    else
        sdr_local_set_gain(1, g.code);
    sdr_local_get_gain(&g);
    ui_manual = g.manual;
    ui_gain = g.code;
    ui_gain_max = g.maximum;
    if (aud && !audio_begin_locked()) ui_audio = false;
    sdr_local_unlock();
    ui_dirty = true;
}

static void edit_digit(int d) {
    if (!ui_editing) {
        ui_editing = true;
        ui_edit_len = 0;
        ui_edit[0] = 0;
    }
    if (ui_edit_len < 4) {
        ui_edit[ui_edit_len++] = (char)('0' + d);
        ui_edit[ui_edit_len] = 0;
    }
    ui_dirty = true;
}

static void edit_backspace(void) {
    if (!ui_editing) return;
    if (ui_edit_len > 0) ui_edit[--ui_edit_len] = 0;
    if (ui_edit_len == 0 && !ui_keypad) ui_editing = false;
    ui_dirty = true;
}

static void edit_finish(void) {
    if (!ui_editing) return;
    if (ui_edit_len > 0) {
        int f = 0;
        for (int i = 0; i < ui_edit_len; i++) f = f * 10 + (ui_edit[i] - '0');
        tune_mhz(f);
    }
    ui_editing = false;
    ui_keypad = false;
    ui_dirty = true;
}

/* On-screen number pad actions, indexed by [row][col]. */
static const uint8_t keypad_act[4][3] = {
    {ACT_DIGIT + 1, ACT_DIGIT + 2, ACT_DIGIT + 3},
    {ACT_DIGIT + 4, ACT_DIGIT + 5, ACT_DIGIT + 6},
    {ACT_DIGIT + 7, ACT_DIGIT + 8, ACT_DIGIT + 9},
    {ACT_BACKSPACE, ACT_DIGIT + 0, ACT_ENTER},
};

/* Preset frequencies in MHz, ascending. */
static const int ui_presets[] = {100, 121, 145, 162, 433, 446, 868, 915, 1090, 1575, 2412, 2442, 5500};
#define PRESET_COUNT ((int)(sizeof(ui_presets) / sizeof(ui_presets[0])))

/* Next preset: the next entry in ui_presets (wraps at the end). */
static int preset_next(int cur) {
    for (int i = 0; i < PRESET_COUNT; i++)
        if (ui_presets[i] == cur) return ui_presets[(i + 1) % PRESET_COUNT];
    return ui_presets[0];
}

/* Settings menu rows: 0 DC fill, 1 average, 2 max hold, 3 span, 4 preset,
 * 5 audio, 6 volume, 7 rotate, 8 calibrate touch, 9 close. */
static void menu_adjust(int delta) {
    switch (menu_sel) {
    case 0:
        ui_dc_fill = !ui_dc_fill;
        break;
    case 1:
        ui_avg = !ui_avg;
        break;
    case 2:
        ui_maxhold = !ui_maxhold;
        if (!ui_maxhold) clear_wf();
        break;
    case 3:
        ui_rate_idx = (ui_rate_idx + (delta >= 0 ? 1 : 2)) % 3;
        clear_wf();
        break;
    case 4:
        tune_mhz(preset_next((int)ui_freq));
        break;
    case MENU_AUDIO_ROW:
        audio_set(!ui_audio);
        break;
    case MENU_VOL_ROW:
        ui_vol = (ui_vol + (delta >= 0 ? 1 : 10)) % 11;
        ui_dirty = true;
        break;
    case MENU_ROT_ROW:
        ui_flip = !ui_flip;
        layout_update();
        if (wf_hist) {
            memset(wf_hist, 0, (size_t)wf_cap * 320);
            wf_h = wf_cap < wf_max_h ? wf_cap : wf_max_h;
        }
        ui_have_frame = false;
        if (s_panel) {
            /* Blank the panel while the new orientation is set, draw the
             * first full frame, then turn it back on: no colour flash. */
            gpio_set_level(LCD_GPIO_BL, 0);
            esp_lcd_panel_disp_on_off(s_panel, false);
            esp_lcd_panel_swap_xy(s_panel, !ui_flip);
            if (ui_flip)
                esp_lcd_panel_mirror(s_panel, false, false);
            else
                esp_lcd_panel_mirror(s_panel, false, true);
            render_menu();
            ui_dirty = false;
            esp_lcd_panel_disp_on_off(s_panel, true);
            gpio_set_level(LCD_GPIO_BL, 1);
        }
        flip_save();
        touch_down = false;
        touch_scroll = false;
        touch_tap_tune = false;
        break;
    case MENU_CAL_ROW:
        ui_menu = false;
        local_ui_calibrate();
        break;
    case MENU_CLOSE_ROW:
        ui_menu = false;
        break;
    default:
        break;
    }
}

/* In 90 degree portrait mode the D-pad and buttons turn with the screen:
 * physical Up/Down become Left/Right (tune) and physical Left/Right become
 * Down/Up (gain). Keyboard keys keep their labels. */
static int rot_action(int act) {
    if (!ui_flip) return act;
    switch (act) {
    case ACT_TUNE_DN: return ACT_GAIN_DN;
    case ACT_TUNE_UP: return ACT_GAIN_UP;
    case ACT_GAIN_DN: return ACT_TUNE_UP;
    case ACT_GAIN_UP: return ACT_TUNE_DN;
    case ACT_TUNE_DN10: return ACT_GAIN_DN10;
    case ACT_TUNE_UP10: return ACT_GAIN_UP10;
    case ACT_GAIN_DN10: return ACT_TUNE_UP10;
    case ACT_GAIN_UP10: return ACT_TUNE_DN10;
    default: return act;
    }
}

static void apply_action(int act) {
    dbg_last_act = act;
    if (act == ACT_NONE) return;
    act = rot_action(act);
    if (act >= ACT_DIGIT && act <= ACT_DIGIT + 9) {
        edit_digit(act - ACT_DIGIT);
        return;
    }
    if (act == ACT_BACKSPACE) {
        edit_backspace();
        return;
    }
    if (act == ACT_KEYPAD) {
        ui_menu = false;
        ui_keypad = !ui_keypad;
        ui_editing = ui_keypad;
        ui_edit_len = 0;
        ui_edit[0] = 0;
        kp_row = 0;
        kp_col = 0;
        ui_dirty = true;
        return;
    }
    if (act == ACT_MENU) {
        ui_menu = !ui_menu;
        ui_keypad = false;
        ui_editing = false;
        ui_dirty = true;
        return;
    }
    if (ui_menu) {
        /* The Core keys and gamepad drive the settings menu too. */
        switch (act) {
        case ACT_GAIN_UP:
            if (menu_sel > 0) menu_sel--;
            break;
        case ACT_GAIN_DN:
            if (menu_sel < MENU_ROWS - 1) menu_sel++;
            break;
        case ACT_TUNE_DN:
            menu_adjust(-1);
            break;
        case ACT_TUNE_UP:
            menu_adjust(1);
            break;
        case ACT_AGC:
        case ACT_ENTER:
            if (menu_sel == MENU_CLOSE_ROW) {
                ui_menu = false;
                break;
            }
            menu_adjust(1);
            break;
        case ACT_RATE:
        case ACT_PAUSE:
            ui_menu = false;
            break;
        default:
            return;
        }
        ui_dirty = true;
        return;
    }
    if (act == ACT_ENTER && ui_editing) {
        edit_finish();
        return;
    }
    if (ui_keypad) {
        /* The Core keys and gamepad drive the number pad too: Left/Right and
         * Up/Down move the cursor, A/Enter press the key, B deletes, X cancels. */
        switch (act) {
        case ACT_TUNE_DN:
            if (kp_col > 0) kp_col--;
            break;
        case ACT_TUNE_UP:
            if (kp_col < 2) kp_col++;
            break;
        case ACT_GAIN_UP:
            if (kp_row > 0) kp_row--;
            break;
        case ACT_GAIN_DN:
            if (kp_row < 3) kp_row++;
            break;
        case ACT_AGC:
        case ACT_ENTER:
            apply_action(keypad_act[kp_row][kp_col]);
            break;
        case ACT_RATE:
            edit_backspace();
            break;
        case ACT_PAUSE:
            ui_keypad = false;
            ui_editing = false;
            break;
        default:
            return;
        }
        ui_dirty = true;
        return;
    }
    if (act == ACT_ENTER) {
        ui_paused = !ui_paused;
        ui_dirty = true;
        return;
    }
    if (ui_editing) { /* another key leaves frequency entry */
        ui_editing = false;
        ui_keypad = false;
    }
    switch (act) {
    case ACT_TUNE_DN:
        tune_mhz((int)ui_freq - (ui_shift ? 10 : 1));
        break;
    case ACT_TUNE_UP:
        tune_mhz((int)ui_freq + (ui_shift ? 10 : 1));
        break;
    case ACT_TUNE_DN10:
        tune_mhz((int)ui_freq - 10);
        break;
    case ACT_TUNE_UP10:
        tune_mhz((int)ui_freq + 10);
        break;
    case ACT_GAIN_DN:
        gain_step(ui_shift ? -10 : -1);
        break;
    case ACT_GAIN_UP:
        gain_step(ui_shift ? 10 : 1);
        break;
    case ACT_GAIN_DN10:
        gain_step(-10);
        break;
    case ACT_GAIN_UP10:
        gain_step(10);
        break;
    case ACT_AGC:
        agc_toggle();
        break;
    case ACT_RATE:
        ui_rate_idx = (ui_rate_idx + 1) % 3;
        clear_wf();
        ui_dirty = true;
        break;
    case ACT_PAUSE:
        ui_paused = !ui_paused;
        ui_dirty = true;
        break;
    case ACT_CLEAR:
        clear_wf();
        ui_dirty = true;
        break;
    case ACT_PRESET:
        tune_mhz(preset_next((int)ui_freq));
        break;
    default:
        break;
    }
}

/* Returns true when at least one new key went down. */
static bool handle_bits(uint32_t pressed, uint32_t *prev, const uint8_t *map, int bits) {
    uint32_t fresh = pressed & ~*prev;
    *prev = pressed;
    for (int i = 0; i < bits; i++) {
        if (fresh & (1u << i)) apply_action(map[i]);
    }
    return fresh != 0;
}

/* Scan one keyboard half: drive one row low on P1 (output), read columns P0. */
static uint32_t kb_scan_half(i2c_master_dev_handle_t dev) {
    static const uint8_t drive[5] = {0xFE, 0xFD, 0xFB, 0xF7, 0xEF};
    uint32_t pressed = 0;
    for (int row = 0; row < 5; row++) {
        if (!i2c_write(dev, 0x03, drive[row])) break;
        esp_rom_delay_us(80);
        uint8_t cols = 0xFF;
        if (!i2c_read(dev, 0x00, &cols)) continue;
        for (int col = 0; col < 5; col++) {
            if (!(cols & (1u << col))) pressed |= 1u << (row * 5 + col);
        }
    }
    i2c_write(dev, 0x03, 0xFF);
    return pressed;
}

/* Tap on the spectrum: tune to that x position (centre = drag start frequency). */
static void touch_tune_x(int sx, int center) {
    if (audio_view_active()) {
        /* 250 kHz view tunes in 50 kHz steps, rounded to the nearest MHz. */
        int khz = sx * 250 / (ui_w - 1) - 125;
        int mhz = khz >= 0 ? (khz + 500) / 1000 : -((-khz + 500) / 1000);
        tune_mhz(center + mhz);
        return;
    }
    int span = (int)rate_span[ui_rate_idx];
    int off = (sx * span + (ui_w - 1) / 2) / (ui_w - 1);
    tune_mhz(center - span / 2 + off);
}

/* Drag: scroll the frequency. One bar width = one span. */
static void touch_scroll_by(int dx) {
    if (dx == 0) return;
    int span = audio_view_active() ? 16 : (int)rate_span[ui_rate_idx];
    touch_scroll_acc += dx * span * 1000 / (ui_w - 1);
    int steps = touch_scroll_acc / 1000;
    touch_scroll_acc -= steps * 1000;
    if (steps) tune_mhz((int)ui_freq + steps);
}

static void poll_touch(void) {
    int tx, ty;
    bool down = false;
    if (!touch_read_raw(&tx, &ty, &down)) return;
    touch_last_tx = tx;
    touch_last_ty = ty;
    if (ui_calibrating) {
        /* 3-point calibration: one tap on each orange box (top-left,
         * top-right, bottom-right). The three raw points fit an affine map
         * that handles axis swap, direction, scale and offset. */
        if (down && !touch_down) {
            touch_down = true;
            touch_mom = 0;
            touch_mom_frac = 0;
            dbg_seen_touch++;
            if (cal_step >= 0 && cal_step < 3) {
                cal_tx[cal_step] = tx;
                cal_ty[cal_step] = ty;
                cal_err = 0;
                cal_step++;
                ui_dirty = true;
            }
            if (cal_step == 3) {
                double x1 = cal_tx[0], y1 = cal_ty[0];
                double x2 = cal_tx[1], y2 = cal_ty[1];
                double x3 = cal_tx[2], y3 = cal_ty[2];
                double det = x1 * (y2 - y3) + x2 * (y3 - y1) + x3 * (y1 - y2);
                int p[3], q[3];
                for (int i = 0; i < 3; i++) cal_target(i, &p[i], &q[i]);
                double v1[3] = {p[0], p[1], p[2]};
                double v2[3] = {q[0], q[1], q[2]};
                double coef[2][3];
                bool ok = fabs(det) > 10000.0;
                for (int k = 0; k < 2 && ok; k++) {
                    double *v = k == 0 ? v1 : v2;
                    double va = (v[0] * (y2 - y3) + v[1] * (y3 - y1) + v[2] * (y1 - y2)) / det;
                    double vb = (x1 * (v[1] - v[2]) + x2 * (v[2] - v[0]) + x3 * (v[0] - v[1])) / det;
                    double vc = (x1 * (y2 * v[2] - y3 * v[1]) + x2 * (y3 * v[0] - y1 * v[2]) +
                                 x3 * (y1 * v[1] - y2 * v[0])) / det;
                    if (!isfinite(va) || !isfinite(vb) || !isfinite(vc)) ok = false;
                    coef[k][0] = va;
                    coef[k][1] = vb;
                    coef[k][2] = vc;
                }
                if (ok) {
                    double lin = coef[0][0] * coef[1][1] - coef[1][0] * coef[0][1];
                    ok = fabs(lin) > 0.2 && fabs(lin) < 5.0;
                }
                if (ok) {
                    cal_ap = (int)lround(coef[0][0] * CAL_FP);
                    cal_bp = (int)lround(coef[0][1] * CAL_FP);
                    cal_cp = (int)lround(coef[0][2] * CAL_FP);
                    cal_aq = (int)lround(coef[1][0] * CAL_FP);
                    cal_bq = (int)lround(coef[1][1] * CAL_FP);
                    cal_cq = (int)lround(coef[1][2] * CAL_FP);
                    cal_x_flip = cal_bp < 0;
                    cal_y_flip = cal_aq < 0;
                    cal_save();
                    ui_calibrating = false;
                    cal_step = 0;
                    cal_err = 0;
                    touch_scroll = false;
                    touch_tap_tune = false;
                    ui_dirty = true;
                } else {
                    cal_step = 0;
                    cal_err = 1;
                    ui_dirty = true;
                }
            }
        } else if (!down) {
            touch_down = false;
        }
        return;
    }
    int sx = 0, sy = 0;
    touch_map(tx, ty, &sx, &sy);
    touch_last_sx = sx;
    touch_last_sy = sy;
    if (down) {
        if (!touch_down) {
            touch_down = true;
            dbg_seen_touch++;
            touch_moved = false;
            touch_scroll_acc = 0;
            touch_vel = 0;
            touch_mom = 0;
            touch_mom_frac = 0;
            touch_last_sx = sx;
            touch_start_sx = sx;
            touch_start_freq = (int)ui_freq;
            touch_scroll = false;
            touch_tap_tune = false;
            if (ui_menu) {
                if (sy >= MENU_Y0 && sy < MENU_Y0 + MENU_ROWS * MENU_RH) {
                    menu_sel = (sy - MENU_Y0) / MENU_RH;
                    if (menu_sel > MENU_CLOSE_ROW) menu_sel = MENU_CLOSE_ROW;
                    apply_action(ACT_AGC); /* change the row */
                } else if (sy < 26) {
                    ui_menu = false;
                    ui_dirty = true;
                }
            } else if (ui_keypad) {
                /* Number pad keys (and the header cancels). */
                if (sy >= kp_top_y()) {
                    int row = (sy - kp_top_y()) / kp_row_h();
                    if (row > 3) row = 3;
                    int col = sx < kp_sep_x(0) ? 0 : (sx < kp_sep_x(1) ? 1 : 2);
                    apply_action(keypad_act[row][col]);
                } else {
                    ui_keypad = false;
                    ui_editing = false;
                    ui_dirty = true;
                }
            } else if (sy < TOP_H) {
                /* Top bar: left half = frequency pad, right half = settings. */
                apply_action(sx < 200 ? ACT_KEYPAD : ACT_MENU);
            } else if (sy >= SPEC_Y) {
                touch_scroll = true;
                touch_tap_tune = (sy < help_y);
            }
        } else if (touch_scroll) {
            int dx = sx - touch_last_sx;
            touch_last_sx = sx;
            if (sx - touch_start_sx > 4 || sx - touch_start_sx < -4) touch_moved = true;
            touch_vel = (touch_vel * 3 + dx * 16) / 4;
            touch_scroll_by(dx);
        }
    } else {
        if (touch_down) {
            if (touch_tap_tune && !touch_moved && !ui_keypad)
                touch_tune_x(touch_start_sx, touch_start_freq);
            /* A swipe on the scroller, spectrum or waterfall keeps scrolling
             * for a short time after the finger lifts (flick). */
            if (touch_scroll && !ui_menu && !ui_keypad) {
                int v = touch_vel;
                if (v > 96) v = 96;
                if (v < -96) v = -96;
                touch_mom = v;
            }
            touch_down = false;
            touch_scroll = false;
            touch_tap_tune = false;
        }
        if (touch_mom) {
            touch_mom_frac += touch_mom;
            int d = touch_mom_frac / 16;
            touch_mom_frac -= d * 16;
            if (d) touch_scroll_by(d);
            touch_mom -= touch_mom / 5; /* decay to about 80% each poll */
            if (touch_mom > -4 && touch_mom < 4) {
                touch_mom = 0;
                touch_mom_frac = 0;
            }
        }
    }
}

/* Holding Left/Right on the Core keys or gamepad D-pad repeats the tune step:
 * first repeat after 400 ms, then every 150 ms. */
static uint32_t rep_core_mask, rep_core_next, rep_gp_mask, rep_gp_next;
static void repeat_tune(uint32_t held, uint32_t *last, uint32_t *next, int bit_dn, int bit_up) {
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (held != *last) {
        *next = now + 400;
    } else if (held & (1u << bit_dn)) {
        if ((int32_t)(now - *next) >= 0) {
            apply_action(ACT_TUNE_DN);
            *next = now + 150;
        }
    } else if (held & (1u << bit_up)) {
        if ((int32_t)(now - *next) >= 0) {
            apply_action(ACT_TUNE_UP);
            *next = now + 150;
        }
    }
    *last = held;
}

static void poll_controls(void) {
    {
        int lvl = gpio_get_level(BOOT_GPIO);
        if (lvl == 0 && prev_boot != 0) apply_action(ACT_MENU);
        prev_boot = lvl;
    }
    if (s_has_core && s_core) {
        uint8_t v = 0xFF;
        if (i2c_read(s_core, 0x00, &v)) {
            uint32_t held = (uint32_t)(uint8_t)~v;
            if (handle_bits(held, &prev_core, core_map, 8)) dbg_seen_core++;
            /* Hold-repeat follows the tune buttons of the current orientation. */
            repeat_tune(held, &rep_core_mask, &rep_core_next, ui_flip ? 4 : 1, ui_flip ? 0 : 3);
        }
    }
    if (s_has_kb_l && s_kb_l) {
        uint32_t k = kb_scan_half(s_kb_l);
        ui_shift = s_has_kb_r && ((k >> 15) & 1u) != 0; /* Shift = left R3C0 */
        if (handle_bits(k, &prev_kb_l, kb_l_map, 25)) dbg_seen_kbl++;
    } else {
        ui_shift = false;
    }
    if (s_has_kb_r && s_kb_r) {
        if (handle_bits(kb_scan_half(s_kb_r), &prev_kb_r, kb_r_map, 25)) dbg_seen_kbr++;
    }
    if (s_has_gp_l && s_gp_l) {
        uint8_t v = 0xFF;
        if (i2c_read(s_gp_l, 0x00, &v)) {
            uint32_t held = (uint32_t)(uint8_t)~v;
            if (handle_bits(held, &prev_gp_l, gp_l_map, 8)) dbg_seen_gpl++;
            repeat_tune(held, &rep_gp_mask, &rep_gp_next, ui_flip ? 5 : 4, ui_flip ? 2 : 3);
        }
    }
    if (s_has_gp_r && s_gp_r) {
        uint8_t v = 0xFF;
        if (i2c_read(s_gp_r, 0x00, &v) && handle_bits((uint32_t)(uint8_t)~v, &prev_gp_r, gp_r_map, 8))
            dbg_seen_gpr++;
    }
    poll_touch();
}

/* AW9523 @0x59: P0 = Core buttons (inputs), P1_0..2 = RGB LED (off = high),
 * P1_3 = CTP_RESET (released = high), P1_4..7 = passthrough inputs. */
static bool aw9523_core_init(void) {
    if (!s_has_core) return false;
    if (!i2c_write(s_core, 0x7F, 0x00)) return false; /* soft reset */
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!i2c_write(s_core, 0x12, 0xFF)) return false; /* LEDMODE P0 = GPIO */
    if (!i2c_write(s_core, 0x13, 0xFF)) return false; /* LEDMODE P1 = GPIO */
    if (!i2c_write(s_core, 0x04, 0xFF)) return false; /* CONFIG P0 = inputs */
    if (!i2c_write(s_core, 0x05, 0xF0)) return false; /* CONFIG P1: P1_0..3 out, P1_4..7 in */
    if (!i2c_write(s_core, 0x02, 0x00)) return false;
    if (!i2c_write(s_core, 0x03, 0x0F)) return false; /* outputs high: LED off, CTP released */
    return true;
}

/* AW9523 @0x58: the interrupt collector. Its power-on state drives all pins
 * low (holding touch/keyboard/gamepad interrupt lines low), so make every pin
 * an input and put both banks in GPIO mode. */
static bool aw9523_agg_init(void) {
    if (!s_has_agg) return false;
    if (!i2c_write(s_agg, 0x7F, 0x00)) return false;
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!i2c_write(s_agg, 0x12, 0xFF)) return false;
    if (!i2c_write(s_agg, 0x13, 0xFF)) return false;
    if (!i2c_write(s_agg, 0x04, 0xFF)) return false;
    if (!i2c_write(s_agg, 0x05, 0xFF)) return false;
    return true;
}

/* FT6636 touch at 0x38. CTP_RESET was released by aw9523_core_init(). */
static bool touch_init(void) {
    vTaskDelay(pdMS_TO_TICKS(300)); /* reset settle time for the FT6x36 */
    if (!i2c_add(TOUCH_ADDR, &s_touch)) return false;
    s_has_touch = true;
    if (!i2c_write(s_touch, 0x00, 0x00)) {
        s_has_touch = false;
        return false;
    }
    int tx, ty;
    bool down = false;
    if (!touch_read_raw(&tx, &ty, &down)) {
        s_has_touch = false;
        return false;
    }
    return true;
}

static bool aw9523_kb_init(i2c_master_dev_handle_t dev) {
    if (!i2c_write(dev, 0x7F, 0x00)) return false; /* chip reset */
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!i2c_write(dev, 0x12, 0xFF)) return false; /* P0 group mode = GPIO */
    if (!i2c_write(dev, 0x13, 0xFF)) return false; /* P1 group mode = GPIO */
    if (!i2c_write(dev, 0x04, 0xFF)) return false; /* P0 inputs (columns) */
    if (!i2c_write(dev, 0x05, 0x00)) return false; /* P1 outputs (rows) */
    if (!i2c_write(dev, 0x02, 0x00)) return false;
    if (!i2c_write(dev, 0x03, 0xFF)) return false; /* rows idle high */
    return true;
}

static bool tca9555_gp_init(i2c_master_dev_handle_t dev) {
    /* Ports as inputs, normal polarity. */
    if (!i2c_write(dev, 0x04, 0x00) || !i2c_write(dev, 0x05, 0x00)) return false;
    if (!i2c_write(dev, 0x06, 0xFF) || !i2c_write(dev, 0x07, 0xFF)) return false;
    return true;
}

static void controls_init(void) {
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_GPIO_SDA,
        .scl_io_num = I2C_GPIO_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    s_bus_err = (int)i2c_new_master_bus(&bus_cfg, &s_bus);
    if (s_bus_err != 0) {
        s_bus = NULL;
        return;
    }
    s_has_agg = i2c_add(AW_AGG_ADDR, &s_agg);
    s_has_core = i2c_add(AW_CORE_ADDR, &s_core);
    s_has_kb_l = i2c_add(AW_KB_L_ADDR, &s_kb_l);
    s_has_kb_r = i2c_add(AW_KB_R_ADDR, &s_kb_r);
    s_has_gp_l = i2c_add(TCA_GP_L_ADDR, &s_gp_l);
    s_has_gp_r = i2c_add(TCA_GP_R_ADDR, &s_gp_r);

    /* 0x58 first: release the interrupt lines before CTP_RESET is let go. */
    bool agg_ok = s_has_agg && aw9523_agg_init();
    bool core_ok = s_has_core && aw9523_core_init();
    bool kb_l_ok = s_has_kb_l && aw9523_kb_init(s_kb_l);
    bool kb_r_ok = s_has_kb_r && aw9523_kb_init(s_kb_r);
    bool gp_l_ok = s_has_gp_l && tca9555_gp_init(s_gp_l);
    bool gp_r_ok = s_has_gp_r && tca9555_gp_init(s_gp_r);
    s_has_agg = s_has_agg && agg_ok;
    s_has_core = s_has_core && core_ok;
    s_has_kb_l = s_has_kb_l && kb_l_ok;
    s_has_kb_r = s_has_kb_r && kb_r_ok;
    s_has_gp_l = s_has_gp_l && gp_l_ok;
    s_has_gp_r = s_has_gp_r && gp_r_ok;
    s_has_touch = core_ok && touch_init();

    gpio_config_t boot_cfg = {
        .pin_bit_mask = 1ULL << BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&boot_cfg);
    prev_boot = gpio_get_level(BOOT_GPIO);

    /* Remember currently held keys so boot does not fire actions. */
    prev_core = prev_gp_l = prev_gp_r = 0;
    prev_kb_l = prev_kb_r = 0;
    if (s_has_core) {
        uint8_t v = 0xFF;
        if (i2c_read(s_core, 0x00, &v)) prev_core = (uint32_t)(uint8_t)~v;
    }
    if (s_has_kb_l) prev_kb_l = kb_scan_half(s_kb_l);
    if (s_has_kb_r) prev_kb_r = kb_scan_half(s_kb_r);
    if (s_has_gp_l) {
        uint8_t v = 0xFF;
        if (i2c_read(s_gp_l, 0x00, &v)) prev_gp_l = (uint32_t)(uint8_t)~v;
    }
    if (s_has_gp_r) {
        uint8_t v = 0xFF;
        if (i2c_read(s_gp_r, 0x00, &v)) prev_gp_r = (uint32_t)(uint8_t)~v;
    }
}

/* ---- Rendering ------------------------------------------------------------ */
static void fill_strip(uint16_t *buf, int rows, uint16_t color) {
    uint16_t pix = __builtin_bswap16(color);
    uint16_t *end = buf + rows * ui_w;
    while (buf < end) *buf++ = pix;
}

static void render_top(void) {
    char freq[16], right[24];
    if (ui_editing)
        snprintf(freq, sizeof(freq), ">%s_", ui_edit);
    else
        snprintf(freq, sizeof(freq), "%u", ui_freq);
    if (audio_view_active())
        snprintf(right, sizeof(right), "AUD V%d", ui_vol * 10);
    else if (ui_paused)
        snprintf(right, sizeof(right), "PAUSED");
    else if (ui_manual)
        snprintf(right, sizeof(right), "%uM G%u", rate_span[ui_rate_idx], ui_gain);
    else
        snprintf(right, sizeof(right), "%uM AGC", rate_span[ui_rate_idx]);

    for (int sy = 0; sy < TOP_H; sy += STRIP_ROWS) {
        int rows = TOP_H - sy < STRIP_ROWS ? TOP_H - sy : STRIP_ROWS;
        fill_strip(s_strip, rows, COL_BG);
        int fx = 3;
        draw_text(s_strip, sy, rows, fx, 1, freq, 2, ui_editing ? COL_ORANGE : COL_TEXT);
        fx += (int)strlen(freq) * 12 + 3;
        draw_text(s_strip, sy, rows, fx, 5, "MHZ", 1, COL_DIM);
        int rw = (int)strlen(right) * 6;
        draw_text(s_strip, sy, rows, ui_w - 3 - rw, 5, right, 1, ui_paused ? COL_ORANGE : COL_TEXT);
        /* Divider line at row 15. */
        if (15 >= sy && 15 < sy + rows) {
            uint16_t g = __builtin_bswap16(COL_GRID);
            for (int x = 0; x < ui_w; x++) s_strip[(15 - sy) * ui_w + x] = g;
        }
        push_strip(sy, rows);
    }
}

static void render_spec(void) {
    int trace_y[320];
    for (int x = 0; x < ui_w; x++) {
        float norm = (col_db[x] - UI_FLOOR_DB) / UI_RANGE_DB;
        if (norm < 0.0f) norm = 0.0f;
        if (norm > 1.0f) norm = 1.0f;
        int y = (int)((1.0f - norm) * (float)(SPEC_H - 1));
        trace_y[x] = y;
    }
    for (int sy = 0; sy < SPEC_H; sy += STRIP_ROWS) {
        int rows = SPEC_H - sy < STRIP_ROWS ? SPEC_H - sy : STRIP_ROWS;
        for (int r = 0; r < rows; r++) {
            int yr = sy + r;
            bool hgrid = (yr == 0 || yr == 24 || yr == 48 || yr == 72 || yr == SPEC_H - 1);
            uint16_t *line = s_strip + r * ui_w;
            for (int x = 0; x < ui_w; x++) {
                uint16_t c;
                if (yr == trace_y[x])
                    c = COL_TRACE;
                else if (yr > trace_y[x])
                    c = COL_SPEC_FILL;
                else
                    c = (hgrid || (x % 40 == 0)) ? COL_GRID : COL_BG;
                line[x] = __builtin_bswap16(c);
            }
        }
        push_strip(SPEC_Y + sy, rows);
    }
}

static void render_wf(void) {
    if (!wf_hist || wf_h <= 0) return;
    for (int sy = 0; sy < wf_h; sy += STRIP_ROWS) {
        int rows = wf_h - sy < STRIP_ROWS ? wf_h - sy : STRIP_ROWS;
        for (int r = 0; r < rows; r++) {
            const uint8_t *src = wf_hist + (size_t)(sy + r) * ui_w;
            uint16_t *line = s_strip + r * ui_w;
            for (int x = 0; x < ui_w; x++) line[x] = __builtin_bswap16(wf_lut[src[x]]);
        }
        push_strip(wf_y + sy, rows);
    }
    /* Fill any unused rows below a shortened waterfall with background. */
    if (wf_h < wf_max_h) {
        for (int sy = wf_h; sy < wf_max_h; sy += STRIP_ROWS) {
            int rows = wf_max_h - sy < STRIP_ROWS ? wf_max_h - sy : STRIP_ROWS;
            fill_strip(s_strip, rows, COL_BG);
            push_strip(wf_y + sy, rows);
        }
    }
}

/* Bottom bar: frequency scroller ruler with MHz labels. Drag it (or the
 * spectrum) to tune. Ticks scroll with frequency; the orange line in the
 * middle is the current tune point. One bar width of drag = one span. */
static void render_scroller(void) {
    bool zoom = audio_view_active();
    int span = zoom ? 16 : (int)rate_span[ui_rate_idx];
    int shift = zoom ? 0 : (int)(((uint64_t)ui_freq * 320000ULL / (uint64_t)span) % 80ULL);
    char lb[16];
    for (int sy = 0; sy < HELP_H; sy += STRIP_ROWS) {
        int rows = HELP_H - sy < STRIP_ROWS ? HELP_H - sy : STRIP_ROWS;
        for (int rr = 0; rr < rows; rr++) {
            int y = sy + rr;
            uint16_t *line = s_strip + rr * ui_w;
            for (int x = 0; x < ui_w; x++) {
                uint16_t c = COL_HELP_BG;
                if (y == 0)
                    c = COL_GRID;
                else if (x == ui_w / 2 - 1 || x == ui_w / 2)
                    c = COL_ORANGE;
                else if ((x + shift) % 20 == 0 && y >= 1 && y <= 5)
                    c = COL_DIM;
                else if ((x + shift) % 10 == 0 && y >= 1 && y <= 3)
                    c = COL_GRID;
                line[x] = __builtin_bswap16(c);
            }
        }
        if (zoom) {
            /* 250 kHz view: label every 50 kHz with one decimal (MHz). */
            static const int khz[5] = {-100, -50, 0, 50, 100};
            for (int k = 0; k < 5; k++) {
                int x = (khz[k] + 125) * (ui_w - 1) / 250;
                int tenth = (int)ui_freq * 10 + khz[k] / 100;
                snprintf(lb, sizeof(lb), "%d.%d", tenth / 10, tenth % 10);
                int w = (int)strlen(lb) * 6;
                int lx = x - w / 2;
                if (lx < 0) lx = 0;
                if (lx > ui_w - w) lx = ui_w - w;
                draw_text(s_strip, sy, rows, lx, 7, lb, 1, COL_TEXT);
            }
        } else {
            for (int x = 0; x < ui_w; x++) {
                if ((x + shift) % 80 != 0) continue;
                int f = (int)ui_freq + ((ui_w / 2 - 1 - x) * span) / (ui_w - 1);
                if (f < 0) continue;
                snprintf(lb, sizeof(lb), "%d", f);
                int w = (int)strlen(lb) * 6;
                int lx = x + 2;
                if (lx > ui_w - w) lx = x - 2 - w;
                if (lx < 0) lx = 0;
                draw_text(s_strip, sy, rows, lx, 7, lb, 1, COL_TEXT);
            }
        }
        push_strip(help_y + sy, rows);
    }
}

/* Number pad geometry: 4 x 3 keys, in landscape or portrait. */
static int kp_top_y(void) { return ui_flip ? 96 : 48; }
static int kp_row_h(void) { return ui_flip ? 56 : 48; }
static int kp_col_x(int c) {
    if (ui_flip) return c == 0 ? 40 : (c == 1 ? 120 : 200);
    return c == 0 ? 53 : (c == 1 ? 160 : 266);
}
static int kp_sep_x(int c) { return ui_flip ? (c == 0 ? 80 : 160) : (c == 0 ? 107 : 214); }
static int kp_box_x0(int c) {
    if (ui_flip) return c == 0 ? 2 : (c == 1 ? 82 : 162);
    return c == 0 ? 2 : (c == 1 ? 109 : 216);
}
static int kp_box_x1(int c) {
    if (ui_flip) return c == 0 ? 78 : (c == 1 ? 158 : 238);
    return c == 0 ? 104 : (c == 1 ? 211 : 317);
}

/* On-screen number pad for frequency entry: header + 4 x 3 keys. */
static void render_keypad(void) {
    static const char *const keys[4][3] = {
        {"1", "2", "3"}, {"4", "5", "6"}, {"7", "8", "9"}, {"DEL", "0", "OK"},
    };
    static const uint16_t keycol[4][3] = {
        {COL_TEXT, COL_TEXT, COL_TEXT},
        {COL_TEXT, COL_TEXT, COL_TEXT},
        {COL_TEXT, COL_TEXT, COL_TEXT},
        {COL_DIM, COL_TEXT, COL_ORANGE},
    };
    char buf[12];
    snprintf(buf, sizeof(buf), ">%s_", ui_edit);
    const char *title = "SET FREQUENCY (MHZ)";
    int tw = (int)strlen(title) * 6;
    int fw = (int)strlen(buf) * 12;
    int top = kp_top_y(), rh = kp_row_h();
    int title_y = ui_flip ? 12 : 4;
    int buf_y = ui_flip ? 32 : 18;
    for (int sy = 0; sy < ui_h; sy += STRIP_ROWS) {
        int rows = ui_h - sy < STRIP_ROWS ? ui_h - sy : STRIP_ROWS;
        for (int r = 0; r < rows; r++) {
            int y = sy + r;
            uint16_t *line = s_strip + r * ui_w;
            for (int x = 0; x < ui_w; x++) {
                uint16_t c;
                if (y < top)
                    c = COL_BG;
                else if (y == top || (y - top) % rh == 0 || x == kp_sep_x(0) || x == kp_sep_x(1))
                    c = COL_GRID;
                else
                    c = COL_HELP_BG;
                line[x] = __builtin_bswap16(c);
            }
        }
        /* Orange cursor box around the key selected by the Core keys / gamepad. */
        {
            int bx0 = kp_box_x0(kp_col);
            int bx1 = kp_box_x1(kp_col);
            int by0 = top + kp_row * rh + 2;
            int by1 = by0 + rh - 5;
            for (int rr = 0; rr < rows; rr++) {
                int y = sy + rr;
                if (y < by0 || y > by1) continue;
                uint16_t *line = s_strip + rr * ui_w;
                uint16_t o = __builtin_bswap16(COL_ORANGE);
                if (y < by0 + 2 || y > by1 - 2) {
                    for (int x = bx0; x <= bx1; x++) line[x] = o;
                } else {
                    line[bx0] = o;
                    line[bx0 + 1] = o;
                    line[bx1 - 1] = o;
                    line[bx1] = o;
                }
            }
        }
        draw_text(s_strip, sy, rows, (ui_w - tw) / 2, title_y, title, 1, COL_DIM);
        draw_text(s_strip, sy, rows, (ui_w - fw) / 2, buf_y, buf, 2, COL_ORANGE);
        for (int row = 0; row < 4; row++) {
            int ty = top + row * rh + (ui_flip ? 21 : 17);
            for (int col = 0; col < 3; col++) {
                const char *s = keys[row][col];
                int w = (int)strlen(s) * 12;
                draw_text(s_strip, sy, rows, kp_col_x(col) - w / 2, ty, s, 2, keycol[row][col]);
            }
        }
        push_strip(sy, rows);
    }
}

/* Touch calibration screen: tap the orange box at the top-left corner, then
 * the top-right corner, then the bottom-right corner. */
static void render_cal(void) {
    const char *l1 = "CALIBRATE TOUCH";
    const char *l2 = "TOUCH THE ORANGE BOX";
    const char *l3 = cal_step == 0 ? "AT THE TOP LEFT CORNER"
                     : (cal_step == 1 ? "AT THE TOP RIGHT CORNER" : "AT THE BOTTOM RIGHT CORNER");
    static const char *const steps[3] = {"STEP 1 OF 3", "STEP 2 OF 3", "STEP 3 OF 3"};
    int st = cal_step < 0 ? 0 : (cal_step > 2 ? 2 : cal_step);
    const char *l4 = steps[st];
    const char *l5 = cal_err ? "TAPS DID NOT FIT - RETRY" : "SERIAL TOUCHCAL = REDO";
    int bx0 = cal_step == 0 ? 0 : ui_w - CAL_BOX;
    int by0 = cal_step == 2 ? ui_h - CAL_BOX : 0;
    for (int sy = 0; sy < ui_h; sy += STRIP_ROWS) {
        int rows = ui_h - sy < STRIP_ROWS ? ui_h - sy : STRIP_ROWS;
        fill_strip(s_strip, rows, COL_BG);
        for (int r = 0; r < rows; r++) {
            int y = sy + r;
            if (y >= by0 && y < by0 + CAL_BOX) {
                uint16_t *line = s_strip + r * ui_w;
                for (int x = bx0; x < bx0 + CAL_BOX; x++) line[x] = __builtin_bswap16(COL_ORANGE);
            }
        }
        draw_text(s_strip, sy, rows, (ui_w - (int)strlen(l1) * 12) / 2, 70, l1, 2, COL_TRACE);
        draw_text(s_strip, sy, rows, (ui_w - (int)strlen(l2) * 12) / 2, 120, l2, 2, COL_TEXT);
        draw_text(s_strip, sy, rows, (ui_w - (int)strlen(l3) * 6) / 2, 160, l3, 1, COL_DIM);
        draw_text(s_strip, sy, rows, (ui_w - (int)strlen(l4) * 6) / 2, 178, l4, 1, COL_DIM);
        draw_text(s_strip, sy, rows, (ui_w - (int)strlen(l5) * 6) / 2, 194, l5, 1, COL_DIM);
        push_strip(sy, rows);
    }
}

/* Settings menu: extra options from the web page. Tap a row to change it;
 * tap the header to close. Keys/gamepad: D-pad moves, A/Enter changes, B/X close. */
static void render_menu(void) {
    static const char *const labels[MENU_ROWS] = {"DC FILL", "AVERAGE", "MAX HOLD", "SPAN", "PRESET", "AUDIO", "VOLUME", "ROTATE", "CALIBRATE", "CLOSE"};
    char vals[MENU_ROWS][12];
    snprintf(vals[0], sizeof(vals[0]), "%s", ui_dc_fill ? "ON" : "OFF");
    snprintf(vals[1], sizeof(vals[1]), "%s", ui_avg ? "ON" : "OFF");
    snprintf(vals[2], sizeof(vals[2]), "%s", ui_maxhold ? "ON" : "OFF");
    snprintf(vals[3], sizeof(vals[3]), "%uM", rate_span[ui_rate_idx]);
    snprintf(vals[4], sizeof(vals[4]), "%d", preset_next((int)ui_freq));
    snprintf(vals[MENU_AUDIO_ROW], sizeof(vals[MENU_AUDIO_ROW]), "%s", ui_audio ? "ON" : "OFF");
    snprintf(vals[MENU_VOL_ROW], sizeof(vals[MENU_VOL_ROW]), "%d%%", ui_vol * 10);
    snprintf(vals[MENU_ROT_ROW], sizeof(vals[MENU_ROT_ROW]), "%s", ui_flip ? "90" : "0");
    vals[MENU_CAL_ROW][0] = 0;
    vals[MENU_CLOSE_ROW][0] = 0;
    const char *title = "SETTINGS";
    int tw = (int)strlen(title) * 12;
    int sy0 = MENU_Y0 + menu_sel * MENU_RH;
    for (int sy = 0; sy < ui_h; sy += STRIP_ROWS) {
        int rows = ui_h - sy < STRIP_ROWS ? ui_h - sy : STRIP_ROWS;
        for (int r = 0; r < rows; r++) {
            int y = sy + r;
            uint16_t *line = s_strip + r * ui_w;
            for (int x = 0; x < ui_w; x++) {
                uint16_t c = COL_BG;
                if (y == 16)
                    c = COL_GRID;
                else if (y >= sy0 && y <= sy0 + MENU_RH - 2 && x >= 2 && x <= ui_w - 3) {
                    bool edge = (y < sy0 + 2) || (y > sy0 + MENU_RH - 4) || (x < 4) || (x > ui_w - 4);
                    c = edge ? COL_ORANGE : COL_HELP_BG;
                }
                line[x] = __builtin_bswap16(c);
            }
        }
        draw_text(s_strip, sy, rows, (ui_w - tw) / 2, 0, title, 2, COL_TRACE);
        for (int row = 0; row < MENU_ROWS; row++) {
            int ty = MENU_Y0 + row * MENU_RH + 5;
            draw_text(s_strip, sy, rows, 12, ty, labels[row], 2, row == menu_sel ? COL_TEXT : COL_DIM);
            int vw = (int)strlen(vals[row]) * 12;
            if (vw > 0)
                draw_text(s_strip, sy, rows, ui_w - 12 - vw, ty, vals[row], 2,
                          row == menu_sel ? COL_ORANGE : COL_DIM);
        }
        push_strip(sy, rows);
    }
}

void local_ui_calibrate(void) {
    ui_calibrating = true;
    cal_step = 0;
    cal_err = 0;
    touch_down = false;
    touch_scroll = false;
    touch_tap_tune = false;
    touch_mom = 0;
    touch_mom_frac = 0;
    ui_dirty = true;
}

/* ---- Diagnostic command (UIDBG) ------------------------------------------ */
void local_ui_debug(char *out, size_t len) {
    int n = 0;
    if (len < 32) return;
    n += snprintf(out + n, len - n, "UIDBG bus=%d err=%d heap=%u flags=%d%d%d%d%d%d%d", s_bus != NULL, s_bus_err,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), s_has_core, s_has_kb_l, s_has_kb_r,
                  s_has_gp_l, s_has_gp_r, s_has_agg, s_has_touch);
    if (s_bus) {
        n += snprintf(out + n, len - n, " found=");
        int cnt = 0;
        for (int a = 0x08; a < 0x78; a++) {
            if (i2c_master_probe(s_bus, a, 5) == ESP_OK) {
                n += snprintf(out + n, len - n, "%02x,", a);
                cnt++;
            }
        }
        if (!cnt) n += snprintf(out + n, len - n, "none");
    }
    uint8_t v = 0xFF;
    if (s_core) {
        int e = i2c_read(s_core, 0x00, &v);
        n += snprintf(out + n, len - n, " core=%d/%02x", e, v);
    }
    if (s_gp_l) {
        v = 0xFF;
        int e = i2c_read(s_gp_l, 0x00, &v);
        n += snprintf(out + n, len - n, " gpL=%d/%02x", e, v);
    }
    if (s_gp_r) {
        v = 0xFF;
        int e = i2c_read(s_gp_r, 0x00, &v);
        n += snprintf(out + n, len - n, " gpR=%d/%02x", e, v);
    }
    if (s_kb_l) {
        uint32_t k = kb_scan_half(s_kb_l);
        n += snprintf(out + n, len - n, " kbL=%06" PRIx32, k);
    }
    if (s_kb_r) {
        uint32_t k = kb_scan_half(s_kb_r);
        n += snprintf(out + n, len - n, " kbR=%06" PRIx32, k);
    }
    {
        /* Register readback self-test: written config must read back, and a
         * pattern written to the TCA9555 output latch must read back as 0xA5. */
        uint8_t c[5] = {0};
        if (s_core) i2c_read(s_core, 0x04, &c[0]);
        if (s_kb_l) {
            i2c_read(s_kb_l, 0x04, &c[1]);
            i2c_read(s_kb_l, 0x05, &c[2]);
        }
        if (s_gp_l) {
            uint8_t r = 0, pi = 0, ci = 0;
            i2c_write(s_gp_l, 0x02, 0xA5);
            i2c_read(s_gp_l, 0x02, &r);
            i2c_write(s_gp_l, 0x02, 0xA5);
            /* Pin loopback: drive P0_0 low as output, then read the input
             * port. It must read back low (0xFE) if pin sensing works. */
            i2c_write(s_gp_l, 0x02, 0xFE);
            i2c_write(s_gp_l, 0x06, 0xFE);
            i2c_read(s_gp_l, 0x00, &pi);
            i2c_write(s_gp_l, 0x06, 0xFF);
            i2c_write(s_gp_l, 0x02, 0xFF);
            i2c_read(s_gp_l, 0x06, &c[3]);
            if (s_core) {
                i2c_write(s_core, 0x02, 0xFE);
                i2c_write(s_core, 0x04, 0xFE);
                i2c_read(s_core, 0x00, &ci);
                i2c_write(s_core, 0x04, 0xFF);
                i2c_write(s_core, 0x02, 0x00);
            }
            n += snprintf(out + n, len - n, " cfg=%02x,%02x/%02x,%02x rb=%02x pin=%02x,%02x", c[0], c[1], c[2], c[3], r,
                          pi, ci);
        }
    }
    {
        int tx = 0, ty = 0, sx = 0, sy = 0;
        bool down = false;
        if (touch_read_raw(&tx, &ty, &down)) {
            touch_map(tx, ty, &sx, &sy);
            n += snprintf(out + n, len - n, " touch=%d,%d>%d,%d,%d", tx, ty, sx, sy, down);
        } else {
            n += snprintf(out + n, len - n, " touch=none");
        }
    }
    n += snprintf(out + n, len - n, " seen=%u,%u,%u,%u,%u,%u act=%d sh=%d edit=%d kp=%d cal=%d%d menu=%d/%d f=%d%d%d flip=%d boot=%d",
                  (unsigned)dbg_seen_core, (unsigned)dbg_seen_kbl, (unsigned)dbg_seen_kbr, (unsigned)dbg_seen_gpl,
                  (unsigned)dbg_seen_gpr, (unsigned)dbg_seen_touch, dbg_last_act, ui_shift, ui_editing, ui_keypad, cal_x_flip,
                  cal_y_flip, ui_menu, menu_sel, ui_dc_fill, ui_avg, ui_maxhold, ui_flip, gpio_get_level(BOOT_GPIO));
    snprintf(out + n, len - n, "\n");
}

/* ---- Init / main loop ----------------------------------------------------- */
void local_ui_run(void) {
    cal_load();
    layout_update();
    fft_re = ui_alloc(FFT_N * sizeof(float));
    fft_im = ui_alloc(FFT_N * sizeof(float));
    hann = ui_alloc(FFT_N * sizeof(float));
    tw_re = ui_alloc((FFT_N / 2) * sizeof(float));
    tw_im = ui_alloc((FFT_N / 2) * sizeof(float));
    fft_accum = ui_alloc(FFT_N * sizeof(float));
    col_db = ui_alloc(ui_w * sizeof(float));
    wf_lut = ui_alloc(256 * sizeof(uint16_t));
    ui_iq = ui_alloc(UI_CAPTURE_N * sizeof(uint32_t));
    if (!fft_re || !fft_im || !hann || !tw_re || !tw_im || !fft_accum || !col_db || !wf_lut || !ui_iq) {
        /* The serial web UI still works; keep the task alive. */
        for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    build_wf_lut();
    fft_init();

    /* Waterfall history; shorten it if memory is tight. Row stride is 320. */
    static const int wf_sizes[] = {192, 112, 72, 48, 0};
    for (unsigned i = 0; i < sizeof(wf_sizes) / sizeof(wf_sizes[0]); i++) {
        if (wf_sizes[i] == 0) {
            wf_h = wf_cap = 0;
            break;
        }
        wf_hist = ui_alloc((size_t)wf_sizes[i] * 320);
        if (wf_hist) {
            wf_cap = wf_sizes[i];
            wf_h = wf_cap < wf_max_h ? wf_cap : wf_max_h;
            break;
        }
    }
    clear_wf();

    controls_init();

    a_pcm = ui_alloc(AUD_BUF * sizeof(int16_t));
    a_iq = ui_alloc(AUD_IQ_BUF * sizeof(uint32_t));
    xTaskCreatePinnedToCore(audio_task, "sdr_audio", 4096, NULL, 2, NULL, 0);

    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << LCD_GPIO_BL,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&bl_cfg);
    gpio_set_level(LCD_GPIO_BL, 0);
    bool disp_ok = display_init();

    /* Read initial radio state. */
    if (sdr_local_lock(50)) {
        sdr_local_gain_t g;
        sdr_local_get_gain(&g);
        ui_manual = g.manual;
        ui_gain = g.code;
        ui_gain_max = g.maximum;
        ui_freq = sdr_local_get_frequency();
        sdr_local_unlock();
    }
    for (int x = 0; x < ui_w; x++) col_db[x] = UI_FLOOR_DB + UI_RANGE_DB * 0.05f;

    if (disp_ok) {
        if (ui_calibrating) {
            render_cal();
        } else {
            render_top();
            render_spec();
            render_wf();
            render_scroller();
        }
        gpio_set_level(LCD_GPIO_BL, 1);
        ui_dirty = false;
    }
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t last_poll = now, last_frame = now;

    for (;;) {
        now = (uint32_t)(esp_timer_get_time() / 1000);
        if (now - last_poll >= POLL_MS) {
            last_poll = now;
            poll_controls();
        }
        if (now - last_frame >= FRAME_MS) {
            last_frame = now;
            if (ui_calibrating) {
                if (disp_ok && ui_dirty) {
                    render_cal();
                    ui_dirty = false;
                }
            } else if (ui_menu) {
                if (disp_ok && ui_dirty) {
                    render_menu();
                    ui_dirty = false;
                }
            } else if (ui_keypad) {
                if (disp_ok && ui_dirty) {
                    render_keypad();
                    ui_dirty = false;
                }
            } else {
                bool new_data = false;
                if (!ui_paused) {
                    new_data = capture_frame();
                    if (new_data) push_wf_row();
                }
                if (disp_ok && (new_data || ui_dirty)) {
                    render_top();
                    render_spec();
                    render_wf();
                    render_scroller();
                    ui_dirty = false;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
