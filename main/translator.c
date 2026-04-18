#include "common.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "esp_system.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const char *TAG = "XLAT";

// ─── Sphero packet builder ────────────────────────────────────────────────────
// Format: SOP(0x8D) FLAGS DID CID SEQ [payload] CHK EOP(0xD8)
// No data_len byte — verified against freer2 reference implementation.
// CHK = ~(sum of FLAGS..last_payload_byte) & 0xFF

// Build a Sphero V2 BLE packet into out[]. Returns total length.
static uint8_t sphero_pkt(uint8_t did, uint8_t cid,
                           const uint8_t *data, uint8_t data_len,
                           uint8_t *out)
{
    uint8_t seq = g_sphero_seq++;
    uint16_t sum = 0x0A + did + cid + seq;
    for (int i = 0; i < data_len; i++) sum += data[i];
    uint8_t chk = (~sum) & 0xFF;

    uint8_t i = 0;
    out[i++] = 0x8D;          // SOP
    out[i++] = 0x0A;          // FLAGS: requestsResponse | resetInactivityTimeout
    out[i++] = did;
    out[i++] = cid;
    out[i++] = seq;
    if (data && data_len) { memcpy(out + i, data, data_len); i += data_len; }
    out[i++] = chk;
    out[i++] = 0xD8;          // EOP
    return i;
}

// Helper: enqueue a Sphero command
static void send_cmd(const uint8_t *pkt, uint8_t len)
{
    uint8_t *buf = malloc(len);
    if (!buf) return;
    memcpy(buf, pkt, len);
    bridge_msg_t msg = { .type = MSG_R2D2_CMD, .data = buf, .len = len };
    if (xQueueSend(g_r2d2_tx_queue, &msg, pdMS_TO_TICKS(50)) != pdTRUE) {
        free(buf);
        ESP_LOGW(TAG, "R2D2 TX queue full");
    }
}

// Sphero command builders — each packs parameters into Sphero V2 format and queues for R2-D2

static void cmd_animate(uint8_t anim_id)
{
    ESP_LOGD(TAG, "→ animate(%d)", anim_id);
    uint8_t data[] = { 0x00, anim_id };
    uint8_t pkt[16]; uint8_t n = sphero_pkt(0x17, 0x05, data, 2, pkt);
    send_cmd(pkt, n);
}

static void cmd_led(uint8_t r, uint8_t g, uint8_t b)
{
    ESP_LOGD(TAG, "→ front_led(%d,%d,%d)", r, g, b);
    // Mask 0x0007 selects channels 0=FRONT_RED, 1=FRONT_GREEN, 2=FRONT_BLUE
    uint8_t data[] = { 0x00, 0x07, r, g, b };
    uint8_t pkt[16]; uint8_t n = sphero_pkt(0x1A, 0x0E, data, 5, pkt);
    send_cmd(pkt, n);
}

static void cmd_back_led(uint8_t r, uint8_t g, uint8_t b)
{
    ESP_LOGD(TAG, "→ back_led(%d,%d,%d)", r, g, b);
    // Mask 0x0070 selects channels 4=BACK_RED, 5=BACK_GREEN, 6=BACK_BLUE
    uint8_t data[] = { 0x00, 0x70, r, g, b };
    uint8_t pkt[16]; uint8_t n = sphero_pkt(0x1A, 0x0E, data, 5, pkt);
    send_cmd(pkt, n);
}

static void cmd_rotate_head(float degrees)
{
    uint32_t f;
    memcpy(&f, &degrees, 4);
    uint8_t data[] = { (f >> 24) & 0xFF, (f >> 16) & 0xFF,
                       (f >>  8) & 0xFF,  f        & 0xFF };
    ESP_LOGD(TAG, "→ rotate_head(%.1f) [%02X %02X %02X %02X]",
             degrees, data[0], data[1], data[2], data[3]);
    uint8_t pkt[16]; uint8_t n = sphero_pkt(0x17, 0x0F, data, 4, pkt);
    send_cmd(pkt, n);
}

