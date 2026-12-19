# Tutorial Lengkap Remote OTA ESP32 melalui MQTT dan GitHub

Dokumen ini menjelaskan proses lengkap memperbarui firmware RESS Logger ESP32-S3 dari jarak jauh menggunakan MQTT. ESP32 tidak menerima file firmware melalui MQTT. MQTT hanya mengirim perintah `fwupdate`; setelah itu ESP32 mengambil manifest dan `firmware.bin` sendiri melalui HTTPS.

Alur kerjanya:

```text
Perintah MQTT fwupdate
        |
        v
ESP32 mengunduh ota-manifest.json dari GitHub
        |
        v
ESP32 memeriksa product, version, size, dan SHA-256
        |
        v
ESP32 mengunduh firmware.bin dari GitHub Release
        |
        v
Firmware ditulis ke partisi OTA yang tidak sedang aktif
        |
        v
ESP32 reboot dan mengirim hasil melalui MQTT
```

## 1. Persyaratan

- Modul: ESP32-S3-WROOM-1-N16R8.
- Firmware OTA dan tabel partisi 16 MB sudah pernah dipasang melalui USB/serial minimal satu kali.
- ESP32 terhubung ke Wi-Fi, NTP sudah valid, dan MQTT sudah connected.
- Repository GitHub harus **public**. Firmware saat ini belum mendukung token GitHub untuk repository private.
- URL manifest dan URL firmware wajib memakai HTTPS.
- Perintah MQTT OTA wajib dikirim dengan **Retain = OFF**.
- Jangan memutus daya saat proses download, verifikasi, atau penulisan flash.

Antarmuka web saat ini tidak memakai autentikasi. Gunakan hanya pada AP/LAN yang dipercaya.

## 2. Memahami versi development

Firmware sekarang mengizinkan OTA dengan:

- Versi yang sama: diperbolehkan.
- Versi lebih baru: diperbolehkan.
- Versi lebih lama: ditolak.

Contoh jika ESP32 sedang menjalankan `0.1.0`:

| Versi manifest | Hasil |
|---|---|
| `0.1.0` | Diunduh dan dipasang ulang |
| `0.1.1` | Diunduh dan dipasang |
| `0.0.9` | Ditolak karena downgrade |

Untuk development, Anda boleh mempertahankan:

```cpp
#define FIRMWARE_VERSION "0.1.0"
```

Namun ada tiga identitas berbeda yang perlu dipahami:

1. `FIRMWARE_VERSION`: versi yang tertanam di dalam program ESP32.
2. GitHub Release tag: identitas unik file di GitHub.
3. MQTT `requestId`: identitas unik satu perintah OTA.

Saat menginstal ulang versi yang sama, gunakan GitHub tag dan MQTT `requestId` yang baru:

```text
Build pertama:
  FIRMWARE_VERSION = 0.1.0
  GitHub tag        = dev-20261109-01
  requestId         = ota-dev-20261109-01

Build kedua:
  FIRMWARE_VERSION = 0.1.0
  GitHub tag        = dev-20261109-02
  requestId         = ota-dev-20261109-02
```

Jangan mengganti file di Release lama dengan nama dan tag yang sama. Tag unik mencegah konflik asset dan cache GitHub.

## 3. Struktur file di GitHub

Gunakan dua tempat berbeda:

```text
Branch main repository:
  ota/ota-manifest.json

GitHub Release:
  firmware.bin
```

Manifest mempunyai URL tetap:

```text
https://raw.githubusercontent.com/OWNER/REPOSITORY/main/ota/ota-manifest.json
```

Sedangkan file firmware berada pada Release dengan tag unik:

```text
https://github.com/OWNER/REPOSITORY/releases/download/TAG/firmware.bin
```

Contoh development:

```text
Manifest:
https://raw.githubusercontent.com/agus/ress-firmware/main/ota/ota-manifest.json

Firmware:
https://github.com/agus/ress-firmware/releases/download/dev-20261109-01/firmware.bin
```

