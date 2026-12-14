#ifndef RC_CONFIG_H
#define RC_CONFIG_H

/* =============================================================
 * ESP32 D1 mini 遙控器 (RC) 設定 — 純 2.4G WiFi 版
 * -------------------------------------------------------------
 * 版本 (Version): 2.5.0   (見 FW_VERSION)
 * 名稱 (Name):    ESP32 D1 mini RC
 * -------------------------------------------------------------
 * 功能:
 *   - 只用 2.4G WiFi: WebSocket 用戶端連線 WT32-ETH01 接收機
 *   - 硬體遙控: 四軸搖桿 (ADC) + SW1~SW4 + VRC1 旋鈕
 *   - 軟體遙控: 網頁模擬搖桿 (WiFi)
 *   - VRC1 切換 SSD1306 OLED 顯示頁面
 *   - SPIFFS: 所有設定儲存在 /config.json
 *   - 開機流程: VRC1 選無人機 ID -> SW1 確認/按住校正 -> 放開結束
 *               按住 SW2 開機 = 沿用已存 ID/校正值
 * ============================================================= */

#include <Arduino.h>

#define FW_NAME "ESP32 D1 mini RC"
#define FW_VERSION "2.5.0"

/* ---------- OLED (SSD1306 I2C, 沿用測試碼接線) ---------- */
#define OLED_SDA 17
#define OLED_SCL 16
#define OLED_ADDR 0x3C
#define OLED_W 128
#define OLED_H 64
#define OLED_REFRESH_MS 200

/* ---------- 類比搖桿 (僅使用 ADC1；WiFi 開啟時 ADC2 無法讀取) ---------- */
#define PIN_THROTTLE 39   /* 油門 (VTX) */
#define PIN_YAW      35   /* 偏航 (VTY) */
#define PIN_PITCH    33   /* 俯仰 (VPIT) */
#define PIN_ROLL     34   /* 橫滾 (VROL) */
/* VRC1 原為 GPIO13 (ADC2)，改用 WiFi 後改接 GPIO36 (ADC1/VP) */
#define PIN_VRC1     36   /* 旋鈕 1: 選無人機 ID / 切換 OLED 頁面 */
/* VRC2/VRC4 為 ADC2，WiFi 模式下不可用；保留定義僅供接線參考 */
#define PIN_VRC2     25
#define PIN_VRC3     32
#define PIN_VRC4     12

/* ---------- 開關 (INPUT_PULLUP, LOW = ON) ---------- */
#define PIN_SW1 10
#define PIN_SW2 18
#define PIN_SW3 19
#define PIN_SW4 23

#define PIN_LED 2         /* 板載 LED, HIGH = 亮 */

/* ---------- 搖桿對應 ---------- */
#define STICK_RANGE      200.0f   /* 角速率滿刻度 deg/s */
#define STICK_DEADBAND   0.05f    /* 置中死區 (正規化 0~0.5) */
#define THR_MIN_US       1000
#define THR_MAX_US       2000
#define ADC_SAMPLES      4        /* 每次讀值平均次數 */
/* 送給飛控的設定點方向 (與 README「搖桿方向對應」一致):
 *   Pitch 上推 +200 / 下推 -200
 *   Roll  右推 +200 / 左推 -200
 *   Yaw   左推 +200 / 右推 -200
 * 實機某軸方向相反時, 把該軸的 STICK_REVERSE_* 改 1; 手勢與 OLED
 * 顯示使用反轉後的邏輯值, 所以只要方向對了, 手勢也會跟著正確。
 * PITCH 預設反向: 推桿向前時 ADC 往低, 取負號後才會是 +200。 */
#define STICK_REVERSE_PITCH 1
#define STICK_REVERSE_ROLL  0
#define STICK_REVERSE_YAW   0

/* ---------- ArduPilot 風格搖桿整形 ----------
 * input_expo() 對應 ArduPilot AP_Math input_expo():
 *   out = (1-expo)*x / (1-expo*|x|)
 * 端點不變, 中央附近較細膩; ACRO_RP_EXPO 預設 0.3。
 * 油門曲線對應 AP_Math throttle_curve(): PILOT_THR_MID 是搖桿中點
 * 對應的油門比例 (0.5 等於原本線性曲線), PILOT_THR_EXPO 為曲率。
 * PILOT_Y_RATE_TC 對 yaw 設定點做一階低通, 對應 PILOT_Y_RATE_TC。
 * 這些值只影響遙控器送出的設定點, 不改變飛控既有方向定義。
 */
