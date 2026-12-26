/* ステア従来ブートとOFWブートの停止待ち更新。全イメージの検証後にだけ対象へ書込みを開始する。 */
#include "App/app_steer_update.h"
#include "App/app_sub_update.h"
#include "App/app_update_buffer.h"
#include "App/app_board_reset.h"
#include "App/app_motor_debug.h"
#include "App/app_power_features.h"
#include "App/app_power_update.h"
#include "Protocol/atlas_motor_packet.h"
#include <string.h>

enum {
    CAPACITY = STEER_IMAGE_CAPACITY, APP_ADDRESS = 0x08004000, TAG_OFFSET = 0x200,
    HARDWARE = 0x34444344, FORMAT = 3, DATA_FRAMES = 43,
    U_ENTER = 1, U_INFO = 2, U_SIZE = 3, U_CRC = 4, U_HARDWARE = 5, U_TARGET = 6,
    U_BEGIN = 0x10, U_BLOCK = 0x11, U_WRITE = 0x12, U_FINISH = 0x13, U_REBOOT = 0x14, U_DATA = 0x20,
    RPC_BOARD = 11, BOARD_ID = 20, RPC_TAG = 0xF4,
    FAIL_TIMEOUT = 1, FAIL_TARGET, FAIL_VERIFY, FAIL_IMAGE,
    STAGING_TIMEOUT = 5000, BOOT_WAIT = 300, REQUEST_TIMEOUT = 250, MAX_ATTEMPTS = 4,
    BLOCK_MAX_ATTEMPTS = 24
};

typedef enum {
    STOP_OUTPUTS, FIND_APP, OLD_CRC, ENTER_BOOT, HARDWARE_CHECK, TARGET_CHECK, CAPACITY_CHECK,
    BEGIN_FLASH, OPEN_BLOCK, SEND_DATA, COMMIT_BLOCK, FINISH_FLASH, VERIFY_SIZE, VERIFY_CRC,
    REBOOT_APP, FIND_NEW_APP, VERIFY_NEW_APP,
    OFW_ENTER, OFW_HELLO, OFW_ERASE, OFW_CRC, OFW_OPEN, OFW_DATA, OFW_CLOSE, OFW_OFFSET,
    OFW_FINISH, OFW_REBOOT, OFW_VERIFY
} update_step_t;

static uint8_t *const image = app_update_buffer.steer;
static steer_update_status_t state;
static uint32_t stage_crc, block_crc, touched_at, request_at;
static uint8_t offset, data_index, attempts, sequence, output_stopped;
static bool awaiting, target_changed;

