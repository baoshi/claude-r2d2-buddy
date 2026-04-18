#include "common.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "MAIN";

// Shared globals
QueueHandle_t g_claude_rx_queue;
QueueHandle_t g_r2d2_tx_queue;
volatile bool g_claude_connected = false;
volatile bool g_r2d2_connected   = false;
uint8_t       g_sphero_seq       = 0;

// ─── NimBLE host task ─────────────────────────────────────────────────────────
void nimble_host_task(void *param)
{
    nimble_port_run();          // blocks until nimble_port_stop()
    nimble_port_freertos_deinit();
}

// ─── NimBLE sync callback (called when host+controller are ready) ─────────────
static void on_nimble_sync(void)
{
    ESP_LOGI(TAG, "NimBLE synced — starting peripheral + central");
    ble_hs_util_ensure_addr(0);

    // Start NUS peripheral advertising (for Claude)
    extern void nus_start_advertising(void);
    nus_start_advertising();

    // Start scanning for R2-D2
    extern void r2d2_start_scan(void);
    r2d2_start_scan();
}

static void on_nimble_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE reset, reason=%d", reason);
}

// ─── app_main ─────────────────────────────────────────────────────────────────
void app_main(void)
{
    ESP_LOGI(TAG, "==============================================");
    ESP_LOGI(TAG, "  Claude Hardware Buddy ↔ R2-D2 Bridge");
    ESP_LOGI(TAG, "  ESP32-C6 / NimBLE / ESP-IDF");
    ESP_LOGI(TAG, "==============================================");

    // NVS (required by BLE for bonding storage)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Create inter-task queues
    g_claude_rx_queue = xQueueCreate(16, sizeof(bridge_msg_t));
    g_r2d2_tx_queue   = xQueueCreate(16, sizeof(bridge_msg_t));
    assert(g_claude_rx_queue && g_r2d2_tx_queue);

    // Init NimBLE
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb  = on_nimble_sync;
    ble_hs_cfg.reset_cb = on_nimble_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    // Init GATT service infrastructure
    ble_svc_gap_init();
    ble_svc_gatt_init();

    // Register NUS peripheral GATT services
    nus_peripheral_init();

    // Init translator task
    translator_init();

    // Init R2-D2 central module
    r2d2_central_init();

    // Set GAP device name (shown in Hardware Buddy scan list)
    ble_svc_gap_device_name_set("Claude-R2D2");

    // Start NimBLE host task
    nimble_port_freertos_init(nimble_host_task);

    ESP_LOGI(TAG, "NimBLE started");
}
