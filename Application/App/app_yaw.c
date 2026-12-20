/* センサー+Zを上とし、反時計回りを正とする。角度の内部単位はrad。 */
#include "App/app_yaw.h"
#include "App/app_upper_input.h"
#include <math.h>

enum { STEP_MS = 2, MAX_AGE_MS = 500, HISTORY = 256, MASK = HISTORY - 1 };
_Static_assert((HISTORY & MASK) == 0 && HISTORY > MAX_AGE_MS / STEP_MS, "回転履歴の長さ");
static const float rad_per_deg = 0.01745329252f;
static const float tau = 6.283185307f;
static float rotation[HISTORY], yaw, travel;
static unsigned int head, count, window;
static uint32_t last_ms, errors;
static yaw_gyro_t gyro;
static bool field_synced;
static uint32_t observation_ms;

bool app_yaw_field_ready(uint32_t now)
{
    if (now - observation_ms > MAX_AGE_MS) { field_synced = false; }
    return field_synced;
}

/* Visionの再同期と独立した手動操作用の積分値。再初期化をまたいで差分を取らない。 */
bool app_yaw_gyro(uint32_t now, yaw_gyro_t *out)
{
    if (!count || now - last_ms > 100U) { return false; }
    *out = gyro;
    return true;
}

float app_yaw_heading_rate(float target_rad, float measured_rad, float rate_rad_s, float limit_rad_s)
{
    const float kp = 4.0f, kd = 0.2f, deadband = 0.3f * rad_per_deg;
    float error = remainderf(target_rad - measured_rad, tau);
    /* 境界でP項を連続にする。目標値の変化を微分せず実測角速度で減衰させる。 */
    float proportional = copysignf(fmaxf(0.0f, fabsf(error) - deadband), error);
    float command = kp * proportional - kd * rate_rad_s;
    float limit = fminf(10.0f, limit_rad_s);
    return fminf(limit, fmaxf(-limit, command));
}

void app_yaw_init(void)
{
    if (count) { ++gyro.epoch; }
    field_synced = false;
    gyro.angle_rad = gyro.rate_rad_s = 0.0f;
    head = count = window = 0;
    yaw = travel = rotation[0] = 0.0f;
}

/* CANの受信後、キューを処理するまでにIMUが1周期進む場合がある。 */
float app_yaw_mouse_rad(uint32_t received_ms)
{
    return count && (received_ms - last_ms <= 100U || last_ms - received_ms <= STEP_MS) ? yaw : NAN;
}

float app_yaw_deg(uint32_t now)
{
    return count && now - last_ms <= 100U ? yaw / rad_per_deg : NAN;
}

/* ±1000 deg/sで500 msの回転は最大8.73 rad。補正を含まない累積値を±16 radで折り返す。 */
static float since_observation(unsigned int age)
{
    unsigned int index = (head - age / STEP_MS) & MASK;
    float delta = remainderf(rotation[head] - rotation[index], 32.0f);
    if (age % STEP_MS) {
        delta += 0.5f * remainderf(rotation[index] - rotation[(index - 1U) & MASK], 32.0f);
    }
    return delta;
}

void app_yaw_sample(const imu_status_t *imu, uint32_t now)
{
    if (!imu->valid || !imu->gyro_z_calibrated || !isfinite(imu->gyro_z_corrected_dps)) {
        app_yaw_init();
        return;
    }
    if (count && (imu->errors != errors || imu->sampled_ms - last_ms > 100U)) {
        app_yaw_init();
    }
    last_ms = imu->sampled_ms;
    errors = imu->errors;
    gyro.rate_rad_s = imu->gyro_z_corrected_dps * rad_per_deg;
    float step = gyro.rate_rad_s * (0.001f * STEP_MS);
    gyro.angle_rad = remainderf(gyro.angle_rad + step, tau);
    yaw = remainderf(yaw + step, tau);
    unsigned int next = (head + 1U) & MASK;
    rotation[next] = remainderf(rotation[head] + step, 32.0f);
    head = next;
    if (count < HISTORY) { ++count; }

    travel += fabsf(step);
    bool stationary = false;
    if (++window == 500U / STEP_MS) {
        stationary = travel < rad_per_deg;
        travel = 0.0f;
        window = 0;
    }

    upper_input_t input = app_upper_input_read(now);
    if (!input.vision || input.vision_yaw_raw > 32767) { return; }
    uint32_t command_age = input.source == UPPER_RTT ? input.rtt.age_ms : input.cm4.age_ms;
    /* FIFO内の過去サンプルに、まだ届いていない指令を適用しない。 */
    uint32_t lag = now - last_ms;
    if (command_age < lag) { return; }
    uint32_t age = command_age - lag + input.latency_ms + input.vision_age_ms;
    if (age > MAX_AGE_MS || age > count * STEP_MS) { return; }

    float observed = input.vision_yaw_raw * (0.5f * tau / 32767.0f) + since_observation(age);
    float error = remainderf(observed - yaw, tau);
    float gain = stationary && fabsf(error) > 10.0f * rad_per_deg ? 1.0f : 0.001f;
    yaw = remainderf(yaw + gain * error, tau);
    /* 大きな初期偏差を抱えたまま駆動しない。過去の受信で期限を延長しない。 */
    if (input.source == UPPER_CM4 && input.field_yaw) {
        if (app_yaw_field_ready(now) || fabsf(error) <= 10.0f * rad_per_deg || stationary) {
            observation_ms = last_ms - age;
            field_synced = true;
        }
    }
}
