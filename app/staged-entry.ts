type Bytes = Uint8Array;

// Only pass local, bounded image formats with verified dimensions to a decoder.
export function entryImageSize(data: Bytes, extension: string) {
  const v = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const signature = (offset: number, value: string) =>
    offset + value.length <= data.length && [...value].every((c, i) => c.charCodeAt(0) === data[offset + i]);
  let width = 0, height = 0;
  if (extension === "png" && data.length >= 24 && signature(0, "\x89PNG\r\n\x1a\n") && signature(12,"IHDR")) {
    width = v.getUint32(16); height = v.getUint32(20);
  } else if (extension === "gif" && data.length >= 10 && (signature(0,"GIF89a") || signature(0,"GIF87a"))) {
    width = v.getUint16(6, true); height = v.getUint16(8, true);
  } else if (/^jpe?g$/.test(extension) && data[0] === 255 && data[1] === 216) {
    for (let i = 2; i + 7 < data.length;) {
      if (data[i++] !== 255) break;
      while (data[i] === 255) i++;
      const marker = data[i++];
      if (i + 6 >= data.length || marker === 0xda || marker === 0xd9) break;
      const length = v.getUint16(i);
      if (length < 2 || i + length > data.length) break;
      if (length >= 8 && [0xc0,0xc1,0xc2,0xc3,0xc5,0xc6,0xc7,0xc9,0xca,0xcb,0xcd,0xce,0xcf].includes(marker)) {
        width = v.getUint16(i + 5); height = v.getUint16(i + 3); break;
      }
      i += length;
    }
  } else if (extension === "webp" && data.length >= 30 && signature(0,"RIFF") && signature(8,"WEBP")) {
    if (signature(12,"VP8X")) {
      width = 1 + data[24] + (data[25] << 8) + (data[26] << 16);
      height = 1 + data[27] + (data[28] << 8) + (data[29] << 16);
    } else if (signature(12,"VP8 ") && signature(23,"\x9d\x01\x2a")) {
      width = v.getUint16(26, true) & 0x3fff; height = v.getUint16(28,true) & 0x3fff;
    } else if (signature(12,"VP8L") && data[20] === 0x2f) {
      const raw = v.getUint32(21,true);
      width = 1 + (raw & 0x3fff); height = 1 + ((raw >>> 14) & 0x3fff);
    }
  }
  if (width > 0 && height > 0 && width <= 2048 && height <= 2048 && width * height <= 3_000_000) return {width,height};
}

function textName(name:string) {
  return /^(?:readme|license|dockerfile|makefile|\.(?:gitignore|gitattributes|env\.example))$|\.(?:txt|text|md|markdown|rst|adoc|org|log|csv|tsv|jsonc?|ya?ml|toml|ini|xml|sql|css|scss|less|[ch]|cpp|hpp|cs|java|go|rs|swift|kt|vue|svelte|[cm]?js|tsx?|jsx|py|ps1|psm1|sh|bash|zsh|bat|cmd|html?|svg|reg|vbs|lua|pl|rb|php)$/i.test(name);
}

export function archiveProbeLimit(name:string, ext:string, size:number) {
  if (size <= 8 * 1024 * 1024) {
    if (ext === "png") return 24;
    if (ext === "gif") return 10;
    if (ext === "webp") return 30;
    if (/^jpe?g$/.test(ext)) return 128 * 1024;
  }
  return textName(name) ? 160 * 1024 : 0;
}

// Old hosts may only publish the asset. Accept it directly only when the
// entire read fits the small compatibility budget; never fall back to MiBs.
export function archiveProbePlan(name:string, ext:string, size:number, prefix?:number) {
  const limit = archiveProbeLimit(name, ext, size);
  if (prefix !== undefined && (prefix !== limit || !limit || prefix >= size))
    throw Error("Invalid archive prefix");
  if (!limit || (prefix === undefined && size > Math.max(limit, 128 * 1024))) return;
  return {suffix:prefix === undefined ? "" : ".head", bytes:prefix ?? size, sample:Math.min(size, limit)};
}

export function entryText(name: string, data: Bytes, partial = false) {
  if (!textName(name)) return;
  try {
    const body = new TextDecoder("utf-8", {fatal:true}).decode(data, {stream:partial});
    if (!/[\x00-\x08\x0B\x0E-\x1F]/.test(body)) return body.replace(/\r\n?/g, "\n");
  } catch { /* A selected archive entry is previewed only as safe text. */ }
}