static uint32_t read_le(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t checksum(uint32_t crc, const uint8_t *p, uint32_t length, uint32_t polynomial)
{
    while (length--) {
        crc ^= *p++;
        for (unsigned int i = 0; i < 8U; ++i) {
            crc = (crc >> 1) ^ ((0U - (crc & 1U)) & polynomial);
        }
    }
    return crc;
}

static void fail(uint8_t reason)
{
    state.error = reason;
    state.state = STEER_UPDATE_FAILED;
    awaiting = false;
    if (target_changed) { board_can_cancel_immediate((board_can_bus_t)state.board); }
}

static void advance(update_step_t step)
{
    state.step = (uint8_t)step;
    awaiting = false;
    attempts = 0;
}

bool app_steer_update_locked(void)
{
    /* Sub更新時もステア更新と同じ駆動禁止・給電維持の条件を使う。 */
    return app_sub_update_locked() || state.state == STEER_UPDATE_STAGING || state.state == STEER_UPDATE_RUNNING ||
        (state.state == STEER_UPDATE_FAILED && target_changed);
}

steer_update_status_t app_steer_update_status(void) { return state; }

bool app_steer_update_begin(uint8_t board, uint32_t size, uint32_t crc, uint32_t now)
{
    if (app_sub_update_locked() || board >= BOARD_CAN_COUNT || size < TAG_OFFSET + 8U || size > CAPACITY ||
        state.state == STEER_UPDATE_STAGING || state.state == STEER_UPDATE_RUNNING ||
        app_board_reset_status() == BOARD_RESET_PENDING || !app_motor_debug_idle() ||
        app_power_update_locked() || !app_power_features_bench_idle() ||
        (target_changed && state.board != board)) { return false; }
    state = (steer_update_status_t){.state = STEER_UPDATE_STAGING, .board = board, .size = size, .image_crc = crc};
    stage_crc = UINT32_MAX;
    touched_at = now;
    return true;
}

bool app_steer_update_ofw(uint8_t board, uint32_t size, uint32_t crc, uint32_t build, uint32_t now)
{
    if (!build || size < 0x408 || !app_steer_update_begin(board,size,crc,now)) return false;
    state.build = build;
    return true;
}

bool app_steer_update_stage(uint32_t at, const uint8_t *data, uint32_t length, uint32_t now)
{
    if (state.state != STEER_UPDATE_STAGING || data == NULL || at > state.staged ||
        length == 0U || length > STEER_UPDATE_CHUNK_SIZE || length > state.size - at) { return false; }
    if (at < state.staged) {
        return length <= state.staged - at && memcmp(image + at, data, length) == 0;
    }
    memcpy(image + at, data, length);
    stage_crc = checksum(stage_crc, data, length, state.build ? 0x82F63B78U : 0xEDB88320U);
    state.staged += length;
    touched_at = now;
    return true;
}

bool app_steer_update_commit(uint32_t now)
{
    if (state.state != STEER_UPDATE_STAGING || state.staged != state.size) { return false; }
    uint32_t sp = read_le(image), vector = read_le(image + 4);
    if ((state.build && (memcmp(image+0x400,"FWVR",4) || read_le(image+0x404) != state.build)) ||
        ~stage_crc != state.image_crc || sp <= 0x20000000U || sp > 0x20020000U ||
        (sp & 7U) != 0U || (vector & 1U) == 0U || (vector & ~1U) < APP_ADDRESS ||
        (vector & ~1U) >= APP_ADDRESS + state.size ||
        read_le(image + TAG_OFFSET) != HARDWARE || read_le(image + TAG_OFFSET + 4) != FORMAT) {
        fail(FAIL_IMAGE);
        return false;
    }
    uint32_t padded = (state.size + STEER_UPDATE_CHUNK_SIZE - 1U) & ~(STEER_UPDATE_CHUNK_SIZE - 1U);
    memset(image + state.size, 0xFF, padded - state.size);
    state.state = STEER_UPDATE_RUNNING;
    output_stopped = 0;
    touched_at = now;
    if (!target_changed) { offset = state.board == BOARD_CAN_1 ? 16U : 0U; }
    advance(STOP_OUTPUTS);
    return true;
}

bool app_steer_update_abort(void)
{
    /* CAN起動後はホスト切断に依存せず、Main内で確定か失敗まで進める。 */
    if (state.state != STEER_UPDATE_STAGING) { return false; }
    state.state = target_changed ? STEER_UPDATE_FAILED : STEER_UPDATE_IDLE;
    return true;
}

static uint8_t opcode(update_step_t step)
{
    static const uint8_t commands[] = {
        [OLD_CRC] = U_CRC, [ENTER_BOOT] = U_ENTER, [HARDWARE_CHECK] = U_HARDWARE,
        [TARGET_CHECK] = U_TARGET, [CAPACITY_CHECK] = U_INFO, [BEGIN_FLASH] = U_BEGIN,
        [OPEN_BLOCK] = U_BLOCK, [SEND_DATA] = U_DATA, [COMMIT_BLOCK] = U_WRITE,
        [FINISH_FLASH] = U_FINISH, [VERIFY_SIZE] = U_SIZE, [VERIFY_CRC] = U_CRC,
        [REBOOT_APP] = U_REBOOT, [VERIFY_NEW_APP] = U_CRC,
    };
    return commands[step];
}

static void accept_update_reply(update_step_t step, uint32_t value)
{
    switch (step) {
    case OLD_CRC: state.old_crc = value; advance(ENTER_BOOT); break;
    case ENTER_BOOT: advance(HARDWARE_CHECK); break;
    case HARDWARE_CHECK:
        if (value != HARDWARE) { fail(FAIL_TARGET); break; }
        advance(TARGET_CHECK);
        break;
    case TARGET_CHECK: advance(CAPACITY_CHECK); break;
    case CAPACITY_CHECK:
        if (value != CAPACITY) { fail(FAIL_TARGET); break; }
        advance(BEGIN_FLASH);
        break;
    case BEGIN_FLASH: advance(OPEN_BLOCK); break;
    case OPEN_BLOCK:
        block_crc = ~checksum(UINT32_MAX, image + state.written, STEER_UPDATE_CHUNK_SIZE, 0xEDB88320U);
        data_index = 0;
        advance(SEND_DATA);
        break;
    case SEND_DATA:
        data_index++;
        advance(data_index == DATA_FRAMES ? COMMIT_BLOCK : SEND_DATA);
        break;
    case COMMIT_BLOCK: {
        uint32_t expected = state.written + STEER_UPDATE_CHUNK_SIZE;
        if (expected > state.size) { expected = state.size; }
        if (value != expected) { fail(FAIL_VERIFY); break; }
        state.written = value;
        advance(value == state.size ? FINISH_FLASH : OPEN_BLOCK);
        break;
    }
    case FINISH_FLASH: advance(VERIFY_SIZE); break;
    case VERIFY_SIZE:
        if (value != state.size) { fail(FAIL_VERIFY); break; }
        advance(VERIFY_CRC);
        break;
    case VERIFY_CRC:
        if (value != state.image_crc) { fail(FAIL_VERIFY); break; }
        advance(REBOOT_APP);
        break;
    case REBOOT_APP: advance(FIND_NEW_APP); break;
    case VERIFY_NEW_APP:
        if (value != state.image_crc) { fail(FAIL_VERIFY); break; }
        target_changed = false;
        state.state = STEER_UPDATE_DONE;
        awaiting = false;
        break;
    default: break;
    }
}

/* 版と容量・能力を別フレームで取得する。応答欠落時には同じ要求を繰り返す。 */
static steer_version_t version;
static uint32_t query_start, query_tx;
static uint8_t query_board, query_part;

void app_steer_version_request(uint8_t board, uint32_t now)
{
    version = (steer_version_t){0};
    query_start = now;
    query_tx = now - 40U;
    query_board = board;
    query_part = 1;
}

steer_version_t app_steer_version_read(void) { return version; }

static void poll_version(uint32_t now)
{
    if (!query_part) return;
    if (now - query_start >= 800U) { query_part = 0; return; }
    if (now - query_tx < 40U) return;
    uint8_t data[8] = {32U + query_board, query_part-1U};
    if (board_can_send_immediate((board_can_bus_t)query_board,0x611U,data,8)) query_tx = now;
}

static uint8_t token, retries, entry_count;

static uint32_t block_size(void)
{
    uint32_t n = state.size - state.written;
    return n > 896U ? 896U : n;
}

static uint8_t command(update_step_t step)
{
    static const uint8_t commands[] = {
        [OFW_HELLO]=1, [OFW_ERASE]=2, [OFW_CRC]=3, [OFW_OPEN]=4,
        [OFW_CLOSE]=5, [OFW_OFFSET]=1, [OFW_FINISH]=6, [OFW_REBOOT]=7
    };
    return commands[step];
}

static void retry_block(void)
{
    if (++retries >= 12U) fail(FAIL_VERIFY);
    else advance(OFW_OPEN);
}

static bool accept_ofw(update_step_t step, const board_can_frame_t *frame)
{
    uint8_t node = 32U + state.board;
    const uint8_t *p = frame->data;
    if (step == OFW_VERIFY && frame->id == 0x660U + node && awaiting) {
        if (read_le(p) != state.build || read_le(p+4) != state.image_crc) fail(FAIL_VERIFY);
        else {
            state.state = STEER_UPDATE_DONE;
            target_changed = awaiting = false;
        }
        return true;
    }
    if (frame->id != 0x650U + node) return false;
    if (!awaiting || step == OFW_VERIFY || p[0] != (command(step)|0x80U) || p[2] != node || p[3] != token) return true;
    if (p[1]) {
        if (step == OFW_CLOSE && (p[1] == 3 || p[1] == 4)) retry_block();
        else fail(16U+p[1]);
        return true;
    }
    uint32_t value = read_le(p+4);
    switch (step) {
    case OFW_HELLO: advance(OFW_ERASE); break;
    case OFW_ERASE: advance(OFW_CRC); break;
    case OFW_CRC: advance(OFW_OPEN); break;
    case OFW_OPEN:
        data_index = 0;
        block_crc = ~checksum(UINT32_MAX,image+state.written,block_size(),0x82F63B78U);
        advance(OFW_DATA);
        break;
    case OFW_OFFSET:
    case OFW_CLOSE:
        if (step == OFW_OFFSET && value == state.written) retry_block();
        else if (value != state.written + block_size()) fail(FAIL_VERIFY);
        else {
            state.written = value;
            ++token;
            retries = 0;
            advance(value == state.size ? OFW_FINISH : OFW_OPEN);
        }
        break;
    case OFW_FINISH: advance(OFW_REBOOT); break;
    case OFW_REBOOT: advance(OFW_VERIFY); break;
    default: break;
    }
    return true;
}

bool app_steer_update_accept(board_can_bus_t bus, const board_can_frame_t *frame)
{
    if (query_part && !app_steer_update_locked() && bus == (board_can_bus_t)query_board && frame->length == 8U &&
        frame->id == (query_part == 1 ? 0x680U : 0x6c0U) + query_board) {
        if (query_part == 1) {
            version.build = read_le(frame->data);
            version.crc = read_le(frame->data+4);
            query_part = 2;
        } else {
            version.size = read_le(frame->data);
            version.ofw = (read_le(frame->data+4) & 1U) != 0U;
            version.valid = version.build && version.size >= 0x408U && version.size <= CAPACITY;
            query_part = 0;
        }
        return true;
    }
    if (state.state != STEER_UPDATE_RUNNING || bus != (board_can_bus_t)state.board ||
        frame->length != 8U) { return false; }
    update_step_t step = (update_step_t)state.step;
    if (step >= OFW_ENTER) return accept_ofw(step,frame);
    uint32_t value;
    if (step == FIND_APP || step == FIND_NEW_APP) {
        if (frame->id != 0x5D1U + offset) { return false; }
        if (awaiting && atlas_decode_rpc(frame->data, RPC_BOARD, RPC_TAG, sequence, &value)) {
            if (value != state.board) { fail(FAIL_TARGET); }
            else { advance(step == FIND_APP ? OLD_CRC : VERIFY_NEW_APP); }
        }
        return true;
    }
    if (frame->id != 0x602U + offset) { return false; }
    if (awaiting && frame->data[0] == opcode(step) &&
        (step != SEND_DATA || (frame->data[2] == data_index && frame->data[3] == 0U))) {
        if (frame->data[1] != 0U) { fail((uint8_t)(16U + frame->data[1])); }
        else { accept_update_reply(step, read_le(frame->data + 4)); }
    }
    return true;
}

static bool send_stop_frames(void)
{
    const uint8_t zeros[8] = {0};
    for (unsigned int bus = 0; bus < BOARD_CAN_COUNT; ++bus) {
        uint8_t zero = (uint8_t)(1U << (bus * 2U)), coast = (uint8_t)(zero << 1);
        if (!(output_stopped & zero) && board_can_send_immediate((board_can_bus_t)bus, 0x200, zeros, 8)) {
            output_stopped |= zero;
        }
        if (!(output_stopped & coast) && board_can_send_immediate((board_can_bus_t)bus, (uint16_t)(0x350U + 2U * bus), zeros, 2)) {
            output_stopped |= coast;
        }
    }
    return output_stopped == 0x0FU;
}

static bool send_update_request(update_step_t step)
{
    uint8_t data[8] = {0};
    board_can_bus_t bus = (board_can_bus_t)state.board;
    if (step == FIND_APP || step == FIND_NEW_APP) {
        atlas_encode_rpc(data, RPC_BOARD, RPC_TAG, ++sequence, BOARD_ID);
        return board_can_send_immediate(bus, (uint16_t)(0x5D0U + offset), data, 8);
    }
    if (step == SEND_DATA) {
        memset(data + 2, 0xFF, 6);
        data[0] = data_index;
        uint32_t at = (uint32_t)data_index * 6U;
        uint32_t count = STEER_UPDATE_CHUNK_SIZE - at;
        if (count > 6U) { count = 6U; }
        memcpy(data + 2, image + state.written + at, count);
        return board_can_send_immediate(bus, (uint16_t)(0x601U + offset), data, 8);
    }
    const uint32_t argument = step == TARGET_CHECK ? FORMAT : step == BEGIN_FLASH ? state.size :
        (step == OPEN_BLOCK || step == COMMIT_BLOCK) ? state.written : 0U;
    const uint32_t value = step == TARGET_CHECK ? HARDWARE : step == BEGIN_FLASH ? state.image_crc :
        step == COMMIT_BLOCK ? block_crc : 0U;
    data[0] = opcode(step);
    for (unsigned int i = 0; i < 3U; ++i) { data[1U + i] = (uint8_t)(argument >> (8U * i)); }
    for (unsigned int i = 0; i < 4U; ++i) { data[4U + i] = (uint8_t)(value >> (8U * i)); }
    return board_can_send_immediate(bus, (uint16_t)(0x600U + offset), data, 8);
}

/* 1 msに最大1データフレーム。確定応答の欠落はHELLOで書込位置を確認する。 */
static void process_ofw(update_step_t step, uint32_t now)
{
    board_can_bus_t bus = (board_can_bus_t)state.board;
    uint8_t node = state.board + 32U;
    uint32_t elapsed = now - request_at;
    if (now - touched_at >= 15000U) { fail(FAIL_TIMEOUT); return; }
    if (step == OFW_DATA) {
        /* TX FIFO登録とバス送信を区別する。再利用で結果が消えた場合も
         * 冪等なデータフレームに限り同じトークン・位置を再投入する。 */
        if (awaiting) {
            if (board_can_tracked_sent(bus)) {
                ++data_index;
                attempts = 0;
                awaiting = false;
                if (data_index * 7U >= block_size()) { advance(OFW_CLOSE); return; }
            } else {
                if (!board_can_tracked_unsent(bus) && elapsed < 8U) return;
                if (attempts >= 12U) { fail(FAIL_TIMEOUT); return; }
                awaiting = false;
            }
        }
        /* 定周期のバス競合を避けるためブロック再試行ごとに送出位相を変える。 */
        uint32_t phase = token + retries * 13U + data_index * 7U;
        uint32_t delay = attempts ? 1U + ((phase + attempts * 3U) % 5U) : 1U + (phase % 11U == 0U);
        if (elapsed < delay) return;
        uint8_t data[8] = {token,255,255,255,255,255,255,255};
        uint32_t pos = data_index * 7U, left = block_size() - pos;
        memcpy(data+1,image+state.written+pos,left > 7U ? 7U : left);
        if (board_can_send_tracked(bus,0x480U+data_index,data)) {
            request_at = touched_at = now;
            ++attempts;
            awaiting = true;
        }
        return;
    }
    if ((step == OFW_HELLO || step == OFW_VERIFY) && elapsed < 300U) return;
    if (step == OFW_ENTER) {
        /* FIFO投入だけでは移行要求が届いたとは限らない。消去前のHELLOまでに限定して再試行する。 */
        if (awaiting) {
            bool unsent = board_can_tracked_unsent(bus);
            if (board_can_tracked_sent(bus) || (!unsent && elapsed >= 8U)) {
                advance(OFW_HELLO);
                return;
            }
            if (!unsent) return;
            awaiting = false;
        }
        if (entry_count >= 12U) { fail(FAIL_TIMEOUT); return; }
        if (elapsed < 2U + (entry_count * 7U) % 11U) return;
        uint8_t data[8] = {'O','F','W','U','P',node,0,token};
        if (board_can_send_tracked(bus,0x600U,data)) {
            ++entry_count;
            target_changed = awaiting = true;
            request_at = touched_at = now;
        }
        return;
    }
    if (step == OFW_CLOSE && elapsed < 2U) return;
    /* 未送信が確定した要求だけは消去・確定を含めて再投入できる。
     * 送信枠が再利用された場合は従来の応答待ちを継続する。 */
    if (awaiting && board_can_tracked_unsent(bus)) {
        if (attempts >= 5U) { fail(FAIL_TIMEOUT); return; }
        if (elapsed < 2U + (attempts * 7U + token) % 11U) return;
        awaiting = false;
    }
    if (awaiting) {
        uint32_t limit = step == OFW_ERASE ? 10000U : step == OFW_FINISH ? 5000U :
                         400U + (attempts * 7U + token) % 17U;
        if (elapsed < limit) return;
        if (step == OFW_HELLO && entry_count < 12U) {
            request_at = now;
            advance(OFW_ENTER);
            return;
        }
        if (step == OFW_CLOSE) { advance(OFW_OFFSET); return; }
        if (step == OFW_REBOOT) { advance(OFW_VERIFY); return; }
        if (step == OFW_ERASE || step == OFW_FINISH || attempts >= (step == OFW_VERIFY ? 12U : 5U)) {
            fail(FAIL_TIMEOUT);
            return;
        }
        awaiting = false;
    }
    uint8_t data[8] = {node};
    if (step != OFW_VERIFY) {
        uint32_t arg = step == OFW_ERASE ? state.size : step == OFW_CRC ? state.image_crc :
            step == OFW_OPEN ? state.written : step == OFW_CLOSE ? block_crc : 0U;
        data[0] = command(step);
        data[1] = node;
        data[2] = token;
        memcpy(data+4,&arg,4);
    }
    if (board_can_send_tracked(bus,step == OFW_VERIFY ? 0x611U : 0x610U,data)) {
        request_at = touched_at = now;
        ++attempts;
        awaiting = true;
    }
}

void app_steer_update_process(uint32_t now)
{
    if (app_steer_update_locked() || app_power_update_locked()) query_part = 0;
    else poll_version(now);
    if (state.state == STEER_UPDATE_STAGING && now - touched_at >= STAGING_TIMEOUT) {
        fail(FAIL_TIMEOUT);
    }
    if (state.state != STEER_UPDATE_RUNNING) { return; }
    update_step_t step = (update_step_t)state.step;
    if (step == STOP_OUTPUTS) {
        if (now - touched_at >= 1000U) { fail(FAIL_TIMEOUT); }
        else if (send_stop_frames()) {
            if (state.build) {
                ++token;
                retries = 0;
                entry_count = 0;
                request_at = now;
                advance(OFW_ENTER);
            } else advance(target_changed ? ENTER_BOOT : FIND_APP);
        }
        return;
    }
    if (step >= OFW_ENTER) { process_ofw(step,now); return; }
    if (step == FIND_NEW_APP && attempts == 0U && now - request_at < BOOT_WAIT) { return; }
    if (awaiting) {
        /* ブートの応答は低優先度で自動再送されない。ブロックの再送間隔を変えて
         * 周期的な帰還フレームとの競合を避ける。これらの操作は再送しても再書込みしない。 */
        bool block_transfer = step == OPEN_BLOCK || step == SEND_DATA || step == COMMIT_BLOCK;
        uint32_t timeout = step == BEGIN_FLASH ? 3000U :
            (step == ENTER_BOOT || step == FINISH_FLASH) ? 800U : REQUEST_TIMEOUT;
        if (block_transfer) { timeout = 35U + (attempts * 7U) % 29U; }
        if (now - request_at < timeout) { return; }
        if (step == REBOOT_APP) { advance(FIND_NEW_APP); return; }
        if (attempts >= (block_transfer ? BLOCK_MAX_ATTEMPTS : MAX_ATTEMPTS) ||
            step == BEGIN_FLASH) { fail(FAIL_TIMEOUT); return; }
        if (step == FIND_APP) { offset ^= 16U; }
        awaiting = false;
    }
    if (now - touched_at >= 15000U) { fail(FAIL_TIMEOUT); return; }
    if (send_update_request(step)) {
        if (step == ENTER_BOOT) { target_changed = true; }
        request_at = touched_at = now;
        awaiting = true;
        attempts++;
    }
}
