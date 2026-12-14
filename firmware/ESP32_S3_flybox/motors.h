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
 * X8 同軸共用腳位:
 *   MOTOR5~8 預設與同臂 MOTOR1~4 使用相同 GPIO (M5=G5, M6=G6,
 *   M7=G7, M8=G8)。同一腳位只會初始化/輸出一次; 8 槳模式下把同臂
 *   上下槳的輸出取平均, 因為共用訊號無法差動, 上下槳相反的 yaw 分量
 *   會互相抵銷 (roll/pitch 相同, 不受影響)。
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

/* 狀態燈若與某顆馬達使用同一腳位，該馬達停用（不初始化 PWM，也不輸出）。
 * 目前 MOTOR6_PIN=G6、STATUS_LED_PIN=G39，兩者不同，M6 正常啟用。 */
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

/* 腳位 i 是否為該 GPIO 的第一次出現 (M5~M8 與 M1~M4 共用時回 false)。 */
static inline bool motorPinIsPrimary(uint8_t i) {
  for (uint8_t j = 0; j < i; j++) {
    if (MOTOR_PINS[j] == MOTOR_PINS[i]) return false;
  }
  return true;
}

/* 計算某個 GPIO 應輸出的 PWM: 若有其他邏輯馬達共用同一腳位,
 * 取所有啟用中馬達的平均 (X8 上下槳共用訊號時, yaw 分量互相抵銷)。 */
static inline float motorPinCommand(const float* us, uint8_t i, uint8_t count) {
  float sum = us[i];
  uint8_t n = 1;
  for (uint8_t j = i + 1; j < count && j < MAX_MOTORS; j++) {
    if (!motorOutputEnabled(j)) continue;
    if (MOTOR_PINS[j] == MOTOR_PINS[i]) {
      sum += us[j];
      n++;
    }
  }
  return sum / (float)n;
}

/* 將 us 換算成 duty 並輸出到馬達 i 的 GPIO。 */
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

/* 輸出 4 或 8 顆馬達。count=8 時, 同一腳位的上下槳取平均後只寫一次;
 * count=4 時只輸出 M1~M4。 */
static inline void escWriteMotors(const float* us, uint8_t count) {
  if (count > MAX_MOTORS) count = MAX_MOTORS;
  for (uint8_t i = 0; i < count; i++) {
    if (!motorOutputEnabled(i)) continue;
    if (!motorPinIsPrimary(i)) continue;
    escWriteUs(i, motorPinCommand(us, i, count));
  }
}

/* 單顆馬達測試: 測試腳位輸出 testUs, 其餘腳位維持 ESC_MIN。
 * 因為共用腳位, 測 M1 或 M5 都會轉動同一個 GPIO 上的兩顆馬達。 */
static inline void escWriteTestMotor(uint8_t index, float us) {
  if (index < 1 || index > MAX_MOTORS) return;
  const uint8_t testPin = MOTOR_PINS[index - 1];
  for (uint8_t i = 0; i < MAX_MOTORS; i++) {
    if (!motorOutputEnabled(i)) continue;
    if (!motorPinIsPrimary(i)) continue;
    escWriteUs(i, (MOTOR_PINS[i] == testPin) ? us : (float)ESC_MIN);
  }
}

/* 對所有實際使用的腳位輸出同一個 PWM (ESC 行程校正用) */
static inline void escWriteAllUs(float us) {
  for (uint8_t i = 0; i < MAX_MOTORS; i++) {
    if (!motorOutputEnabled(i)) continue;
    if (!motorPinIsPrimary(i)) continue;
    escWriteUs(i, us);
  }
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
    if (!motorPinIsPrimary(i)) continue;   /* 共用腳位只初始化一次 */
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

/* 切換 4 / 8 槳。共用腳位時不需要把未使用的 M5~M8 寫成 ESC_MIN,
 * 否則會覆蓋同腳位 M1~M4 的輸出; 下一個控制週期會自動套用新槳數。 */
static inline bool motorsApplyCount(uint8_t count) {
  if (count != 8) count = 4;
#if !MOTOR6_OUTPUT_ENABLED
  if (count == 8) return false;
#endif
  motorCount = count;
  return true;
}

#endif
