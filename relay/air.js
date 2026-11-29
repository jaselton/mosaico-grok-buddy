// Airspace labels for the radar screen.
//
// The device fetches nearby traffic itself (the community ADS-B feeds refuse
// Cloudflare's shared egress), then POSTs a compact list here. The relay adds
// what the feeds don't carry: the airline name and the route leg the aircraft
// is actually flying (VRS standing data, by callsign), and the side-view kind
// for the plane card. Route logic is the same as the home display's: a leg
// counts only when the aircraft's position fits it.
//
//   GET  /home  device: {lat, lon} the radar is centred on (HOME_LOCATION, else IP)
//   POST /air   device: {p:[[hex, cs, x10, y10, trk, alt100, gs, vr, type, reg, desc, cat], ...]}
//               x10/y10 are tenths of a nautical mile east/north of home.
//               -> {r: {CALLSIGN: {al, o, oc, d, dc, pct, k}}}

import { placeOf } from "./voice.js";

const ROUTE_TTL_MS = 6 * 3600e3;
const NEW_ROUTES_PER_REPORT = 4;
const routes = new Map();   // callsign -> {exp, aps}; per isolate, best effort

export function home(req, env) {
  const loc = placeOf(req.cf, env);
  if (!Number.isFinite(loc.lat) || !Number.isFinite(loc.lon)) return { ok: false, error: "location unknown" };
  return { ok: true, lat: Math.round(loc.lat * 1e4) / 1e4, lon: Math.round(loc.lon * 1e4) / 1e4 };
}

export async function airLabels(req, env, body) {
  const h = home(req, env);
  if (!h.ok) return h;
  const k = Math.cos(h.lat * Math.PI / 180);
  const rows = Array.isArray(body?.p) ? body.p.slice(0, 16) : [];
  const out = {};
  let fresh = 0;
  for (const r of rows) {
    if (!Array.isArray(r) || typeof r[1] !== "string") continue;
    const cs = r[1].trim().toUpperCase().slice(0, 10);
    if (!cs || out[cs]) continue;
    const x = Number(r[2]) / 10, y = Number(r[3]) / 10;
    const p = {
      cs, lat: h.lat + y / 60, lon: h.lon + x / (60 * k),
      trk: Number(r[4]) >= 0 ? Number(r[4]) : null,
      vr: Number(r[7]) < 0 ? -500 : Number(r[7]) > 0 ? 500 : 0,
      type: typeof r[8] === "string" ? r[8] : "", cat: typeof r[11] === "string" ? r[11] : "",
    };
    const info = { k: planeKind(p) };
    const al = airlineFor(cs);
    if (al) info.al = al;
    if (/^[A-Z]{3}\d[0-9A-Z]{0,4}$/.test(cs)) {
      const hit = routes.get(cs), cached = !!hit && hit.exp > Date.now();
      if (cached || fresh++ < NEW_ROUTES_PER_REPORT) {
        const leg = await routeFor(p);
        if (leg) Object.assign(info, leg);
      }
    }
    out[cs] = info;
  }
  return { ok: true, r: out };
}

async function routeFor(p) {
  let hit = routes.get(p.cs);
  if (!hit || hit.exp < Date.now()) {
    try {
      const r = await fetch(`https://vrs-standing-data.adsb.lol/routes/${p.cs.slice(0, 2)}/${p.cs}.json`,
        { headers: { "User-Agent": "grok-desk-buddy-relay/1.0" }, signal: AbortSignal.timeout(4000) });
      hit = { exp: Date.now() + ROUTE_TTL_MS, aps: r.status === 404 ? null : r.ok ? routeAirports(await r.json()) : null };
      if (routes.size > 500) routes.clear();
      routes.set(p.cs, hit);
    } catch {
      return null;
    }
  }
  return hit.aps ? pickLeg(hit.aps, p) : null;
}

const num = (v) => typeof v === "number" && isFinite(v) ? v : null;
const txt = (v, n) => typeof v === "string" && v.trim() ? v.trim().replace(/\s+/g, " ").slice(0, n) : undefined;
// The device's label font is ASCII.
const ascii = (s) => s.normalize("NFKD").replace(/[^\x20-\x7e]/g, "");

function distBrg(lat1, lon1, lat2, lon2) {   // nm, initial bearing
  const R = Math.PI / 180, p1 = lat1 * R, p2 = lat2 * R, dp = p2 - p1, dl = (lon2 - lon1) * R;
  const a = Math.sin(dp / 2) ** 2 + Math.cos(p1) * Math.cos(p2) * Math.sin(dl / 2) ** 2;
  const y = Math.sin(dl) * Math.cos(p2), x = Math.cos(p1) * Math.sin(p2) - Math.sin(p1) * Math.cos(p2) * Math.cos(dl);
  return [2 * 3440.065 * Math.asin(Math.min(1, Math.sqrt(a))), (Math.atan2(y, x) / R + 360) % 360];
}

