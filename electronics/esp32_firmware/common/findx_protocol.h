#ifndef FINDX_PROTOCOL_H
#define FINDX_PROTOCOL_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FINDX_COMPANY_ID        0xFFFF
#define FINDX_MAGIC_0           'F'
#define FINDX_MAGIC_1           'X'
#define FINDX_PROTOCOL_VERSION  0x01
#define FINDX_DEFAULT_TX_POWER  (-59)

/* Flag bits in findx_adv_payload_t.flags */
#define FINDX_FLAG_LOST_MODE        (1U << 0)
#define FINDX_FLAG_FIND_PHONE_PING  (1U << 1)
#define FINDX_FLAG_LOW_BATTERY      (1U << 2)
#define FINDX_FLAG_RINGING          (1U << 3)

/* Ring commands written to GATT Ring Control characteristic */
#define FINDX_CMD_STOP_RING     0x00
#define FINDX_CMD_LOCATE_CHIME  0x01
#define FINDX_CMD_LOST_ALARM    0x02

/*
 * 128-bit UUIDs in little-endian byte order for NimBLE BLE_UUID128_DECLARE()
 * Base: f1d0000X-7a4b-4b6e-9e3a-1b2c3d4e5f01
 */
#define FINDX_SVC_UUID_BYTES \
    0x01, 0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x3a, 0x9e, \
    0x6e, 0x4b, 0x4b, 0x7a, 0x01, 0x00, 0xd0, 0xf1

#define FINDX_CHR_RING_UUID_BYTES \
    0x01, 0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x3a, 0x9e, \
    0x6e, 0x4b, 0x4b, 0x7a, 0x02, 0x00, 0xd0, 0xf1

#define FINDX_CHR_STATUS_UUID_BYTES \
    0x01, 0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x3a, 0x9e, \
    0x6e, 0x4b, 0x4b, 0x7a, 0x03, 0x00, 0xd0, 0xf1

#define FINDX_CHR_INFO_UUID_BYTES \
    0x01, 0x5f, 0x4e, 0x3d, 0x2c, 0x1b, 0x3a, 0x9e, \
    0x6e, 0x4b, 0x4b, 0x7a, 0x04, 0x00, 0xd0, 0xf1

typedef struct __attribute__((packed)) {
    uint16_t company_id;   /* 0xFFFF (little-endian) */
    uint8_t  magic[2];     /* 'F', 'X' */
    uint8_t  version;      /* 0x01 */
    uint8_t  tag_id[6];    /* Unique 6-byte tag identifier */
    uint8_t  battery_pct;  /* 0..100, or 0xFF if external USB */
    uint8_t  flags;        /* FINDX_FLAG_* bitmask */
    int8_t   tx_power_1m;  /* Calibrated RSSI at 1m */
} findx_adv_payload_t;

static inline bool findx_is_valid_payload(const uint8_t *data, uint8_t len)
{
    if (!data || len < sizeof(findx_adv_payload_t)) {
        return false;
    }
    const findx_adv_payload_t *p = (const findx_adv_payload_t *)data;
    return p->company_id == FINDX_COMPANY_ID &&
           p->magic[0] == FINDX_MAGIC_0 &&
           p->magic[1] == FINDX_MAGIC_1 &&
           p->version == FINDX_PROTOCOL_VERSION;
}

#ifdef __cplusplus
}
#endif

#endif /* FINDX_PROTOCOL_H */
