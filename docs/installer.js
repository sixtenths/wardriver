import { ESPLoader, Transport } from "./vendor/esptool-js-0.7.1.js";
import { personalizeScoutFirmware } from "./personalize-scout.js";

const PARTITION_TABLE_ADDRESS = 0x8000;
const PARTITION_TABLE_SIZE = 0xc00;
const SCOUT_TABLE_MD5 = "801ba71678a964614657a6d8fbc6baca";
const EMPTY_TABLE_MD5 = "988a096f6bee866b744ec2be0247ba9e";
const APP_ADDRESS = 0x10000;
const APP_CAPACITY = 0x330000;
const CONTRIBUTOR_KEY = /^[A-Za-z0-9_-]{43}$/;

const options = document.querySelector("#options");
const imageInput = document.querySelector("#image");
const keyInput = document.querySelector("#contributor-key");
const confirmation = document.querySelector("#confirmed");
const install = document.querySelector("#install");
const status = document.querySelector("#status");
const progress = document.querySelector("#progress");
const log = document.querySelector("#log");
const logDetails = document.querySelector("#log-details");
const browserMessage = document.querySelector("#browser-message");

const serial = window.isSecureContext && navigator.serial;
const flasherReady = serial && window.SparkMD5;
let busy = false;

function selectedMode() {
  return options.querySelector('input[name="firmware"]:checked').value;
}

function updateControls() {
  const mode = selectedMode();
  const useLocal = mode === "local";
  document.querySelector("#local-file").hidden = !useLocal;
  document.querySelector("#named-key").hidden = mode !== "named";
  options.disabled = !flasherReady || busy;
  install.disabled = !flasherReady || busy || !confirmation.checked ||
    (useLocal && !imageInput.files.length) ||
    (mode === "named" && !CONTRIBUTOR_KEY.test(keyInput.value.trim()));
}

function showStatus(message, state = "") {
  status.textContent = message;
  status.dataset.state = state;
}

function addLog(value) {
  log.textContent += value;
  log.scrollTop = log.scrollHeight;
}

async function readManifest() {
  const manifest = options.dataset.manifest || "manifest.json";
  const response = await fetch("./firmware/" + manifest, { cache: "no-cache" });
  if (!response.ok) throw new Error("The firmware manifest is unavailable. Reload the page and try again.");
  return response.json();
}

async function fetchPart(part) {
  const response = await fetch("./firmware/" + part.file);
  if (!response.ok) throw new Error("A firmware file is unavailable. Reload the page and try again.");
  const data = await response.arrayBuffer();
  const digest = await crypto.subtle.digest("SHA-256", data);
  const hex = Array.from(new Uint8Array(digest), (byte) => byte.toString(16).padStart(2, "0")).join("");
  if (hex !== part.sha256) throw new Error("Firmware verification failed. Reload the page and try again.");
  return new Uint8Array(data);
}

function validateAppImage(image) {
  if (image.byteLength < 36 || image.byteLength > APP_CAPACITY) {
    throw new Error("Choose the Scout’s app .bin within its 3.19 MiB app partition.");
  }
  const header = new DataView(image.buffer, image.byteOffset, image.byteLength);
  if (header.getUint8(0) !== 0xe9 || header.getUint16(12, true) !== 23 ||
      header.getUint32(32, true) !== 0xabcd5432) {
    throw new Error("Choose a Scout ESP32-C5 app .bin. A merged image or a bootloader will not work here.");
  }
}