function routeAirports(rec) {
  if (!Array.isArray(rec?._airports)) return null;
  const out = [];
  for (const ap of rec._airports.slice(0, 6)) {
    const lat = num(ap?.lat), lon = num(ap?.lon), code = txt(ap?.iata, 4) ?? txt(ap?.icao, 4);
    if (lat == null || lon == null || !code) return null;
    out.push([code.toUpperCase(), ascii(txt(ap.location, 24) ?? txt(ap.name, 24) ?? code), lat, lon]);
  }
  return out.length >= 2 ? out : null;
}

// The leg the aircraft is actually flying: flying via its position adds <= 10% / 40 nm, and away from the
// destination it heads roughly toward it; ties settled by climb (departing) or descent (arriving).
function pickLeg(aps, p) {
  const ang = (a, b) => Math.abs(((a - b + 540) % 360) - 180);
  const fits = [];
  for (let i = 0; i + 1 < aps.length; i++) {
    const x = aps[i], y = aps[i + 1];
    const [leg] = distBrg(x[2], x[3], y[2], y[3]), [tx] = distBrg(p.lat, p.lon, x[2], x[3]), [ty, by] = distBrg(p.lat, p.lon, y[2], y[3]);
    const extra = tx + ty - leg;
    if (leg < 1 || extra > Math.max(40, 0.1 * leg)) continue;
    if (p.trk != null && ty > 15 && ang(p.trk, by) > 100) continue;
    fits.push({ extra, tx, ty, x, y });
  }
  if (!fits.length) return null;
  if (fits.length > 1) {
    fits.sort(p.vr <= -300 ? (a, b) => a.ty - b.ty : p.vr >= 300 ? (a, b) => a.tx - b.tx : (a, b) => a.extra - b.extra);
  }
  const f = fits[0];
  return { o: f.x[0], oc: f.x[1], d: f.y[0], dc: f.y[1], pct: Math.round(100 * f.tx / Math.max(1, f.tx + f.ty)) };
}

// Side-view silhouette on the card: 0 airliner/jet, 1 light single/twin, 2 helicopter (emitter category, else type).
function planeKind(p) {
  if (p.cat === "A7" || /^(R22|R44|R66|EC|AS3|AS5|B06|B407|B429|H60|S76|A109|A139)/.test(p.type)) return 2;
  if (p.cat === "A1" || (!p.cat && /^(C1\d\d|C2\d\d|P28|PA|SR2|BE3|BE[1-9]|M20|DA4|DA6|RV)/.test(p.type))) return 1;
  return 0;
}

function airlineFor(cs) {
  const m = /^([A-Z]{3})\d[0-9A-Z]{0,4}$/.exec(cs);
  return m ? AIRLINES[m[1]] ?? null : null;
}

const AIRLINES = {
  AAL: "American", SWA: "Southwest", UAL: "United", DAL: "Delta", ASA: "Alaska", JBU: "JetBlue", NKS: "Spirit", FFT: "Frontier", AAY: "Allegiant",
  SCX: "Sun Country", HAL: "Hawaiian", MXY: "Breeze", SKW: "SkyWest", RPA: "Republic", FDX: "FedEx", UPS: "UPS", GTI: "Atlas Air", ABX: "ABX Air",
  ACA: "Air Canada", WJA: "WestJet", AMX: "Aeromexico", VIV: "VivaAerobus", VOI: "Volaris", BAW: "British Airways", DLH: "Lufthansa", AFR: "Air France",
  KLM: "KLM", QFA: "Qantas", QTR: "Qatar Airways", UAE: "Emirates", JAL: "Japan Airlines", ANA: "All Nippon", KAL: "Korean Air", IBE: "Iberia",
  AVA: "Avianca", CMP: "Copa", EVA: "EVA Air", CPA: "Cathay Pacific", ETD: "Etihad", THY: "Turkish", VIR: "Virgin Atlantic", SWR: "Swiss",
  AUA: "Austrian", FIN: "Finnair", TAP: "TAP Air Portugal", EIN: "Aer Lingus", ICE: "Icelandair", SIA: "Singapore", CCA: "Air China",
  CES: "China Eastern", CSN: "China Southern", LAN: "LATAM", TAM: "LATAM Brasil", SVA: "Saudia", ETH: "Ethiopian", ITY: "ITA Airways",
  ENY: "American Eagle", PDT: "American Eagle", JIA: "American Eagle", EDV: "Delta Connection", GJS: "United Express", ASH: "United Express",
  QXE: "Alaska Horizon", EJA: "NetJets", LXJ: "Flexjet", JTL: "Jet Linx", TMC: "Wheels Up", GAJ: "Wheels Up", RCH: "US Air Force (Reach)",
};
