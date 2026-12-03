// Cards for the device's card screen, in the Grok sphere's format (see docs/cards.md).
//
// A sender with CARD_TOKEN (or the Grok Bot with BOT_TOKEN) POSTs /card; the device polls GET /cards and shows new
// alerting cards full screen. A tap on a choice card comes back as POST /card-answer from the device; the sender
// reads GET /card-answer?id= or gets a POST to the card's callback URL. The relay keeps the last 10 cards and a short
// notification log (cards and Grok Bot replies).

const TONES = ["orange", "teal", "magenta", "green", "red"];
const TYPES = ["note", "list", "stat", "choice"];
const KEEP = 10;
const str = (v, n) => (typeof v === "string" ? v.replace(/[\u0000-\u001f]/g, " ").trim().slice(0, n) : "");

// Validate a sender's card into the compact form the device reads.
export function cleanCard(b, from) {
  const type = TYPES.indexOf(String(b?.type || "note").toLowerCase());
  const title = str(b?.title, 40);
  if (type < 0) return { error: "type must be note, list, stat or choice" };
  if (!title) return { error: "title required" };
  const c = { ty: type, ti: title, fr: str(from, 16) || "Grok Bot" };
  const tone = TONES.indexOf(String(b?.tone || "").toLowerCase());
  c.to = tone >= 0 ? tone : 1;
  if (b?.text) c.tx = str(b.text, 160);
  if (type === 1) {
    const rows = Array.isArray(b?.rows) ? b.rows.slice(0, 5) : [];
    c.ro = rows.map((r) => (Array.isArray(r) ? [str(String(r[0] ?? ""), 32), str(String(r[1] ?? ""), 14)] : [str(String(r), 32), ""]));
    if (!c.ro.length) return { error: "rows required for a list" };
  }
  if (type === 2) {
    c.va = str(String(b?.value ?? ""), 10); c.un = str(b?.unit, 8); c.la = str(b?.label, 32);
    const p = Number(b?.pct); c.pc = Number.isFinite(p) ? Math.max(0, Math.min(100, Math.round(p))) : -1;
  }
  if (type === 3) {
    const opts = Array.isArray(b?.options) ? b.options.map((o) => str(String(o), 20)).filter(Boolean).slice(0, 3) : [];
    if (opts.length < 2) return { error: "a choice needs 2 or 3 options" };
    c.op = opts;
  }
  c.al = b?.alert === false ? 0 : 1;
  const ttl = Number(b?.ttl); c.tt = Number.isFinite(ttl) ? Math.max(0, Math.min(3600, Math.round(ttl))) : 0;
  const cb = typeof b?.callback === "string" && /^https:\/\//.test(b.callback) && b.callback.length <= 300 ? b.callback : null;
  return { card: c, callback: cb };
}

export async function deliverAnswer(callback, id, pick, label) {
  if (!callback) return;
  try {
    await fetch(callback, { method: "POST", headers: { "content-type": "application/json" },
      body: JSON.stringify({ id, answered: true, pick, label }) });
  } catch { /* the sender can still read GET /card-answer */ }
}

// Durable Object side (mixed into Relay).
export const cardStore = {
  initCards() {
    this.sql.exec(`CREATE TABLE IF NOT EXISTS cards (
      seq INTEGER PRIMARY KEY AUTOINCREMENT, id TEXT UNIQUE, card TEXT NOT NULL, callback TEXT,
      created INTEGER NOT NULL, pick INTEGER, picked INTEGER)`);
    this.sql.exec(`CREATE TABLE IF NOT EXISTS notes (
      seq INTEGER PRIMARY KEY AUTOINCREMENT, kind INTEGER NOT NULL, title TEXT NOT NULL, text TEXT, at INTEGER NOT NULL)`);
  },
  addCard(card, callback) {
    const id = crypto.randomUUID().slice(0, 12);
    const now = Date.now();
    this.sql.exec("INSERT INTO cards (id, card, callback, created) VALUES (?, ?, ?, ?)", id, JSON.stringify(card), callback, now);
    this.sql.exec("DELETE FROM cards WHERE seq NOT IN (SELECT seq FROM cards ORDER BY seq DESC LIMIT ?)", KEEP);
    this.addNote(4, card.ti, card.tx || (card.ro ? card.ro.map((r) => r[0]).join(", ") : card.va ? `${card.va} ${card.un || ""}`.trim() : ""));
    return id;
  },
  addNote(kind, title, text) {
    this.sql.exec("INSERT INTO notes (kind, title, text, at) VALUES (?, ?, ?, ?)", kind, String(title).slice(0, 28), String(text || "").slice(0, 64), Date.now());
    this.sql.exec("DELETE FROM notes WHERE seq NOT IN (SELECT seq FROM notes ORDER BY seq DESC LIMIT 5)");
  },
  // Device feed: newest first; each card carries its seq so the device can tell which are new.
  cardFeed() {
    const cards = this.sql.exec("SELECT seq, id, card, pick FROM cards ORDER BY seq DESC LIMIT 6").toArray()
      .map((r) => ({ sq: r.seq, id: r.id, ...JSON.parse(r.card), ...(r.pick != null ? { pk: r.pick } : {}) }));
    const notes = this.sql.exec("SELECT kind, title, text, at FROM notes ORDER BY seq DESC LIMIT 5").toArray()
      .map((r) => ({ k: r.kind, ti: r.title, tx: r.text || "", at: Math.round(r.at / 1000) }));
    return { ok: true, cards, notes };
  },
  answerCard(id, pick) {
    const row = this.sql.exec("SELECT card, callback, pick FROM cards WHERE id = ?", id).toArray()[0];
    if (!row) return { ok: false, error: "no such card" };
    const card = JSON.parse(row.card);
    if (card.ty !== 3 || !Array.isArray(card.op) || pick < 0 || pick >= card.op.length) return { ok: false, error: "bad pick" };
    if (row.pick != null) return { ok: true, already: true };
    this.sql.exec("UPDATE cards SET pick = ?, picked = ? WHERE id = ?", pick, Date.now(), id);
    return { ok: true, callback: row.callback, label: card.op[pick] };
  },
  cardAnswer(id) {
    const row = this.sql.exec("SELECT card, pick FROM cards WHERE id = ?", id).toArray()[0];
    if (!row) return { ok: false, error: "no such card" };
    if (row.pick == null) return { ok: true, answered: false };
    return { ok: true, answered: true, pick: row.pick, label: JSON.parse(row.card).op?.[row.pick] ?? "" };
  },
};
