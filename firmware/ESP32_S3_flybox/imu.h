#ifndef FLYBOX_IMU_H
#define FLYBOX_IMU_H

#include <Arduino.h>
#include <M5Unified.h>
#include <Preferences.h>
#include "config.h"

/* 機體座標 (NED): +X 前 (Type-C), +Y 右, +Z 下 */
struct GyroData { float roll, pitch, yaw; };   /* deg/s */
struct Attitude  { float roll, pitch, yaw; };  /* deg, yaw 0~360 */
struct Axis3     { float x, y, z; };

/* 一維卡爾曼濾波 (隨機漫步模型): 單軸角速度去噪。
 * 預測: x = x, P = P + Q
 * 更新: K = P / (P + R), x += K * (z - x), P = (1 - K) * P
 * Q 大 -> 信任量測、反應快; R 大 -> 信任模型、較平滑。
 */
class Kalman1D {
public:
  Kalman1D() : _x(0), _p(0) {}
  void reset() { _x = 0; _p = 0; }
  float update(float z) {
    if (_p <= 0.0f) {          /* 第一筆: 直接以量測初始化 */
      _x = z;
      _p = GYRO_KALMAN_P_INIT;
      return _x;
    }
    _p += GYRO_KALMAN_Q;
    float k = _p / (_p + GYRO_KALMAN_R);
    _x += k * (z - _x);
    _p *= (1.0f - k);
    return _x;
  }

private:
  float _x, _p;
};

/* BMI270 + BMM150 讀取器:
 *   1. 開機 / calibrate() 時量測 BMI270 陀螺靜止零點偏移。
 *   2. update() 讀取 M5Unified 的最新資料, 扣除零點、轉到機體座標,
 *      對角速度做卡爾曼濾波, 並以互補濾波估 roll / pitch / yaw。
 *   3. BMM150 位於 BMI270 的 Sensor Hub, M5Unified 會一併讀取;
 *      mag.ok() 表示地磁資料有效 (BMM150 有回應且量值合理)。
 *   4. BMM150 校正 (硬鐵零點 + 軟鐵比例) 存於 NVS, 重開機仍保留。
 */
class Imu {
public:
  Imu() : _ok(false), _magOk(false), _attInit(false), _levelValid(false), _lastUs(0),
          _magCalActive(false), _magCalDone(false), _magCalValid(false),
          _magCalStartMs(0), _magCalMs(0), _magCalSamples(0),
          _flipSinceMs(0), _flipped(false) {
    _o[0] = _o[1] = _o[2] = 0.0f;
    _f[0] = _f[1] = _f[2] = 0.0f;
    _rate = { 0.0f, 0.0f, 0.0f };
    _att  = { 0.0f, 0.0f, 0.0f };
    _attOut = { 0.0f, 0.0f, 0.0f };
    _attOff[0] = _attOff[1] = 0.0f;
    _acc  = { 0.0f, 0.0f, 0.0f };
    _mag  = { 0.0f, 0.0f, 0.0f };
    _magRaw = { 0.0f, 0.0f, 0.0f };
    for (uint8_t i = 0; i < 3; i++) {
      _magOff[i]   = 0.0f;
      _magScale[i] = 1.0f;
      _magMin[i]   = 1e9f;
      _magMax[i]   = -1e9f;
    }
  }

  bool begin() {
    magCalLoad();
    levelLoad();
    _ok = M5.Imu.isEnabled();
    return _ok;
  }
  bool ok() const    { return _ok; }
  bool magOk() const { return _magOk; }

  /* IMU 判定機體上下翻轉 (需持續 FLIP_CONFIRM_MS) */
  bool flipped() const { return _flipped; }

  /* 目前這一刻是否倒置 (未經確認時間), 供解鎖前檢查。
   * 以加速度計重力方向計算傾角: 0 度 = 平放, 180 度 = 完全倒置,
   * 不受 Roll/Pitch 估算在倒飛時失去方向性 (pitch 被限在 ±90) 影響。 */
  bool upsideDown() const {
#if FLIP_STOP_ENABLE
    const float n2 = _acc.x * _acc.x + _acc.y * _acc.y + _acc.z * _acc.z;
    if (n2 < 0.09f) return false;          /* 自由落體 / 無有效重力 */
    float c = _acc.z / sqrtf(n2);          /* 平放 = +1, 倒置 = -1 */
    if (c >  1.0f) c =  1.0f;
    if (c < -1.0f) c = -1.0f;
    const float tilt = acosf(c) * RAD_TO_DEG;
    return (tilt > FLIP_ANGLE_DEG) || (_acc.z < -FLIP_ACC_UP_G);
#else
    return false;
#endif
  }

