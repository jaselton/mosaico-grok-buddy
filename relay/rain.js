// Rain radar for the device's rain page (GET /rain), ported from the Grok sphere's relay.
//
// RainViewer's free radar mosaic: one 256-px tile centred on the device's location (Cloudflare's geolocation of its
// IP, as for weather) at zoom 7, about 80 miles each way, for the last six 10-minute frames. Each frame is cut down to
// a 64 x 64 grid of RGB565 colours (0 = nothing there). Optional place labels come from the RAIN_PLACES variable,
// JSON [["Name", lat, lon], ...], kept out of the repo (it says where the device is).
//
// Binary reply, little-endian:
//   u8 frames, u8 places
//   places x { char name[12] (NUL-padded), i16 x, i16 y }   screen px from centre in the sphere's 360-px design space
//   frames x { u32 epoch seconds, u16 px[64 * 64] }
import { placeOf } from "./voice.js";

const CACHE_S = 300;
const G = 64;

async function pngRgba(buf) {
  const b = new Uint8Array(buf), dv = new DataView(buf);
  if (b.length < 33 || dv.getUint32(0) !== 0x89504e47) return null;
  let o = 8, w = 0, h = 0, ok = false; const idat = [];
  while (o + 8 <= b.length) {
    const len = dv.getUint32(o), type = String.fromCharCode(b[o + 4], b[o + 5], b[o + 6], b[o + 7]);
    if (type === "IHDR") { w = dv.getUint32(o + 8); h = dv.getUint32(o + 12); ok = b[o + 16] === 8 && b[o + 17] === 6 && b[o + 20] === 0; }
    else if (type === "IDAT") idat.push(b.subarray(o + 8, o + 8 + len));
    else if (type === "IEND") break;
    o += 12 + len;
  }
  if (!ok || !w || !h || w > 512 || h > 512) return null;
  const raw = new Uint8Array(await new Response(new Blob(idat).stream().pipeThrough(new DecompressionStream("deflate"))).arrayBuffer());
  const st = w * 4; if (raw.length < (st + 1) * h) return null;
  const px = new Uint8Array(st * h);
  for (let y = 0; y < h; y++) {
    const f = raw[y * (st + 1)], src = y * (st + 1) + 1, dst = y * st;
    for (let x = 0; x < st; x++) {
      const a = x >= 4 ? px[dst + x - 4] : 0, up = y ? px[dst - st + x] : 0, c = x >= 4 && y ? px[dst - st + x - 4] : 0;
      let v = raw[src + x];
      if (f === 1) v += a; else if (f === 2) v += up; else if (f === 3) v += (a + up) >> 1;
      else if (f === 4) { const pp = a + up - c, pa = Math.abs(pp - a), pb = Math.abs(pp - up), pc = Math.abs(pp - c); v += pa <= pb && pa <= pc ? a : pb <= pc ? up : c; }
      px[dst + x] = v & 255;
    }
  }
  return { w, h, px };
}

function places(env, lat, lon) {
  let list = [];
  try { list = JSON.parse(env.RAIN_PLACES || "[]"); } catch { list = []; }
  const k = Math.cos(lat * Math.PI / 180), mpp = 156543.03392 * k / 128 * 256 / 360;   // metres per design px
  return list.filter((p) => Array.isArray(p) && typeof p[0] === "string")
    .map(([n, la, lo]) => [n.slice(0, 11), Math.round((lo - lon) * 111320 * k / mpp), Math.round(-(la - lat) * 110574 / mpp)])
    .filter((c) => Math.hypot(c[1], c[2]) > 14 && Math.hypot(c[1], c[2]) < 160)
    .slice(0, 8);
}

export async function rainRadar(req, env) {
  const loc = placeOf(req.cf, env);
  if (!Number.isFinite(loc.lat) || !Number.isFinite(loc.lon)) return null;
  const lat = +loc.lat.toFixed(2), lon = +loc.lon.toFixed(2);
  const key = new Request(`https://rain.cache/${lat}/${lon}`);
  const hit = await caches.default.match(key);
  if (hit) return new Uint8Array(await hit.arrayBuffer());

  const idx = await (await fetch("https://api.rainviewer.com/public/weather-maps.json")).json();
  const past = (idx?.radar?.past ?? []).slice(-6);
  const frames = [];
  for (const fr of past) {
    const res = await fetch(`${idx.host}${fr.path}/256/7/${lat}/${lon}/2/1_0.png`);
    if (!res.ok) continue;
    const im = await pngRgba(await res.arrayBuffer()); if (!im || im.w !== 256 || im.h !== 256) continue;
    const out = new Uint8Array(G * G * 2);
    for (let gy = 0; gy < G; gy++) for (let gx = 0; gx < G; gx++) {
      let n = 0, rr = 0, gg = 0, bb = 0;
      for (let y = 0; y < 4; y++) for (let x = 0; x < 4; x++) { const o = ((gy * 4 + y) * 256 + gx * 4 + x) * 4; if (im.px[o + 3] > 40) { n++; rr += im.px[o]; gg += im.px[o + 1]; bb += im.px[o + 2]; } }
      if (n < 2) continue;
      const v = (((rr / n) >> 3) << 11 | ((gg / n) >> 2) << 5 | ((bb / n) >> 3)) || 1;
      out[(gy * G + gx) * 2] = v & 255; out[(gy * G + gx) * 2 + 1] = v >> 8;
    }
    frames.push({ at: fr.time, px: out });
  }
  const pts = places(env, lat, lon);
  const size = 2 + pts.length * 16 + frames.length * (4 + G * G * 2);
  const buf = new Uint8Array(size), dv = new DataView(buf.buffer);
  buf[0] = frames.length; buf[1] = pts.length;
  let o = 2;
  for (const [n, x, y] of pts) {
    for (let i = 0; i < 12; i++) buf[o + i] = i < n.length ? n.charCodeAt(i) & 0x7f : 0;
    dv.setInt16(o + 12, x, true); dv.setInt16(o + 14, y, true); o += 16;
  }
  for (const f of frames) { dv.setUint32(o, f.at, true); buf.set(f.px, o + 4); o += 4 + G * G * 2; }
  if (frames.length) {
    await caches.default.put(key, new Response(buf, { headers: { "cache-control": `max-age=${CACHE_S}` } }));
  }
  return buf;
}