// Animation IDs (sounds bundled into animations)
// Known IDs confirmed by observation; others are candidates to try experimentally.
#define ANIM_IDLE     0   // blinks red/blue — avoid, not a static state
#define ANIM_UNK_1    1   // unknown — try experimentally
#define ANIM_UNK_2    2   // unknown — try experimentally
#define ANIM_ALERT    3   // impatient / waiting
#define ANIM_SAD      4   // denied
#define ANIM_ASTERISK 5   // unknown — try experimentally
#define ANIM_SHUTTER  6   // unknown — try experimentally
#define ANIM_HAPPY    7   // approved / excited
#define ANIM_UNK_8    8   // unknown — will move forward
#define ANIM_WIGGLE   9   // Wiggle body
#define ANIM_UNK_10  10   // unknown — try experimentally
#define ANIM_UNK_11  11   // Move around
#define ANIM_UNK_12  12   // unknown — try experimentally
#define ANIM_CHATTY  13   // longer R2D2 chatter
#define ANIM_UNK_14  14   // unknown — try experimentally
#define ANIM_HAHAHA  15   // Hahaha

// ─── R2D2 action table ────────────────────────────────────────────────────────
// One row per named event. Edit here to change R2D2 reactions.
typedef struct {
    uint8_t  anim;
    uint8_t  r, g, b;        // front dome LED
    uint8_t  br, bg, bb;     // back logic display LED
    float    head;
} r2d2_action_t;

typedef enum {
    EVT_CONNECTED = 0,
    EVT_WAITING,        // permission prompt appeared
    EVT_RUNNING,        // tool call started
    EVT_DONE,           // all tasks finished
    EVT_DISCONNECTED,
    EVT_COUNT
} r2d2_evt_t;

static const r2d2_action_t s_actions[EVT_COUNT] = {
    //                       front            back             head
    [EVT_CONNECTED]   = { ANIM_HAPPY,      0, 255,  80,    0, 255,  80,   90.0f },
    [EVT_WAITING]     = { ANIM_ASTERISK, 255,  80,   0,  255,  40,   0,   45.0f },
    [EVT_RUNNING]     = { ANIM_UNK_10,     0, 100, 255,    0,  60, 255,  -30.0f },
    [EVT_DONE]        = { ANIM_CHATTY,   255, 255, 255,  255, 255, 255,    0.0f },
    [EVT_DISCONNECTED]= { ANIM_SAD,        0,   0,   0,    0,   0,   0,    0.0f },
};

static void r2d2_act(r2d2_evt_t evt)
{
    if (!g_r2d2_connected) return;
    const r2d2_action_t *a = &s_actions[evt];
    cmd_animate(a->anim);
    cmd_led(a->r, a->g, a->b);
    cmd_back_led(a->br, a->bg, a->bb);
    cmd_rotate_head(a->head);
}

// ─── State ───────────────────────────────────────────────────────────────────
static int  s_prev_waiting = 0;
static int  s_prev_running = 0;
static int  s_prev_total   = 0;
static bool s_skip_first_heartbeat = false;  // ignore first heartbeat after connect

// ─── Line buffer for reassembling JSON lines from Claude ─────────────────────
#define LINE_BUF_SIZE 4096
static char  s_linebuf[LINE_BUF_SIZE];
static int   s_linebuf_pos = 0;

// Tracks bytes received in current file transfer (for file_end ack)
static uint32_t s_file_bytes = 0;

// Send a JSON line back to Claude Desktop over NUS TX
static void nus_reply(const char *json)
{
    // Append newline — protocol is one JSON object per line
    size_t len = strlen(json);
    char *buf = malloc(len + 2);
    if (!buf) return;
    memcpy(buf, json, len);
    buf[len]     = '\n';
    buf[len + 1] = '\0';
    nus_notify_claude((const uint8_t *)buf, len + 1);
    free(buf);
}

