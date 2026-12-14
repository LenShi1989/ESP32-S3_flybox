#ifndef FLYBOX_MOTORS_H
#define FLYBOX_MOTORS_H

#include <Arduino.h>
#include "config.h"

/* 8 顆 ESC 使用 ESP32 內建 LEDC 產生 50Hz PWM (1000~2000us)。
 *
 * 為何不用 ESP32Servo: 部分版本在 ESP32-S3 會優先使用 MCPWM, 但其
 * MCPWM 配置有誤——同一 unit 的所有 timer 的 A/B operator 都對應到
 * 同一個 MCPWM0A/0B 訊號, 造成不同馬達共用輸出 (例如 M1 與 M3 同時
 * 轉動)。直接使用 LEDC 可確保每顆馬達有獨立通道, 且行為跨 core
 * 2.x / 3.x 一致。
 *
 * 未使用的通道仍持續輸出 ESC_MIN, 避免 ESC 收不到訊號。
 */

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  #define ESC_LEDC_BY_PIN 1   /* core 3.x: ledcAttach/ledcWrite 以 GPIO 操作 */
#else
  #define ESC_LEDC_BY_PIN 0   /* core 2.x: ledcSetup/ledcAttachPin 以通道操作 */
#endif

#define ESC_PWM_BITS 14       /* ESP32-S3 LEDC 上限 14-bit (50Hz 下 1 count 約 1.2us) */
#define ESC_PERIOD_US (1000000UL / ESC_PWM_HZ)

static const uint8_t MOTOR_PINS[MAX_MOTORS] = {
  MOTOR1_PIN, MOTOR2_PIN, MOTOR3_PIN, MOTOR4_PIN,
  MOTOR5_PIN, MOTOR6_PIN, MOTOR7_PIN, MOTOR8_PIN
};

/* 狀態燈與馬達腳位衝突時，該馬達停用（不初始化 PWM，也不輸出）。
 * 預設 G39 = MOTOR6，啟用外接狀態燈後 M6 停用，因此 X8 無法使用。 */
#if USE_GPIO_STATUS_LED && (STATUS_LED_PIN == MOTOR6_PIN)
  #define MOTOR6_OUTPUT_ENABLED 0
#else
  #define MOTOR6_OUTPUT_ENABLED 1
#endif

static inline bool motorOutputEnabled(uint8_t i) {
#if !MOTOR6_OUTPUT_ENABLED
  return i != 5;   /* index 5 = M6 */
#else
  (void)i;
  return true;
#endif
}

static uint8_t motorCount = MOTOR_COUNT;

static inline void escWriteUs(uint8_t i, float us) {
  if (!motorOutputEnabled(i)) return;
  if (us < ESC_MIN) us = ESC_MIN;
  if (us > ESC_MAX) us = ESC_MAX;

  /* 將 1000~2000us 映射到 0~(2^ESC_PWM_BITS - 1) 的 duty。 */
  const uint32_t maxDuty = (1UL << ESC_PWM_BITS) - 1UL;
  uint32_t duty = (uint32_t)(us * (float)maxDuty / (float)ESC_PERIOD_US + 0.5f);
  if (duty > maxDuty) duty = maxDuty;

#if ESC_LEDC_BY_PIN
  ledcWrite(MOTOR_PINS[i], duty);
#else
  ledcWrite(i, duty);
#endif
}

/* 對所有啟用中的馬達輸出同一個 PWM (ESC 行程校正用) */
static inline void escWriteAllUs(float us) {
  for (uint8_t i = 0; i < MAX_MOTORS; i++) escWriteUs(i, us);
}

/* 開機 ESC 行程校正: 先全油門, 再降到最低油門。
 * 阻塞式, 僅可在 setup() 內、控制迴圈啟動前呼叫。
 * 校正期間馬達會短暫收到全油門訊號, 務必拆槳或固定好機體。 */
static inline void motorsEscCalibrate() {
#if ESC_CAL_ENABLE
  Serial.printf("[ESC] 行程校正: 輸出 %dus 維持 %dms (請拆槳)\n",
                ESC_CAL_HIGH_US, ESC_CAL_TIME_MS);
  escWriteAllUs(ESC_CAL_HIGH_US);
  delay(ESC_CAL_TIME_MS);
  escWriteAllUs(ESC_MIN);
  Serial.printf("[ESC] 已降到 %dus, 等待 %dms 完成初始化\n",
                ESC_MIN, ESC_CAL_LOW_MS);
  delay(ESC_CAL_LOW_MS);
#else
  escWriteAllUs(ESC_MIN);
#endif
}

static inline void motorsInit() {
  for (uint8_t i = 0; i < MAX_MOTORS; i++) {
    if (!motorOutputEnabled(i)) continue;
#if ESC_LEDC_BY_PIN
    /* core 3.x 會自動分配 LEDC 通道, 避免與其他周邊衝突。 */
    ledcAttach(MOTOR_PINS[i], ESC_PWM_HZ, ESC_PWM_BITS);
#else
    ledcSetup(i, ESC_PWM_HZ, ESC_PWM_BITS);
    ledcAttachPin(MOTOR_PINS[i], i);
#endif
    escWriteUs(i, ESC_MIN);
  }
}

/* 切換 4 / 8 槳；未使用的馬達維持 ESC_MIN，不 detach。
 * 回傳 false 表示 M6 被狀態燈占用，無法使用 X8（維持原槳數）。 */
static inline bool motorsApplyCount(uint8_t count) {
  if (count != 8) count = 4;
#if !MOTOR6_OUTPUT_ENABLED
  if (count == 8) return false;
#endif
  motorCount = count;
  for (uint8_t i = count; i < MAX_MOTORS; i++) escWriteUs(i, ESC_MIN);
  return true;
}

#endif
