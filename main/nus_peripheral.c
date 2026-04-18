#include "common.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_uuid.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "NUS";

// Forward declaration
void nus_start_advertising(void);

// Connection handle for the Claude central (Hardware Buddy)
static uint16_t g_claude_conn_handle = BLE_HS_CONN_HANDLE_NONE;
// TX characteristic value handle (needed to send notifications)
static uint16_t g_nus_tx_val_handle  = 0;

// ─── UUIDs ───────────────────────────────────────────────────────────────────
static const ble_uuid128_t nus_svc_uuid = {
    .u = { .type = BLE_UUID_TYPE_128 },
    .value = NUS_SVC_UUID128,
};
static const ble_uuid128_t nus_rx_uuid = {
    .u = { .type = BLE_UUID_TYPE_128 },
    .value = NUS_RX_UUID128,
};
static const ble_uuid128_t nus_tx_uuid = {
    .u = { .type = BLE_UUID_TYPE_128 },
    .value = NUS_TX_UUID128,
};

// ─── RX characteristic access callback (Claude writes here) ──────────────────
static int nus_rx_access(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return 0;

    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len == 0 || len > 512) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    uint8_t *buf = malloc(len);
    if (!buf) return BLE_ATT_ERR_INSUFFICIENT_RES;

    uint16_t copied;
    os_mbuf_copydata(ctxt->om, 0, len, buf);
    copied = len;

    // Forward to translator via queue
    bridge_msg_t msg = {
        .type = MSG_CLAUDE_DATA,
        .data = buf,        // translator must free()
        .len  = copied,
    };
    if (xQueueSend(g_claude_rx_queue, &msg, 0) != pdTRUE) {
        free(buf);
        ESP_LOGW(TAG, "RX queue full, dropped %u bytes", copied);
    }
    return 0;
}

// ─── TX characteristic access callback (read-only placeholder) ───────────────
static int nus_tx_access(uint16_t conn_handle, uint16_t attr_handle,
                         struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    // TX is notify-only; reads return empty
    return 0;
}

// ─── GATT service table ───────────────────────────────────────────────────────
static const struct ble_gatt_svc_def g_nus_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &nus_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                // RX — Claude writes here
                .uuid       = &nus_rx_uuid.u,
                .access_cb  = nus_rx_access,
                .flags      = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                // TX — we notify Claude here
                .uuid       = &nus_tx_uuid.u,
                .access_cb  = nus_tx_access,
                .val_handle = &g_nus_tx_val_handle,
                .flags      = BLE_GATT_CHR_F_NOTIFY,
            },
            { 0 },  // end of characteristics
        },
    },
    { 0 },  // end of services
};

// ─── GAP event handler ────────────────────────────────────────────────────────
static int nus_gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            ESP_LOGI(TAG, "Claude connected (handle=%d)",
                     event->connect.conn_handle);
            g_claude_conn_handle = event->connect.conn_handle;
            g_claude_connected   = true;
        } else {
            ESP_LOGW(TAG, "Claude connection failed, restarting adv");
            nus_start_advertising();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        if (event->disconnect.conn.conn_handle == g_claude_conn_handle) {
            ESP_LOGI(TAG, "Claude disconnected (reason=%d)",
                     event->disconnect.reason);
            g_claude_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            g_claude_connected   = false;
            nus_start_advertising();
        }
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "Claude subscribed to TX notify (handle=%d cur_notify=%d)",
                 event->subscribe.conn_handle,
                 event->subscribe.cur_notify);
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU updated: conn=%d mtu=%d",
                 event->mtu.conn_handle, event->mtu.value);
        break;

    default:
        break;
    }
    return 0;
}

// ─── Start advertising (called from main on sync + on disconnect) ─────────────
void nus_start_advertising(void)
{
    // Advertisement packet: flags + name only (128-bit UUID would overflow 31 bytes)
    struct ble_hs_adv_fields adv_fields = {0};
    adv_fields.flags            = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv_fields.name             = (uint8_t *)"Claude-R2D2";
    adv_fields.name_len         = strlen("Claude-R2D2");
    adv_fields.name_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&adv_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_fields error: %d", rc);
        return;
    }

    // Scan response: put NUS UUID here (Claude scans for this UUID)
    struct ble_hs_adv_fields rsp_fields = {0};
    rsp_fields.uuids128             = (ble_uuid128_t[]){ nus_svc_uuid };
    rsp_fields.num_uuids128         = 1;
    rsp_fields.uuids128_is_complete = 1;

    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_rsp_set_fields error: %d", rc);
        return;
    }

    struct ble_gap_adv_params adv_params = {0};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                            &adv_params, nus_gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv_start error: %d", rc);
    } else {
        ESP_LOGI(TAG, "Advertising as 'Claude-R2D2' ✓ (tx_val_handle=%d)",
                 g_nus_tx_val_handle);
        ESP_LOGI(TAG, "→ Claude: Developer → Open Hardware Buddy → Connect");
    }
}

// ─── Send notification to Claude over NUS TX ─────────────────────────────────
void nus_notify_claude(const uint8_t *data, uint16_t len)
{
    if (!g_claude_connected ||
        g_claude_conn_handle == BLE_HS_CONN_HANDLE_NONE ||
        g_nus_tx_val_handle == 0) {
        ESP_LOGW(TAG, "notify_claude skipped: connected=%d conn=%d val_handle=%d",
                 g_claude_connected, g_claude_conn_handle, g_nus_tx_val_handle);
        return;
    }

    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (!om) {
        ESP_LOGE(TAG, "Failed to alloc mbuf for notify");
        return;
    }

    int rc = ble_gatts_notify_custom(g_claude_conn_handle,
                                      g_nus_tx_val_handle, om);
    ESP_LOGI(TAG, "notify_claude rc=%d conn=%d val=%d len=%d",
             rc, g_claude_conn_handle, g_nus_tx_val_handle, len);
}

// ─── Init: register GATT services ────────────────────────────────────────────
void nus_peripheral_init(void)
{
    int rc = ble_gatts_count_cfg(g_nus_svcs);
    assert(rc == 0);
    rc = ble_gatts_add_svcs(g_nus_svcs);
    assert(rc == 0);
    ESP_LOGI(TAG, "NUS GATT services registered");
}
