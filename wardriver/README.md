# Wardriver for Flipper Zero

Wardriver by oinkers is a Flipper Zero app for Wi-Fi and Bluetooth surveys with a Scout Lite. It shows live counts and GPS status, displays progress while the Scout saves or uploads a log, and attempts to resume a survey after a USB charger is unplugged. The survey and its local copies live on the Scout's microSD card.

## Build

Install [uFBT](https://github.com/flipperdevices/flipperzero-ufbt), then run the build in this directory using an SDK compatible with the firmware on your Flipper.

```sh
python -m pip install ufbt
ufbt
```

The app is compiled to `dist/sigroam.fap`. The public source build was verified against the F7 SDK with API 88.2.

## Install and use

1. Copy `dist/sigroam.fap` to `apps/GPIO/` on the Flipper's microSD card.
2. Power off the Flipper, seat the Scout Lite on the GPIO header, and put a FAT32 microSD card in the Scout.
3. Turn on the Flipper. In **Settings → System → Log Device**, choose **Off** so Wardriver can use the Scout's serial connection.
4. Open **Apps → GPIO → Wardriver → Dashboard**. Press **OK** to start or stop a survey. Use the Scout where its GPS can get a fix if you want locations in the log.
5. To upload to the [map at cum.dev/map](https://cum.dev/map/), use the [public Scout firmware](../scout/#upload-from-the-public-build) for `public-scout` attribution or build with a [personal key](../scout/#configure-uploads-to-signalmap) for your own name. In **Upload → Set WiFi**, set up a saved network. Once a survey is saved, the Scout uploads it directly to cum.dev when it connects to Wi-Fi. **Upload** requests another attempt and shows the map's confirmation.

## Host tests

On a machine with Make and a C compiler, run `make -C tools/host_test`.

## Credits and license

This is a modified version of [SigRoam Wardriving by PINGEQUA Lab](https://github.com/pingequalab/sigroam-wardriving), based on upstream commit `df5d66f5e25cab7334137884b2c352a06efb58db`. Wardriver modifications by oinkers include the SignalMap upload interface, charger handoff recovery, and battery display. Distributed under the [GNU General Public License v3.0](LICENSE).
