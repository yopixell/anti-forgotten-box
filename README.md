# Anti-Forgotten Box: IoT System Optimization

Repositori ini dibuat untuk memenuhi tugas **Laporan Optimasi Sistem Terintegrasi**. 
Proyek ini adalah sistem *Smart Package Box* berbasis IoT (NodeMCU ESP8266) yang mengoptimalkan latensi komunikasi jaringan dan stabilitas pemrosesan sensor menggunakan Kecerdasan Buatan (Fuzzy Logic).

## 📌 Penyesuaian Metrik Pengujian
Karena proyek ini berbasis *hardware* (bukan Web App), metrik pengujian diadaptasi sebagai berikut:
*   **Lighthouse (Web Speed) ➜ Latensi Serial Monitor & Telegram Bot.**
*   **k6/JMeter (Load Test) ➜ Outbox Stress Test (Uji ketahanan RAM saat menerima banyak pesan).**

## 🚀 Perbandingan Performa (Baseline vs Optimized)
| Parameter | Baseline (Sebelum) | Optimized (Sesudah) |
| :--- | :--- | :--- |
| **Latensi Polling** | ~3.900 ms | **~45 ms** |
| **Kirim Notifikasi** | > 4.000 ms (Timeout) | **< 850 ms** |
| **Filter Sensor** | Sering *False Alarm* | **Akurat (AI Fuzzy)** |
| **Sisa Memori (RAM)** | ~15.000 bytes | **~35.000 bytes** |

## 🌿 Penjelasan Branch
Repositori ini memiliki dua *branch* utama untuk menunjukkan proses optimasi:
1.  **`baseline`**: Kode versi awal. Menggunakan *library blocking* (`UniversalTelegramBot`), `delay()`, tanpa filter AI. Menyebabkan mikrokontroler *freeze* dan *memory leak*.
2.  **`optimized`**: Kode final. Menggunakan *Custom HTTP Sender* (mengganti fungsi bawaan), *BearSSL Session Resume* (mempercepat HTTPS), *Non-Blocking Timer* (`millis()`), dan algoritma **Fuzzy Logic** untuk memfilter getaran palsu.

## 🛠️ Komponen Hardware
*   NodeMCU ESP8266
*   Sensor Load Cell 5kg + HX711
*   Modul Relay 5V
*   Solenoid Door Lock 12V
*   Dioda 1N4007 (Flyback)
*   LED Indikator (Hijau & Kuning)

## ⚙️ Cara Menjalankan (Arduino IDE)
1.  Buka Arduino IDE.
2.  Pastikan *board manager* sudah terinstal untuk ESP8266.
3.  Instal library: `UniversalTelegramBot`, `ArduinoJson`, dan `HX711`.
4.  Pilih branch `optimized`.
5.  Buka file `src/anti_forgotten_box.ino`.
6.  Ganti `WIFI_SSID`, `WIFI_PASSWORD`, dan `BOT_TOKEN` dengan milik Anda.
7.  Lakukan *Upload* ke board ESP8266.

## 📸 Dokumentasi Visual
*(Lihat folder `/docs` untuk skema wiring dan screenshot Serial Monitor sebelum/sesudah optimasi).*