  bool magCalActive() const { return _magCalActive; }
  bool magCalValid()  const { return _magCalValid; }

  /* 清除 BMM150 校正資料 (NVS)，重置為預設值 */
  void magCalClear() {
    Preferences p;
    if (!p.begin("flybox", false)) return;
    p.remove("mox"); p.remove("moy"); p.remove("moz");
    p.remove("msx"); p.remove("msy"); p.remove("msz");
    p.end();
    _magOff[0] = _magOff[1] = _magOff[2] = 0.0f;
    _magScale[0] = _magScale[1] = _magScale[2] = 1.0f;
    _magCalValid = false;
    _attInit = false;   /* 重新初始化 yaw */
  }

  /* 校正完成事件 (讀取後清除), 供主程式送出 evt */
  bool magCalDone() {
    if (!_magCalDone) return false;
    _magCalDone = false;
    return true;
  }

  /* BMM150 硬鐵 / 軟鐵校正: 期間請把機體各方向緩慢旋轉。
   * 非阻塞; update() 收集樣本, 時間到自動計算並存入 NVS。 */
  bool magCalStart(uint32_t durationMs) {
    if (!_ok || _magCalActive) return false;
    if (durationMs == 0) durationMs = BMM150_CAL_MS;
    _magCalActive  = true;
    _magCalDone    = false;
    _magCalValid   = false;
    _magCalMs      = durationMs;
    _magCalStartMs = millis();
    _magCalSamples = 0;
    for (uint8_t i = 0; i < 3; i++) {
      _magMin[i] =  1e9f;
      _magMax[i] = -1e9f;
    }
    return true;
  }

  /* 量測 BMI270 陀螺靜止零點 (機體必須靜止放平); 同時重置濾波器與姿態 */
  void calibrate(uint16_t samples) {
    if (samples == 0) samples = 1;
    float sum[3] = { 0.0f, 0.0f, 0.0f };
    uint16_t n = 0;
    uint32_t start = millis();
    /* BMI270 約 100Hz 輸出: 每筆之間留 1ms, 並加上逾時保護,
     * 避免 IMU 無回應時卡在開機流程。 */
    while (n < samples && millis() - start < (uint32_t)samples * 20UL + 2000UL) {
      if (M5.Imu.update()) {
        auto d = M5.Imu.getImuData();
        sum[0] += d.gyro.x;
        sum[1] += d.gyro.y;
        sum[2] += d.gyro.z;
        n++;
      }
      delay(1);
    }
    if (n) {
      _o[0] = sum[0] / n;
      _o[1] = sum[1] / n;
      _o[2] = sum[2] / n;
    }
    _f[0] = _f[1] = _f[2] = 0.0f;
    _rate = { 0.0f, 0.0f, 0.0f };
    _att  = { 0.0f, 0.0f, 0.0f };
    _attOut = _att;
    _acc  = { 0.0f, 0.0f, 0.0f };
    _mag  = { 0.0f, 0.0f, 0.0f };
    _magRaw = { 0.0f, 0.0f, 0.0f };
#if GYRO_KALMAN_ENABLE
    _kR.reset(); _kP.reset(); _kY.reset();
#endif
    _attInit = false;
    _lastUs  = 0;
    _flipSinceMs = 0;
    _flipped = false;
  }

  /* 以目前姿態作為 Roll / Pitch 零點 (機體必須靜止放平), 並存入 NVS。
   * 校正後 attitude() 的 roll / pitch 即為 0, 內部姿態積分狀態不變。 */
  void calibrateLevel() {
    _attOff[0] = _att.roll;
    _attOff[1] = _att.pitch;
    levelSave();
    applyLevelOffset();
  }

  /* 清除 Roll / Pitch 歸零校正 (NVS) */
  void levelClear() {
    _attOff[0] = _attOff[1] = 0.0f;
    levelSave();
    applyLevelOffset();
  }

  bool levelValid() const { return _levelValid; }

  /* 姿態是否已由加速度計 / 地磁計完成初始化 */
  bool attReady() const { return _attInit; }

