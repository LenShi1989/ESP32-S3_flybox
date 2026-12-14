#ifndef FLYBOX_MIXER_H
#define FLYBOX_MIXER_H

#include <Arduino.h>
#include "config.h"

/* 混控: 輸出 (us) = 油門 + roll/pitch/yaw PID 修正量。
 * 支援執行中切換 4 槳 (Quad-X / Quad-+) 與 8 槳 (X8 同軸)。
 *
 * 4 槳 Quad-X (Type-C 機頭朝上, M1~M4 為上槳):
 *
 *        Type-C / 機頭 ^
 *    M1(FL) CW      M2(FR) CCW
 *            \   /
 *             \ /
 *              X
 *             / \
 *            /   \
 *    M4(RL) CCW      M3(RR) CW
 *          機尾 v
 *
 *   對角同轉向 (M1/M3 = CW, M2/M4 = CCW); 正/反槳需對應馬達轉向。
 *
 * 混控正向 (與 config.h / controlStep 的設定點同號):
 *   roll+  = 右傾 -> 右側 M2/M3 減速、左側 M1/M4 加速
 *   pitch+ = 機頭下壓 (前進) -> 前 M1/M2 減速、後 M3/M4 加速
 *   yaw+   = 機頭左轉 (由上往下看逆時針) -> 加速 CW 槳 M1/M3、
 *            減速 CCW 槳 M2/M4, 靠反作用力矩讓機頭逆時針轉。
 *
 * 8 槳 X8 同軸 (4 臂, 每臂上下兩顆反槳):
 *   上槳 M1~M4 位置/轉向同上; 下槳 M5~M8 依序對應同臂
 *   (M5=FL, M6=FR, M7=RR, M8=RL), 同 roll/pitch、yaw 反號。
 */

/* 每臂係數 [roll, pitch, yaw] (單一槳) */
#if KK_FRAME == 0
static const int8_t MIX_ARM[4][3] = {
  {  1, -1,  1 },  /* M1 FL: roll+, pitch-, yaw+(CW)      */
  { -1, -1, -1 },  /* M2 FR: roll-, pitch-, yaw-(CCW)     */
  { -1,  1,  1 },  /* M3 RR: roll-, pitch+, yaw+(CW)      */
  {  1,  1, -1 }   /* M4 RL: roll+, pitch+, yaw-(CCW)     */
};
#else
static const int8_t MIX_ARM[4][3] = {
  {  0, -1,  1 },  /* M1 前 (需照此順序接線) */
  { -1,  0, -1 },  /* M2 右 */
  {  0,  1,  1 },  /* M3 後 */
  {  1,  0, -1 }   /* M4 左 */
};
#endif

/* 混控結果: 供主程式回報與 anti-windup 使用。
 * rpyScale < 1 表示 roll/pitch 為避免輸出超出 ESC 行程而被縮小;
 * yawScale < 1 表示 yaw 已被行程限制。 */
struct MixerInfo {
  float rpyScale;
  float yawScale;
  bool  saturated;
};

/* 依 motorCount (4 或 8) 計算各馬達輸出 (us)。
 *
 * 參考 ArduPilot AP_MotorsMatrix::output_armed_stabilizing():
 *   1. 先計算 yaw 在目前油門下每個馬達還剩多少行程, 把 yaw 限制在
 *      可容納範圍 (yaw 優先, 不被 roll/pitch 吃掉)。
 *   2. 再把 roll/pitch 修正量依剩餘行程等比縮小 (rpyScale), 讓所有
 *      馬達輸出都落在 ESC_MIN~ESC_MAX, 避免硬切造成姿態突然改變。
 *   3. 油門本身不改; 因此低油門時不會為了修正而自行加油門。
 *
 * info 可為 nullptr; 有傳入時回填縮放比例與是否飽和。
 */
static inline void mixerCompute(uint8_t motorCount, float thr,
                                float roll, float pitch, float yaw, float* out,
                                MixerInfo* info = nullptr) {
  uint8_t n = (motorCount == 8) ? 8 : 4;
  if (n > MAX_MOTORS) n = MAX_MOTORS;

  if (thr < ESC_MIN) thr = ESC_MIN;
  if (thr > ESC_MAX) thr = ESC_MAX;

  /* ---- 第一步: 限制 yaw, 保留每個馬達的行程 ---- */
  float yawLimit = fabsf(yaw);
  for (uint8_t i = 0; i < n; i++) {
    uint8_t a = i & 3;
    const float yawFactor = (i < 4) ? (float)MIX_ARM[a][2]
                                    : -(float)MIX_ARM[a][2];
    if (yawFactor == 0.0f) continue;
    const float room = (yaw * yawFactor > 0.0f) ? (ESC_MAX - thr)
                                                : (thr - ESC_MIN);
    const float motorLimit = room / fabsf(yawFactor);
    if (motorLimit < yawLimit) yawLimit = motorLimit;
  }
  if (yawLimit < 0.0f) yawLimit = 0.0f;
  const float yawApplied = (yaw >= 0.0f) ? yawLimit : -yawLimit;

  /* ---- 第二步: 依剩餘行程縮小 roll/pitch ---- */
  float rpyScale = 1.0f;
  for (uint8_t i = 0; i < n; i++) {
    uint8_t a = i & 3;
    const float yawFactor = (i < 4) ? (float)MIX_ARM[a][2]
                                    : -(float)MIX_ARM[a][2];
    const float base = thr + yawApplied * yawFactor;
    const float rp = (float)MIX_ARM[a][0] * roll +
                     (float)MIX_ARM[a][1] * pitch;
    if (rp > 0.0f) {
      const float s = (ESC_MAX - base) / rp;
      if (s < rpyScale) rpyScale = s;
    } else if (rp < 0.0f) {
      const float s = (base - ESC_MIN) / (-rp);
      if (s < rpyScale) rpyScale = s;
    }
  }
  if (rpyScale < 0.0f) rpyScale = 0.0f;
  if (rpyScale > 1.0f) rpyScale = 1.0f;

  /* ---- 第三步: 輸出 ---- */
  for (uint8_t i = 0; i < n; i++) {
    uint8_t a = i & 3;
    const float yawFactor = (i < 4) ? (float)MIX_ARM[a][2]
                                    : -(float)MIX_ARM[a][2];
    float v = thr + yawApplied * yawFactor
                  + rpyScale * ((float)MIX_ARM[a][0] * roll +
                                (float)MIX_ARM[a][1] * pitch);
    if (v < ESC_MIN) v = ESC_MIN;
    if (v > ESC_MAX) v = ESC_MAX;
    out[i] = v;
  }

  if (info) {
    info->rpyScale  = rpyScale;
    info->yawScale  = (fabsf(yaw) > 0.001f) ? (yawLimit / fabsf(yaw)) : 1.0f;
    info->saturated = (rpyScale < 0.999f || yawLimit < fabsf(yaw) - 0.001f);
  }
}

#endif
