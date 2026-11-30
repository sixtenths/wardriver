# Wardriver

Wardriver is oinkers' Flipper Zero app for the PINGEQUA Scout Lite. The Scout records Wi-Fi and Bluetooth observations with GPS on its microSD card. Wardriver controls the survey, shows save and upload progress, and can resume scanning after the Flipper switches to battery power.

## Install and configure

**[Open the Scout Lite web installer](https://sixtenths.github.io/wardriver/)** to flash the survey firmware over USB and download the Flipper app. The public firmware uploads to the [map at cum.dev/map](https://cum.dev/map/) under the shared name `public-scout` after Wi-Fi setup.

1. Build the [Wardriver Flipper app](wardriver/README.md) or download the `sigroam.fap` asset from [Releases](https://github.com/sixtenths/wardriver/releases). The published FAP targets Flipper Zero API 88.2.
2. Install the public Scout firmware from the web installer. To have uploads credited to your own name, build and flash the firmware with a personal key from the [Scout Lite firmware guide](scout/README.md#configure-uploads-to-signalmap).
3. Mount the Scout Lite while the Flipper is powered off. Start and stop surveys from **Wardriver → Dashboard**. Set a saved network under **Wardriver → Upload**. With a configured endpoint and saved Wi-Fi network, the Scout sends completed surveys when it can connect.

Wardriver is based on [SigRoam](https://github.com/pingequalab/sigroam-wardriving) by PINGEQUA Lab. The Scout changes build on [ESP32 Marauder for Scout Lite](https://github.com/pingequalab/ESP32Marauder). The [Flipper app is GPL-3.0](wardriver/LICENSE) and the [Scout integration is MIT-licensed](scout/LICENSE).