  /* 有新資料時更新濾波與姿態; 回傳目前濾波後的機體角速度 */
  GyroData update() {
    if (!M5.Imu.update()) return _rate;

    uint32_t now = micros();
    float dt = (_lastUs == 0) ? 0.0f : (now - _lastUs) * 1e-6f;
    _lastUs = now;
    if (dt > CTRL_MAX_DT) dt = CTRL_MAX_DT;

    auto d = M5.Imu.getImuData();

    /* ---- 角速度: 扣零點 -> 機體軸向 -> 濾波 ---- */
    float g[3] = {
      d.gyro.value[0] - _o[0],
      d.gyro.value[1] - _o[1],
      d.gyro.value[2] - _o[2]
    };
    float r = g[IMU_GYRO_ROLL_AXIS]  * IMU_GYRO_ROLL_SIGN;
    float p = g[IMU_GYRO_PITCH_AXIS] * IMU_GYRO_PITCH_SIGN;
    float y = g[IMU_GYRO_YAW_AXIS]   * IMU_GYRO_YAW_SIGN;

#if GYRO_KALMAN_ENABLE
    _f[0] = _kR.update(r);
    _f[1] = _kP.update(p);
    _f[2] = _kY.update(y);
#else
    _f[0] += GYRO_LPF * (r - _f[0]);
    _f[1] += GYRO_LPF * (p - _f[1]);
    _f[2] += GYRO_LPF * (y - _f[2]);
#endif
    _rate = { _f[0], _f[1], _f[2] };

    /* ---- 加速度計 (g): +X 前 / +Y 右 / +Z 下 ---- */
    _acc.x = d.accel.value[IMU_ACC_FORWARD_AXIS] * IMU_ACC_FORWARD_SIGN;
    _acc.y = d.accel.value[IMU_ACC_RIGHT_AXIS]   * IMU_ACC_RIGHT_SIGN;
    _acc.z = d.accel.value[IMU_ACC_DOWN_AXIS]    * IMU_ACC_DOWN_SIGN;

    /* ---- 地磁計 (uT): +X 前 / +Y 右 / +Z 下 ---- */
    _magRaw.x = d.mag.value[IMU_MAG_FORWARD_AXIS] * IMU_MAG_FORWARD_SIGN;
    _magRaw.y = d.mag.value[IMU_MAG_RIGHT_AXIS]   * IMU_MAG_RIGHT_SIGN;
    _magRaw.z = d.mag.value[IMU_MAG_DOWN_AXIS]    * IMU_MAG_DOWN_SIGN;

    /* 校正期間收集未補償樣本; 完成後套用硬鐵零點與軟鐵比例 */
    if (_magCalActive) updateMagCal();
    _mag.x = (_magRaw.x - _magOff[0]) * _magScale[0];
    _mag.y = (_magRaw.y - _magOff[1]) * _magScale[1];
    _mag.z = (_magRaw.z - _magOff[2]) * _magScale[2];

    float magNorm = sqrtf(_mag.x * _mag.x + _mag.y * _mag.y + _mag.z * _mag.z);
    /* BMM150 量測範圍約 ±1300uT; 地球磁場約 25~65uT。
     * 低於 5uT 視為沒有資料 (Sensor Hub 未回應時為 0)。 */
    _magOk = (magNorm > 5.0f && magNorm < 2000.0f);

    updateAttitude(dt);
    return _rate;
  }

  const GyroData& rates()    const { return _rate; }
  const Attitude& attitude() const { return _attOut; }
  const Axis3&    accel()    const { return _acc; }
  const Axis3&    mag()      const { return _mag; }

private:
  /* ---------- Roll / Pitch 歸零校正 (NVS) ----------
   * 軸向定義改動後 (roll/pitch 互換 + pitch 反號) 舊的零點偏移對應
   * 的是不同的軸, 因此改用新的 key (lvlo2 / lvlp2) 讓舊值自動失效,
   * 避免把舊 roll 偏移套到新的 roll 軸上。 */
  void levelLoad() {
    Preferences p;
    if (!p.begin("flybox", true)) return;
    if (p.isKey("lvlo2") && p.isKey("lvlp2")) {
      _attOff[0] = p.getFloat("lvlo2", 0.0f);
      _attOff[1] = p.getFloat("lvlp2", 0.0f);
      _levelValid = true;
    }
    p.end();
  }

  void levelSave() {
    Preferences p;
    if (!p.begin("flybox", false)) return;
    p.putFloat("lvlo2", _attOff[0]);
    p.putFloat("lvlp2", _attOff[1]);
    p.end();
    _levelValid = true;
  }

