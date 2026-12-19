/* 基礎ドライバの起動、診断、モーターデバッグ処理を統括する。 */
#ifndef APP_H
#define APP_H
#include <stdbool.h>
bool app_init(void);
void app_process(void);
#endif
