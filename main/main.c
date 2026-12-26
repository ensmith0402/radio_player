#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_sntp.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_xpt2046.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "captive_portal.h"

LV_FONT_DECLARE(lv_font_montserrat_14_cyr);

static const char *TAG = "radio_player";

#define PIN_SCK   18
#define PIN_MOSI  23
#define PIN_CS    17
#define PIN_DC    16
#define PIN_RST   5
#define PIN_BL    32
#define LCD_H_RES 320
#define LCD_V_RES 240
#define LCD_PIXEL_CLOCK_HZ (10 * 1000 * 1000)

/* --- Тач XPT2046 (аппаратный SPI2) --- */
#define TOUCH_SCK  27
#define TOUCH_CS   14
#define TOUCH_MOSI 4
#define TOUCH_MISO 13
#define TOUCH_IRQ  33

#define PROV_SSID     "Radio_ESP32"
#define PROV_PASSWORD "1234567890"

static esp_lcd_panel_io_handle_t io_handle = NULL;
static esp_lcd_panel_handle_t panel_handle = NULL;
static lv_disp_t *disp = NULL;
static esp_lcd_touch_handle_t touch_handle = NULL;

static EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

typedef struct {
    const char *name;
    const char *url;
} station_t;

static const station_t stations[] = {
    { "Русское Радио",   "https://rusradio.hostingradio.ru/rusradio128.mp3" },
    { "Дорожное Радио",  "https://dorognoe.hostingradio.ru/dorognoe" },
    { "Радио Шансон",    "https://chanson.hostingradio.ru:8041/chanson128.mp3" },
    { "Зайцев.FM Pop",   "https://abs.zaycev.fm/pop256k" },
    { "Зайцев.FM Рус",   "https://abs.zaycev.fm/rus256k" },
};
#define STATION_COUNT (sizeof(stations) / sizeof(stations[0]))

static int current_station = -1;
static bool is_playing = false;
static int volume = 50;

static lv_obj_t *time_lbl = NULL;
static lv_obj_t *date_lbl = NULL;
static lv_obj_t *wifi_lbl = NULL;
static lv_obj_t *now_playing_lbl = NULL;
static lv_obj_t *station_list = NULL;
static lv_obj_t *play_btn_lbl = NULL;
static lv_obj_t *vol_lbl = NULL;

static void lcd_init(void)
{
    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_SCK,
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * 20 * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_DC,
        .cs_gpio_num = PIN_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 3,
        .trans_queue_depth = 4,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_config, &panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_handle, false));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_handle, false));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_handle, false, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    gpio_config_t bl_cfg = {
        .pin_bit_mask = (1ULL << PIN_BL),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&bl_cfg);
    gpio_set_level(PIN_BL, 1);
}

static void touch_init(void)
{
    spi_bus_config_t touch_buscfg = {
        .sclk_io_num = TOUCH_SCK,
        .mosi_io_num = TOUCH_MOSI,
        .miso_io_num = TOUCH_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 64,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &touch_buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t tp_io_config = ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG(TOUCH_CS);
    tp_io_config.spi_mode = 0;
    tp_io_config.pclk_hz = 1 * 1000 * 1000;

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &tp_io_config, &tp_io_handle));

    esp_lcd_touch_config_t tp_cfg = {0};
    tp_cfg.x_max = LCD_H_RES;
    tp_cfg.y_max = LCD_V_RES;
    tp_cfg.rst_gpio_num = GPIO_NUM_NC;
    tp_cfg.int_gpio_num = GPIO_NUM_NC;

    ESP_LOGI(TAG, "Initialize touch controller XPT2046");
    ESP_ERROR_CHECK(esp_lcd_touch_new_spi_xpt2046(tp_io_handle, &tp_cfg, &touch_handle));
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x[1], y[1], strength[1];
    uint8_t count = 0;

    esp_lcd_touch_read_data(touch_handle);
    bool pressed = esp_lcd_touch_get_coordinates(touch_handle, x, y, strength, &count, 1);

    if (pressed && count > 0) {
        data->point.x = x[0];
        data->point.y = y[0];
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}



