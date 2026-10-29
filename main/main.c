#include <stdio.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lcd_panel_ops.h"
#include "lvgl.h"
#include "draw/sw/lv_draw_sw_utils.h"
#include "board.h"
#include "state.h"
#include "persist.h"
#include "ui.h"
#include "network.h"
#include "ntp.h"
#include "webserver.h"
#include "weather.h"
#include "tipboard_mqtt.h"
#include "backlight_policy.h"
#include <time.h>

static const char *TAG = "tipboard";

static esp_lcd_touch_handle_t s_touch = NULL;

/* Thread-safe state→UI marshalling: API calls on Core 1 set this flag,
 * the LVGL timer on Core 0 picks it up and calls ui_update(). */
static atomic_bool s_state_dirty = false;
static atomic_bool s_mqtt_dirty = false;  /* deferred MQTT publish — avoids reentrant publish from the MQTT event task */
static int s_time_update_counter = 0;

/* Off-hours backlight: fully off, a tap wakes it for BACKLIGHT_WAKE_US.
 * All of this runs in the LVGL task (touch cb + 1 s timer), so no locking. */
#define BACKLIGHT_WAKE_US (30LL * 1000 * 1000)
static int64_t s_wake_until_us = 0;
static int s_backlight_applied = -1;  /* last value written; -1 = force first write */
static bool s_swallow_touch = false;  /* eat the tap that woke a dark screen */

/* Recompute and apply the backlight, writing the LEDC duty only on change —
 * re-writing an unchanged duty every cycle is pointless churn on the PWM. */
static void backlight_apply(void)
{
    const device_config_t *cfg = config_get();
    bool time_valid = ntp_is_synced();
    int hour = 0;
    if (time_valid) {
        time_t now;
        time(&now);
        struct tm ti;
        localtime_r(&now, &ti);
        hour = ti.tm_hour;
    }
    bool woken = esp_timer_get_time() < s_wake_until_us;
    uint8_t target = backlight_target_pct(time_valid, hour,
                                          cfg->dim_start_hour, cfg->dim_end_hour,
                                          cfg->brightness, cfg->dim_brightness, woken);
    if (target != s_backlight_applied) {
        board_backlight_set(target);
        s_backlight_applied = target;
    }
}

/* ── LVGL display flush callback ── */
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel = lv_display_get_user_data(disp);

#ifdef BOARD_CYD
    /* SPI ILI9341 needs byte-swapped RGB565 (big-endian) */
    uint32_t size = (area->x2 - area->x1 + 1) * (area->y2 - area->y1 + 1);
    lv_draw_sw_rgb565_swap(px_map, size);
#endif

    esp_lcd_panel_draw_bitmap(panel,
        area->x1, area->y1,
        area->x2 + 1, area->y2 + 1,
        px_map);
    lv_display_flush_ready(disp);
}

