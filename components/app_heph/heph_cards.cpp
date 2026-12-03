// SPDX-License-Identifier: Apache-2.0
// Cards and the notification log, as on the sphere. Cards come from the relay's GET /cards (newest first; see
// relay/cards.js): note, list, stat or choice, each on a 2049 ground in the sender's tone. A new alerting card
// takes over the screen until tapped (or its ttl runs out); a choice card's tap goes back to the relay.
#include "heph_faces.h"

#include "cJSON.h"

namespace heph {

struct Card { int sq, type, tone, nrows, pct, nopt, pick, ttl; bool alert; char title[41], text[161], rows[5][2][33], value[13], unit[9], label[33], from[17], id[25], opt[3][21]; };
static Card cards[6]; static int nCards = 0;
struct Note { uint8_t kind; char title[29]; char text[65]; uint32_t at; };
static Note notes[5]; static int noteN = 0;
static int curCard = 0;                 // which card the card screen shows (0 = newest)
static bool alertOn = false;            // the card screen is up as an alert
static uint32_t alertUntil = 0;         // ms; 0 = until tapped
static int lastSeenSq = -1;             // newest card seen (-1 = no feed yet: the first one is history)
static uint32_t cardSeq = 0;
static int pendingPick = -1; static char pendingId[25];
static bool wantTakeover = false, wantRelease = false;

static Box card_opt_box(int i, int n) { float y0 = (n == 3 ? 186 : 200) + i * 34; return {CX - 96, y0, CX + 96, y0 + 29}; }

static void draw_card_body(const Card* card, bool alert, int histI, int histN) {
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(214, 222, 234);
  static const uint16_t TONE[5] = {c565(255, 190, 110), c565(64, 224, 232), c565(255, 130, 200), c565(60, 220, 190), c565(255, 110, 96)};
  int tone = card ? card->tone : 3;
  if (!cached_ground(2, tone)) { tm_2049(tone); save_ground(2, tone); }
  uint16_t ac = TONE[tone];
  ta_tr(fb_sm, card ? card->from : "Cards", CX, 58, ac, 2.6f);
  if (!card) { ta_tr(fb_lt, "No card", CX, 168, WHITE, 3.0f); tk(fb_sm, "Cards from Grok Bot appear here", CX, 198, SOFT); return; }
  auto title = [&](float y) {
    if (ta_tr_w(fb_lt, card->title, 2.4f) <= 232) ta_tr(fb_lt, card->title, CX, y, WHITE, 2.4f);
    else { char tt[41]; cpy(tt, card->title, sizeof tt); int len = strlen(tt); while (len > 4 && ta_tr_w(fb_md, tt, 1.8f) > 236) tt[--len] = 0; ta_tr(fb_md, tt, CX, y, WHITE, 1.8f); }
  };
  int maxRows = alert ? 4 : 5;
  if (card->type == 3 && card->pick < 0) {   // choice still open: a button per option
    title(96);
    char ln[3][64]; int n = wrap_lines(fg_md, card->text, 216, ln, card->nopt == 3 ? 2 : 3);
    for (int i = 0; i < n; i++) ta(fg_md, ln[i], CX, 124 + i * 19, SOFT);
    for (int i = 0; i < card->nopt; i++) { Box b = card_opt_box(i, card->nopt);
      if (i == 0) rrect(b.x0, b.y0, b.x1, b.y1, 14.5f, ac); else { gA = 0.5f; rrect(b.x0, b.y0, b.x1, b.y1, 14.5f, 0); gA = 1.f; }
      ta_tr(fb_md, card->opt[i], CX, (b.y0 + b.y1) / 2 + 1, i == 0 ? c565(4, 10, 14) : WHITE, 1.6f); }
    return;
  }
  if (card->type == 3) {                     // answered choice
    title(104);
    char b[64]; snprintf(b, sizeof b, "You chose: %s", card->opt[card->pick < card->nopt ? card->pick : 0]);
    char ln[3][64]; int n = wrap_lines(fg_md, b, 216, ln, 3); for (int i = 0; i < n; i++) ta(fg_md, ln[i], CX, 150 + i * 19, SOFT);
  } else if (card->type == 1) {              // list
    title(92);
    int n = card->nrows < maxRows ? card->nrows : maxRows;
    for (int i = 0; i < n; i++) { float y = 126 + i * 28;
      gA = 0.18f; line(72, y - 14, 288, y - 14, 1.0f, WHITE); gA = 1.f;
      bool hasV = card->rows[i][1][0] != 0;
      ta(fg_md, card->rows[i][0], 74, y, WHITE, -1, hasV ? 150 : 212);
      if (hasV) { float w = ta_tr_w(fb_md, card->rows[i][1], 1.0f); ta_tr(fb_md, card->rows[i][1], 286 - w / 2.f, y, ac, 1.0f); } }
  } else if (card->type == 2) {              // stat
    if (card->pct >= 0) { wx_arc(152, 167, -180.1f, 180.1f, 0, 0.44f); arc_band(152, 167, card->pct * 3.6f, ac); }
    title(96);
    bool digits = true; for (const char* q = card->value; *q; q++) if (glyph_index(*q) < 0) digits = false;
    if (digits && card->value[0]) {
      float wn = numw(fb_big, card->value), wu = card->unit[0] ? ta_w(fb_lt, card->unit) + 5 : 0, x0 = CX - (wn + wu) / 2.f;
      text(fb_big, card->value, x0 + wn / 2.f, 152, WHITE); if (card->unit[0]) ta(fb_lt, card->unit, x0 + wn + 5, 162, SOFT, -1);
    } else { char v[24]; snprintf(v, sizeof v, "%s%s%s", card->value, card->unit[0] ? " " : "", card->unit); ta_tr(fb_lt, v, CX, 152, WHITE, 2.4f); }
    if (card->label[0]) tk(fb_sm, card->label, CX, 196, SOFT);
    if (card->text[0]) { char ln[2][64]; int n = wrap_lines(fg_sm, card->text, 210, ln, 2); for (int i = 0; i < n; i++) ta(fg_sm, ln[i], CX, 216 + i * 15, SOFT); }
  } else {                                   // note
    title(104);
    char ln[5][64]; int n = wrap_lines(fg_md, card->text, 216, ln, alert ? 4 : 5);
    float y0 = 138 + ((alert ? 4 : 5) - n) * 9;
    for (int i = 0; i < n; i++) ta(fg_md, ln[i], CX, y0 + i * 19, SOFT);
  }
  if (alert) { gA = 0.42f; rrect(CX - 100, 240, CX + 100, 268, 14, 0); gA = 1.f; tk(fb_sm, "Tap to dismiss", CX, 255, WHITE); }
  else if (histN > 1) { char b[32]; snprintf(b, sizeof b, "%d of %d \x7f tap for older", histI, histN); tk(fb_sm, b, CX, 300, SOFT); }
}

void draw_card() {
  if (curCard >= nCards) curCard = 0;
  draw_card_body(nCards ? &cards[curCard] : nullptr, alertOn, curCard + 1, nCards);
}

void draw_notes() {
  const uint16_t WHITE = c565(255, 255, 255), SOFT = c565(214, 222, 234);
  static const uint16_t NCOL[5] = {c565(255, 255, 255), c565(64, 224, 232), c565(255, 200, 96), c565(255, 96, 84), c565(60, 220, 190)};   // message, calendar, usage, weather, card
  if (!cached_ground(3, 2)) { tm_2049(2); save_ground(3, 2); }
  ta_tr(fb_sm, "Notifications", CX, 58, WHITE, 2.6f);
  if (!noteN) { ta_tr(fb_lt, "All clear", CX, 168, WHITE, 3.0f); tk(fb_sm, "Nothing waiting", CX, 198, SOFT); return; }
  time_t now = time(nullptr);
  for (int i = 0; i < noteN; i++) { const Note& n = notes[i]; float y = 92 + i * 42;
    if (i) { gA = 0.16f; line(74, y - 15, 286, y - 15, 1.0f, WHITE); gA = 1.f; }
    disc(72, y, 3.6f, NCOL[n.kind]);
    char t[29]; cpy(t, n.title, sizeof t); int len = strlen(t);
    while (len > 3 && ta_tr_w(fb_md, t, 1.4f) > 158) t[--len] = 0;
    ta_tr(fb_md, t, 84 + ta_tr_w(fb_md, t, 1.4f) / 2.f, y, WHITE, 1.4f);
    char age[8] = "";
    if (now > 1600000000 && n.at) { uint32_t m = now > (time_t)n.at ? (now - n.at) / 60 : 0;
      if (m < 60) snprintf(age, sizeof age, "%luM", (unsigned long)m); else if (m < 1440) snprintf(age, sizeof age, "%luH", (unsigned long)(m / 60)); else snprintf(age, sizeof age, "%luD", (unsigned long)(m / 1440)); }
    if (age[0]) ta_tr(fb_sm, age, 288 - ta_tr_w(fb_sm, age, 1.0f) / 2.f, y, SOFT, 1.0f);
    ta(fg_sm, n.text, 84, y + 17, SOFT, -1, 204);
  }
}

uint32_t card_key() { return cardSeq * 131u + (uint32_t)curCard * 7u + (alertOn ? 3u : 0u); }
uint32_t notes_key() { return cardSeq * 131u + (uint32_t)(time(nullptr) / 60); }

// ---------------------------------------------------------------- feed
static const char* jstr(const cJSON* o, const char* k) { const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k); return cJSON_IsString(v) ? v->valuestring : ""; }
static int jint(const cJSON* o, const char* k, int d) { const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k); return cJSON_IsNumber(v) ? (int)v->valuedouble : d; }

