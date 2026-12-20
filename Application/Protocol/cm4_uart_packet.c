/* Orion互換のUARTフレーム境界・検査値とフィードバックの配置を管理する。 */
#include "Protocol/cm4_uart_packet.h"
#include <math.h>
#include <string.h>

bool cm4_uart_rx_byte(cm4_uart_rx_t *rx, uint8_t byte)
{
    rx->maintenance = false;
    if (rx->used == 0U && byte != 0xfeU) { return false; }
    rx->data[rx->used++] = byte;
    if (rx->used < CM4_UART_COMMAND_SIZE) { return false; }

    uint8_t sum = 0;
    for (unsigned int i = 0; i < CM4_UART_COMMAND_SIZE - 1U; ++i) { sum += rx->data[i]; }
    if (sum == byte) {
        rx->used = 0;
        rx->maintenance = memcmp(rx->data + 1, "FWUP", 4) == 0;
        return memcmp(rx->data + 1, "FWVR", 4) != 0 && memcmp(rx->data + 1, "FWUP", 4) != 0;
    }

    ++rx->checksum_errors;
    /* バイト欠落・挿入でフレームがずれた場合、次の同期候補から検証をやり直す。 */
    const uint8_t *next = memchr(rx->data + 1, 0xfe, CM4_UART_COMMAND_SIZE - 1U);
    rx->used = next == NULL ? 0U : (uint8_t)(rx->data + CM4_UART_COMMAND_SIZE - next);
    if (rx->used != 0U) { memmove(rx->data, next, rx->used); }
    return false;
}

static void write_float(uint8_t *out, float value)
{
    uint32_t bits;
    _Static_assert(sizeof(bits) == sizeof(value), "feedback requires binary32 floats");
    memcpy(&bits, &value, sizeof(bits));
    for (unsigned int i = 0; i < 4U; ++i) { out[i] = (uint8_t)(bits >> (8U * i)); }
}

static uint8_t frame_crc(const uint8_t *data, unsigned int length)
{
    uint8_t crc = 0;
    for (unsigned int i = 3; i < length; ++i) {
        crc ^= data[i];
        for (unsigned int bit = 0; bit < 8U; ++bit) {
            crc = (uint8_t)((crc << 1U) ^ ((crc & 0x80U) != 0U ? 0x07U : 0U));
        }
    }
    return crc;
}

void cm4_uart_encode_feedback(uint8_t out[CM4_UART_FEEDBACK_SIZE], const cm4_uart_feedback_t *feedback,
                              uint8_t check_counter, uint8_t tx_sequence)
{
    memset(out, 0, CM4_UART_FEEDBACK_SIZE);
    out[0] = 0xabU;
    out[1] = 0xebU; /* 4WS Mainの機種識別 */
    out[3] = check_counter;
    out[4] = tx_sequence;
    out[5] = (uint8_t)feedback->error_id;
    out[6] = (uint8_t)(feedback->error_id >> 8U);
    write_float(out + 9, feedback->error_value);
    out[17] = feedback->ball_present;
    write_float(out + 20, feedback->relative_deg);
    memcpy(out + 56, feedback->current, 4);
    write_float(out + 64, feedback->vx);
    write_float(out + 68, feedback->vy);
    write_float(out + 24, feedback->battery_v);
    out[29] = feedback->fet_c;
    out[30] = feedback->coil_c[0];
    out[31] = feedback->coil_c[1];
    write_float(out + 32, feedback->capacitor_v);
    write_float(out + 52, feedback->mouse_quality);
    for (unsigned int i = 0; i < 4U; ++i) {
        write_float(out + 72U + 4U * i, feedback->motor_rps[i]);
        int16_t mrad = feedback->steer_mrad[i];
        /* 共通操舵角は±10π rad。無効・範囲外は0xFFFFを使う。 */
        uint16_t angle = UINT16_MAX;
        if (mrad >= -31415 && mrad <= 31415) { angle = (uint16_t)lroundf(32767.0f + mrad * (32.767f / 31.41592654f)); }
        out[100U + 2U * i] = (uint8_t)(angle >> 8U);
        out[101U + 2U * i] = (uint8_t)angle;
        out[108U + i] = feedback->steer_c[i];
    }
    write_float(out + 13, feedback->imu_yaw_deg);
    /* 位置・オドメトリの未実装値を有効な0として配信しない。 */
    for (unsigned i=0; i<4; ++i) { write_float(out + 36 + 4*i, feedback->mouse[i]); }
    for (unsigned int at = 88; at <= 96; at += 4U) { write_float(out + at, NAN); }
    for (unsigned int at = 112; at < CM4_UART_FEEDBACK_SIZE; at += 4U) { write_float(out + at, NAN); }
    out[2] = frame_crc(out, CM4_UART_FEEDBACK_SIZE);
}

/* 128 byte帰還の直後に置く独立フレーム。通常AI走行は未対応のためbit 7を立てない。 */
void cm4_uart_encode_status(uint8_t out[CM4_UART_STATUS_SIZE], uint8_t cycle, uint8_t state, uint8_t echo)
{
    out[0] = 0xabU;
    out[1] = 0xecU;
    out[3] = 1U;
    out[4] = 0xebU;
    out[5] = cycle;
    out[6] = state;
    out[7] = echo;
    out[2] = frame_crc(out, CM4_UART_STATUS_SIZE);
}

/* 直前の帰還と照合できる独立した診断フレーム。 */
void cm4_uart_finish_motion(uint8_t *out, uint8_t cycle, uint8_t echo)
{
    out[0] = 0xab;
    out[1] = 0xef;
    out[3] = 1;
    out[4] = cycle;
    out[5] = echo;
    out[2] = frame_crc(out, CM4_UART_MOTION_SIZE);
}

void cm4_uart_finish_range(uint8_t *out, uint8_t cycle, uint8_t echo)
{
    out[0] = 0xab;
    out[1] = 0xee;
    out[3] = 1;
    out[4] = cycle;
    out[5] = echo;
    out[2] = frame_crc(out, CM4_UART_RANGE_SIZE);
}

void cm4_uart_finish_diag(uint8_t out[CM4_UART_DIAG_SIZE], uint8_t cycle, uint8_t echo)
{
    out[0] = 0xab;
    out[1] = 0xed;
    out[3] = 1;
    out[4] = cycle;
    out[5] = echo;
    out[2] = frame_crc(out, CM4_UART_DIAG_SIZE);
}
