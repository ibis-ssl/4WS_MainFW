#ifndef APP_HOST_RTT_H
#define APP_HOST_RTT_H
#include "Device/user_switch.h"

/* RTTは物理ボタンが解放されている間だけ有効。SW7は常に実機から読む。 */
bool app_host_rtt_process(uint32_t now, uint8_t mode, user_switch_t *key);

#endif