`OWNER` adalah username atau organisasi GitHub. `REPOSITORY` adalah nama repository.

## 4. Membuat repository GitHub dari awal

### 4.1 Membuat akun

Jika belum memiliki akun:

1. Buka `https://github.com`.
2. Pilih **Sign up**.
3. Selesaikan verifikasi email dan login.

### 4.2 Membuat repository public

1. Setelah login, tekan ikon **+** di kanan atas.
2. Pilih **New repository**.
3. Pilih owner yang benar.
4. Isi nama, misalnya:

   ```text
   ress-firmware
   ```

5. Pilih **Public**.
6. Aktifkan **Add a README file** agar branch `main` langsung tersedia.
7. Tekan **Create repository**.

Catat nilai berikut:

```text
OWNER      = username GitHub Anda
REPOSITORY = ress-firmware
BRANCH     = main
```

GitHub menjelaskan Release sebagai tempat untuk mendistribusikan software dan file binary pada [About releases](https://docs.github.com/en/repositories/releasing-projects-on-github/about-releases).

## 5. Mengisi URL server pada web ESP32

URL yang diisi di web ESP32 adalah URL manifest, bukan URL langsung `firmware.bin`.

1. Hubungkan laptop/ponsel ke AP `RESS_<boardID>` (nama board ID, mis. `RESS_RB261107RFT001`), atau gunakan IP ESP32 pada router.
2. Buka:

   ```text
   http://192.168.4.1/settings
   ```

3. Cari bagian **Firmware Update Settings**.
4. Isi **HTTPS OTA Manifest URL**:

   ```text
   https://raw.githubusercontent.com/OWNER/REPOSITORY/main/ota/ota-manifest.json
   ```

5. Contoh:

   ```text
   https://raw.githubusercontent.com/agus/ress-firmware/main/ota/ota-manifest.json
   ```

6. Tekan **Save and Reboot**.
7. Setelah reboot, buka:

   ```text
   http://192.168.4.1/update
   ```

8. Pastikan URL manifest yang tampil sudah benar.

Pada tahap ini URL boleh masih menghasilkan `404`, karena file manifest baru dibuat pada langkah berikutnya.

Jangan memakai URL seperti ini:

```text
https://github.com/OWNER/REPOSITORY/blob/main/ota/ota-manifest.json
```

URL `/blob/` menghasilkan halaman HTML. ESP32 memerlukan raw JSON dari `raw.githubusercontent.com`.

## 6. Menyiapkan build firmware

### 6.1 Menentukan versi dan tag

Untuk production, biasanya versi dan tag dibuat sejalan:

```text
FIRMWARE_VERSION = 0.1.1
GitHub tag        = v0.1.1
```

Untuk development dengan versi yang sama:

```text
FIRMWARE_VERSION = 0.1.0
GitHub tag        = dev-20261109-01
```

Format tag development bebas, tetapi harus unik. Format yang disarankan:

```text
dev-YYYYMMDD-NN
```

Contoh:

```text
dev-20261109-01
dev-20261109-02
dev-20261110-01
```

### 6.2 Mengatur FIRMWARE_VERSION

Buka `include/config.h`:

```cpp
#define FIRMWARE_VERSION "0.1.0"
```

Untuk reinstall development, nilai ini boleh tetap `0.1.0`.

Field `version` di manifest harus sama persis dengan `FIRMWARE_VERSION` yang dikompilasi ke binary. Jika tidak sama, setelah reboot ESP32 akan melaporkan bahwa versi yang diharapkan tidak berhasil boot.

### 6.3 Build dengan penggunaan resource rendah

Jalankan dari folder ESP32:

```powershell
pio run -j 1
```

Opsi `-j 1` membatasi compiler ke satu pekerjaan agar komputer tidak terlalu berat.

Hasil build berada di:

```text
.pio/build/esp32-s3-devkitc-1/firmware.bin
```

File inilah yang harus diunggah. Jangan memakai ZIP/TAR source code yang dibuat otomatis oleh GitHub.

## 7. Membuat manifest secara otomatis

Misalnya:

```text
OWNER            = agus
REPOSITORY       = ress-firmware
FIRMWARE_VERSION = 0.1.0
RELEASE_TAG      = dev-20261109-01
```

Jalankan:

```powershell
New-Item -ItemType Directory -Force ota

powershell -ExecutionPolicy Bypass -File tools\create_ota_manifest.ps1 `
  -Version "0.1.0" `
  -FirmwareUrl "https://github.com/agus/ress-firmware/releases/download/dev-20261109-01/firmware.bin" `
  -OutputPath "ota\ota-manifest.json"
```

Script membaca binary yang baru dibangun dan menghitung:

- Ukuran file yang tepat.
- SHA-256 binary yang tepat.
- Product ID yang diterima ESP32.

Contoh hasil:

```json
{
  "product": "ress-logger-esp32s3",
  "version": "0.1.0",
  "url": "https://github.com/agus/ress-firmware/releases/download/dev-20261109-01/firmware.bin",
  "size": 1130000,
  "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
}
```

Nilai `size` dan `sha256` di atas hanya contoh. Jangan menyalin nilai contoh. Gunakan hasil script untuk binary Anda.

Setiap kali source code berubah dan firmware dibangun ulang, SHA-256 biasanya berubah meskipun `FIRMWARE_VERSION` tetap sama. Oleh karena itu manifest wajib dibuat ulang setelah setiap build.

## 8. Membuat GitHub Release dan upload firmware.bin

### 8.1 Membuka halaman Release

1. Buka halaman utama repository GitHub.
2. Pada sisi kanan halaman repository, klik **Releases**.
3. Klik **Draft a new release**.

Dokumentasi resmi GitHub untuk alur ini tersedia di [Managing releases in a repository](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository?tool=webui).

### 8.2 Membuat tag

Pada **Choose a tag**:

1. Masukkan tag yang sudah direncanakan, misalnya:

   ```text
   dev-20261109-01
   ```

2. Pilih **Create new tag on publish**.
3. Target branch biasanya `main`.

Untuk build berikutnya dengan versi firmware yang masih `0.1.0`, buat tag baru seperti `dev-20261109-02`. Jangan memakai tag lama.

### 8.3 Mengisi Release

Isi judul, misalnya:

```text
RESS Logger Development 2026-11-09 Build 01
```

Isi catatan perubahan, misalnya:

```text
- Perbaikan respons web server
- Penyesuaian retry MQTT
- Pengujian OTA versi sama
```

Untuk development, Anda boleh menandai **Set as a pre-release**, tetapi jangan memakai URL `/releases/latest/` karena pre-release tidak selalu dipilih sebagai latest. Gunakan selalu URL tag yang eksplisit.

### 8.4 Upload firmware.bin

Pada area attachment/binary:

1. Drag and drop file berikut:

   ```text
   .pio/build/esp32-s3-devkitc-1/firmware.bin
   ```

2. Tunggu upload selesai.
3. Pastikan nama asset tetap:

   ```text
   firmware.bin
   ```

4. Klik **Publish release**.

GitHub menyebut URL langsung asset sebagai `browser_download_url`. Formatnya dijelaskan pada [REST API endpoints for release assets](https://docs.github.com/en/rest/releases/assets).

### 8.5 Menguji URL firmware

Buka URL berikut di browser:

```text
https://github.com/OWNER/REPOSITORY/releases/download/TAG/firmware.bin
```

Contoh:

```text
https://github.com/agus/ress-firmware/releases/download/dev-20261109-01/firmware.bin
```

Browser harus mengunduh file binary, bukan menampilkan halaman `404`.

## 9. Menerbitkan ota-manifest.json

Manifest sebaiknya diterbitkan setelah Release dan URL firmware berhasil diuji. Ini mencegah ESP32 membaca manifest yang menunjuk ke binary yang belum tersedia.

### Cara A: memakai Git

Jika project firmware berada dalam repository yang sama:

```powershell
git add ota/ota-manifest.json
git commit -m "Publish OTA manifest for dev-20261109-01"
git push
```

Jika repository distribusi firmware berbeda, clone repository tersebut terlebih dahulu, lalu salin folder `ota` ke repository distribusi sebelum commit dan push.

### Cara B: memakai web GitHub

1. Buka repository GitHub.
2. Klik **Add file**.
3. Pilih **Upload files**.
4. Upload `ota-manifest.json` ke folder `ota`.
5. Isi commit message, misalnya:

   ```text
   Publish OTA manifest for dev-20261109-01
   ```

6. Commit ke branch `main`.

Pastikan hasil akhirnya berada pada path:

```text
ota/ota-manifest.json
```

### 9.1 Memeriksa raw manifest

Buka:

```text
https://raw.githubusercontent.com/OWNER/REPOSITORY/main/ota/ota-manifest.json
```

Browser harus menampilkan JSON mentah. Periksa:

- `product` adalah `ress-logger-esp32s3`.
- `version` sama dengan `FIRMWARE_VERSION` binary.
- `url` mengarah ke tag Release yang benar.
- `size` bukan nol.
- `sha256` berisi 64 karakter hexadecimal.

GitHub/raw CDN kadang menyimpan cache selama beberapa menit. Jika baru saja memperbarui manifest tetapi browser masih menampilkan data lama, tunggu sebentar lalu refresh.

## 10. Mengirim perintah melalui MQTT

### 10.1 Konfigurasi broker default

```text
Host     : ressmqtt.sems.web.id
Port     : 11833
Username : RB261107RFT001
Password : RB261107RFT001
Topic    : ress/RB261107RFT001/cmd
QoS      : 1
Retain   : OFF
```

Sesuaikan board ID untuk perangkat lain.

### 10.2 Payload yang disarankan

```json
{
  "cmd": "fwupdate",
  "requestId": "ota-dev-20261109-01",
  "target": "RB261107RFT001"
}
```

Penjelasan:

- `cmd`: harus persis `fwupdate`.
- `requestId`: harus unik. Ganti untuk setiap percobaan baru.
- `target`: harus sama dengan board ID ESP32.

Jika Anda mengirim ulang firmware dengan versi yang sama, tetap gunakan `requestId` baru. Request ID yang pernah diproses akan ditolak sebagai duplikat.

Payload sederhana berikut juga diterima:

```text
fwupdate
```

Namun JSON lebih aman karena memiliki target dan perlindungan duplikasi.

### 10.3 Menggunakan MQTT Explorer

1. Buka MQTT Explorer.
2. Buat koneksi baru.
3. Isi host, port, username, dan password.
4. Connect.
5. Subscribe atau lihat topic:

   ```text
   ress/RB261107RFT001/cmd
   ```

6. Publish payload JSON ke topic yang sama.
7. Pilih QoS 1.
8. Pastikan Retain tidak dicentang.

Karena command dan response memakai topic yang sama, MQTT Explorer akan menampilkan payload perintah dan payload respons ESP32 pada topic tersebut.

### 10.4 Menggunakan mosquitto_sub

Buka terminal pertama untuk menerima respons:

```powershell
mosquitto_sub `
  -h ressmqtt.sems.web.id `
  -p 11833 `
  -u RB261107RFT001 `
  -P RB261107RFT001 `
  -t "ress/RB261107RFT001/cmd" `
  -q 1 -v
```

### 10.5 Menggunakan mosquitto_pub

Buka terminal kedua:

```powershell
mosquitto_pub `
  -h ressmqtt.sems.web.id `
  -p 11833 `
  -u RB261107RFT001 `
  -P RB261107RFT001 `
  -t "ress/RB261107RFT001/cmd" `
  -q 1 `
  -m '{"cmd":"fwupdate","requestId":"ota-dev-20261109-01","target":"RB261107RFT001"}'
```

Jangan menambahkan opsi `-r`, karena opsi itu membuat pesan retained.

## 11. Respons yang diharapkan

Saat perintah diterima:

```text
FW update accepted for RB261107RFT001
current version: 0.1.0
checking remote firmware...
```

Versi sama tetap dipasang. Setelah download, verifikasi, dan reboot berhasil:

```text
FW update for RB261107RFT001
version: 0.1.0
date updated: 26/11/09 07:35 UTC
```

Versi lebih lama ditolak:

```text
FW update skipped for RB261107RFT001
version: 0.1.0
remote version: 0.0.9
reason: remote version is older than installed version
```

Jika SHA-256 salah:

```text
FW update failed for RB261107RFT001
version: 0.1.0
reason: SHA-256 verification failed
```

Waktu pada respons menggunakan UTC.

## 12. Checklist sebelum mengirim fwupdate

- [ ] ESP32 online dan MQTT connected.
- [ ] NTP sudah valid.
- [ ] Build dibuat dengan `pio run -j 1`.
- [ ] `firmware.bin` berasal dari build terakhir.
- [ ] Manifest dibuat ulang setelah build terakhir.
- [ ] `version` manifest sama dengan `FIRMWARE_VERSION` binary.
- [ ] GitHub Release memakai tag unik.
- [ ] Asset bernama `firmware.bin`.
- [ ] URL firmware bisa diunduh melalui browser.
- [ ] Raw manifest menampilkan JSON terbaru.
- [ ] MQTT `requestId` unik.
- [ ] MQTT Retain OFF.
- [ ] Daya ESP32 stabil.

## 13. Troubleshooting

### `OTA manifest URL is not configured`

Isi URL raw manifest pada web Settings, lalu **Save and Reboot**.

### `HTTP GET returned 404`

Periksa:

- Repository harus public.
- Nama owner dan repository benar.
- Tag pada URL sama persis dengan tag Release.
- Asset bernama `firmware.bin`.
- Release sudah dipublish, bukan masih draft.

### `duplicate requestId ignored`

Ganti `requestId` pada payload MQTT.

### `remote version is older than installed version`

Gunakan versi yang sama atau lebih tinggi. Versi yang sama diperbolehkan untuk development.

### `firmware Content-Length does not match manifest`

Manifest dan binary berbeda. Build ulang bila perlu, lalu jalankan kembali `create_ota_manifest.ps1` dari binary yang benar.

### `SHA-256 verification failed`

File yang diunduh tidak sama dengan file yang dipakai untuk membuat manifest. Gunakan tag Release baru, upload binary yang benar, buat ulang manifest, lalu gunakan `requestId` baru.

### Setelah reboot muncul `expected version ... did not boot`

Nilai `version` manifest tidak sama dengan `FIRMWARE_VERSION` yang tertanam di binary. Samakan keduanya, build ulang, buat tag baru, dan buat manifest baru.

### Tidak ada respons MQTT

Periksa:

- Status Wi-Fi dan MQTT di serial log.
- Topic command sesuai board ID.
- Username/password broker.
- Field `target` sesuai board ID.
- NTP valid.
- Retain tidak wajib untuk respons, tetapi command harus Retain OFF.

## 14. Recovery melalui upload lokal

Jika GitHub atau MQTT bermasalah:

1. Hubungkan ke AP ESP32.
2. Buka:

   ```text
   http://192.168.4.1/update
   ```

3. Pilih:

   ```text
   .pio/build/esp32-s3-devkitc-1/firmware.bin
   ```

4. Tekan **Upload and Install**.

Web OTA saat ini tidak memakai autentikasi. Pastikan perangkat hanya dapat diakses dari jaringan tepercaya.
