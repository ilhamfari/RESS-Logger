# Remote MQTT OTA Update Tutorial

Versi Bahasa Indonesia yang lebih mendalam tersedia di [TUTORIAL_OTA_MQTT_ID.md](TUTORIAL_OTA_MQTT_ID.md).

This guide explains how to update the RESS Logger ESP32-S3 remotely by publishing an MQTT `fwupdate` command. The ESP32 downloads a small JSON manifest, downloads `firmware.bin` over verified HTTPS, verifies its size and SHA-256, writes the inactive OTA partition, and reboots.

## Requirements

- ESP32-S3-WROOM-1-N16R8 running the OTA-enabled firmware.
- The 16 MB partition table must have been installed once through USB/serial.
- ESP32 connected to Wi-Fi, synchronized to NTP, and connected to MQTT.
- Public GitHub repository. Private GitHub repositories are not currently supported because the ESP32 does not store a GitHub access token.
- A build may use the same version during development. Only a version lower than the installed `FIRMWARE_VERSION` is rejected.
- MQTT update commands must be published with **Retain disabled**.

> Do not interrupt power while the ESP32 is verifying or installing firmware.

## OTA file arrangement

Use the GitHub repository for a stable manifest and GitHub Releases for the binary:

```text
GitHub repository:
  ota/ota-manifest.json

GitHub Release v0.1.1:
  firmware.bin
```

The ESP32 stores this stable manifest URL once:

```text
https://raw.githubusercontent.com/OWNER/REPOSITORY/main/ota/ota-manifest.json
```

The manifest points to a versioned Release asset:

```text
https://github.com/OWNER/REPOSITORY/releases/download/v0.1.1/firmware.bin
```

Replace `OWNER`, `REPOSITORY`, `main`, and the version with the real GitHub values.

## 1. Configure the server URL in the gateway web page

1. Connect to the RESS gateway AP or its normal Wi-Fi network.
2. Open the Settings page:

   ```text
   http://192.168.4.1/settings
   ```

   When connected through the router, replace `192.168.4.1` with the ESP32 station IP.

3. Find **Firmware Update Settings**.
4. Enter the stable raw manifest URL in **HTTPS OTA Manifest URL**:

   ```text
   https://raw.githubusercontent.com/OWNER/REPOSITORY/main/ota/ota-manifest.json
   ```

5. Click **Save and Reboot**.
6. After reboot, return to `/update` and confirm that the displayed Manifest URL is correct.

The manifest may return `404` until Step 2 is completed. Do not use a GitHub page URL containing `/blob/`; that URL returns HTML rather than raw JSON.

## 2. Build and upload firmware.bin to GitHub

### 2.1 Choose the firmware version

Edit `include/config.h` and set `FIRMWARE_VERSION`:

```cpp
#define FIRMWARE_VERSION "0.1.1"
```

If the ESP32 currently runs `0.1.0`, the OTA build may also use `0.1.0` during development. A same-version build is downloaded and installed normally. Only an older version, such as `0.0.9`, is rejected.

When reinstalling the same version, always rebuild the binary, regenerate the manifest, publish the new Release asset, and use a new MQTT `requestId`. SHA-256—not the version alone—identifies the exact binary being installed.

The version compiled into `firmware.bin` must exactly match the version written into the manifest. Otherwise, the post-reboot health message reports that the expected version did not boot.

### 2.2 Build using low-resource mode

From the ESP32 project directory, run:

```powershell
pio run -j 1
```

The generated application image is:

```text
.pio/build/esp32-s3-devkitc-1/firmware.bin
```

Use this `firmware.bin`. Do not upload GitHub's automatically generated source-code ZIP or TAR files.

### 2.3 Generate ota-manifest.json

Create the manifest using the included helper. The firmware URL must match the GitHub Release tag that will be created:

```powershell
New-Item -ItemType Directory -Force ota

powershell -ExecutionPolicy Bypass -File tools\create_ota_manifest.ps1 `
  -Version "0.1.1" `
  -FirmwareUrl "https://github.com/OWNER/REPOSITORY/releases/download/v0.1.1/firmware.bin" `
  -OutputPath "ota\ota-manifest.json"
