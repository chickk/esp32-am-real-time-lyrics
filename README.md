# ESP32 Apple Music Real-Time Lyrics

使用 ESP32-S3 與 ILI9488 TFT 顯示器，透過 USB 從 macOS Apple Music 即時取得歌曲資訊、專輯封面、播放進度與同步歌詞。

> 專案目前以 USB Serial/JTAG 傳輸資料，不需要讓 ESP32 連接 Wi-Fi。歌詞由 Mac 端透過 [LRCLIB](https://lrclib.net) 查詢。

## 功能

- 顯示歌曲名稱、歌手與專輯名稱
- 顯示並自動更新專輯封面
- 顯示目前播放時間、歌曲長度與進度條
- 顯示上一句、目前句與下一句同步歌詞
- 長歌詞自動換行
- 切歌時自動更新歌曲資料、封面與歌詞
- 顯示播放或暫停狀態
- ESP32 與 Mac 透過 USB 傳送 JSON 與 RGB565 圖片資料

## 系統架構

```text
Apple Music
    │ AppleScript
    ▼
Mac Python helper ── LRCLIB
    │ USB Serial/JTAG
    │ JSON + RGB565 artwork
    ▼
ESP32-S3 ── LVGL ── ILI9488 TFT
```

Mac helper 每秒讀取一次 Apple Music 狀態。歌曲改變時，它會取得專輯封面、查詢 LRCLIB，然後把資料傳給 ESP32。ESP32 的 USB task 負責接收資料，再透過 FreeRTOS queue 交給 LVGL 更新畫面。

## 硬體

- ESP32-S3
- 480 × 320 ILI9488 SPI TFT
- 可傳輸資料的 USB 線
- 執行 Apple Music 的 Mac

目前 TFT 接腳設定在 `main/Display.cpp`：

| TFT | ESP32-S3 GPIO |
| --- | ---: |
| CS | 10 |
| DC | 9 |
| RST | 14 |
| MOSI | 11 |
| MISO | 13 |
| SCLK | 12 |

如果你的接線不同，請修改 `main/Display.cpp` 中的 GPIO 常數。

## 軟體需求

- macOS 與 Apple Music
- ESP-IDF 6.1.1（目前測試版本）
- Python 3
- ESP-IDF Component Manager

ESP-IDF 會依據 `main/idf_component.yml` 安裝 LVGL 與 cJSON。

## 建置與燒錄 ESP32

先進入已設定完成的 ESP-IDF shell：

```bash
cd ~/Desktop/esp32-am-real-time-lyrics
idf.py set-target esp32s3
idf.py build
```

查看 ESP32 的序列埠：

```bash
ls /dev/cu.usbmodem*
```

以 115200 baud 燒錄；這個速度在目前硬體上較穩定：

```bash
idf.py -p /dev/cu.usbmodem1301 -b 115200 flash
```

若要查看啟動訊息：

```bash
idf.py -p /dev/cu.usbmodem1301 monitor
```

執行 Mac helper 前必須先關閉 monitor，否則兩個程式會搶用同一個序列埠。

## 設定 Mac helper

建立獨立的 Python virtual environment：

```bash
python3 -m venv apple-music-helper/.venv
source apple-music-helper/.venv/bin/activate
pip install -r apple-music-helper/requirements.txt
```

第一次執行時，macOS 可能會詢問 Terminal 是否可以控制 Music。請到「系統設定 → 隱私權與安全性 → 自動化」允許 Terminal 或你使用的終端機控制 Music。

執行 helper：

```bash
python apple-music-helper/main.py --port /dev/cu.usbmodem1301
```

請依自己的電腦修改 `--port`。按 `Ctrl+C` 可以停止 helper。

## 測試 USB 傳輸

先確認 `main.py` 與 ESP-IDF monitor 都已停止，再執行：

```bash
source apple-music-helper/.venv/bin/activate
python apple-music-helper/test_serial.py
```

成功時會看到：

```text
PASS: ESP32 received the complete message
```

`test_serial.py` 目前使用固定的 `/dev/cu.usbmodem1301`。如果裝置名稱不同，請修改檔案中的 `PORT`。

## USB 資料格式

一般歌曲資訊使用一行一筆的 UTF-8 JSON：

```json
{
  "type": "now_playing",
  "title": "Song title",
  "artist": "Artist",
  "album": "Album",
  "duration": 180.0,
  "position": 42.0,
  "playing": true,
  "previous_lyric": "Previous line",
  "current_lyric": "Current line",
  "next_lyric": "Next line"
}
```

專輯封面使用以下流程：

1. Mac 傳送包含尺寸與資料長度的 `artwork` JSON header。
2. ESP32 回傳 `READY`。
3. Mac 傳送 112 × 112、little-endian RGB565 binary data。
4. ESP32 回傳 `ACK`。

## 專案結構

```text
.
├── apple-music-helper/
│   ├── main.py             # Apple Music、LRCLIB 與 USB 傳輸
│   ├── requirements.txt
│   └── test_serial.py      # USB JSON 傳輸測試
├── main/
│   ├── main.cpp            # LVGL UI、USB protocol、FreeRTOS tasks
│   ├── Display.cpp         # ILI9488 SPI driver
│   ├── Display.hpp
│   └── idf_component.yml
├── CMakeLists.txt
└── sdkconfig.defaults
```

## 已知限制

- 目前字型主要支援拉丁字母；韓文等字元可能無法正確顯示。
- 是否能取得同步歌詞取決於 LRCLIB 是否有對應歌曲。
- Mac helper 僅支援 macOS Apple Music。
- 畫面上的上一首、播放／暫停與下一首目前是顯示元件，尚未接上觸控或實體按鍵控制。
- 同一時間只能有一個程式開啟 ESP32 序列埠。

## 下一步

- 讓 ESP32 透過 USB 控制 Apple Music 的上一首、播放／暫停與下一首
- 加入觸控或實體按鍵輸入
- 加入 CJK／韓文字型
- 將序列埠設定從測試程式的固定值改為命令列參數

