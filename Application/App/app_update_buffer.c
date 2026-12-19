/* ステアの全イメージと電源の1ブロックを同じRAMに置く。更新状態は個別に保持する。 */
#include "App/app_update_buffer.h"

_Static_assert(STEER_IMAGE_CAPACITY % STEER_UPDATE_CHUNK_SIZE == 0, "incomplete final steering block");
_Static_assert(sizeof(app_update_buffer_t) == STEER_IMAGE_CAPACITY, "update buffer exceeds steering capacity");
app_update_buffer_t app_update_buffer;