void set_cards(const char* json) {
  cJSON* root = cJSON_Parse(json);
  if (!root) return;
  const cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "cards");
  int n = 0, newest = lastSeenSq, alertIdx = -1;
  const char* curId = nCards && curCard < nCards ? cards[curCard].id : "";
  char keepId[25]; cpy(keepId, curId, sizeof keepId);
  const cJSON* c;
  cJSON_ArrayForEach(c, arr) {
    if (n >= 6) break;
    Card& k = cards[n]; memset(&k, 0, sizeof k);
    k.sq = jint(c, "sq", 0); k.type = jint(c, "ty", 0); k.tone = jint(c, "to", 1); if (k.tone < 0 || k.tone > 4) k.tone = 1;
    k.pct = jint(c, "pc", -1); k.pick = jint(c, "pk", -1); k.ttl = jint(c, "tt", 0); k.alert = jint(c, "al", 1) != 0;
    cpy(k.title, jstr(c, "ti"), sizeof k.title); cpy(k.text, jstr(c, "tx"), sizeof k.text); cpy(k.from, jstr(c, "fr"), sizeof k.from);
    cpy(k.id, jstr(c, "id"), sizeof k.id); cpy(k.value, jstr(c, "va"), sizeof k.value); cpy(k.unit, jstr(c, "un"), sizeof k.unit); cpy(k.label, jstr(c, "la"), sizeof k.label);
    const cJSON* ro = cJSON_GetObjectItemCaseSensitive(c, "ro"); const cJSON* r;
    cJSON_ArrayForEach(r, ro) { if (k.nrows >= 5) break; cpy(k.rows[k.nrows][0], cJSON_IsString(cJSON_GetArrayItem(r, 0)) ? cJSON_GetArrayItem(r, 0)->valuestring : "", 33);
      cpy(k.rows[k.nrows][1], cJSON_IsString(cJSON_GetArrayItem(r, 1)) ? cJSON_GetArrayItem(r, 1)->valuestring : "", 33); k.nrows++; }
    const cJSON* op = cJSON_GetObjectItemCaseSensitive(c, "op"); const cJSON* o;
    cJSON_ArrayForEach(o, op) { if (k.nopt >= 3) break; if (cJSON_IsString(o)) cpy(k.opt[k.nopt++], o->valuestring, 21); }
    if (pendingPick >= 0 && !strcmp(k.id, pendingId)) k.pick = pendingPick;   // our tap, not yet on the relay
    if (lastSeenSq >= 0 && k.sq > lastSeenSq && k.alert && k.pick < 0 && alertIdx < 0) alertIdx = n;
    if (k.sq > newest) newest = k.sq;
    n++;
  }
  nCards = n;
  curCard = 0; for (int i = 0; i < n; i++) if (keepId[0] && !strcmp(cards[i].id, keepId)) curCard = i;
  lastSeenSq = newest < 0 ? 0 : newest;
  if (alertIdx >= 0) { curCard = alertIdx; alertOn = true; const Card& k = cards[alertIdx];
    alertUntil = k.ttl > 0 ? millis() + (uint32_t)k.ttl * 1000u : 0; wantTakeover = true; }
  const cJSON* na = cJSON_GetObjectItemCaseSensitive(root, "notes"); const cJSON* nn; int m = 0;
  cJSON_ArrayForEach(nn, na) { if (m >= 5) break; Note& t = notes[m++]; int kd = jint(nn, "k", 0); t.kind = kd < 0 || kd > 4 ? 0 : kd;
    cpy(t.title, jstr(nn, "ti"), sizeof t.title); cpy(t.text, jstr(nn, "tx"), sizeof t.text); t.at = (uint32_t)jint(nn, "at", 0); }
  noteN = m;
  cJSON_Delete(root);
  cardSeq++;
}