  /* ---------- BMM150 校正資料 (NVS) ---------- */
  void magCalLoad() {
    Preferences p;
    if (!p.begin("flybox", true)) return;
    if (p.isKey("mox") && p.isKey("moy") && p.isKey("moz") &&
        p.isKey("msx") && p.isKey("msy") && p.isKey("msz")) {
      _magOff[0]   = p.getFloat("mox", 0.0f);
      _magOff[1]   = p.getFloat("moy", 0.0f);
      _magOff[2]   = p.getFloat("moz", 0.0f);
      _magScale[0] = p.getFloat("msx", 1.0f);
      _magScale[1] = p.getFloat("msy", 1.0f);
      _magScale[2] = p.getFloat("msz", 1.0f);
    }
    p.end();
  }

  void magCalSave() {
    Preferences p;
    if (!p.begin("flybox", false)) return;
    p.putFloat("mox", _magOff[0]);
    p.putFloat("moy", _magOff[1]);
    p.putFloat("moz", _magOff[2]);
    p.putFloat("msx", _magScale[0]);
    p.putFloat("msy", _magScale[1]);
    p.putFloat("msz", _magScale[2]);
    p.end();
  }

  void updateMagCal() {
    float n = sqrtf(_magRaw.x * _magRaw.x + _magRaw.y * _magRaw.y +
                    _magRaw.z * _magRaw.z);
    if (n > 5.0f && n < 2000.0f) {
      if (_magRaw.x < _magMin[0]) _magMin[0] = _magRaw.x;
      if (_magRaw.x > _magMax[0]) _magMax[0] = _magRaw.x;
      if (_magRaw.y < _magMin[1]) _magMin[1] = _magRaw.y;
      if (_magRaw.y > _magMax[1]) _magMax[1] = _magRaw.y;
      if (_magRaw.z < _magMin[2]) _magMin[2] = _magRaw.z;
      if (_magRaw.z > _magMax[2]) _magMax[2] = _magRaw.z;
      _magCalSamples++;
    }

    if (millis() - _magCalStartMs < _magCalMs) return;

    _magCalActive = false;
    _magCalDone   = true;
    _magCalValid  = false;
    if (_magCalSamples < 20) return;

    float span[3] = {
      _magMax[0] - _magMin[0],
      _magMax[1] - _magMin[1],
      _magMax[2] - _magMin[2]
    };
    for (uint8_t i = 0; i < 3; i++) {
      if (span[i] < MAG_CAL_MIN_SPAN_UT) return;
    }

    float half[3];
    float avg = 0.0f;
    for (uint8_t i = 0; i < 3; i++) {
      half[i] = span[i] * 0.5f;
      avg += half[i];
    }
    avg /= 3.0f;

    for (uint8_t i = 0; i < 3; i++) {
      _magOff[i] = (_magMin[i] + _magMax[i]) * 0.5f;
      float s = avg / half[i];
      if (s < 0.25f) s = 0.25f;
      if (s > 4.0f)  s = 4.0f;
      _magScale[i] = s;
    }
    magCalSave();
    _magCalValid = true;
    _attInit = false;   /* 用新的地磁校正值重新初始化 yaw */
  }