async function installFirmware() {
  if (busy || install.disabled) return;
  busy = true;
  updateControls();
  progress.hidden = true;
  progress.removeAttribute("value");
  log.textContent = "";
  logDetails.hidden = true;
  const mode = selectedMode();
  const localFile = mode === "local" ? imageInput.files[0] : null;
  const contributorKey = mode === "named" ? keyInput.value.trim() : "";
  let transport;
  let connected = false;
  let writing = false;
  let verified = false;
  let outcome = "success";
  let message = "";

  try {
    showStatus("Choose the Scout’s USB port.");
    const port = await serial.requestPort();
    showStatus("Preparing the firmware…");

    if (localFile && localFile.size > APP_CAPACITY) {
      throw new Error("This file is too large for the Scout’s app partition. Select the app .bin.");
    }
    const manifest = await readManifest();
    let app = localFile ? new Uint8Array(await localFile.arrayBuffer()) : await fetchPart(manifest.app);
    if (contributorKey) app = await personalizeScoutFirmware(app, contributorKey);
    validateAppImage(app);

    showStatus("Checking the Scout’s chip and flash layout…");
    logDetails.hidden = false;
    transport = new Transport(port);
    const loader = new ESPLoader({
      transport,
      baudrate: 115200,
      terminal: {
        clean() { log.textContent = ""; },
        writeLine(value) { addLog(value + "\n"); },
        write(value) { addLog(value); },
      },
    });

    await loader.main("no_reset");
    connected = true;
    if (loader.chip.CHIP_NAME !== "ESP32-C5") throw new Error("This installer requires a Scout Lite with an ESP32-C5.");
    if (loader.secureDownloadMode) throw new Error("This board uses Secure Download Mode. The installer stopped before writing.");
    if (await loader.detectFlashSize() !== "8MB") throw new Error("This installer requires the Scout Lite’s 8 MB flash layout.");

    const layout = await loader.flashMd5sum(PARTITION_TABLE_ADDRESS, PARTITION_TABLE_SIZE);
    if (layout !== SCOUT_TABLE_MD5 && layout !== EMPTY_TABLE_MD5) {
      throw new Error("The flash layout differs from the Scout Lite factory layout. Restore the official Scout firmware before retrying.");
    }

    const bootSelection = await fetchPart(manifest.bootApp);
    const files = [{ address: APP_ADDRESS, data: app }, { address: 0xe000, data: bootSelection }];
    if (layout === EMPTY_TABLE_MD5) {
      const [bootloader, partitionTable] = await Promise.all([
        fetchPart(manifest.bootloader), fetchPart(manifest.partitions),
      ]);
      files.push({ address: 0x8000, data: partitionTable }, { address: 0x2000, data: bootloader });
    }

    writing = true;
    progress.hidden = false;
    progress.value = 0;
    showStatus("Writing the firmware. Keep the Scout plugged in.");
    await loader.writeFlash({
      fileArray: files,
      flashMode: "keep",
      flashFreq: "keep",
      flashSize: "keep",
      eraseAll: false,
      compress: true,
      calculateMD5Hash: (image) => window.SparkMD5.ArrayBuffer.hash(image.slice().buffer),
      reportProgress(file, written, total) {
        if (!total) return;
        // The loader reports compressed byte counts per image.
        const portion = Math.min(written / total, 1);
        const fraction = file === 0 ? portion * .94 : .94 + .05 * (file - 1 + portion) / (files.length - 1);
        progress.value = Math.max(progress.value, Math.floor(fraction * 100));
      },
    });

    verified = true;
    progress.value = 100;
    message = "Firmware installed and verified. Tap RESET without holding BOOT. Then unplug the Scout and remount it on the powered-off Flipper.";
  } catch (error) {
    outcome = error.name === "NotFoundError" && !transport ? "" : "error";
    if (outcome) {
      const next = writing
        ? " Keep the Scout connected, put it in BOOT mode again, and retry."
        : transport && !connected ? " Check that the Scout is in BOOT mode and close any other app using its USB port." : "";
      message = error.message + next;
    } else {
      message = "No USB port selected.";
    }
  } finally {
    try {
      if (transport) await transport.disconnect();
    } catch {
      if (verified) message = "Firmware installed and verified. Unplug the Scout from USB and reconnect it without holding BOOT.";
    }
    showStatus(message, outcome);
    busy = false;
    updateControls();
  }
}

if (!flasherReady) {
  browserMessage.hidden = false;
  browserMessage.textContent = serial
    ? "The installer could not load. Reload the page to try again."
    : "USB installation needs a desktop browser with Web Serial, such as Chrome or Edge.";
}

options.addEventListener("change", updateControls);
keyInput.addEventListener("input", updateControls);
install.addEventListener("click", installFirmware);
updateControls();
