# Scout Lite firmware integration

This is the Scout Lite firmware used alongside the [Wardriver Flipper app](../wardriver/). It adds passive 2.4 and 5 GHz Wi-Fi surveying, works with the upstream BLE and GPS collectors, reports save progress to the Flipper, and can upload completed surveys over Wi-Fi directly to the [map at cum.dev/map](https://cum.dev/map/). The web installer supports a shared upload key and your own contributor key.

If the Scout briefly resets when the Flipper changes power sources, the Flipper app can reconnect and resume surveying. A restarted Scout opens a fresh survey file and its on-screen counts start over. Preserve both files if you want both segments. The upload worker gives the Flipper time to reconnect before using the Scout's radio.

## Install from a browser

The [Scout Lite web installer](https://sixtenths.github.io/wardriver/) works with the 8 MB ESP32-C5 Scout Lite. It records passive Wi-Fi and Bluetooth surveys with GPS and saves them to the microSD card. Use the public build for shared uploads, **Use a contributor key** for uploads under your name, or **Use my own build** for an app image you compiled.

## Build for the Scout Lite ESP32-C5

Use Arduino CLI 1.5.1, Git, and the ESP32 Arduino core 3.3.12. Clone the pinned [Scout Lite source](https://github.com/pingequalab/ESP32Marauder/tree/3b41073437d1896d37fb0ebae8ef30928dbf5131). The following commands use Git Bash or a similar shell and assume a checkout of this Wardriver repository in the current directory.

~~~
RELEASE_SCOUT="$PWD/scout"
git clone -c core.autocrlf=false https://github.com/pingequalab/ESP32Marauder.git scout-build
cd scout-build
git checkout --detach 3b41073437d1896d37fb0ebae8ef30928dbf5131

git apply --check --unidiff-zero --ignore-space-change "$RELEASE_SCOUT/patches/scout-c5-signalmap.patch"
git apply --unidiff-zero --ignore-space-change "$RELEASE_SCOUT/patches/scout-c5-signalmap.patch"
cp "$RELEASE_SCOUT"/esp32_marauder/SignalMap{Endpoint.example.h,Endpoint.h,Sync.cpp,Sync.h} esp32_marauder/
~~~

Install the board core and the Scout dependencies. The [pinned upstream build setup](https://github.com/pingequalab/ESP32Marauder/blob/3b41073437d1896d37fb0ebae8ef30928dbf5131/.github/workflows/scout-lite-ci.yml) lists each library source and version. The headless build uses AsyncTCP 3.4.8, ESP32Ping 1.6, MicroNMEA 2.0.6, NimBLE-Arduino 2.5.1, Adafruit NeoPixel 1.12.0, ArduinoJson 6.18.2, LinkedList 1.3.3, and EspSoftwareSerial 8.1.0. The pinned upstream tree includes ESPAsyncWebServer in its `libraries` directory.

~~~sh
ESP32_CORE_INDEX=https://github.com/espressif/arduino-esp32/releases/download/3.3.12/package_esp32_dev_index.json
arduino-cli core update-index --additional-urls "$ESP32_CORE_INDEX"
arduino-cli core install esp32:esp32@3.3.12 --additional-urls "$ESP32_CORE_INDEX"

arduino-cli compile \
  --fqbn esp32:esp32:esp32c5:FlashSize=8M,PartitionScheme=default_8MB,PSRAM=enabled \
  --build-property 'compiler.cpp.extra_flags=-DMARAUDER_C5 -DSIGNALMAP_SCOUT_NO_WIGLE' \
  --build-property 'compiler.c.elf.extra_flags=-Wl,-zmuldefs' \
  --libraries libraries \
  --output-dir ../scout-output \
  esp32_marauder
~~~

Choose **Use my own build** in the web installer and select the compiled `esp32_marauder.ino.bin` app image. The installer checks the Scout’s chip and partition table. On the factory layout it writes app0 at `0x10000` and the boot selection at `0xE000`. On a blank chip it also writes the bootloader at `0x2000` and the partition table at `0x8000`. Both paths preserve the microSD card, NVS and SPIFFS. To check the save transcript and SSID formatting without Scout hardware, run the host tests from the patched checkout.

~~~sh
c++ -std=c++17 -Wall -Wextra -Werror -Iesp32_marauder \
  tools/test_sigroam_logic.cpp -o ../scout-tests
../scout-tests
~~~

## Upload from the public build

1. Install **Wardriver survey firmware** with the [web installer](https://sixtenths.github.io/wardriver/).
2. Open Wardriver on your Flipper. Go to **Upload → Set WiFi** and save a network.
3. Start and stop a survey. When the Scout is idle and connected to Wi-Fi, it sends saved surveys to [cum.dev/map](https://cum.dev/map/) under the shared name `public-scout`. Uploads can include eligible logs already on the microSD card.

## Upload under your own name

1. Reserve a name and create a key on [cum.dev](https://cum.dev/map/register) or the [GitHub installer](https://sixtenths.github.io/wardriver/#join). Save the key somewhere private.
2. In the installer, choose **Use a contributor key** and paste it. If you created the key in the installer, select **Use key in installer**. The page prepares the firmware on your computer and writes it directly to the Scout over USB.
3. Open **Wardriver → Upload → Set WiFi** to connect. The map credits surveys to the name bound to your upload key.

## Configure uploads to SignalMap

1. [Reserve your contributor name and create an upload key](https://cum.dev/map/register). The server assigns attribution using this key.
2. In your build checkout, copy `esp32_marauder/SignalMapEndpoint.example.h` to `esp32_marauder/SignalMapEndpoint.config.h`. Set `SIGNALMAP_UPLOAD_TOKEN` to your device's token and rebuild. The example is set to the HTTPS upload endpoint at `https://cum.dev/map/api/scout/upload` and includes the public ISRG Root X1 certificate. For a different SignalMap server, set its HTTPS URL and the matching root certificate.
3. On the Flipper, open Wardriver, go to **Upload**, and use **Set WiFi** to save a Wi-Fi profile the Scout can use. Stop the survey from the dashboard to save it. The Scout uploads while idle when it can join Wi-Fi.

A build without a configured token keeps automatic upload disabled. Keep the completed config and the image you build with it private. The token is compiled into the firmware and can be read from the image. It can be revoked independently if the device changes hands.

The Scout verifies the server certificate and needs a valid clock to do so. When upload fails, it keeps the survey on the microSD card for retry. After SignalMap confirms it has stored readings, the Scout archives the log and its receipt under `Uploaded` on the card.

## Connect your own map

The Scout sends a CSV with bearer authentication, the original filename in `X-Filename`, and a hardware identifier in `X-Device-ID`. Set up the endpoint to derive contributor ownership from the token. The upload is complete when the server responds with HTTP 200 and JSON with `ok` set to `true`, `status` set to `complete`, the original filename in `file`, a nonempty import `id`, and a positive `readings` count. The same file may be retried, so return its existing receipt when it has already been imported.

See [NOTICE.md](NOTICE.md) for licensing and attribution.