  static float wrap180(float a) {
    while (a >  180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
  }
  static float wrap360(float a) {
    while (a >= 360.0f) a -= 360.0f;
    while (a <    0.0f) a += 360.0f;
    return a;
  }

  /* 傾斜補償方位角: 以目前 roll/pitch 把地磁向量轉到水平面,
   * 回傳以磁北為 0 度、順時針增加的方位角 (含磁偏角)。
   * 傾斜補償公式的 pitch 採「機頭抬起為正」, 而 _att.pitch 是
   * 「機頭向下為正」, 因此這裡用 -pitch 代入 (cos 為偶函數不受影響)。 */
  float headingFromMag() const {
    const float sr = sinf(_att.roll  * DEG_TO_RAD);
    const float cr = cosf(_att.roll  * DEG_TO_RAD);
    const float sp = sinf(-_att.pitch * DEG_TO_RAD);
    const float cp = cosf(_att.pitch * DEG_TO_RAD);
    const float xh = _mag.x * cp + _mag.y * sr * sp + _mag.z * cr * sp;
    const float yh = _mag.y * cr - _mag.z * sr;
    return wrap360(atan2f(-yh, xh) * RAD_TO_DEG + MAG_DECLINATION_DEG);
  }

  void updateAttitude(float dt) {
    const float accNorm = sqrtf(_acc.x * _acc.x + _acc.y * _acc.y + _acc.z * _acc.z);
    const bool  accOk   = (accNorm > ATT_ACC_MIN_G && accNorm < ATT_ACC_MAX_G);

    float rollAcc = 0.0f, pitchAcc = 0.0f;
    if (accOk) {
      /* 機體 +Z 軸的加速度慣例: 平放時 _acc.z = +1g、倒置 -1g
       * (翻機判定也用這個慣例)。_acc 為機體軸的重力分量:
       * 前 = +X (機頭下壓時為正)、右 = +Y (右側下壓時為正)。
       * 正方向: roll+ = 右側向下, pitch+ = 機頭向下。 */
      rollAcc  = atan2f(_acc.y, _acc.z) * RAD_TO_DEG;
      pitchAcc = atan2f(_acc.x, sqrtf(_acc.y * _acc.y + _acc.z * _acc.z)) * RAD_TO_DEG;
    }

    /* 第一筆有效資料: 直接以加速度計 / 地磁計初始化 */
    if (!_attInit) {
      if (!accOk) return;
      _att.roll  = rollAcc;
      _att.pitch = pitchAcc;
      _att.yaw   = _magOk ? headingFromMag() : 0.0f;
      _attInit = true;
      applyLevelOffset();
      return;
    }

    /* 陀螺儀積分 */
    _att.roll  = wrap180(_att.roll  + _f[0] * dt);
    _att.pitch = wrap180(_att.pitch + _f[1] * dt);
    _att.yaw   = wrap360(_att.yaw   + _f[2] * dt);

    /* 加速度計修正 roll/pitch (只在接近 1g 時修正) */
    if (accOk) {
      const float k = dt / (ATT_TAU_S + dt);
      _att.roll  = wrap180(_att.roll  + k * wrap180(rollAcc  - _att.roll));
      _att.pitch = wrap180(_att.pitch + k * wrap180(pitchAcc - _att.pitch));
    }
    if (_att.pitch >  90.0f) _att.pitch =  90.0f;
    if (_att.pitch < -90.0f) _att.pitch = -90.0f;

    /* 地磁計修正 yaw (需要有效的地磁資料) */
    if (_magOk) {
      const float k = dt / (ATT_MAG_TAU_S + dt);
      const float target = wrap360(MAG_HEADING_SIGN * headingFromMag());
      _att.yaw = wrap360(_att.yaw + k * wrap180(target - _att.yaw));
    }

    applyLevelOffset();
    updateFlip();
  }

  /* 把 Roll / Pitch 歸零校正量套用到輸出姿態 (不影響內部積分狀態) */
  void applyLevelOffset() {
    _attOut.roll  = wrap180(_att.roll  - _attOff[0]);
    _attOut.pitch = wrap180(_att.pitch - _attOff[1]);
    _attOut.yaw   = _att.yaw;
  }

  /* 翻機判定: 倒置以加速度計 Z 軸判斷 (平放 +1g、倒置 -1g),
   * 不受 Roll/Pitch 估算在倒飛時失去方向性的影響;
   * 另外以傾角超過門檻作為輔助條件。
   * 條件需持續 FLIP_CONFIRM_MS 才成立, 避免瞬間負 G / 特技滾轉誤判。 */
  void updateFlip() {
#if FLIP_STOP_ENABLE
    if (!upsideDown()) {
      _flipSinceMs = 0;
      _flipped = false;
      return;
    }
    const uint32_t now = millis();
    if (_flipSinceMs == 0) _flipSinceMs = now;
    if (now - _flipSinceMs >= FLIP_CONFIRM_MS) _flipped = true;
#endif
  }

  bool  _ok;
  bool  _magOk;
  bool  _attInit;
  float _o[3];        /* 陀螺零點 (M5Unified 板載座標) */
  float _f[3];        /* 濾波後角速度 (機體座標) */
  uint32_t _lastUs;
  GyroData _rate;
  Attitude _att;
  Attitude _attOut;    /* 套用 Roll/Pitch 歸零校正後的輸出姿態 */
  float    _attOff[2]; /* Roll / Pitch 零點偏移 (deg) */
  bool     _levelValid;
  Axis3    _acc;
  Axis3    _mag;
  Axis3    _magRaw;   /* 未補償地磁 (機體座標) */

  /* BMM150 校正狀態 / 資料 */
  bool     _magCalActive;
  bool     _magCalDone;
  bool     _magCalValid;
  uint32_t _magCalStartMs;
  uint32_t _magCalMs;
  uint32_t _magCalSamples;
  float    _magOff[3];
  float    _magScale[3];
  float    _magMin[3];
  float    _magMax[3];

  /* 翻機偵測 */
  uint32_t _flipSinceMs;
  bool     _flipped;
#if GYRO_KALMAN_ENABLE
  Kalman1D _kR, _kP, _kY;
#endif
};

#endif