#define PILOT_RP_RATE    200.0f   /* roll/pitch 滿刻度角速率 (deg/s) */
#define PILOT_Y_RATE     200.0f   /* yaw 滿刻度角速率 (deg/s) */
#define PILOT_RP_EXPO    0.30f    /* roll/pitch expo, 0=線性 */
#define PILOT_Y_EXPO     0.00f    /* yaw expo, 0=線性 */
#define PILOT_THR_MID    0.50f    /* 搖桿中點油門比例 (0~1) */
#define PILOT_THR_EXPO   0.00f    /* 油門曲線指數, 0=線性 */
#define PILOT_Y_RATE_TC  0.10f    /* yaw 設定點平滑時間常數 (秒), 0=停用 */

/* ---------- 遙控命令傳送 ---------- */
#define LINK_SEND_MS     50       /* 20Hz 連續傳送硬體搖桿命令 */

/* ---------- OLED 頁面 (VRC1 4 段切換) ---------- */
#define OLED_PAGES       4
#define VRC1_HYST        80       /* 頁面邊界遲滯 (ADC counts) */

/* ---------- 控制來源 ---------- */
#define CTRL_AUTO     0   /* 自動: 軟體搖桿優先, 實體搖桿移動才交還硬體 */
#define CTRL_HARDWARE 1   /* 只送硬體搖桿 */
#define CTRL_SOFTWARE 2   /* 只由網頁軟體搖桿控制 */

/* ---------- Web / AP ---------- */
#define WEB_PORT 80
/* SoftAP 一律啟動, 與 STA 共存; SSID = 前綴 + MAC 後 4 碼 */
#define AP_SSID_PREFIX "Flybox-RC-"
#define AP_PASS "12345678"
/* mDNS 主機名: 區網內可用 http://flybox-rc.local/ 連線 (不必知道 IP) */
#define MDNS_HOST "flybox-rc"
/* RC 的 SoftAP 使用 192.168.10.x, 與接收機 (192.168.4.x) 區隔 */
#define AP_IP_ADDR "192.168.10.1"
#define SESSION_MAX 8

/* ---------- 預設帳密 ---------- */
#define DEF_USER "admin"
#define DEF_PASS "admin"

/* ---------- 預設接收機連線 ---------- */
#define DEF_RX_PORT 80

/* ---------- 預設 PID (與 kkbox/config.h 一致) ---------- */
/* roll/pitch KI 即自動配平積分 (auto-trim): 搖桿置中時緩慢學習配平量 */
#define DEF_ROLL_KP   3.0f
#define DEF_ROLL_KI   0.08f
#define DEF_ROLL_KD   8.0f
#define DEF_PITCH_KP  3.0f
#define DEF_PITCH_KI  0.08f
#define DEF_PITCH_KD  8.0f
#define DEF_YAW_KP    4.0f
#define DEF_YAW_KI    0.5f
#define DEF_YAW_KD    0.0f

/* ---------- 預設校正值 (尚未校正時仍可開機顯示) ---------- */
#define DEF_ADC_MIN 800
#define DEF_ADC_MAX 3200
/* 尚未校正的軸: 以開機第一次讀值為中央, 至少給這個半行程 (±) */
#define AUTO_SPAN_HALF ((DEF_ADC_MAX - DEF_ADC_MIN) / 2)
/* 尚未校正的軸: 實際推過的行程要超過這個值才採用 (ADC counts)。
 * 小於此值視為「還沒推到底 / 雜訊」, 先沿用 AUTO_SPAN_HALF,
 * 避免把雜訊放大成大幅度的命令。 */
#define AUTO_SPAN_MIN  200

/* ESP32-S3 Flybox motor[] 順序固定為 M1..M8：M1=FL(CW), M2=FR(CCW),
 * M3=RR(CW), M4=RL(CCW); M5..M8 為各位置 X8 下槳 (轉向與同臂上槳相反)。 */

#endif