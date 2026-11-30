const releaseSha256 = "2d3e546f985ba3568d8a29c09108ca14e1f3c9e5940e72a44d455c000705098b";
const releaseSize = 1_795_344;
const keyOffset = 5_572;
const keySize = 43;

async function sha256(bytes) {
  return new Uint8Array(await globalThis.crypto.subtle.digest("SHA-256", bytes));
}

/**
 * Personalize the pinned Scout Lite ESP32-C5 application image.
 * Accepts ArrayBuffer or Uint8Array and a 43-character URL-safe key.
 * Returns a new Uint8Array. No I/O occurs outside the browser.
 */
export async function personalizeScoutFirmware(image, contributorKey) {
  if (typeof contributorKey !== "string" ||
      contributorKey.length !== keySize ||
      !/^[A-Za-z0-9_-]{43}$/.test(contributorKey)) {
    throw new Error("Use the 43-character contributor key from the generator.");
  }

  const input = image instanceof ArrayBuffer ? new Uint8Array(image) : image;
  if (!(input instanceof Uint8Array) || input.length !== releaseSize) {
    throw new Error("Unsupported Scout firmware image.");
  }
  const bytes = new Uint8Array(input);
  const sourceHash = Array.from(await sha256(bytes), (byte) => byte.toString(16).padStart(2, "0")).join("");
  if (sourceHash !== releaseSha256) {
    throw new Error("Scout firmware does not match the verified release.");
  }

  const header = new DataView(bytes.buffer);
  if (bytes[0] !== 0xe9 || bytes[1] !== 5 || header.getUint16(12, true) !== 23 || bytes[23] !== 1) {
    throw new Error("Unsupported Scout firmware header.");
  }

  bytes.set(new TextEncoder().encode(contributorKey), keyOffset);
  let checksum = 0xef;
  let end = 24;
  let slotFound = false;
  for (let segment = 0; segment < bytes[1]; segment++) {
    const size = header.getUint32(end + 4, true);
    const start = end + 8;
    end = start + size;
    if (end > bytes.length - 32) {
      throw new Error("Invalid Scout firmware segment.");
    }
    if (start < keyOffset && keyOffset + keySize < end &&
        bytes[keyOffset - 1] === 0 && bytes[keyOffset + keySize] === 0) {
      slotFound = true;
    }
    for (let index = start; index < end; index++) {
      checksum ^= bytes[index];
    }
  }

  const checksumOffset = Math.ceil((end + 1) / 16) * 16 - 1;
  if (!slotFound || checksumOffset + 33 !== bytes.length) {
    throw new Error("Invalid Scout firmware key slot or footer.");
  }
  bytes[checksumOffset] = checksum;
  bytes.set(await sha256(bytes.subarray(0, checksumOffset + 1)), checksumOffset + 1);
  return bytes;
}