bool card_takeover() { bool t = wantTakeover; wantTakeover = false; return t; }
bool card_release() {   // an alert ran its time, or was tapped away
  if (alertOn && alertUntil && (int32_t)(millis() - alertUntil) >= 0) { alertOn = false; alertUntil = 0; cardSeq++; wantRelease = true; }
  bool r = wantRelease; wantRelease = false; return r;
}
bool card_alert() { return alertOn; }
void card_leave() { if (alertOn) { alertOn = false; alertUntil = 0; cardSeq++; } }

// A tap on the card screen (design units). Returns true when used.
bool card_tap(float x, float y) {
  if (!nCards) return false;
  Card& k = cards[curCard < nCards ? curCard : 0];
  if (k.type == 3 && k.pick < 0 && k.nopt) {
    for (int i = 0; i < k.nopt; i++) { Box b = card_opt_box(i, k.nopt);
      if (x >= b.x0 - 4 && x <= b.x1 + 4 && y >= b.y0 - 3 && y <= b.y1 + 3) {
        k.pick = i; pendingPick = i; cpy(pendingId, k.id, sizeof pendingId); cardSeq++; return true; } }
    return true;   // beside the buttons: neither answers nor dismisses
  }
  if (alertOn) { alertOn = false; alertUntil = 0; cardSeq++; wantRelease = true; return true; }
  if (nCards > 1) { curCard = (curCard + 1) % nCards; cardSeq++; return true; }
  return false;
}

bool take_pick(char* id, size_t n, int* pick) {
  if (pendingPick < 0 || !pendingId[0]) return false;
  cpy(id, pendingId, n); *pick = pendingPick; pendingPick = -1; pendingId[0] = 0; return true;
}

}  // namespace heph
