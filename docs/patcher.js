/* Bare-bones browser patcher for FTSpotter DISPLAY firmware.
 *
 * The file never leaves the browser.  Patch operations are generated from the
 * release loaders by tools/patcher/export_web_patches.py; this script only decodes the
 * stock SFL, applies the byte changes, re-encodes it and fixes the CRC line.
 */
(function () {
  "use strict";

  const KEY = [
    30, 39, 27, 18, 17, 22, 25, 23, 36, 37, 41, 28, 13, 11, 6, 4, 3, 1, 2,
    5, 7, 12, 14, 15, 24, 29, 32, 34, 42, 43, 8, 9, 10, 16, 19, 20, 21, 26,
    31, 33, 40, 35, 38
  ];
  const SALT = [0xa6, 0xec, 0x9e, 0x13];
  const PAYLOAD_OFFSET = 0x240;

  const CRC_TABLE = (() => {
    const t = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
      let c = n;
      for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
      t[n] = c >>> 0;
    }
    return t;
  })();

  function crc32(data, seed) {
    let c = ((seed || 0) ^ 0xffffffff) >>> 0;
    for (let i = 0; i < data.length; i++)
      c = (CRC_TABLE[(c ^ data[i]) & 0xff] ^ (c >>> 8)) >>> 0;
    return (c ^ 0xffffffff) >>> 0;
  }

  function decode(payload) {
    const out = new Uint8Array(payload.length);
    for (let i = 0; i < payload.length; i++)
      out[i] = (payload[i] - KEY[i % KEY.length]) & 0xff;
    return out;
  }

  function encode(image) {
    const out = new Uint8Array(image.length);
    for (let i = 0; i < image.length; i++)
      out[i] = (image[i] + KEY[i % KEY.length]) & 0xff;
    return out;
  }

  function hex(s) {
    const a = new Uint8Array(s.length / 2);
    for (let i = 0; i < a.length; i++)
      a[i] = parseInt(s.substr(i * 2, 2), 16);
    return a;
  }

  function eq(a, off, b) {
    for (let i = 0; i < b.length; i++)
      if (a[off + i] !== b[i]) return false;
    return true;
  }

  function record(type, size, crc) {
    let s = type.padEnd(16) + String(size).padEnd(16) +
            crc.padEnd(16) + " ".repeat(14) + "\r\n";
    while (s.length < 64) s += " ";
    return new TextEncoder().encode(s.slice(0, 64));
  }

  const $ = (id) => document.getElementById(id);
  const status = (msg, bad) => {
    const el = $("pstatus");
    el.textContent = msg;
    el.className = bad ? "bad" : "";
  };

  function selected() {
    return window.FTS_PATCHES[$("radio").value] || null;
  }

  window.addEventListener("DOMContentLoaded", () => {
    const sel = $("radio");
    const placeholder = document.createElement("option");
    placeholder.value = "";
    placeholder.textContent = "Select radio...";
    sel.appendChild(placeholder);
    sel.value = "";
    for (const id of Object.keys(window.FTS_PATCHES)) {
      const p = window.FTS_PATCHES[id];
      if (p.hidden) continue;
      const o = document.createElement("option");
      o.value = id;
      o.textContent = p.name + " (DISPLAY " + p.display + ")";
      sel.appendChild(o);
    }

    function showFirmware() {
      const p = selected();
      const el = $("firmware");
      if (!p || !p.modules) { el.textContent = ""; return; }
      let html = "<div>Before you continue, make sure your radio is running " +
                 "exactly these stock versions:</div><table class=\"fwtab\">";
      for (const m of p.modules)
        html += "<tr><td>" + m[0] + "</td><td>" + m[1] + "</td></tr>";
      html += "</table><div>Other versions are not supported.</div>";
      el.innerHTML = html;
    }
    function showPlugins() {
      const p = selected();
      const id = p ? $("radio").value : "";
      const hint = $("plugin-hint");
      let shown = 0;
      for (const li of document.querySelectorAll("#plugin-list li")) {
        const show = !id || li.dataset.radio === id;
        li.hidden = !show;
        if (show) shown++;
      }
      hint.textContent = id && shown
        ? "Showing the plugin build for the selected radio: " + p.name + "."
        : "";
    }
    sel.addEventListener("change", showFirmware);
    sel.addEventListener("change", showPlugins);
    showFirmware();
    showPlugins();

    $("patch").addEventListener("click", async () => {
      const p = selected();
      const file = $("file").files[0];
      $("download").hidden = true;
      if (!p) return status("Select a radio first.", true);
      if (!file) return status("Choose a stock DISPLAY .SFL first.", true);

      try {
        const raw = new Uint8Array(await file.arrayBuffer());
        if (raw.length !== p.size)
          throw new Error("wrong file size for " + p.name + " (expected " +
                          p.size + " bytes, got " + raw.length + ")");
        const rec = new TextDecoder("ascii").decode(raw.subarray(512, 576));
        if (!rec.startsWith("PC"))
          throw new Error("not a DISPLAY (PC) SFL");

        const image = decode(raw.subarray(PAYLOAD_OFFSET));
        if (crc32(image) >>> 0 !== p.stockCrc32)
          throw new Error("unsupported stock firmware version");

        for (const op of p.ops) {
          const a = hex(op.a), b = hex(op.b);
          if (!eq(image, op.o, a))
            throw new Error("stock image does not match this patch set");
          image.set(b, op.o);
        }
        if (crc32(image) >>> 0 !== p.patchedCrc32)
          throw new Error("self-check failed after patching");

        const enc = encode(image);
        const crc = crc32(SALT, crc32(enc)).toString(16).toUpperCase().padStart(8, "0");
        const out = new Uint8Array(raw.length);
        out.set(raw.subarray(0, 512), 0);
        out.set(record(p.type, enc.length + PAYLOAD_OFFSET, crc), 512);
        out.set(enc, PAYLOAD_OFFSET);

        let sha = "";
        if (crypto.subtle) {
          const d = await crypto.subtle.digest("SHA-256", out);
          sha = Array.from(new Uint8Array(d))
            .map((b) => b.toString(16).padStart(2, "0")).join("").toUpperCase();
          if (p.sha256 && sha !== p.sha256)
            throw new Error("SHA-256 mismatch after patching (expected " +
                            p.sha256 + ", got " + sha + ")");
        }

        const blob = new Blob([out], { type: "application/octet-stream" });
        const a = $("download");
        a.href = URL.createObjectURL(blob);
        a.download = p.out;
        a.hidden = false;
        $("checksum").textContent = sha ? "SHA-256 " + sha : "";
        status("Patched OK. Tag CRC " + crc +
               (sha ? " - SHA-256 verified." : ".") +
               " Download the file below.");
      } catch (e) {
        status(String(e.message || e), true);
      }
    });
  });
})();