static void process_line(const char *line)
{
    if (!line || line[0] == '\0') return;
    ESP_LOGD(TAG, "← Claude: %s", line);

    cJSON *root = cJSON_Parse(line);
    if (!root) {
        ESP_LOGW(TAG, "JSON parse failed: %s", line);
        return;
    }

    // ── Heartbeat (has "total" field) ──────────────────────────────────────
    cJSON *total_j   = cJSON_GetObjectItem(root, "total");
    cJSON *running_j = cJSON_GetObjectItem(root, "running");
    cJSON *waiting_j = cJSON_GetObjectItem(root, "waiting");
    cJSON *msg_j     = cJSON_GetObjectItem(root, "msg");
    cJSON *cmd_j     = cJSON_GetObjectItem(root, "cmd");

    // Heartbeat: Claude sends total/running/waiting counts on state changes
    // We react only on 0→1 or 1→0 transitions to avoid spamming R2-D2 with redundant commands
    if (cJSON_IsNumber(total_j) && !cJSON_IsString(cmd_j)) {
        int total   = total_j->valueint;
        int running = running_j ? running_j->valueint : 0;
        int waiting = waiting_j ? waiting_j->valueint : 0;

        ESP_LOGD(TAG, "Heartbeat: total=%d running=%d waiting=%d  msg=%s",
                 total, running, waiting,
                 msg_j ? msg_j->valuestring : "");

        if (!g_r2d2_connected) goto done;

        // Skip first heartbeat after connect so the greeting animation is not overridden
        if (s_skip_first_heartbeat) {
            ESP_LOGD(TAG, "Skipping first heartbeat after connect");
            s_skip_first_heartbeat = false;
            s_prev_waiting = waiting;
            s_prev_running = running;
            s_prev_total   = total;
            goto done;
        }

        // Permission dialog popped — user must approve/deny the tool use
        if (waiting > 0 && s_prev_waiting == 0) {
            ESP_LOGD(TAG, "Waiting → alert");
            r2d2_act(EVT_WAITING);

        // Claude is actively executing a tool call or operation
        } else if (running > 0 && s_prev_running == 0 && waiting == 0) {
            ESP_LOGD(TAG, "Running → active");
            r2d2_act(EVT_RUNNING);

        // All tasks completed; back to idle awaiting next request
        } else if (running == 0 && waiting == 0 &&
                   (s_prev_running > 0 || s_prev_waiting > 0 ||
                    (total > 0 && s_prev_total == 0))) {
            // Done: either we saw it running, or it completed before we got a running heartbeat
            ESP_LOGD(TAG, "Idle → done");
            r2d2_act(EVT_DONE);
        }

        s_prev_waiting = waiting;
        s_prev_running = running;
        s_prev_total   = total;
        goto done;
    }

    // ── Turn event ────────────────────────────────────────────────────────
    cJSON *evt_j = cJSON_GetObjectItem(root, "evt");
    if (cJSON_IsString(evt_j) &&
        strcmp(evt_j->valuestring, "turn") == 0) {
        ESP_LOGD(TAG, "Turn event");
        goto done;
    }

    // ── Command handling: responses to Hardware Buddy management requests ──────
    // Most are simple acks; status includes system info (uptime, heap, fake battery)
    if (cJSON_IsString(cmd_j)) {
        const char *cmd = cmd_j->valuestring;
        if (strcmp(cmd, "status") == 0) {
            // Report system health: fake 100% battery, report uptime and free heap
            uint32_t up_sec  = (uint32_t)(esp_timer_get_time() / 1000000ULL);
            uint32_t heap    = esp_get_free_heap_size();
            char buf[256];
            snprintf(buf, sizeof(buf),
                "{\"ack\":\"status\",\"ok\":true,\"n\":0,\"data\":{"
                "\"name\":\"Claude-R2D2\",\"sec\":true,"
                "\"bat\":{\"pct\":100,\"mV\":5000,\"mA\":0,\"usb\":true},"
                "\"sys\":{\"up\":%lu,\"heap\":%lu},"
                "\"stats\":{\"appr\":0,\"deny\":0,\"vel\":0,\"nap\":0,\"lvl\":1}"
                "}}",
                (unsigned long)up_sec, (unsigned long)heap);
            nus_reply(buf);
            ESP_LOGD(TAG, "Status ack sent (up=%lus heap=%lu)", (unsigned long)up_sec, (unsigned long)heap);
        } else if (strcmp(cmd, "owner") == 0) {
            // Owner name assignment — just log and ack
            cJSON *name_j = cJSON_GetObjectItem(root, "name");
            if (cJSON_IsString(name_j))
                ESP_LOGD(TAG, "Owner: %s", name_j->valuestring);
            nus_reply("{\"ack\":\"owner\",\"ok\":true,\"n\":0}");
        } else if (strcmp(cmd, "name") == 0) {
            // Device name query — Hardware Buddy already knows it, just ack
            nus_reply("{\"ack\":\"name\",\"ok\":true,\"n\":0}");
        } else if (strcmp(cmd, "unpair") == 0) {
            // Pairing reset — ack (actual pairing handled by BLE layer)
            nus_reply("{\"ack\":\"unpair\",\"ok\":true,\"n\":0}");
        } else if (strcmp(cmd, "char_begin") == 0) {
            // File transfer session starting — reset byte counter
            s_file_bytes = 0;
            ESP_LOGD(TAG, "File transfer begin");
            nus_reply("{\"ack\":\"char_begin\",\"ok\":true,\"n\":0}");
        } else if (strcmp(cmd, "file") == 0) {
            // File metadata (path + size) — track expected size for file_end verification
            s_file_bytes = 0;
            cJSON *path_j = cJSON_GetObjectItem(root, "path");
            cJSON *size_j = cJSON_GetObjectItem(root, "size");
            if (cJSON_IsNumber(size_j))
                s_file_bytes = (uint32_t)size_j->valueint;
            ESP_LOGD(TAG, "File: %s size=%lu", path_j ? path_j->valuestring : "?",
                     (unsigned long)s_file_bytes);
            nus_reply("{\"ack\":\"file\",\"ok\":true,\"n\":0}");
        } else if (strcmp(cmd, "chunk") == 0) {
            // Data chunk received (bytes not exposed; just ack receipt)
            nus_reply("{\"ack\":\"chunk\",\"ok\":true,\"n\":0}");
        } else if (strcmp(cmd, "file_end") == 0) {
            // File transfer complete — ack with byte count for verification
            char fend_buf[64];
            snprintf(fend_buf, sizeof(fend_buf),
                "{\"ack\":\"file_end\",\"ok\":true,\"n\":%lu}",
                (unsigned long)s_file_bytes);
            nus_reply(fend_buf);
            ESP_LOGD(TAG, "File end ack, n=%lu", (unsigned long)s_file_bytes);
        } else if (strcmp(cmd, "char_end") == 0) {
            // File transfer session complete
            ESP_LOGD(TAG, "File transfer complete");
            nus_reply("{\"ack\":\"char_end\",\"ok\":true,\"n\":0}");
        }
        goto done;
    }

    // ── Time sync / owner (ignore) ────────────────────────────────────────

done:
    cJSON_Delete(root);
}