```

The helper reads `firmware.bin` and writes the exact byte count and SHA-256. The result looks like:

```json
{
  "product": "ress-logger-esp32s3",
  "version": "0.1.1",
  "url": "https://github.com/OWNER/REPOSITORY/releases/download/v0.1.1/firmware.bin",
  "size": 1140000,
  "sha256": "64-character-lowercase-sha256-value"
}
```

Do not manually estimate `size` or reuse the SHA-256 from an older build.

### 2.4 Create the GitHub Release

1. Open the public GitHub repository.
2. Open **Releases** and select **Draft a new release**.
3. Create or select the tag `v0.1.1`.
4. Set the release title, for example `RESS Logger v0.1.1`.
5. In the binary attachment area, upload:

   ```text
   .pio/build/esp32-s3-devkitc-1/firmware.bin
   ```

6. Make sure the asset name remains exactly `firmware.bin`.
7. Publish the release.
8. Open this URL in a browser and confirm that it downloads the binary:

   ```text
   https://github.com/OWNER/REPOSITORY/releases/download/v0.1.1/firmware.bin
   ```

GitHub documents the web release workflow in [Managing releases in a repository](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository?tool=webui). GitHub Release assets use a `browser_download_url` such as the versioned URL above, as shown in the [release assets API documentation](https://docs.github.com/en/rest/releases/assets).

### 2.5 Publish the stable manifest

Commit and push the generated manifest to the default branch:

```powershell
git add ota/ota-manifest.json
git commit -m "Publish OTA manifest for v0.1.1"
git push
```

Alternatively, use GitHub's **Add file → Upload files** interface and upload `ota/ota-manifest.json` into the `ota` directory.

Verify the raw URL in a browser:

```text
https://raw.githubusercontent.com/OWNER/REPOSITORY/main/ota/ota-manifest.json
```

It must display JSON containing the new version, release URL, exact size, and SHA-256.

For every later update, repeat these steps with the same or a higher version. Production releases should normally increase the version, while development builds may reuse it. The raw manifest URL configured in the ESP32 stays unchanged.

## 3. Trigger the update through MQTT

### MQTT connection

Use the broker settings configured in the gateway. The current defaults are:

```text
Host: ressmqtt.sems.web.id
Port: 11833
Username: RB261107RFT001
Password: RB261107RFT001
```

The command and response topic is:

```text
ress/RB261107RFT001/cmd
```

Replace the board ID when operating a different gateway.

### Recommended JSON command

Publish with QoS 1 and **Retain disabled**:

```json
{
  "cmd": "fwupdate",
  "requestId": "ota-20261109-001",
  "target": "RB261107RFT001"
}
```

Rules:

- `cmd` must equal `fwupdate`.
- `requestId` must be unique for every new attempt. A duplicate is rejected.
- `target` must match the gateway board ID.
- Retain must be disabled so the broker does not replay an old update command after reconnect.

A plain `fwupdate` payload is accepted, but the JSON command is safer.

### MQTT Explorer

1. Create a connection using the broker host, port, username, and password.
2. Subscribe to `ress/RB261107RFT001/cmd` to see responses.
3. Publish the JSON command to the same topic.
4. Select QoS 1.
5. Make sure **Retain** is off.

### mosquitto command line

Subscribe to responses in one terminal:

```powershell
mosquitto_sub `
  -h ressmqtt.sems.web.id `
  -p 11833 `
  -u RB261107RFT001 `
  -P RB261107RFT001 `
  -t "ress/RB261107RFT001/cmd" `
  -q 1 -v
```

Publish the update command from another terminal:

```powershell
mosquitto_pub `
  -h ressmqtt.sems.web.id `
  -p 11833 `
  -u RB261107RFT001 `
  -P RB261107RFT001 `
  -t "ress/RB261107RFT001/cmd" `
  -q 1 `
  -m '{"cmd":"fwupdate","requestId":"ota-20261109-001","target":"RB261107RFT001"}'
```

Do not add `-r`; that option makes the command retained.

## Expected MQTT responses

The command is accepted:

```text
FW update accepted for RB261107RFT001
current version: 0.1.0
checking remote firmware...
```

The remote version is older and therefore rejected:

```text
FW update skipped for RB261107RFT001
version: 0.1.1
remote version: 0.1.0
reason: remote version is older than installed version
```

The update fails validation or download:

```text
FW update failed for RB261107RFT001
version: 0.1.0
reason: SHA-256 verification failed
```

After successful installation and reboot:

```text
FW update for RB261107RFT001
version: 0.1.1
date updated: 26/11/09 07:35 UTC
```

The date is reported in UTC.

## Troubleshooting

### `OTA manifest URL is not configured`

Enter the raw manifest URL in the gateway Settings page and save/reboot.

### `HTTP GET returned 404`

Check that:

- The repository is public.
- The raw manifest path is correct.
- The GitHub Release tag exactly matches the URL.
- The release asset is named exactly `firmware.bin`.

### `manifest product does not match this gateway`

The manifest must contain:

```json
"product": "ress-logger-esp32s3"
```

### `remote version is older than installed version`

Use the same version as the installed firmware or a higher version. A same-version reinstall is permitted for development.

### `firmware Content-Length does not match manifest`

The manifest was generated for a different binary. Regenerate it from the exact `firmware.bin` uploaded to GitHub.

### `SHA-256 verification failed`

The downloaded binary does not match the manifest. Re-upload the correct binary or regenerate and republish the manifest.

### No response to the MQTT command

Check:

- ESP32 Wi-Fi connection.
- NTP synchronization; this firmware waits for a valid clock before connecting to MQTT.
- MQTT username, password, and topic.
- Board ID in `target`.
- Serial logs for `[MQTT]` and `[OTA]` messages.

## Local recovery upload

If remote OTA cannot be used, open:

```text
http://192.168.4.1/update
```

Select `.pio/build/esp32-s3-devkitc-1/firmware.bin` and choose **Upload and Install**. Authentication is currently disabled, so keep the gateway web interface on a trusted network.