/* ── LVGL touch read callback ── */
static void lvgl_touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    if (s_touch == NULL) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    esp_lcd_touch_read_data(s_touch);

    esp_lcd_touch_point_data_t tp_data[1];
    uint8_t count = 0;
    esp_lcd_touch_get_data(s_touch, tp_data, &count, 1);

    if (count > 0) {
        /* During off hours any touch (re)starts the wake window. If the screen
         * was dark, swallow that tap so waking it doesn't also press a button. */
        bool was_dark = (s_backlight_applied == 0);
        s_wake_until_us = esp_timer_get_time() + BACKLIGHT_WAKE_US;
        if (was_dark) {
            s_swallow_touch = true;
            backlight_apply();
        }
        if (s_swallow_touch) {
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
#ifdef BOARD_CYD
        /* Rotate touch from native portrait (240x320) to landscape (320x240) */
        data->point.x = 319 - tp_data[0].y;
        data->point.y = tp_data[0].x;
#else
        data->point.x = tp_data[0].x;
        data->point.y = tp_data[0].y;
#endif
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        s_swallow_touch = false;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ── LVGL tick callback (2ms) ── */
static void lvgl_tick_cb(void *arg)
{
    lv_tick_inc(2);
}

/* ── State change callback — may run from any task ── */
static void on_state_change(const status_state_t *new_state, void *user_data)
{
    /* Runs from any task (httpd / MQTT / LVGL). WS push is async + thread-safe,
     * so it stays here for immediacy. MQTT publish is DEFERRED to the LVGL timer:
     * calling esp_mqtt_client_publish() from inside the MQTT event handler (the
     * command path lands here) is reentrant into the mqtt task and can stall it. */
    s_state_dirty = true;
    s_mqtt_dirty = true;
    webserver_notify_clients();
}

/* ── 1-second LVGL timer: state tick + timer + time + WiFi display ── */
static void one_second_lv_timer_cb(lv_timer_t *timer)
{
    /* Pick up state changes from API/MQTT (cross-task) */
    if (atomic_exchange(&s_state_dirty, false)) {
        status_state_t snap;
        state_get_copy(&snap);
        ui_update(&snap);
    }
    /* Deferred MQTT publish (decoupled from the MQTT event task — see on_state_change) */
    if (atomic_exchange(&s_mqtt_dirty, false)) {
        tipboard_mqtt_publish_state();
    }
    /* Apply any calendar update stashed by the MQTT task (LVGL-task-only render) */
    ui_apply_pending_calendar();

    state_tick();

    /* Off hours: backlight fully off unless a tap woke it (checked every second
     * so a 30 s wake ends on time; only writes on change). */
    backlight_apply();

    status_state_t snap;
    state_get_copy(&snap);
    int32_t seconds = state_timer_get_seconds();
    ui_update_timer(seconds, snap.timer_type);

    /* Update clock + WiFi status every 30 seconds */
    if (++s_time_update_counter >= 30) {
        s_time_update_counter = 0;

        char time_str[16], date_str[16];
        ntp_get_time_str(time_str, sizeof(time_str));
        ntp_get_date_str(date_str, sizeof(date_str));
        ui_update_time(time_str, date_str);

        wifi_state_t ws = network_get_state();
        bool connected = (ws == WIFI_STATE_CONNECTED);
        ui_update_wifi_status(network_get_ip(), connected,
                              connected ? network_get_rssi_percent() : -1);

        /* Weather display */
        weather_data_t w;
        weather_get_copy(&w);
        ui_update_weather(w.temp_f, weather_code_icon(w.weather_code),
                          w.precip_chance, w.valid);

    }
}

/* ── LVGL task — Core 0, dedicated ── */
static void lvgl_task(void *pvParameters)
{
    ESP_LOGI(TAG, "LVGL task started on core %d", xPortGetCoreID());

    while (1) {
        uint32_t time_till_next = lv_timer_handler();
        if (time_till_next < 2) time_till_next = 2;
        vTaskDelay(pdMS_TO_TICKS(time_till_next));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Tipboard Phase 2A starting...");

    /* ── Hardware init ── */
    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(board_display_init(&panel));
    ESP_ERROR_CHECK(board_backlight_init());

    esp_lcd_touch_handle_t touch = NULL;
    esp_err_t touch_err = board_touch_init(&touch);
    if (touch_err == ESP_OK) {
        s_touch = touch;
        ESP_LOGI(TAG, "Touch initialized");
    } else {
        ESP_LOGW(TAG, "Touch init failed (0x%x), continuing without touch", touch_err);
    }

    /* ── LVGL init ── */
    lv_init();

#ifdef BOARD_CYD
    /* CYD: create with native portrait size, LVGL rotates to landscape */
    lv_display_t *disp = lv_display_create(BOARD_DISP_NATIVE_H, BOARD_DISP_NATIVE_V);
#else
    lv_display_t *disp = lv_display_create(BOARD_DISP_H_RES, BOARD_DISP_V_RES);
#endif
    lv_display_set_flush_cb(disp, lvgl_flush_cb);
    lv_display_set_user_data(disp, panel);

#ifdef BOARD_CYD
    /* CYD: rotate display to landscape via LVGL (not panel swap_xy) */
    lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_90);
#endif

    /* Draw buffers must be DMA-capable */
    int buf_lines = (BOARD_DISP_V_RES >= 600) ? 50 : 20;
    size_t buf_size = BOARD_DISP_H_RES * buf_lines * sizeof(lv_color_t);
    void *buf1 = heap_caps_malloc(buf_size, MALLOC_CAP_DMA);
    void *buf2 = heap_caps_malloc(buf_size, MALLOC_CAP_DMA);
    assert(buf1 && buf2);
    lv_display_set_buffers(disp, buf1, buf2, buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_touch_cb);

    const esp_timer_create_args_t tick_args = {
        .callback = lvgl_tick_cb,
        .name = "lvgl_tick",
    };
    esp_timer_handle_t tick_timer;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 2000));

    /* ── Config + State init ── */
    ESP_ERROR_CHECK(persist_init());  /* Mount LittleFS first — config and state both need it */
    config_init();  /* Load device config from LittleFS (must be before state_init) */
    ESP_ERROR_CHECK(state_init());
    state_register_change_cb(on_state_change, NULL);

    /* ── UI init ── */
    ESP_ERROR_CHECK(ui_init());
    status_state_t init_snap;
    state_get_copy(&init_snap);
    ui_update(&init_snap);

    /* ── 1-second LVGL timer ── */
    lv_timer_create(one_second_lv_timer_cb, 1000, NULL);

    /* ── Backlight on ── */
    board_backlight_set(100);

    /* ── LVGL task on Core 0 ── */
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8192, NULL, 5, NULL, 0);

    /* ── Network init (WiFi + NTP) ── */
    ESP_ERROR_CHECK(network_init());

    /* WiFi credentials come from NVS (captive-portal setup), never from the
     * firmware binary — see CMakeLists.txt. If NVS has none, network_wifi_connect
     * brings up the AP setup portal. */
    /* Don't swallow the result: on the P4 a transient esp_hosted/SDIO failure
     * can leave the device with no WiFi and no AP fallback — log it loudly so
     * it isn't an invisible "web/MQTT never came up" mystery. NTP/HTTP/MQTT
     * below still start and recover if WiFi comes up later. */
    esp_err_t wifi_err = network_wifi_connect();
    if (wifi_err != ESP_OK) {
        ESP_LOGE(TAG, "network_wifi_connect failed: %s — running without WiFi until recovery",
                 esp_err_to_name(wifi_err));
    }
    ntp_init();

    /* ── HTTP server (starts immediately, serves once WiFi connects) ── */
    webserver_start();

    /* ── MQTT (connects to Mosquitto broker for HA integration) ──
     * MQTT client has built-in auto-reconnect with backoff. */
    tipboard_mqtt_init();

    /* ── Weather polling (fetches every 15 min on Core 1) ── */
    weather_init();

    ESP_LOGI(TAG, "Tipboard Phase 2C running");
}
