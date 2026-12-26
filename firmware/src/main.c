// ESP32-S3 AirPrint print server for the Epson L3151 (L3150 series).
//
// Based on ngxson/esp32-usb-to-airprint (MIT), trimmed for this printer:
// AirPrint/IPP server + URF decode + ESC/P-R (epson-l3150) driver + USB Host,
// plus the maintenance web UI (provisioning, naming, status, logs, test page,
// OTA, optional PIN) in maint.c / web_maint/.
//
// LED:  solid yellow = ready, no printer / solid green = printer attached /
//       blinking green = printing (test page or AirPrint) / fast red = last
//       job failed / blue flashes = Identify-Printer.
// BOOT button (GPIO0): twice = print an A4 test page; hold 2 s while printing
//       = cancel; hold 5 s while idle = open the pairing AP (10 min).
// AirPrint: joins the Wi-Fi from settings (NVS; .env seeds the defaults) and
//       serves IPP on port 631; the maintenance page is http://<hostname>.local/
//       (port 80, and 631).
// MODE=debug: also the debug server on port 8080 (log, crash dumps, OTA, raw).
#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "airprint_esp.h"
#include "debug.h"
#include "history.h"
#include "local_config.h"
#include "maint.h"
#include "print_job.h"
#include "settings.h"
#include "sdkconfig.h"
#include "status_led.h"
#include "usb_printer.h"
#include "wifi.h"

static const char *TAG = "main";

#define LONG_PRESS_MS 2000
#define PAIR_PRESS_MS 5000     // idle: open the pairing AP
#define DOUBLE_PRESS_MS 400     // a second press within this is a double press
#define ERROR_SHOW_MS 3000

static volatile bool s_busy;            // test page task running

static bool any_printer(void)
{
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        if (usb_printer_connected(i))
            return true;
    return false;
}

// the button's test page goes to the first printer a driver takes, -1 if none
static int test_page_slot(void)
{
    usb_printer_info_t info;
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        if (usb_printer_get_info(i, &info) && info.supported)
            return i;
    return -1;
}
static volatile bool s_airprint_busy;   // AirPrint job running
static volatile bool s_showing_error;

static void show_idle_state(void)
{
    if (s_showing_error)
        return;
    if (s_busy || s_airprint_busy)
        status_led_set(LED_BUSY);
    else if (!wifi_connected())
        status_led_set(LED_NO_WIFI);
    else
        status_led_set(any_printer() ? LED_READY : LED_WAITING);
}

static void on_printer(int slot, bool connected, const usb_printer_info_t *info)
{
    if (connected) {
        ESP_LOGI(TAG, "[%d] printer ready: %s %s", slot, info->manufacturer, info->product);
        print_job_set_printer(slot, info);
    }
    // another model, or printer 1 came or went: announce what is there
    airprint_esp_driver_changed();
    show_idle_state();
}

static void on_airprint_job(bool printing)
{
    s_airprint_busy = printing;
    show_idle_state();
}

static void print_task(void *arg)
{
    int slot = (int)(intptr_t)arg;
    print_stats_t st;
    status_led_set(LED_BUSY);
    esp_err_t err = print_job_test_page(slot, false, print_job_default_dpi(slot), &st);
    ESP_LOGI(TAG, "print job finished: %s, %lu bytes in %lu ms", esp_err_to_name(err), (unsigned long)st.bytes,
             (unsigned long)st.ms);
    history_add(HIST_SRC_BTN_TEST, err == ESP_OK ? HIST_DONE : HIST_FAILED, "", err == ESP_OK ? 1 : 0, st.bytes,
                st.ms);
    s_busy = false;
    if (err != ESP_OK) {
        s_showing_error = true;
        status_led_set(LED_ERROR);
        vTaskDelay(pdMS_TO_TICKS(ERROR_SHOW_MS));
        s_showing_error = false;
    }
    show_idle_state();
    vTaskDelete(NULL);
}

static void on_press(void)
{
    if (s_busy || s_airprint_busy) {
        ESP_LOGI(TAG, "busy; hold BOOT for 2 s to cancel");
        return;
    }
    ESP_LOGI(TAG, "single press: no action (twice = test page, hold 5 s = pairing AP)");
}

static void on_double_press(void)
{
    if (s_busy || s_airprint_busy) {
        ESP_LOGI(TAG, "busy; hold BOOT for 2 s to cancel");
        return;
    }
    int slot = test_page_slot();
    if (slot < 0) {
        ESP_LOGW(TAG, "no supported printer attached: cannot print a test page");
        return;
    }
    s_busy = true;
    // lower priority than the USB tasks; rendering is CPU heavy
    if (xTaskCreatePinnedToCore(print_task, "print", 8192, (void *)(intptr_t)slot, 4, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "cannot start print task");
        s_busy = false;
    }
}

// The second button (GPIO5): free for whatever you want it to do. Called once
// per press (debounced), on the button task: start long work in a task of its
// own.
static void on_user_button(void)
{
    ESP_LOGI(TAG, "user button (GPIO%d) pressed: no action assigned", CONFIG_USER_BUTTON_GPIO);
}