// Reassemble newline-delimited JSON lines from raw bytes.
// Claude sends one JSON object per line; we buffer until '\n' then parse.
static void push_bytes(const uint8_t *data, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++) {
        char c = (char)data[i];
        if (c == '\n') {
            s_linebuf[s_linebuf_pos] = '\0';
            process_line(s_linebuf);
            s_linebuf_pos = 0;
        } else if (s_linebuf_pos < LINE_BUF_SIZE - 1) {
            s_linebuf[s_linebuf_pos++] = c;
        }
    }
}

// ─── Translator task: main event loop ──────────────────────────────────────────
// Waits for JSON data from Claude or connection-state changes from R2-D2.
// Parses JSON heartbeats and commands, drives R2-D2 animations/LEDs accordingly.
static void translator_task(void *arg)
{
    bridge_msg_t msg;
    while (1) {
        if (xQueueReceive(g_claude_rx_queue, &msg, portMAX_DELAY) != pdTRUE)
            continue;

        switch (msg.type) {
        case MSG_CLAUDE_DATA:
            // Raw bytes from Claude → reassemble into JSON lines and process
            push_bytes(msg.data, msg.len);
            free(msg.data);
            break;

        case MSG_R2D2_CONNECTED:
            ESP_LOGD(TAG, "R2-D2 connected — greeting");
            s_skip_first_heartbeat = true;
            r2d2_act(EVT_CONNECTED);
            break;

        case MSG_R2D2_DISCONNECTED:
            // Lost connection to R2-D2 — reset state machine to avoid stale transitions
            ESP_LOGW(TAG, "R2-D2 disconnected");
            s_prev_waiting = 0;
            s_prev_running = 0;
            s_prev_total   = 0;
            s_skip_first_heartbeat = false;
            break;

        default:
            break;
        }
    }
}

void translator_init(void)
{
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
    xTaskCreate(translator_task, "translator", 8192, NULL, 5, NULL);
    ESP_LOGI(TAG, "Translator task started");
}
