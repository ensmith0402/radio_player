# Radio Player на ESP32-WROOM-32

Интернет-радио / медиаплеер на ESP32-WROOM-32 с дисплеем ST7789 2.8" (320×240), LVGL 9, веб-управлением и I2S.

## Возможности

- ST7789 320×240 (горизонтально), LVGL 9, тёмная тема, кириллица
- Wi-Fi: SoftAP `Radio_ESP32` / `1234567890`, веб-настройка, автоподключение
- NTP-часы (МСК), дата
- Список станций, подсветка активной, kbps
- Веб-управление: `/play?id=N`, `/pause`, `/next`, `/prev`, `/vol?dir=up|down`, `/status`, `/tone`
- HTTP/ICY поток MP3, скорость потока
- I2S (MAX98357A): BCLK=26, LRC=25, DIN=22; тестовый тон 440 Гц
- Кнопки: GPIO4 (Play/Pause), GPIO33 (Next)
- Тач XPT2046: отложен

## Распиновка

### ST7789 (SPI2_HOST)
| ST7789 | ESP32 |
|---|---|
| SCK | GPIO18 |
| MOSI | GPIO23 |
| CS | GPIO17 |
| DC | GPIO16 |
| RST | GPIO5 |
| BL | GPIO32 |

### MAX98357A (I2S)
| MAX98357A | ESP32 |
|---|---|
| BCLK | GPIO26 |
| LRC | GPIO25 |
| DIN | GPIO22 |

### Кнопки
| Кнопка | ESP32 |
|---|---|
| Play/Pause | GPIO4 → GND |
| Next | GPIO33 → GND |

## Сборка

Требуется ESP-IDF v5.5 (не v6.x).

```bash
. ~/esp/esp-idf-v5.5/export.sh
cd ~/esp/radio_player
idf.py set-target esp32
idf.py build
idf.py -p /dev/ttyUSB0 flash
idf.py -p /dev/ttyUSB0 monitor
Первая настройка Wi-Fi
При пустом NVS поднимается SoftAP Radio_ESP32, пароль 1234567890.

Подключитесь к нему, откройте http://192.168.4.1/.

Введите SSID/пароль домашней сети — данные сохранятся в NVS.

При следующих запусках — автоподключение.

Веб-управление
IP смотрите в мониторе (sta ip:), например 192.168.1.5.

http://<ip>/status — JSON

http://<ip>/play?id=0 — станция 0..4

http://<ip>/pause — пауза/возобновление

http://<ip>/next, /prev — переключение

http://<ip>/vol?dir=up|down — громкость

http://<ip>/tone — тестовый тон 440 Гц

Список станций
#	Название	URL
0	Русское Радио	https://rusradio.hostingradio.ru/rusradio128.mp3
1	Дорожное Радио	https://dorognoe.hostingradio.ru/dorognoe
2	Радио Шансон	https://chanson.hostingradio.ru:8041/chanson128.mp3
3	Зайцев.FM Pop	https://abs.zaycev.fm/pop256k
4	Зайцев.FM Рус	https://abs.zaycev.fm/rus256k
Статус
☑ Дисплей ST7789 + LVGL
☑ Wi-Fi настройка + автоподключение
☑ NTP-часы
☑ Список станций, кнопки, веб-управление
☑ HTTP/ICY поток, скорость
☑ I2S + тестовый тон
□ MP3-декодер → I2S (ожидается усилитель)
□ Тач XPT2046 (отложен)