static void input_pullup(int pin)
{
    if (pin < 0)
        return;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
}

static bool is_down(int pin)
{
    return pin >= 0 && gpio_get_level(pin) == 0;   // active low
}

// 30 ms of the same level; true when the stable state changes
static bool debounce(bool down, bool *stable, int *same)
{
    if (down == *stable) {
        *same = 0;
        return false;
    }
    if (++*same < 3)
        return false;
    *stable = down;
    *same = 0;
    return true;
}

static void button_task(void *arg)
{
    input_pullup(CONFIG_PRINT_BUTTON_GPIO);
    input_pullup(CONFIG_PRINT_BUTTON2_GPIO);
    input_pullup(CONFIG_USER_BUTTON_GPIO);

    // the print buttons (BOOT and its twin): one button for the logic below
    bool down = false;
    int same = 0;
    TickType_t pressed_at = 0, released_at = 0;
    bool long_fired = false;
    bool pairing_fired = false;   // BOOT held 5 s while idle: open the pairing AP
    bool pending = false;       // a press waiting to see whether a second one follows
    // the user button
    bool user_down = false;
    int user_same = 0;
    for (int tick = 0;; tick++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (tick % 50 == 0)
            show_idle_state();      // follows the WiFi (red until connected, then green)
        if (debounce(is_down(CONFIG_PRINT_BUTTON_GPIO) || is_down(CONFIG_PRINT_BUTTON2_GPIO), &down, &same)) {
            if (down) {
                pressed_at = xTaskGetTickCount();
                long_fired = false;
                pairing_fired = false;
            } else if (!long_fired) {
                if (pending) {
                    pending = false;
                    on_double_press();
                } else {
                    pending = true;
                    released_at = xTaskGetTickCount();
                }
            }
        }
        if (pending && !down && xTaskGetTickCount() - released_at >= pdMS_TO_TICKS(DOUBLE_PRESS_MS)) {
            pending = false;
            on_press();
        }
        if (down && !long_fired && xTaskGetTickCount() - pressed_at >= pdMS_TO_TICKS(LONG_PRESS_MS)) {
            long_fired = true;
            if (s_busy || s_airprint_busy) {
                ESP_LOGW(TAG, "cancel requested");
                for (int i = 0; i < USB_PRINTER_SLOTS; i++)
                    usb_printer_cancel(i);
            }
        }
        // idle + held 5 s: open the pairing AP (10 min, keeps the station)
        if (down && !pairing_fired && !s_busy && !s_airprint_busy &&
            xTaskGetTickCount() - pressed_at >= pdMS_TO_TICKS(PAIR_PRESS_MS)) {
            pairing_fired = true;
            int rc = wifi_start_pairing();
            if (rc == 0)
                ESP_LOGI(TAG, "BOOT held 5 s: pairing AP on \"%s\" -> http://192.168.4.1/ (10 min)", SETTINGS_AP_SSID);
            else if (rc == -2)
                ESP_LOGW(TAG, "BOOT held 5 s: no Wi-Fi configured, already in the setup AP");
            else
                ESP_LOGW(TAG, "BOOT held 5 s: could not start the pairing AP");
        }

        if (debounce(is_down(CONFIG_USER_BUTTON_GPIO), &user_down, &user_same) && user_down)
            on_user_button();
    }
}

static volatile bool s_debug_server_up;

static bool device_busy(void)
{
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        if (usb_printer_job_active(i))
            return true;
    return false;
}

// a freshly updated firmware is kept once the WiFi (and in debug mode the
// debug server, the way to fix things) has worked for a while
static bool healthy(void)
{
    return wifi_connected() && (strcmp(MODE, "debug") != 0 || s_debug_server_up);
}

static void ota_confirm_task(void *arg)
{
    debug_ota_confirm(healthy, 20, 180);
    vTaskDelete(NULL);
}

void app_main(void)
{
    bool debug = strcmp(MODE, "debug") == 0;
    debug_log_start(64 * 1024);     // RAM log ring: always on (web UI /api/log); the stream server stays debug-only
    settings_init();
    history_init();
    maint_init();                   // on-chip temperature sensor (chip die temperature)
    ESP_ERROR_CHECK(status_led_init());
    status_led_set(LED_NO_WIFI);
    ESP_ERROR_CHECK(usb_printer_start(on_printer, print_job_accept));
    xTaskCreate(button_task, "button", 3072, NULL, 5, NULL);
    ESP_LOGI(TAG, "ready: press BOOT twice for a test page, hold 2 s while printing to cancel, hold 5 s for the pairing AP");

    xTaskCreate(ota_confirm_task, "ota_confirm", 3072, NULL, 2, NULL);
    // AirPrint (also runs in the setup AP: the web maintenance UI is on port 80)
    if (wifi_start() == ESP_OK) {
        if (airprint_esp_start(settings_hostname(), on_airprint_job) != ESP_OK)
            ESP_LOGE(TAG, "AirPrint failed to start (mDNS)");
        if (debug)
            s_debug_server_up = debug_server_start(device_busy) == ESP_OK;
    } else {
        ESP_LOGE(TAG, "Wi-Fi failed to start");
    }
}
