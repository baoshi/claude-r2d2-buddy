#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"

// ─── Nordic UART Service UUIDs (what Claude Hardware Buddy expects) ───────────
// 128-bit UUIDs in little-endian byte order for NimBLE
#define NUS_SVC_UUID128  {0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0,\
                          0x93,0xf3,0xa3,0xb5,0x01,0x00,0x40,0x6e}
#define NUS_RX_UUID128   {0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0,\
                          0x93,0xf3,0xa3,0xb5,0x02,0x00,0x40,0x6e}
#define NUS_TX_UUID128   {0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0,\
                          0x93,0xf3,0xa3,0xb5,0x03,0x00,0x40,0x6e}

// ─── Sphero R2-D2 UUIDs ───────────────────────────────────────────────────────
// freer2 naming:
//   CONNECT_SERVICE  00020001-...  contains HANDLE_CHAR (notify) + CONNECT_CHAR (magic write)
//   MAIN_SERVICE     00010001-...  contains MAIN_CHAR (commands + responses)
#define R2D2_NAME               "D2-"   // prefix — scan for any name starting with this

// MAIN_SERVICE and its command characteristic
#define R2D2_MAIN_SVC           {0x21,0x21,0x6f,0x72,0x65,0x68,0x70,0x53,\
                                  0x20,0x4f,0x4f,0x57,0x01,0x00,0x01,0x00}
#define R2D2_CMD_CHR            {0x21,0x21,0x6f,0x72,0x65,0x68,0x70,0x53,\
                                  0x20,0x4f,0x4f,0x57,0x02,0x00,0x01,0x00}

// CONNECT_SERVICE and its two characteristics
#define R2D2_CONNECT_SVC        {0x21,0x21,0x6f,0x72,0x65,0x68,0x70,0x53,\
                                  0x20,0x4f,0x4f,0x57,0x01,0x00,0x02,0x00}
#define R2D2_HANDLE_CHR         {0x21,0x21,0x6f,0x72,0x65,0x68,0x70,0x53,\
                                  0x20,0x4f,0x4f,0x57,0x02,0x00,0x02,0x00}
#define R2D2_CONNECT_CHR        {0x21,0x21,0x6f,0x72,0x65,0x68,0x70,0x53,\
                                  0x20,0x4f,0x4f,0x57,0x05,0x00,0x02,0x00}

// Sphero connection magic string
#define R2D2_MAGIC              "usetheforce...band"

// ─── Inter-task message types ─────────────────────────────────────────────────
typedef enum {
    MSG_CLAUDE_DATA,      // raw bytes from Claude → translator
    MSG_R2D2_CMD,         // Sphero command bytes → R2-D2 central
    MSG_R2D2_CONNECTED,   // R2-D2 connected
    MSG_R2D2_DISCONNECTED,// R2-D2 disconnected
} msg_type_t;

typedef struct {
    msg_type_t type;
    uint8_t   *data;
    uint16_t   len;
} bridge_msg_t;

// ─── Shared queues ────────────────────────────────────────────────────────────
extern QueueHandle_t g_claude_rx_queue;   // NUS peripheral → translator
extern QueueHandle_t g_r2d2_tx_queue;    // translator → R2-D2 central

// ─── Connection state (set by respective modules) ─────────────────────────────
extern volatile bool g_claude_connected;
extern volatile bool g_r2d2_connected;

// ─── Sphero packet sequence counter (shared across all senders) ───────────────
extern uint8_t g_sphero_seq;

// ─── Functions exposed between modules ───────────────────────────────────────
// nus_peripheral.c
void nus_peripheral_init(void);
void nus_notify_claude(const uint8_t *data, uint16_t len);

// r2d2_central.c
void r2d2_central_init(void);

// translator.c
void translator_init(void);