static void lvgl_init(void)
{
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));

    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = LCD_H_RES * 20,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .rotation = {
            .swap_xy = true,
            .mirror_x = true,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,
        },
    };
    disp = lvgl_port_add_disp(&disp_cfg);

    touch_init();

    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp = disp,
        .handle = touch_handle,
    };
    lvgl_port_add_touch(&touch_cfg);
    ESP_LOGI(TAG, "LVGL + touch initialized");
}

static void apply_dark_theme(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x101820), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, lv_color_white(), 0);
}

static void show_status(const char *text)
{
    lvgl_port_lock(0);
    lv_obj_t *scr = lv_scr_act();
    lv_obj_clean(scr);
    apply_dark_theme(scr);

    lv_obj_t *lbl = lv_label_create(scr);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    lvgl_port_unlock();
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t root_handler(httpd_req_t *req)
{
    const char *html =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Radio ESP32 Setup</title></head><body>"
        "<h2>Wi-Fi Setup</h2>"
        "<p><a href='/scan'><button>Scan networks</button></a></p>"
        "<form action='/connect' method='post'>"
        "SSID: <input name='ssid'><br>"
        "Pass: <input name='pass' type='password'><br>"
        "<button type='submit'>Connect</button></form></body></html>";
    httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t scan_handler(httpd_req_t *req)
{
    wifi_scan_config_t scan_cfg = { .show_hidden = false };
    if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) {
        httpd_resp_send(req, "Scan failed", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n > 20) n = 20;
    wifi_ap_record_t *ap = calloc(n, sizeof(wifi_ap_record_t));
    esp_wifi_scan_get_ap_records(&n, ap);

    char *html = malloc(4096);
    int pos = snprintf(html, 4096,
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Scan</title></head><body><h2>Networks</h2><ul>");
    for (int i = 0; i < n; i++) {
        const char *ssid_esc = (const char *)ap[i].ssid;
        pos += snprintf(html + pos, 4096 - pos,
            "<li><a href='/select?ssid=%s'>%s</a> (%d dBm)</li>",
            ssid_esc, ssid_esc, ap[i].rssi);
    }
    pos += snprintf(html + pos, 4096 - pos,
        "</ul><p><a href='/'>Back</a></p></body></html>");
    httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    free(html);
    free(ap);
    return ESP_OK;
}

static esp_err_t select_handler(httpd_req_t *req)
{
    char query[128] = {0}, ssid[64] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "ssid", ssid, sizeof(ssid));
    }
    char html[1024];
    snprintf(html, sizeof(html),
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Connect</title></head><body><h2>Connect to %s</h2>"
        "<form action='/connect' method='post'>"
        "<input type='hidden' name='ssid' value='%s'>"
        "Pass: <input name='pass' type='password'><br>"
        "<button type='submit'>Connect</button></form></body></html>",
        ssid, ssid);
    httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t connect_handler(httpd_req_t *req)
{
    char buf[128] = {0};
    if (httpd_req_recv(req, buf, sizeof(buf) - 1) <= 0) return ESP_FAIL;

    char ssid[32] = {0}, pass[64] = {0};
    char *p = strstr(buf, "ssid=");
    if (p) {
        p += 5;
        char *amp = strchr(p, '&');
        int n = amp ? (amp - p) : strlen(p);
        if (n > 31) n = 31;
        memcpy(ssid, p, n);
    }
    p = strstr(buf, "pass=");
    if (p) {
        p += 5;
        int n = strlen(p);
        if (n > 63) n = 63;
        memcpy(pass, p, n);
    }

    wifi_config_t sta_cfg = {0};
    strncpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, pass, sizeof(sta_cfg.sta.password) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    esp_wifi_connect();

    httpd_resp_send(req, "Connecting...", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}


/* --- Управление плеером через веб --- */
static int current_volume = 50;
static bool player_playing = false;
static volatile uint32_t bytes_received = 0;
static volatile uint32_t stream_kbps = 0;
static lv_obj_t *station_btns[STATION_COUNT] = {0};
static TaskHandle_t radio_task_handle = NULL;

static void radio_task(void *arg)
{
    int idx = (int)(intptr_t)arg;
    if (idx < 0 || idx >= STATION_COUNT) {
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "Radio task start: %s -> %s", stations[idx].name, stations[idx].url);

    esp_http_client_config_t cfg = {
        .url = stations[idx].url,
        .timeout_ms = 10000,
        .buffer_size = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "http client init failed");
        radio_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "http open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        radio_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "HTTP status: %d", status);

    char buf[512];
    bytes_received = 0;
    while (player_playing) {
        int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n <= 0) {
            ESP_LOGW(TAG, "stream read end/err: %d", n);
            break;
        }
        bytes_received += n;
        static uint32_t last_sec = 0, last_bytes = 0;
        uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS / 1000;
        if (now != last_sec) {
            stream_kbps = (bytes_received - last_bytes) * 8 / 1000;
            last_bytes = bytes_received;
            last_sec = now;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    esp_http_client_close(client);
    stream_kbps = 0;
    esp_http_client_cleanup(client);
    radio_task_handle = NULL;
    ESP_LOGI(TAG, "Radio task stop");
    vTaskDelete(NULL);
}

static void start_station(int idx)
{
    if (idx < 0 || idx >= STATION_COUNT) return;
    if (radio_task_handle) {
        player_playing = false;
        vTaskDelay(pdMS_TO_TICKS(200));
        radio_task_handle = NULL;
    }
    current_station = idx;
    player_playing = true;
    xTaskCreate(radio_task, "radio", 8192, (void *)(intptr_t)idx, 4, &radio_task_handle);
    if (now_playing_lbl) {
        lv_label_set_text_fmt(now_playing_lbl, "Playing: %s", stations[idx].name);
    }
    for (int i = 0; i < STATION_COUNT; i++) {
        if (station_btns[i]) lv_obj_set_style_bg_color(station_btns[i], lv_color_hex(0x243444), 0);
    }
    if (station_btns[idx]) lv_obj_set_style_bg_color(station_btns[idx], lv_color_hex(0x2E6B3E), 0);
    ESP_LOGI(TAG, "Start station: %s", stations[idx].name);
}

static esp_err_t play_handler(httpd_req_t *req)
{
    char query[64] = {0}, id_str[8] = {0};
    int idx = 0;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "id", id_str, sizeof(id_str)) == ESP_OK) {
            idx = atoi(id_str);
        }
    }
    start_station(idx);
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t pause_handler(httpd_req_t *req)
{
    player_playing = !player_playing;
    if (now_playing_lbl) {
        if (current_station >= 0) {
            lv_label_set_text_fmt(now_playing_lbl, "%s: %s",
                player_playing ? "Playing" : "Paused", stations[current_station].name);
        } else {
            lv_label_set_text(now_playing_lbl, player_playing ? "Playing" : "Paused");
        }
    }
    httpd_resp_send(req, player_playing ? "PLAY" : "PAUSE", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t next_handler(httpd_req_t *req)
{
    int next = (current_station < 0) ? 0 : (current_station + 1) % STATION_COUNT;
    start_station(next);
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t prev_handler(httpd_req_t *req)
{
    int prev = (current_station <= 0) ? STATION_COUNT - 1 : current_station - 1;
    start_station(prev);
    httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t vol_handler(httpd_req_t *req)
{
    char query[32] = {0}, dir[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "dir", dir, sizeof(dir));
    }
    if (strcmp(dir, "up") == 0 && current_volume <= 90) current_volume += 10;
    else if (strcmp(dir, "down") == 0 && current_volume >= 10) current_volume -= 10;
    if (vol_lbl) lv_label_set_text_fmt(vol_lbl, "Vol %d", current_volume);
    char resp[16];
    snprintf(resp, sizeof(resp), "%d", current_volume);
    httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    char resp[256];
    snprintf(resp, sizeof(resp),
        "{\"station\":\"%s\",\"playing\":%s,\"volume\":%d,\"bytes\":%lu,\"kbps\":%lu}",
        current_station >= 0 ? stations[current_station].name : "",
        player_playing ? "true" : "false",
        current_volume,
        (unsigned long)bytes_received,
        (unsigned long)stream_kbps);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static void sync_time(void)
{
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_init();
    setenv("TZ", "MSK-3", 1);
    tzset();
}

static void update_now_playing(void)
{
    if (!now_playing_lbl) return;
    if (current_station < 0) {
        lv_label_set_text(now_playing_lbl, "Not playing");
    } else if (is_playing) {
        lv_label_set_text_fmt(now_playing_lbl, "Playing: %s", stations[current_station].name);
    } else {
        lv_label_set_text_fmt(now_playing_lbl, "Paused: %s", stations[current_station].name);
    }
}

static void on_station_clicked(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(btn);
    current_station = idx;
    is_playing = true;
    update_now_playing();
    ESP_LOGI(TAG, "Selected station: %s", stations[idx].name);
}

static void on_prev_clicked(lv_event_t *e)
{
    if (STATION_COUNT == 0) return;
    if (current_station < 0) current_station = 0;
    else current_station = (current_station + STATION_COUNT - 1) % STATION_COUNT;
    is_playing = true;
    update_now_playing();
}

static void on_next_clicked(lv_event_t *e)
{
    if (STATION_COUNT == 0) return;
    current_station = (current_station + 1) % STATION_COUNT;
    is_playing = true;
    update_now_playing();
}

static void on_play_pause_clicked(lv_event_t *e)
{
    is_playing = !is_playing;
    if (play_btn_lbl) {
        lv_label_set_text(play_btn_lbl, is_playing ? "||" : ">");
    }
    update_now_playing();
}

static void on_vol_down_clicked(lv_event_t *e)
{
    if (volume >= 10) volume -= 10;
    if (vol_lbl) lv_label_set_text_fmt(vol_lbl, "Vol %d", volume);
}

static void on_vol_up_clicked(lv_event_t *e)
{
    if (volume <= 90) volume += 10;
    if (vol_lbl) lv_label_set_text_fmt(vol_lbl, "Vol %d", volume);
}

static lv_obj_t *make_btn(lv_obj_t *parent, const char *text, lv_event_cb_t cb, int w)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, w, 28);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x243444), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x3A5A7A), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_radius(btn, 4, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14_cyr, 0);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    return btn;
}

static void create_main_screen(void)
{
    lvgl_port_lock(0);
    lv_obj_t *scr = lv_scr_act();
    lv_obj_clean(scr);
    apply_dark_theme(scr);

    time_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(time_lbl, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(time_lbl, lv_color_white(), 0);
    lv_label_set_text(time_lbl, "--:--:--");
    lv_obj_align(time_lbl, LV_ALIGN_TOP_LEFT, 8, 4);

    date_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(date_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(date_lbl, lv_color_hex(0xA0B0C0), 0);
    lv_label_set_text(date_lbl, "--.--.----");
    lv_obj_align(date_lbl, LV_ALIGN_TOP_LEFT, 12, 48);

    wifi_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(wifi_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(wifi_lbl, lv_color_hex(0x80E080), 0);
    lv_label_set_text(wifi_lbl, "Wi-Fi: OK");
    lv_obj_align(wifi_lbl, LV_ALIGN_TOP_RIGHT, -8, 8);

    now_playing_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(now_playing_lbl, &lv_font_montserrat_14_cyr, 0);
    lv_obj_set_style_text_color(now_playing_lbl, lv_color_hex(0xE0C080), 0);
    lv_label_set_text(now_playing_lbl, "Not playing");
    lv_obj_align(now_playing_lbl, LV_ALIGN_TOP_RIGHT, -8, 48);

    station_list = lv_list_create(scr);
    lv_obj_set_size(station_list, 304, 134);
    lv_obj_align(station_list, LV_ALIGN_TOP_LEFT, 8, 70);
    lv_obj_set_style_bg_color(station_list, lv_color_hex(0x1C2836), 0);
    lv_obj_set_style_bg_opa(station_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(station_list, 1, 0);
    lv_obj_set_style_border_color(station_list, lv_color_hex(0x304050), 0);
    lv_obj_set_style_pad_all(station_list, 2, 0);
    lv_obj_set_style_text_color(station_list, lv_color_white(), 0);
    lv_obj_set_style_width(station_list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(station_list, lv_color_hex(0x80A0C0), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(station_list, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(station_list, 2, LV_PART_SCROLLBAR);

    for (int i = 0; i < STATION_COUNT; i++) {
        lv_obj_t *btn = lv_list_add_btn(station_list, NULL, stations[i].name);
        station_btns[i] = btn;
        lv_obj_set_user_data(btn, (void *)(intptr_t)i);
        lv_obj_add_event_cb(btn, on_station_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_set_style_text_font(btn, &lv_font_montserrat_14_cyr, 0);
        lv_obj_set_style_text_color(btn, lv_color_white(), 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x243444), 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x3A5A7A), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_style_pad_ver(btn, 3, 0);
        lv_obj_set_style_pad_hor(btn, 6, 0);

        lv_obj_t *lbl = lv_obj_get_child(btn, 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
            lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14_cyr, 0);
            lv_label_set_long_mode(lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
        }
    }

    lv_obj_t *prev_btn = make_btn(scr, "|<", on_prev_clicked, 40);
    lv_obj_align(prev_btn, LV_ALIGN_BOTTOM_LEFT, 8, -8);

    lv_obj_t *play_btn = make_btn(scr, ">", on_play_pause_clicked, 56);
    lv_obj_align(play_btn, LV_ALIGN_BOTTOM_LEFT, 56, -8);
    play_btn_lbl = lv_obj_get_child(play_btn, 0);

    lv_obj_t *next_btn = make_btn(scr, ">|", on_next_clicked, 40);
    lv_obj_align(next_btn, LV_ALIGN_BOTTOM_LEFT, 120, -8);

    lv_obj_t *vdown = make_btn(scr, "-", on_vol_down_clicked, 32);
    lv_obj_align(vdown, LV_ALIGN_BOTTOM_RIGHT, -120, -8);

    vol_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(vol_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(vol_lbl, lv_color_hex(0xE0C080), 0);
    lv_label_set_text_fmt(vol_lbl, "Vol %d", volume);
    lv_obj_align(vol_lbl, LV_ALIGN_BOTTOM_RIGHT, -70, -14);

    lv_obj_t *vup = make_btn(scr, "+", on_vol_up_clicked, 32);
    lv_obj_align(vup, LV_ALIGN_BOTTOM_RIGHT, -8, -8);

    lvgl_port_unlock();
}

static void clock_task(void *arg)
{
    while (1) {
        time_t now;
        struct tm tm;
        time(&now);
        localtime_r(&now, &tm);

        char tbuf[32], dbuf[32];
        strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm);
        strftime(dbuf, sizeof(dbuf), "%d.%m.%Y", &tm);

        lvgl_port_lock(0);
        if (time_lbl) lv_label_set_text(time_lbl, tbuf);
        if (date_lbl) lv_label_set_text(date_lbl, dbuf);
        if (now_playing_lbl && current_station >= 0) {
            lv_label_set_text_fmt(now_playing_lbl, "%s: %s",
                is_playing ? "Playing" : "Paused",
                stations[current_station].name);
        }
        /* Обновить текст активной кнопки в списке: имя + kbps */
        if (current_station >= 0 && station_btns[current_station]) {
            lv_obj_t *lbl = lv_obj_get_child(station_btns[current_station], 0);
            if (lbl) {
                lv_label_set_text_fmt(lbl, "%s   %lu kbps",
                    stations[current_station].name,
                    (unsigned long)stream_kbps);
            }
        }
        lvgl_port_unlock();

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}




#define BTN_PLAY 4
#define BTN_NEXT 33

static void buttons_init(void)
{
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BTN_PLAY) | (1ULL << BTN_NEXT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn_cfg);
}

static void buttons_task(void *arg)
{
    int last_play = 1, last_next = 1;
    while (1) {
        int play = gpio_get_level(BTN_PLAY);
        int next = gpio_get_level(BTN_NEXT);
        if (last_play == 1 && play == 0) {
            ESP_LOGI(TAG, "BTN PLAY pressed");
            on_play_pause_clicked(NULL);
        }
        if (last_next == 1 && next == 0) {
            ESP_LOGI(TAG, "BTN NEXT pressed");
            on_next_clicked(NULL);
        }
        last_play = play;
        last_next = next;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}


static httpd_handle_t g_http_server = NULL;

static esp_err_t tone_handler(httpd_req_t *req);

static httpd_handle_t start_http_server(void)
{
    if (g_http_server) return g_http_server;

    httpd_config_t http_config = HTTPD_DEFAULT_CONFIG();
    http_config.uri_match_fn = httpd_uri_match_wildcard;
    http_config.max_uri_handlers = 24;
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &http_config));

    static const httpd_uri_t root_uri = { .uri = "/", .method = HTTP_GET, .handler = root_handler };
    static const httpd_uri_t scan_uri = { .uri = "/scan", .method = HTTP_GET, .handler = scan_handler };
    static const httpd_uri_t select_uri = { .uri = "/select", .method = HTTP_GET, .handler = select_handler };
    static const httpd_uri_t connect_uri = { .uri = "/connect", .method = HTTP_POST, .handler = connect_handler };
    static const httpd_uri_t play_uri = { .uri = "/play", .method = HTTP_GET, .handler = play_handler };
    static const httpd_uri_t pause_uri = { .uri = "/pause", .method = HTTP_GET, .handler = pause_handler };
    static const httpd_uri_t next_uri = { .uri = "/next", .method = HTTP_GET, .handler = next_handler };
    static const httpd_uri_t prev_uri = { .uri = "/prev", .method = HTTP_GET, .handler = prev_handler };
    static const httpd_uri_t vol_uri = { .uri = "/vol", .method = HTTP_GET, .handler = vol_handler };
    static const httpd_uri_t status_uri = { .uri = "/status", .method = HTTP_GET, .handler = status_handler };
    static const httpd_uri_t tone_uri = { .uri = "/tone", .method = HTTP_GET, .handler = tone_handler };

    httpd_register_uri_handler(server, &root_uri);
    httpd_register_uri_handler(server, &scan_uri);
    httpd_register_uri_handler(server, &select_uri);
    httpd_register_uri_handler(server, &connect_uri);
    httpd_register_uri_handler(server, &play_uri);
    httpd_register_uri_handler(server, &pause_uri);
    httpd_register_uri_handler(server, &next_uri);
    httpd_register_uri_handler(server, &prev_uri);
    httpd_register_uri_handler(server, &vol_uri);
    httpd_register_uri_handler(server, &status_uri);
    httpd_register_uri_handler(server, &tone_uri);

    captive_portal_register(server, NULL);
    g_http_server = server;
    return server;
}



/* --- I2S + тестовый тон 440 Гц --- */
#include "driver/i2s_std.h"
#include "math.h"

#define I2S_BCLK 26
#define I2S_LRC  25
#define I2S_DIN  22

static i2s_chan_handle_t tx_chan = NULL;
static volatile bool tone_enabled = false;
static TaskHandle_t tone_task_handle = NULL;

static void i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_chan, NULL));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(44100),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_BCLK,
            .ws = I2S_LRC,
            .dout = I2S_DIN,
            .din = I2S_GPIO_UNUSED,
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_chan, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_chan));
    ESP_LOGI(TAG, "I2S initialized (BCLK=%d, LRC=%d, DIN=%d)", I2S_BCLK, I2S_LRC, I2S_DIN);
}

static void tone_task(void *arg)
{
    const int sample_rate = 44100;
    const float freq = 440.0f;
    const int buf_samples = 256;
    int16_t *buf = malloc(buf_samples * 2 * sizeof(int16_t));
    if (!buf) {
        vTaskDelete(NULL);
        return;
    }
    float phase = 0.0f;
    float phase_inc = 2.0f * 3.14159265f * freq / sample_rate;

    while (1) {
        if (!tone_enabled) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        for (int i = 0; i < buf_samples; i++) {
            int16_t s = (int16_t)(sinf(phase) * 8000);
            phase += phase_inc;
            if (phase > 2.0f * 3.14159265f) phase -= 2.0f * 3.14159265f;
            buf[i * 2] = s;
            buf[i * 2 + 1] = s;
        }
        size_t written = 0;
        i2s_channel_write(tx_chan, buf, buf_samples * 2 * sizeof(int16_t), &written, portMAX_DELAY);
    }
}

static void start_tone(bool on)
{
    tone_enabled = on;
    if (on && !tone_task_handle) {
        xTaskCreate(tone_task, "tone", 4096, NULL, 5, &tone_task_handle);
    }
    ESP_LOGI(TAG, "Tone %s", on ? "ON" : "OFF");
}

static esp_err_t tone_handler(httpd_req_t *req)
{
    char query[32] = {0}, st[8] = {0};
    bool on = true;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "on", st, sizeof(st)) == ESP_OK) {
            on = (atoi(st) != 0);
        }
    }
    start_tone(on);
    httpd_resp_send(req, on ? "TONE ON" : "TONE OFF", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

void app_main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    lcd_init();
    lvgl_init();
    i2s_init();
    buttons_init();
    vTaskDelay(pdMS_TO_TICKS(500));

    wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
        ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
        IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_config_t sta_cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &sta_cfg) == ESP_OK && sta_cfg.sta.ssid[0]) {
        ESP_LOGI(TAG, "Trying saved SSID: %s", sta_cfg.sta.ssid);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
        esp_wifi_connect();
        EventBits_t bits = xEventGroupWaitBits(wifi_event_group,
            WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(10000));
        if (bits & WIFI_CONNECTED_BIT) goto connected;
        ESP_LOGI(TAG, "Saved network failed, starting AP");
    }

    wifi_config_t ap_cfg = {
        .ap = {
            .ssid = PROV_SSID,
            .ssid_len = strlen(PROV_SSID),
            .password = PROV_PASSWORD,
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    show_status("Wi-Fi Setup\nConnect to Radio_ESP32\nOpen http://192.168.4.1");
    start_http_server();

    show_status("Connecting to Wi-Fi...");

    EventBits_t bits = xEventGroupWaitBits(wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    if (!(bits & WIFI_CONNECTED_BIT)) {
        show_status("Wi-Fi connect failed\nReboot to retry");
        return;
    }

connected:
    start_http_server();
    sync_time();
    vTaskDelay(pdMS_TO_TICKS(2000));

    create_main_screen();
    xTaskCreate(buttons_task, "buttons", 4096, NULL, 5, NULL);
    xTaskCreate(clock_task, "clock", 4096, NULL, 5, NULL);
}
