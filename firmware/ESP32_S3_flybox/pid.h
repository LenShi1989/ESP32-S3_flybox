#ifndef FLYBOX_PID_H
#define FLYBOX_PID_H

#include <Arduino.h>

/* =============================================================
 * ArduPilot 風格三軸 rate PID (參考 libraries/AC_PID/AC_PID.cpp)
 * -------------------------------------------------------------
 * 與舊版差異:
 *   1. P / I / D / FF 分開，支援目標前饋 (kff) 與目標微分前饋 (kdff)。
 *   2. 目標值、誤差、D 項各自可低通濾波 (filt_T / filt_E / filt_D)。
 *   3. D 作用於「量測值」並濾波，避免搖桿設定點跳變造成 D 衝擊；
 *      需要等同 ArduPilot「D 作用於誤差」時，把 kdff 設成 kd 即可。
 *   4. 積分項在輸出受限時只允許往誤差變小的方向增減 (shrink-not-grow)，
 *      對應 AC_PID::update_i() 的 limit 行為。
 *   5. 可限制 P+D 總量 (pdMax)，對應 ArduPilot 的 *_PDMX 參數。
 *
 * 輸出單位沿用本專案的 us (ESC 修正量)，不是 ArduPilot 的 0~1 推力。
 * update() 的第四個參數 limit = true 表示「限制積分成長」(與 ArduPilot
 * 同名參數語意一致)，不是「允許積分」。舊程式若需要允許積分請傳 false。
 * ============================================================= */
class PID {
public:
  PID()
    : _kp(0), _ki(0), _kd(0), _kff(0), _kdff(0),
      _filtT_hz(0), _filtE_hz(0), _filtD_hz(20.0f),
      _target(0), _error(0), _derivative(0), _targetDerivative(0),
      _lastMeas(0), _iTerm(0),
      _outMin(-400), _outMax(400), _iLimit(0), _pdMax(0),
      _havePrev(false) {}

  void setTunings(float kp, float ki, float kd) { _kp = kp; _ki = ki; _kd = kd; }
  void setFF(float kff, float kdff) { _kff = kff; _kdff = kdff; }
  void setFilters(float targetHz, float errorHz, float derivHz) {
    _filtT_hz = targetHz;
    _filtE_hz = errorHz;
    _filtD_hz = derivHz;
  }
  void setPDLimit(float pdMax) { _pdMax = pdMax; }
  void setOutputLimits(float lo, float hi) { _outMin = lo; _outMax = hi; }
  void setIntegralLimit(float l) { _iLimit = l; }

  /* 清除積分與濾波器狀態；下一次 update() 會以當時輸入重新初始化，
   * 不會把上鎖期間或模式切換瞬間的誤差帶進積分。 */
  void reset() {
    _target = 0.0f;
    _error = 0.0f;
    _derivative = 0.0f;
    _targetDerivative = 0.0f;
    _lastMeas = 0.0f;
    _iTerm = 0.0f;
    _havePrev = false;
  }

  /* target / measured 單位 deg/s, dt 秒。
   * limit=true 時積分只允許往減少誤差的方向變化 (anti-windup)。
   * 回傳 P + I + D + FF 的限幅結果。 */
  float update(float target, float measured, float dt, bool limit = false) {
    if (dt <= 0.0f) return 0.0f;
    if (!isfinite(target) || !isfinite(measured)) return 0.0f;

    if (!_havePrev) {
      _target            = target;
      _error             = target - measured;
      _derivative        = 0.0f;
      _targetDerivative  = 0.0f;
      _lastMeas          = measured;
      _havePrev          = true;
    } else {
      const float targetLast = _target;

      /* 目標低通 (filt_T_hz = 0 表示不濾波) */
      _target += lpfAlpha(_filtT_hz, dt) * (target - _target);

      /* 誤差低通 (filt_E_hz = 0 表示不濾波) */
      float error = _target - measured;
      _error += lpfAlpha(_filtE_hz, dt) * (error - _error);

      /* D 作用於量測值，再低通；目標微分只提供 kdff 前饋。 */
      float measDeriv = (measured - _lastMeas) / dt;
      _derivative += lpfAlpha(_filtD_hz, dt) * (measDeriv - _derivative);
      _targetDerivative = (_target - targetLast) / dt;
      _lastMeas = measured;
    }

    /* 積分：limit=true 時，只有當積分正在把誤差拉回零才允許成長。 */
    if (!isZero(_ki)) {
      const bool shrinkOnly =
        (limit && !((_iTerm > 0.0f && _error < 0.0f) ||
                    (_iTerm < 0.0f && _error > 0.0f)));
      if (!shrinkOnly) {
        _iTerm += _ki * _error * dt;
        if (_iLimit > 0.0f) {
          if (_iTerm >  _iLimit) _iTerm =  _iLimit;
          if (_iTerm < -_iLimit) _iTerm = -_iLimit;
        }
      }
    }

    float p = _kp * _error;
    float d = -_kd * _derivative;

    /* P+D 總量限制 (ArduPilot *_PDMX)。0 = 停用。 */
    if (_pdMax > 0.0f) {
      const float pdAbs = fabsf(p + d);
      if (pdAbs > _pdMax) {
        const float s = _pdMax / pdAbs;
        p *= s;
        d *= s;
      }
    }

    float out = p + d + _iTerm + _kff * _target + _kdff * _targetDerivative;
    if (out > _outMax) out = _outMax;
    if (out < _outMin) out = _outMin;
    return out;
  }

  float kp()   const { return _kp; }
  float ki()   const { return _ki; }
  float kd()   const { return _kd; }
  float kff()  const { return _kff; }
  float kdff() const { return _kdff; }
  float iTerm() const { return _iTerm; }

private:
  /* 一階低通係數: alpha = dt / (dt + 1/(2*pi*f))。
   * f <= 0 時回傳 1.0 (不濾波)。 */
  static float lpfAlpha(float hz, float dt) {
    if (hz <= 0.0f) return 1.0f;
    const float tau = 1.0f / (6.283185307f * hz);
    return dt / (dt + tau);
  }
  static bool isZero(float v) { return fabsf(v) < 1e-6f; }

  float _kp, _ki, _kd, _kff, _kdff;
  float _filtT_hz, _filtE_hz, _filtD_hz;
  float _target, _error, _derivative, _targetDerivative;
  float _lastMeas;
  float _iTerm;
  float _outMin, _outMax, _iLimit, _pdMax;
  bool  _havePrev;
};

#endif
