// Turtletone for Cardputer ADV (v2)
// Screen + keyboard + speaker for the Turtletone Android app. The phone does all the heavy work.
#include <M5Cardputer.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <SD.h>
#include <SPI.h>
#include <esp_system.h>
#include <vector>
#include <algorithm>
#include "config.h"
#include <new>


// Forward declarations: PlatformIO auto-generates function prototypes ABOVE these structs,
// so the types must already be known by name.
struct Job;
struct Th;
struct Net;

#define TT_RGB(r, g, b) ((uint16_t)((((r)&0xF8) << 8) | (((g)&0xFC) << 3) | ((b) >> 3)))
static const uint16_t C_BG = TT_RGB(14, 17, 19), C_SURF = TT_RGB(30, 35, 39), C_SURF2 = TT_RGB(44, 51, 56),
                      C_SEL = TT_RGB(22, 66, 62), C_ACC = TT_RGB(20, 184, 166), C_LIME = TT_RGB(155, 229, 100),
                      C_TXT = TT_RGB(236, 239, 241), C_DIM = TT_RGB(140, 150, 156), C_SHELL = TT_RGB(63, 163, 77),
                      C_LINE = TT_RGB(30, 107, 46);
static const int W = 240, H = 135, TOPH = 14, MINIH = 18;
static const lgfx::IFont* const F10 = &fonts::efontJA_10;
static const lgfx::IFont* const F12 = &fonts::efontJA_12;
static const lgfx::IFont* const F14 = &fonts::efontJA_14;
static const lgfx::IFont* const FB = &fonts::FreeSansBold12pt7b;

M5Canvas cv(&M5Cardputer.Display);
SemaphoreHandle_t uiMux, npMux, sdMux;
QueueHandle_t jobQ;

// ============================================================ data (fixed buffers: no heap churn)
struct Item {
  char id[28], t[56], u[36], h[14];
  uint16_t d, ord, col;
  char k;  // s song, a album, r artist, p playlist, e endpoint, H header
  uint8_t th;  // 1 = its cover was already queued for the SD-card cache
};
enum { LAY_ROWS, LAY_HOME, LAY_TILES, LAY_ICONS, LAY_SHELF };
struct Screen {
  char title[32], path[110];
  std::vector<Item> items;
  int sel = 0, top = 0, nextOff = -1, lastHdr = -1;
  bool az = false, spilled = false;  // spilled = items parked on the SD card (RAM freed)
  uint16_t spillN = 0;
  float ax = 0, ar = 0;  // animated scroll position / selection ring position (shelves)
  uint8_t lay = LAY_ROWS, kind = 0;  // kind 1 = search results
  Screen() { title[0] = 0; path[0] = 0; }
};
struct LLine { uint32_t t; char s[92]; };
struct NowPlaying {
  uint32_t rev = 0, d = 0, posMs = 0, syncedAt = 0;
  int qi = -1, n = 0;
  char id[16] = {0}, t[56] = {0}, u[36] = {0}, h[14] = {0};
  bool play = false, shuf = false, audio = false, valid = false;
  uint8_t rep = 0;
  char out = 'c';  // c = Cardputer plays, p = phone plays
};

enum { T_HOME, T_SEARCH, T_LIB, T_PLAYER };
enum { PV_MAIN, PV_LYRICS, PV_QUEUE };
enum { ST_BOOT, ST_PAIR, ST_RUN };
static const int MAXDEPTH = 4;

int appState = ST_BOOT, tab = T_HOME, pview = PV_MAIN;
std::vector<Screen> stk[3];
Screen qscr;
int qcur = -1;
char query[44];
bool searchOpen = false, helpOn = false, screenOff = false, dirty = true;
uint32_t homeAt = 0;
static const uint32_t HOME_REFRESH_MS = 8UL * 60UL * 1000UL;  // Home refreshes itself every 8 minutes
static const size_t HOME_CAP = 120, HOME_RESERVE = 130;       // Home: 120 items at most in RAM (shelves are fetched lazily)
static bool animNow = false;
static float frameDt = 0.03f;
static volatile bool moreBusy = false;
static volatile bool secBusy = false;  // a Home shelf is being fetched
static uint32_t secFail = 0;           // do not retry a failed shelf before this time
int vol = 10, volMax = 15, bright = 120;  // volume steps follow the phone's media volume
static uint32_t volHold = 0, volSendAt = 0, volSaveAt = 0;
static bool volSendPending = false;
static volatile int volIn = -1, volInMax = 0;  // from the phone (state task) -> applied in loop()
static int crashCount = 0;
long lyrOffset = 0;
std::vector<LLine> lyr;
bool lyrSynced = false, lyrLoaded = false;
char lyrFor[16];
int lyrScroll = 0;

bool menuOpen = false;
int menuSel = 0;
Item menuItem;
const char* MENUN[] = {"Play next", "Add to queue", "Start radio", "Cancel"};

char toastMsg[48], serverBase[72], baseBuf[72], tokBuf[48], pairCode[10], pairMsg[48];
char overlayLabel[16];
int overlayVal = 0, overlayMax = 20;
uint32_t toastUntil = 0, overlayUntil = 0, lastDraw = 0, jumpUntil = 0, lastKeyMs = 0;
char jumpCh = 0;
Preferences prefs;
bool sdOk = false;

NowPlaying np;
volatile bool needRepair = false, stateChanged = false;
volatile int busyJobs = 0;
volatile uint8_t audioSt = 0;  // 0 offline, 1 connecting, 2 live

static void cpy(char* d, size_t n, const char* s) {
  if (!s) { d[0] = 0; return; }
  size_t i = 0;
  while (s[i] && i < n - 1) { d[i] = s[i]; i++; }
  if (s[i] && (((uint8_t)s[i]) & 0xC0) == 0x80) {  // cut inside a UTF-8 character: drop it entirely
    while (i > 0 && (((uint8_t)d[i - 1]) & 0xC0) == 0x80) i--;
    if (i > 0) i--;
  }
  d[i] = 0;
}
static void toast(const char* m) { cpy(toastMsg, sizeof(toastMsg), m); toastUntil = millis() + 1800; dirty = true; }
static void overlay(const char* label, int v, int mx) { cpy(overlayLabel, sizeof(overlayLabel), label); overlayVal = v; overlayMax = mx; overlayUntil = millis() + 1200; dirty = true; }
static void fmtTime(uint32_t s, char* o) { snprintf(o, 12, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); }

NowPlaying snap() {
  NowPlaying c;
  xSemaphoreTake(npMux, portMAX_DELAY);
  c = np;
  xSemaphoreGive(npMux);
  return c;
}
// Estimated position. The Cardputer plays ~0.5 s behind the phone, so we show that moment.
uint32_t posMsOf(const NowPlaying& n) {
  uint32_t p = n.posMs;
  if (n.play) p += millis() - n.syncedAt;
  p = p > 500 ? p - 500 : 0;
  if (n.d && p > n.d * 1000UL) p = n.d * 1000UL;
  return p;
}
Screen& cur() { return stk[tab][stk[tab].size() - 1]; }

// ============================================================ jobs (all network work happens off the UI thread)
enum { J_SCREEN, J_MORE, J_CMD, J_THUMB, J_LYRICS, J_QUEUE, J_SEC };
struct Job {
  uint8_t t, tab, mode, lay, kind, sz;  // mode: 0 push, 1 replace root, 2 search results
  int idx;
  char path[420], title[32], key[22];
};
static void postJob(const Job& j) {
  busyJobs++;
  if (xQueueSend(jobQ, &j, 0) != pdTRUE) busyJobs--;
}
static void jobCmd(const char* qs) {
  Job j;
  memset(&j, 0, sizeof(j));
  j.t = J_CMD;
  snprintf(j.path, sizeof(j.path), "/cmd?%s", qs);
  postJob(j);
}
static void jobScreen(int tb, int mode, const char* path, const char* title, int lay, int kind) {
  Job j;
  memset(&j, 0, sizeof(j));
  j.t = J_SCREEN; j.tab = tb; j.mode = mode; j.lay = lay; j.kind = kind;
  cpy(j.path, sizeof(j.path), path);
  cpy(j.title, sizeof(j.title), title);
  postJob(j);
}

// ---- Player "disc" view (V): the cover becomes a round record label that spins while playing.
// The spinning label is a sprite (up to 122x122 = 29 KB) that only exists while the disc view is on.
static int DISC_D = 0;  // label size: as big as RAM allows (122 / 104 / 88 px), so little of the cover is cropped
static const uint16_t DISC_KEY = TT_RGB(7, 3, 5);  // transparent colour of the label sprite
static M5Canvas* discSp = nullptr;
static char discFor[16] = "";   // which cover is rendered into the label
static bool discMode = false;
static float discAngle = 0;
static uint32_t discRetryAt = 0;
static void destroyDisc() {
  if (discSp) { discSp->deleteSprite(); delete discSp; discSp = nullptr; }
  discFor[0] = 0;
}
static void thEvict(bool force);
// Last line of defence: if any allocation fails, drop every cached cover and retry instead of aborting (= resetting).
static void noMemHandler() {
  static uint8_t tries = 0;
  bool freed = false;
  if (tries++ < 4 && uiMux && xSemaphoreTake(uiMux, 0) == pdTRUE) {
    uint32_t before = ESP.getFreeHeap();
    thEvict(true);
    freed = ESP.getFreeHeap() > before;
    xSemaphoreGive(uiMux);
  }
  if (!freed) abort();
}

// ============================================================ thumbnails: SD card first, then the phone
struct Th { char key[22]; uint8_t* d; uint16_t len; uint32_t used, retryAt; bool pending, inuse, sdTried; };
static Th thc[26];
static int sdLoadsLeft = 2;  // covers read from the SD card per frame (each ~3-5 ms), keeps scrolling smooth
static volatile uint32_t pfPause = 0;  // background cover download is paused until this time (phone unreachable)
static uint32_t thBytes = 0;
static const uint32_t TH_BUDGET = 40000;  // RAM for covers. Everything else is one quick read away on the SD card.

static Th* thFind(const char* key) {
  for (auto& t : thc) if (t.inuse && strcmp(t.key, key) == 0) return &t;
  return nullptr;
}
static Th* thAlloc(const char* key) {
  Th* best = nullptr;
  for (auto& t : thc) {
    if (!t.inuse) { best = &t; break; }
    if (!t.pending && (!best || t.used < best->used)) best = &t;
  }
  if (!best) return nullptr;
  if (best->d) { thBytes -= best->len; free(best->d); best->d = nullptr; }
  best->inuse = true; best->len = 0; best->pending = false; best->sdTried = false; best->retryAt = 0; best->used = millis();
  strlcpy(best->key, key, sizeof(best->key));
  return best;
}
// Low-memory cleanup. Only frees thumbnails that were NOT drawn in the last 2.5 s, so the cover on
// screen (drawThumb refreshes `used` every frame) is never thrown away. It comes back from the SD
// cache for the others when needed. (The old version freed everything, which made the cover blink.)
static void thEvict(bool force) {  // force = also drop what is on screen (last resort, it reloads from SD)
  uint32_t now = millis();
  if (force) { destroyDisc(); discRetryAt = now + 8000; }  // the disc label is rebuilt later when memory is back
  for (auto& t : thc) {
    if (!t.inuse || t.pending || (!force && now - t.used < 2500)) continue;
    if (t.d) { thBytes -= t.len; free(t.d); }
    t.d = nullptr; t.len = 0; t.inuse = false;
  }
}
static void requestThumb(Th* t, const char* key) {
  if (uxQueueSpacesAvailable(jobQ) < 5) { t->retryAt = millis() + 250; return; }  // keep slots free for commands
  Job j;
  memset(&j, 0, sizeof(j));
  j.t = J_THUMB;
  strlcpy(j.key, key, sizeof(j.key));
  const char* us = strrchr(key, '_');
  j.sz = us ? atoi(us + 1) : 40;
  t->pending = true;
  postJob(j);
}
// ---- SD cache layout: /tt/t3/<2 hex>/<key>.jpg  (256 small folders, so a folder never holds thousands of files
// and finding one stays fast). Files are written as .tmp and renamed, so a cover file is always complete.
static uint8_t shardMade[32];
static unsigned thShard(const char* key) {
  uint32_t h = 2166136261u;
  for (const char* p = key; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
  return (h ^ (h >> 11)) & 0xFF;
}
static void thPath(const char* key, char* out, size_t n, bool tmp) {
  snprintf(out, n, "/tt/t3/%02x/%s.%s", thShard(key), key, tmp ? "tmp" : "jpg");
}
static void thMakeDir(const char* key) {  // call with sdMux held
  unsigned sh = thShard(key);
  if (shardMade[sh >> 3] & (1 << (sh & 7))) return;
  char d[16];
  snprintf(d, sizeof(d), "/tt/t3/%02x", sh);
  SD.mkdir(d);
  shardMade[sh >> 3] |= 1 << (sh & 7);
}
// free RAM for one more cover: drop the least recently used one that is not on screen
static void thFit(Th* keep, uint32_t len) {
  uint32_t nowMs = millis();
  while (thBytes + len > TH_BUDGET) {
    Th* old = nullptr;
    for (auto& e : thc) if (e.inuse && !e.pending && e.d && &e != keep && nowMs - e.used > 1500 && (!old || e.used < old->used)) old = &e;
    if (!old) break;
    thBytes -= old->len; free(old->d); old->d = nullptr; old->len = 0;
  }
}
// Read a cover from the SD card right now (uiMux held). A cover that is on the card appears in the same frame
// instead of waiting in the job queue behind network downloads.
static bool thLoadSD(Th* t, const char* key) {
  if (!sdOk) return false;
  char p[48];
  thPath(key, p, sizeof(p), false);
  uint8_t* buf = nullptr;
  uint16_t len = 0;
  xSemaphoreTake(sdMux, portMAX_DELAY);
  File f = SD.open(p, FILE_READ);
  if (f) {
    size_t n = f.size();
    bool bad = true;
    if (n > 4 && n < 30000 && ESP.getMaxAllocHeap() > n + 6000) {
      buf = (uint8_t*)malloc(n);
      if (buf && f.read(buf, n) == n && buf[0] == 0xFF && buf[1] == 0xD8 && buf[n - 2] == 0xFF && buf[n - 1] == 0xD9) { len = n; bad = false; }
      else { free(buf); buf = nullptr; }
    } else if (n >= 30000 || n <= 4) bad = true; else bad = false;  // (only low RAM: keep the file)
    f.close();
    if (bad) SD.remove(p);  // truncated / corrupt: gone, it is downloaded again
  }
  xSemaphoreGive(sdMux);
  if (!buf) return false;
  thFit(t, len);
  if (thBytes + len > TH_BUDGET + 16000) {  // everything in RAM is on screen right now: hard limit, try again later
    free(buf);
    t->sdTried = false;
    return false;
  }
  t->d = buf; t->len = len; thBytes += len;
  return true;
}
// One step of a cover's life: RAM -> SD card (instant) -> phone (job). Used for drawing and for prefetching.
static Th* thTouch(const char* h, int sz) {
  if (!h[0]) return nullptr;
  char key[22];
  snprintf(key, sizeof(key), "%s_%d", h, sz);
  Th* t = thFind(key);
  if (!t) t = thAlloc(key);
  if (!t) return nullptr;
  if (!t->d && !t->pending) {
    if (!t->sdTried) {
      if (!sdOk) t->sdTried = true;
      else if (sdLoadsLeft > 0) { sdLoadsLeft--; t->sdTried = true; thLoadSD(t, key); }
    }
    if (!t->d && t->sdTried && millis() > t->retryAt) requestThumb(t, key);
  }
  return t;
}
static void prefetchThumb(const char* h, int sz) { thTouch(h, sz); }  // no drawing: just have it ready
static bool drawThumb(const char* h, int sz, int x, int y) {
  if (!h[0]) { cv.fillRoundRect(x, y, sz, sz, 3, C_SURF); return false; }
  Th* t = thTouch(h, sz);
  if (t && t->d && t->len) {
    t->used = millis();
    if (cv.drawJpg(t->d, t->len, x, y, sz, sz)) return true;
    // a corrupt picture: drop it from RAM and from the SD cache, it is downloaded fresh next time
    thBytes -= t->len; free(t->d); t->d = nullptr; t->len = 0; t->retryAt = millis() + 4000;
    char sp[48];
    thPath(t->key, sp, sizeof(sp), false);
    xSemaphoreTake(sdMux, portMAX_DELAY);
    if (sdOk) SD.remove(sp);
    xSemaphoreGive(sdMux);
  }
  cv.fillRoundRect(x, y, sz, sz, 3, C_SURF);
  return false;
}

// ============================================================ network helpers (worker / setup only)
static bool beginReq(HTTPClient& http, const char* path, uint32_t connTo, uint32_t to) {
  char url[500];
  snprintf(url, sizeof(url), "%s%s", baseBuf, path);
  http.setConnectTimeout(connTo);
  http.setTimeout(to);
  if (!http.begin(url)) return false;
  http.addHeader("X-TT-Token", tokBuf);
  return true;
}
static int getJson(const char* path, JsonDocument& doc, uint32_t to) {
  HTTPClient http;
  if (!beginReq(http, path, 5000, to)) return 0;
  int code = http.GET();
  if (code == 200 && deserializeJson(doc, http.getStream())) code = -1;
  http.end();
  return code;
}


// Names are shown in plain English letters only: accents are folded (é -> e), typographic punctuation is
// converted, everything else (Bengali, Hindi, Arabic, CJK, emoji...) is removed. Big unicode glyphs were what made scrolling lag.
static void cleanText(char* s) {
  static const char L1[] = "AAAAAAACEEEEIIIIDNOOOOO*OUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";  // U+00C0..U+00FF
  char* o = s;
  const uint8_t* p = (const uint8_t*)s;
  while (*p) {
    uint8_t c = *p;
    if (c < 0x80) { *o++ = (c < 32) ? ' ' : (char)c; p++; continue; }
    uint32_t cp; int n;
    if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 1; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 2; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 3; }
    else { p++; continue; }
    p++;
    for (int i = 0; i < n && (*p & 0xC0) == 0x80; i++) cp = (cp << 6) | (*p++ & 0x3F);
    if (cp >= 0xC0 && cp <= 0xFF) { if (cp != 0xD7 && cp != 0xF7) *o++ = L1[cp - 0xC0]; }
    else if (cp == 0x2018 || cp == 0x2019 || cp == 0x2032) *o++ = '\'';
    else if (cp == 0x201C || cp == 0x201D) *o++ = '"';
    else if (cp == 0x2013 || cp == 0x2014) *o++ = '-';
    else if (cp == 0x2026) { *o++ = '.'; *o++ = '.'; *o++ = '.'; }
    else if (cp == 0xA0 || cp == 0x3000) *o++ = ' ';
    // anything else is dropped
  }
  *o = 0;
  // tidy: collapse runs of spaces, trim both ends, drop empty brackets left behind
  char* w = s;
  bool sp = true;
  for (char* r = s; *r; r++) {
    if (*r == ' ') { if (!sp) { *w++ = ' '; sp = true; } }
    else { *w++ = *r; sp = false; }
  }
  if (w > s && w[-1] == ' ') w--;
  *w = 0;
  for (char* q = s; q[0] && q[1]; ) {  // "()" "[]" "{}" "||" left over after removing a translation
    if ((q[0] == '(' && q[1] == ')') || (q[0] == '[' && q[1] == ']') || (q[0] == '{' && q[1] == '}')) memmove(q, q + 2, strlen(q + 2) + 1);
    else q++;
  }
  w = s; sp = true;
  for (char* r = s; *r; r++) { if (*r == ' ') { if (!sp) { *w++ = ' '; sp = true; } } else { *w++ = *r; sp = false; } }
  if (w > s && w[-1] == ' ') w--;
  *w = 0;
}

// ---- stream a JSON list without building the whole document in RAM
struct ListMeta { char title[32]; char err[40]; int n; int cur; int p; int s; bool none; };
typedef void (*ElemCb)(JsonVariantConst, void*);
static int sget(Stream& s, uint32_t dl) {
  while (!s.available()) { if (!s.connected() || millis() > dl) return -1; delay(1); }
  return s.read();
}
static int speek(Stream& s, uint32_t dl) {
  while (!s.available()) { if (!s.connected() || millis() > dl) return -1; delay(1); }
  return s.peek();
}
static bool skipWs(Stream& s, uint32_t dl) {
  for (;;) {
    int c = speek(s, dl);
    if (c < 0) return false;
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') s.read(); else return true;
  }
}
static bool readStr(Stream& s, char* out, size_t n, uint32_t dl) {  // at the opening quote
  if (sget(s, dl) != '"') return false;
  size_t i = 0;
  for (;;) {
    int c = sget(s, dl);
    if (c < 0) return false;
    if (c == '"') break;
    if (c == '\\') {
      int e = sget(s, dl);
      if (e < 0) return false;
      if (e == 'u') { for (int k = 0; k < 4; k++) if (sget(s, dl) < 0) return false; c = '?'; }
      else c = (e == 'n' || e == 't' || e == 'r') ? ' ' : e;
    }
    if (out && i + 1 < n) out[i++] = (char)c;
  }
  if (out && n) out[i] = 0;
  return true;
}
static bool skipNested(Stream& s, uint32_t dl) {
  int depth = 0;
  for (;;) {
    int c = speek(s, dl);
    if (c < 0) return false;
    if (c == '"') { if (!readStr(s, nullptr, 0, dl)) return false; continue; }
    s.read();
    if (c == '[' || c == '{') depth++;
    else if (c == ']' || c == '}') { if (--depth <= 0) return true; }
  }
}
// Top-level object: scalars go to ListMeta, every element of the array called arrKey goes to cb (one at a time).
// Returns the number of elements, or -1 on a broken / timed-out response.
static int streamTop(Stream& st, uint32_t dl, const char* arrKey, ElemCb cb, void* ctx, ListMeta& m, JsonDocument& e) {
  int rc = 0;
  if (!skipWs(st, dl) || sget(st, dl) != '{') return -1;
  for (;;) {
    if (!skipWs(st, dl)) return -1;
    int c = speek(st, dl);
    if (c == '}') { st.read(); break; }
    if (c == ',') { st.read(); continue; }
    if (c != '"') return -1;
    char key[12];
    if (!readStr(st, key, sizeof(key), dl)) return -1;
    if (!skipWs(st, dl) || sget(st, dl) != ':' || !skipWs(st, dl)) return -1;
    c = speek(st, dl);
    if (c == '[' && arrKey && strcmp(key, arrKey) == 0) {
      st.read();
      for (;;) {
        if (!skipWs(st, dl)) return -1;
        c = speek(st, dl);
        if (c == ']') { st.read(); break; }
        if (c == ',') { st.read(); continue; }
        if (c < 0) return -1;
        e.clear();
        if (deserializeJson(e, st)) return -1;
        cb(e.as<JsonVariantConst>(), ctx);
        rc++;
      }
    } else if (c == '"') {
      char buf[40];
      if (!readStr(st, buf, sizeof(buf), dl)) return -1;
      if (!strcmp(key, "title")) cpy(m.title, sizeof(m.title), buf);
      else if (!strcmp(key, "err")) cpy(m.err, sizeof(m.err), buf[0] ? buf : "error");
    } else if (c == '[' || c == '{') {
      if (!skipNested(st, dl)) return -1;
    } else {
      char t[16];
      int i = 0;
      for (;;) {
        c = speek(st, dl);
        if (c < 0 || c == ',' || c == '}' || c == ' ' || c == '\n' || c == '\r' || c == '\t') break;
        st.read();
        if (i < 15) t[i++] = (char)c;
      }
      t[i] = 0;
      if (!strcmp(key, "n")) m.n = atoi(t);
      else if (!strcmp(key, "cur")) m.cur = atoi(t);
      else if (!strcmp(key, "p")) m.p = atoi(t);
      else if (!strcmp(key, "s")) m.s = atoi(t);
      else if (!strcmp(key, "none")) m.none = true;
    }
  }
  return rc;
}

// GET a list and hand its items to cb one at a time (peak RAM = one item, not the whole document).
static int getStreamed(const char* path, uint32_t to, const char* arrKey, ElemCb cb, void* ctx, ListMeta& m) {
  memset(&m, 0, sizeof(m));
  m.n = -1; m.cur = -1;
  HTTPClient http;
  if (!beginReq(http, path, 5000, to)) return 0;
  int code = http.GET();
  if (code == 200) {
    JsonDocument e;
    if (streamTop(http.getStream(), millis() + to, arrKey, cb, ctx, m, e) < 0) code = -1;
  }
  http.end();
  return code;
}
struct ItemCtx { std::vector<Item>* out; size_t cap; };
static void itemCb(JsonVariantConst v, void* c) {
  ItemCtx* x = (ItemCtx*)c;
  if (x->out->size() >= x->cap) return;
  JsonObjectConst o = v.as<JsonObjectConst>();
  if (o.isNull()) return;
  Item it;
  memset(&it, 0, sizeof(it));
  cpy(it.id, sizeof(it.id), o["i"] | "");
  const char* k = o["k"] | "s";
  it.k = k[0];
  cpy(it.t, sizeof(it.t), o["t"] | "");
  cpy(it.u, sizeof(it.u), o["u"] | "");
  cpy(it.h, sizeof(it.h), o["h"] | "");
  cleanText(it.t);
  cleanText(it.u);
  if (!it.t[0]) cpy(it.t, sizeof(it.t), "-");  // a title that was only non-English letters
  it.d = o["d"] | 0;
  uint32_t c2 = o["c"] | 0;
  it.col = c2 ? TT_RGB((c2 >> 16) & 255, (c2 >> 8) & 255, c2 & 255) : 0;
  it.ord = o["x"].is<int>() ? (uint16_t)(int)o["x"] : (uint16_t)x->out->size();
  x->out->push_back(it);
}
struct LyrCtx { std::vector<LLine>* out; };
static void lyrCb(JsonVariantConst v, void* c) {
  LyrCtx* x = (LyrCtx*)c;
  if (x->out->size() >= 160) return;
  JsonArrayConst a = v.as<JsonArrayConst>();
  if (a.isNull()) return;
  LLine l;
  memset(&l, 0, sizeof(l));
  l.t = a[0] | 0;
  cpy(l.s, sizeof(l.s), a[1] | "");
  cleanText(l.s);
  x->out->push_back(l);
}

// Screens that are not on top of a tab's stack are parked on the SD card (RAM freed) and read back on "back".
static bool memOk(uint32_t total, uint32_t contig);
static void spillScreen(Screen& s, int tb, int depth) {  // call with uiMux held
  if (!sdOk || s.spilled || s.items.size() < 12 || !s.path[0]) return;  // path needed to be able to reload
  char p[32], tp[36];
  snprintf(p, sizeof(p), "/tt/sc/%d_%d.bin", tb, depth);
  snprintf(tp, sizeof(tp), "%s.tmp", p);
  size_t bytes = s.items.size() * sizeof(Item);
  bool ok = false;
  xSemaphoreTake(sdMux, portMAX_DELAY);
  File f = SD.open(tp, FILE_WRITE);
  if (f) { ok = f.write((const uint8_t*)s.items.data(), bytes) == bytes; f.close(); }
  if (ok) { SD.remove(p); ok = SD.rename(tp, p); }  // written fully first, then swapped in: never a half file
  if (!ok) SD.remove(tp);
  xSemaphoreGive(sdMux);
  if (ok) { s.spillN = s.items.size(); std::vector<Item>().swap(s.items); s.spilled = true; }
}
static bool unspillScreen(Screen& s, int tb, int depth) {  // call with uiMux held
  if (!s.spilled) return true;
  char p[32];
  snprintf(p, sizeof(p), "/tt/sc/%d_%d.bin", tb, depth);
  size_t n = s.spillN, bytes = n * sizeof(Item);
  size_t rsv = strcmp(s.path, "/home") == 0 ? std::max<size_t>(n, HOME_RESERVE) : n;  // Home needs room for later shelves
  s.spilled = false;
  std::vector<Item>().swap(s.items);
  // RAM first. A failed allocation here used to reset the device when you came back from a search.
  if (!memOk(rsv * sizeof(Item) + 3000, rsv * sizeof(Item) + 300)) thEvict(true);
  if (!memOk(rsv * sizeof(Item) + 3000, rsv * sizeof(Item) + 300)) return false;  // caller reloads from the phone
  bool ok = false;
  xSemaphoreTake(sdMux, portMAX_DELAY);
  File f = SD.open(p, FILE_READ);
  if (f) {
    if (f.size() == bytes) {
      s.items.reserve(rsv);
      s.items.resize(n);
      ok = f.read((uint8_t*)s.items.data(), bytes) == bytes;
    }
    f.close();
  }
  xSemaphoreGive(sdMux);
  if (!ok) std::vector<Item>().swap(s.items);
  return ok;
}
// Before a download/parse: make sure there is RAM (drop covers that are not on screen first, then everything).
// total = free heap needed, contig = biggest single block needed. Nothing here blocks or crashes: it just says yes / no.
static bool memOk(uint32_t total, uint32_t contig) { return ESP.getFreeHeap() >= total && ESP.getMaxAllocHeap() >= contig; }
static bool memGuard(uint32_t total, uint32_t contig, bool quiet) {
  if (memOk(total, contig)) return true;
  xSemaphoreTake(uiMux, portMAX_DELAY);
  thEvict(false);
  bool still = !memOk(total, contig);
  if (still && !quiet) thEvict(true);  // background work (quiet) never blanks the covers on screen; it just waits
  xSemaphoreGive(uiMux);
  if (memOk(total, contig)) return true;
  if (!quiet) toast("Memory is full, press H");
  return false;
}
static void parseItems(JsonDocument& doc, std::vector<Item>& out, size_t cap) {
  size_t cnt = doc["items"].as<JsonArray>().size();
  out.reserve(std::min(cap, out.size() + cnt));  // exact size: no doubling, less fragmentation
  for (JsonObject o : doc["items"].as<JsonArray>()) {
    if (out.size() >= cap) break;
    Item it;
    memset(&it, 0, sizeof(it));
    cpy(it.id, sizeof(it.id), o["i"] | "");
    const char* k = o["k"] | "s";
    it.k = k[0];
    cpy(it.t, sizeof(it.t), o["t"] | "");
    cpy(it.u, sizeof(it.u), o["u"] | "");
    cpy(it.h, sizeof(it.h), o["h"] | "");
    it.d = o["d"] | 0;
    uint32_t c = o["c"] | 0;
    it.col = c ? TT_RGB((c >> 16) & 255, (c >> 8) & 255, c & 255) : 0;
    it.ord = out.size();
    out.push_back(it);
  }
}
static int firstSelectable(const Screen& s) {
  for (size_t i = 0; i < s.items.size(); i++) if (s.items[i].k != 'H') return i;
  return 0;
}

static void runScreenJob(const Job& j) {
  bool quiet = j.mode == 4;  // background refresh of Home: never bother the user
  bool isHome = strcmp(j.path, "/home") == 0;
  size_t cap = isHome ? HOME_CAP : 90;
  size_t rsv = isHome ? HOME_RESERVE : cap;
  if (!memGuard(rsv * sizeof(Item) + 7000, rsv * sizeof(Item) + 600, quiet)) return;
  Screen ns;
  ns.items.reserve(rsv);  // Home: shelves are inserted later, so reserve once and never let the list move in RAM
  ItemCtx ic{&ns.items, cap};
  ListMeta m;
  int code = getStreamed(j.path, 25000, "items", itemCb, &ic, m);
  if (code == 401) { needRepair = true; return; }
  if (code != 200 || m.err[0]) {
    if (quiet) return;
    toast(code == 0 ? "Phone not reachable" : m.err[0] ? m.err : "Could not load");
    return;
  }
  cpy(ns.title, sizeof(ns.title), j.title[0] ? j.title : m.title);
  cpy(ns.path, sizeof(ns.path), j.path);
  ns.lay = j.lay;
  ns.kind = j.kind;
  if (!isHome && ns.items.size() < rsv / 2 && ESP.getMaxAllocHeap() > ns.items.size() * sizeof(Item) + 2048) ns.items.shrink_to_fit();
  ns.nextOff = m.n;
  ns.sel = firstSelectable(ns);
  // phone still building the rest of Home (p=1): look again in ~12 s, otherwise in HOME_REFRESH_MS
  if (isHome) homeAt = m.p ? millis() - HOME_REFRESH_MS + 12000 : millis();
  xSemaphoreTake(uiMux, portMAX_DELAY);
  std::vector<Screen>& v = stk[j.tab];
  if (j.mode == 4) {  // silent refresh: stay on the same shelf (matched by its title) and the same cover column
    if (!v.empty() && !v[0].spilled && !ns.items.empty()) {
      Screen& o = v[0];
      int osel = o.sel, oh = -1;
      if (osel >= 0 && osel < (int)o.items.size()) { oh = osel; while (oh >= 0 && o.items[oh].k != 'H') oh--; }
      int off = oh >= 0 ? osel - oh - 1 : 0;
      if (off < 0) off = 0;
      if (oh >= 0)
        for (int i = 0; i < (int)ns.items.size(); i++)
          if (ns.items[i].k == 'H' && strcmp(ns.items[i].t, o.items[oh].t) == 0) {
            int c = 0;
            for (int q = i + 1; q < (int)ns.items.size() && ns.items[q].k != 'H'; q++) c++;
            ns.sel = c > 0 ? i + 1 + std::min(off, c - 1) : i;
            break;
          }
      v[0] = std::move(ns);
    }
  }
  else if (j.mode == 1) { v[0] = std::move(ns); }
  else if (j.mode == 2 && v.size() > 1 && v.back().kind == 1) { v.back() = std::move(ns); }
  else if (j.mode == 3 && !v.empty()) { v.back() = std::move(ns); }  // reload the top screen
  else if (v.size() < (size_t)MAXDEPTH) { spillScreen(v.back(), j.tab, (int)v.size() - 1); v.push_back(std::move(ns)); }
  dirty = true;
  xSemaphoreGive(uiMux);
}
static void runMoreJob(const Job& j) {
  if (!memGuard(40 * sizeof(Item) + 7000, 40 * sizeof(Item) + 600, true)) { moreBusy = false; return; }
  std::vector<Item> more;
  more.reserve(40);
  ItemCtx ic{&more, 40};
  ListMeta m;
  if (getStreamed(j.path, 25000, "items", itemCb, &ic, m) != 200 || m.err[0]) { moreBusy = false; return; }
  xSemaphoreTake(uiMux, portMAX_DELAY);
  std::vector<Screen>& v = stk[j.tab];
  if ((int)v.size() == j.idx + 1 && !v.back().spilled) {
    Screen& s = v.back();
    s.items.reserve(std::min<size_t>(90, s.items.size() + more.size()));
    for (auto& it : more) if (s.items.size() < 90) { it.ord = s.items.size(); s.items.push_back(it); }
    s.nextOff = m.n;
  }
  moreBusy = false;
  dirty = true;
  xSemaphoreGive(uiMux);
}
// One Home shelf, fetched when the user gets near it. Inserted right under its header.
static void runSecJob(const Job& j) {
  if (!memGuard(30 * sizeof(Item) + 7000, 30 * sizeof(Item) + 600, true)) { secFail = millis() + 3000; secBusy = false; return; }
  std::vector<Item> items;
  items.reserve(30);
  ItemCtx ic{&items, 30};
  ListMeta m;
  int code = getStreamed(j.path, 20000, "items", itemCb, &ic, m);
  if (code != 200 || m.err[0]) {
    if (code == 200) homeAt = millis() - HOME_REFRESH_MS + 1500;  // the phone has rebuilt Home meanwhile: refresh soon
    secFail = millis() + 4000;
    secBusy = false;
    return;
  }
  xSemaphoreTake(uiMux, portMAX_DELAY);
  std::vector<Screen>& v = stk[T_HOME];
  if (!v.empty() && !v[0].spilled && !items.empty()) {
    Screen& s = v[0];
    int h = -1;
    for (int i = 0; i < (int)s.items.size(); i++)
      if (s.items[i].k == 'H' && strcmp(s.items[i].id, j.key) == 0) { h = i; break; }
    if (h >= 0) {
      int have = 0;
      for (int i = h + 1; i < (int)s.items.size() && s.items[i].k != 'H'; i++) have++;
      int n = items.size();
      if (have == 0 && s.items.size() + n <= s.items.capacity()) {  // never reallocate the big list
        s.items.insert(s.items.begin() + h + 1, items.begin(), items.end());
        if (s.sel > h) s.sel += n; else if (s.sel == h) s.sel = h + 1;
        if (s.lastHdr > h) s.lastHdr += n;
      } else if (have == 0) secFail = millis() + 1500;  // no room yet: the trimmer frees a far shelf first
    }
  }
  secBusy = false;
  dirty = true;
  xSemaphoreGive(uiMux);
}
static void runThumbJob(const Job& j) {
  bool pre = j.mode == 1;  // background download into the SD cache only (nothing is kept in RAM)
  uint8_t* buf = nullptr;
  uint16_t len = 0;
  char sp[48];
  thPath(j.key, sp, sizeof(sp), false);
  if (sdOk) {
    xSemaphoreTake(sdMux, portMAX_DELAY);
    bool have = SD.exists(sp);
    if (have && !pre) {  // (the UI normally reads the SD card itself; this is the rare race)
      File f = SD.open(sp, FILE_READ);
      if (f) {
        size_t n = f.size();
        if (n > 4 && n < 30000) {
          buf = (uint8_t*)malloc(n);
          if (buf && f.read(buf, n) == n && buf[0] == 0xFF && buf[1] == 0xD8 && buf[n - 2] == 0xFF && buf[n - 1] == 0xD9) len = n;
          else { free(buf); buf = nullptr; }
        }
        f.close();
        if (!buf) SD.remove(sp);
      }
    }
    xSemaphoreGive(sdMux);
    if (have && pre) return;
  }
  bool netFail = false;
  if (!buf) {
    char key2[22];
    strlcpy(key2, j.key, sizeof(key2));
    char* us = strrchr(key2, '_');
    if (us) {
      *us = 0;
      char path[80];
      snprintf(path, sizeof(path), "/thumb?h=%s&s=%d", key2, j.sz);
      HTTPClient http;
      if (beginReq(http, path, 4000, 6000)) {
        if (http.GET() == 200) {
          int n = http.getSize();
          if (n > 0 && n < 30000 && ESP.getMaxAllocHeap() > (uint32_t)n + 6000) {
            buf = (uint8_t*)malloc(n);
            if (buf) {
              WiFiClient* st = http.getStreamPtr();
              size_t got = 0;
              uint32_t t0 = millis();
              while (http.connected() && got < (size_t)n && millis() - t0 < 5000) {
                int a = st->available();
                if (a > 0) got += st->readBytes(buf + got, min((size_t)a, (size_t)n - got));
                else vTaskDelay(2);
              }
              if (got == (size_t)n && buf[0] == 0xFF && buf[1] == 0xD8) {
                len = n;
                if (sdOk) {  // cache it on the SD card (temp file, then rename)
                  xSemaphoreTake(sdMux, portMAX_DELAY);
                  thMakeDir(j.key);
                  char tp[48];
                  thPath(j.key, tp, sizeof(tp), true);
                  File f = SD.open(tp, FILE_WRITE);
                  if (f) {
                    bool ok = f.write(buf, n) == (size_t)n;
                    f.close();
                    if (ok) { SD.remove(sp); SD.rename(tp, sp); } else SD.remove(tp);
                  }
                  xSemaphoreGive(sdMux);
                }
              } else { free(buf); buf = nullptr; }
            }
          }
        } else netFail = true;
        http.end();
      } else netFail = true;
    }
  }
  if (pre) {  // prefetch: the file is on the card now, RAM is not touched
    if (buf) free(buf);
    if (netFail) pfPause = millis() + 30000;  // phone not answering: stop background downloads for a while
    return;
  }
  xSemaphoreTake(uiMux, portMAX_DELAY);
  Th* t = thFind(j.key);
  if (t) {
    t->pending = false;
    if (buf) {
      thFit(t, len);
      if (thBytes + len > TH_BUDGET + 16000) { t->sdTried = false; t->retryAt = millis() + 300; }  // RAM full of on-screen covers: it is on the SD card, load it a bit later
      else { t->d = buf; t->len = len; thBytes += len; buf = nullptr; }
    } else t->retryAt = millis() + 3000;
  }
  dirty = true;
  xSemaphoreGive(uiMux);
  if (buf) free(buf);
}
static void runLyricsJob(const Job& j) {
  std::vector<LLine> tmp;
  bool synced = false;
  if (memGuard(160 * sizeof(LLine) + 6000, 160 * sizeof(LLine) + 600, false)) {
    tmp.reserve(160);
    LyrCtx lc{&tmp};
    ListMeta m;
    int code = getStreamed(j.path, 25000, "l", lyrCb, &lc, m);
    if (code == 200 && !m.none && !m.err[0]) synced = m.s == 1;
    else tmp.clear();
  }
  xSemaphoreTake(uiMux, portMAX_DELAY);
  lyr.swap(tmp);
  lyrSynced = synced;
  lyrLoaded = true;
  dirty = true;
  xSemaphoreGive(uiMux);
}
static void runQueueJob() {
  std::vector<Item> items;
  int cur = -1;
  if (memGuard(100 * sizeof(Item) + 7000, 100 * sizeof(Item) + 600, false)) {
    items.reserve(100);
    ItemCtx ic{&items, 100};
    ListMeta m;
    if (getStreamed("/queue", 10000, "items", itemCb, &ic, m) == 200 && !m.err[0]) cur = m.cur;
    else items.clear();
  }
  xSemaphoreTake(uiMux, portMAX_DELAY);
  qscr.items.swap(items);
  qcur = -1;
  for (size_t i = 0; i < qscr.items.size(); i++) if ((int)qscr.items[i].ord == cur) qcur = i;
  qscr.sel = qcur >= 0 ? qcur : 0;
  qscr.top = 0;
  dirty = true;
  xSemaphoreGive(uiMux);
}
static void workerTask(void*) {
  Job j;
  for (;;) {
    if (xQueueReceive(jobQ, &j, portMAX_DELAY) != pdTRUE) continue;
    switch (j.t) {
      case J_SCREEN: runScreenJob(j); break;
      case J_MORE: runMoreJob(j); break;
      case J_CMD: {
        HTTPClient http;
        if (beginReq(http, j.path, 3000, 6000)) {
          int c = http.GET();
          if (c == 401) needRepair = true;
          else if (c != 200) toast("Phone not reachable");
          http.end();
        }
        break;
      }
      case J_THUMB: runThumbJob(j); break;
      case J_LYRICS: runLyricsJob(j); break;
      case J_QUEUE: runQueueJob(); break;
      case J_SEC: runSecJob(j); break;
    }
    if (busyJobs > 0) busyJobs--;
  }
}

// ============================================================ audio + live state (core 0)
#define ABUF 6144  // int16 samples per buffer (stereo interleaved): 3 x 12 KB, was 3 x 16 KB
static int16_t abuf[3][ABUF];

static void queueBuf(int idx, size_t samples) {
  uint32_t t0 = millis();
  while (M5Cardputer.Speaker.isPlaying(0) == 2 && millis() - t0 < 400) vTaskDelay(2);
  M5Cardputer.Speaker.playRaw(abuf[idx], samples, PCM_RATE, true, 1, 0, false);
}
// One continuous PCM stream from the app: it carries whatever the app is playing.
static void audioTask(void*) {
  HTTPClient http;
  WiFiClient* s = nullptr;
  bool open = false, starting = false, stopped = false;
  size_t fillB = 0;
  int bi = 0;
  uint32_t retryAt = 0;
  for (;;) {
    if (!open) {
      if (appState != ST_RUN || tokBuf[0] == 0 || WiFi.status() != WL_CONNECTED || millis() < retryAt) { vTaskDelay(150); continue; }
      char url[130];
      snprintf(url, sizeof(url), "%s/audio?r=%d", baseBuf, PCM_RATE);
      audioSt = 1;
      if (http.begin(url)) {
        http.addHeader("X-TT-Token", tokBuf);
        http.setConnectTimeout(6000);
        http.setTimeout(30000);
        if (http.GET() == 200) { s = http.getStreamPtr(); open = true; starting = true; fillB = 0; bi = 0; audioSt = 2; }
        else { http.end(); retryAt = millis() + 2500; audioSt = 0; }
      } else { retryAt = millis() + 2500; audioSt = 0; }
      continue;
    }
    int avail = s->available();
    char outNow = np.out;
    if (outNow == 'p') {  // phone is the output: drop anything that arrives, silence the speaker
      if (!stopped) { M5Cardputer.Speaker.stop(0); stopped = true; fillB = 0; starting = true; bi = 0; }
      while (avail > 0) { uint8_t tmp[256]; s->readBytes(tmp, min(avail, 256)); avail = s->available(); }
      if (!s->connected()) { http.end(); open = false; audioSt = 0; retryAt = millis() + 1000; }
      vTaskDelay(20);
      continue;
    }
    stopped = false;
    if (avail > 0) {
      size_t room = ABUF * 2 - fillB;
      size_t n = (size_t)avail < room ? (size_t)avail : room;
      int got = s->readBytes(((uint8_t*)abuf[bi]) + fillB, n);
      if (got > 0) fillB += got;
      if (fillB >= (size_t)ABUF * 2) {
        fillB = 0;
        if (starting && bi == 0) bi = 1;  // hold buffer 0 until buffer 1 is ready (pre-buffer)
        else {
          if (starting) { queueBuf(0, ABUF); starting = false; }
          queueBuf(bi, ABUF);
          bi = (bi + 1) % 3;
        }
      }
    } else if (!s->connected()) {
      http.end(); open = false; audioSt = 0; retryAt = millis() + 1000;
    }
    vTaskDelay(1);
  }
}
// Long-poll: the app answers the moment anything changes, so both stay in sync.
static void stateTask(void*) {
  for (;;) {
    if (appState != ST_RUN || tokBuf[0] == 0 || WiFi.status() != WL_CONNECTED) { vTaskDelay(300); continue; }
    uint32_t rev;
    xSemaphoreTake(npMux, portMAX_DELAY);
    rev = np.rev;
    xSemaphoreGive(npMux);
    char path[40];
    snprintf(path, sizeof(path), "/state?rev=%u", (unsigned)rev);
    HTTPClient http;
    if (!beginReq(http, path, 4000, 15000)) { vTaskDelay(1500); continue; }
    int code = http.GET();
    if (code == 200) {
      JsonDocument doc;
      if (!deserializeJson(doc, http.getStream())) {
        xSemaphoreTake(npMux, portMAX_DELAY);
        np.rev = doc["rev"] | 0;
        np.qi = doc["qi"] | -1;
        np.n = doc["n"] | 0;
        cpy(np.id, sizeof(np.id), doc["id"] | "");
        cpy(np.t, sizeof(np.t), doc["t"] | "");
        cpy(np.u, sizeof(np.u), doc["u"] | "");
        cleanText(np.t);
        cleanText(np.u);
        if (!np.t[0] && np.id[0]) cpy(np.t, sizeof(np.t), "-");
        cpy(np.h, sizeof(np.h), doc["h"] | "");
        np.d = doc["d"] | 0;
        np.posMs = doc["pos"] | 0;
        np.play = doc["play"] | false;
        np.shuf = doc["shuf"] | false;
        np.rep = doc["rep"] | 0;
        np.audio = doc["audio"] | false;
        np.out = ((const char*)(doc["out"] | "c"))[0];
        int vm = doc["vm"] | 0, vl = doc["vl"] | -1;
        if (vm > 0) volInMax = vm;
        if (vl >= 0) volIn = vl;
        np.syncedAt = millis();
        np.valid = true;
        xSemaphoreGive(npMux);
        stateChanged = true;
      }
    } else if (code == 401) { needRepair = true; vTaskDelay(1000); }
    else vTaskDelay(1500);
    http.end();
  }
}

// ============================================================ drawing helpers
static void text(const char* s, int x, int y, const lgfx::IFont* f, uint16_t col, textdatum_t d) {
  cv.setFont(f);
  cv.setTextColor(col);
  cv.setTextDatum(d);
  cv.drawString(s, x, y);
}
static const void* fitFont = nullptr;  // set by txtFit so the cache knows which font the width was measured with
struct FitEntry { uint32_t h; char out[84]; };
static FitEntry fitCache[40];
static uint8_t fitNext = 0;
static int byteOff(const char* s, int k) {  // byte offset of the k-th UTF-8 character
  int i = 0;
  while (k > 0 && s[i]) { i++; while (((uint8_t)s[i] & 0xC0) == 0x80) i++; k--; }
  return i;
}
static void fitTo(const char* s, int maxw, char* out, size_t n) {
  uint32_t h = 2166136261u;
  for (const char* q = s; *q; q++) { h ^= (uint8_t)*q; h *= 16777619u; }
  h ^= (uint32_t)maxw * 2654435761u;
  h ^= (uint32_t)(uintptr_t)fitFont;
  if (!h) h = 1;
  for (auto& e : fitCache)
    if (e.h == h) { cpy(out, n, e.out); return; }  // same text, width and font as before: no measuring at all
  char src[90];
  cpy(src, sizeof(src), s);
  char res[90];
  if (cv.textWidth(src) <= maxw) cpy(res, sizeof(res), src);
  else {  // binary search for the longest prefix that still fits with ".."
    int chars = 0;
    for (int i = 0; src[i];) { i++; while (((uint8_t)src[i] & 0xC0) == 0x80) i++; chars++; }
    int lo = 0, hi = chars - 1;
    while (lo < hi) {
      int mid = (lo + hi + 1) / 2, bo = byteOff(src, mid);
      char tmp[90];
      if (bo > (int)sizeof(tmp) - 4) { hi = mid - 1; continue; }
      memcpy(tmp, src, bo);
      tmp[bo] = '.'; tmp[bo + 1] = '.'; tmp[bo + 2] = 0;
      if (cv.textWidth(tmp) <= maxw) lo = mid; else hi = mid - 1;
    }
    int bo = byteOff(src, lo);
    if (bo > (int)sizeof(res) - 4) bo = sizeof(res) - 4;
    memcpy(res, src, bo);
    res[bo] = '.'; res[bo + 1] = '.'; res[bo + 2] = 0;
  }
  FitEntry& e = fitCache[fitNext++ % 40];
  e.h = h;
  cpy(e.out, sizeof(e.out), res);
  cpy(out, n, res);
}
static void txtFit(const char* s, int x, int y, int maxw, const lgfx::IFont* f, uint16_t col, textdatum_t d) {
  cv.setFont(f);
  fitFont = f;
  char b[90];
  fitTo(s, maxw, b, sizeof(b));
  text(b, x, y, f, col, d);
}
static void wrapText(const char* s, int x, int y, int w, int lines, int lineH, const lgfx::IFont* f, uint16_t col) {
  cv.setFont(f);
  fitFont = f;
  const char* p = s;
  for (int l = 0; l < lines && *p; l++) {
    char buf[64];
    int good = 0, i = 0;
    while (p[i]) {
      int j = i + 1;
      while (p[j] && (((uint8_t)p[j]) & 0xC0) == 0x80) j++;
      if (j >= (int)sizeof(buf) - 3) break;
      memcpy(buf, p, j);
      buf[j] = 0;
      if (cv.textWidth(buf) > w) break;
      good = j;
      i = j;
    }
    if (good == 0) good = 1;
    memcpy(buf, p, good);
    buf[good] = 0;
    p += good;
    if (l == lines - 1 && *p) fitTo(buf, w - 8, buf, sizeof(buf)), strcat(buf, "..");
    text(buf, x, y + l * lineH, f, col, top_left);
  }
}
static void glyph(int id, int cx, int cy, uint16_t c) {
  switch (id) {
    case 0:  // playlist
      for (int i = 0; i < 3; i++) cv.fillRect(cx - 11, cy - 8 + i * 6, 14, 2, c);
      cv.fillTriangle(cx + 6, cy + 2, cx + 6, cy + 12, cx + 14, cy + 7, c);
      break;
    case 1:  // heart
      cv.fillCircle(cx - 5, cy - 3, 5, c);
      cv.fillCircle(cx + 5, cy - 3, 5, c);
      cv.fillTriangle(cx - 10, cy - 1, cx + 10, cy - 1, cx, cy + 10, c);
      break;
    case 2:  // note
      cv.fillCircle(cx - 4, cy + 6, 4, c);
      cv.fillRect(cx - 1, cy - 10, 2, 16, c);
      cv.fillRect(cx - 1, cy - 10, 9, 3, c);
      break;
    case 3:  // album disc
      cv.fillCircle(cx, cy, 11, c);
      cv.fillCircle(cx, cy, 3, C_SURF);
      break;
    case 4:  // artist
      cv.fillCircle(cx, cy - 5, 5, c);
      cv.fillEllipse(cx, cy + 8, 10, 6, c);
      break;
    case 5:  // history clock
      cv.drawCircle(cx, cy, 11, c);
      cv.drawCircle(cx, cy, 10, c);
      cv.drawLine(cx, cy, cx, cy - 7, c);
      cv.drawLine(cx, cy, cx + 5, cy + 2, c);
      break;
    case 6:  // wifi
      cv.fillArc(cx, cy + 8, 12, 14, 225, 315, c);
      cv.fillArc(cx, cy + 8, 7, 9, 225, 315, c);
      cv.fillCircle(cx, cy + 8, 2, c);
      break;
    case 7:  // power
      cv.drawCircle(cx, cy + 1, 9, c);
      cv.fillRect(cx - 1, cy - 11, 3, 10, c);
      break;
    case 8:  // shuffle (two crossing arrows)
      cv.drawLine(cx - 6, cy - 4, cx + 4, cy + 4, c);
      cv.drawLine(cx - 6, cy + 4, cx + 4, cy - 4, c);
      cv.fillTriangle(cx + 7, cy - 4, cx + 2, cy - 6, cx + 2, cy - 1, c);
      cv.fillTriangle(cx + 7, cy + 4, cx + 2, cy + 1, cx + 2, cy + 6, c);
      break;
    case 9:  // repeat
      cv.drawRoundRect(cx - 7, cy - 4, 14, 9, 3, c);
      cv.fillTriangle(cx + 3, cy - 7, cx + 3, cy - 1, cx + 8, cy - 4, c);
      break;
    case 10:  // output: phone
      cv.drawRoundRect(cx - 4, cy - 7, 8, 14, 2, c);
      cv.fillRect(cx - 1, cy + 4, 3, 1, c);
      break;
    case 11:  // output: speaker / headphones
      cv.fillRect(cx - 7, cy - 2, 4, 5, c);
      cv.fillTriangle(cx - 3, cy - 2, cx - 3, cy + 3, cx + 2, cy + 7, c);
      cv.fillTriangle(cx - 3, cy - 2, cx + 2, cy - 6, cx + 2, cy + 7, c);
      cv.drawArc(cx + 3, cy, 4, 5, 300, 60, c);
      break;
  }
}
static void drawTurtle(lgfx::LGFXBase& g, int cx, int cy, float k) {
  auto X = [&](float x) { return (int)(cx + (x - 54) * k); };
  auto Y = [&](float y) { return (int)(cy + (y - 56) * k); };
  auto R = [&](float r) { int v = (int)lroundf(r * k); return v < 1 ? 1 : v; };
  g.fillCircle(X(54), Y(33), R(6.5), C_LIME);
  const float lx[4] = {37, 71, 37, 71}, ly[4] = {43, 43, 67, 67};
  for (int i = 0; i < 4; i++) g.fillCircle(X(lx[i]), Y(ly[i]), R(5.8), C_LIME);
  g.fillTriangle(X(51), Y(75), X(57), Y(75), X(54), Y(83), C_LIME);
  g.fillEllipse(X(54), Y(56), R(18.8), R(20.8), C_LINE);
  g.fillEllipse(X(54), Y(56), R(17.2), R(19.2), C_SHELL);
  float hx[6], hy[6];
  for (int i = 0; i < 6; i++) {
    float a = (-90 + 60 * i) * 3.14159265f / 180.0f;
    hx[i] = 54 + 8.5f * cosf(a);
    hy[i] = 56 + 8.5f * sinf(a);
  }
  for (int i = 0; i < 6; i++) {
    int j = (i + 1) % 6;
    g.drawLine(X(hx[i]), Y(hy[i]), X(hx[j]), Y(hy[j]), C_LINE);
    float dx = hx[i] - 54, dy = hy[i] - 56, l = sqrtf(dx * dx + dy * dy);
    dx /= l; dy /= l;
    float t = 0.97f / sqrtf((dx / 18) * (dx / 18) + (dy / 20) * (dy / 20));
    g.drawLine(X(hx[i]), Y(hy[i]), X(54 + dx * t), Y(56 + dy * t), C_LINE);
  }
}
static const char* resetName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "CRASH";
    case ESP_RST_INT_WDT: return "int-wdt";
    case ESP_RST_TASK_WDT: return "task-wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    default: return "other";
  }
}
static void splash(const char* l1, const char* l2) {
  auto& d = M5Cardputer.Display;
  d.fillScreen(C_BG);
  drawTurtle(d, 62, 66, 1.05f);
  d.setTextDatum(middle_left);
  d.setFont(FB);
  d.setTextColor(C_TXT);
  d.drawString("Turtletone", 112, 52);
  d.setFont(F10);
  d.setTextColor(C_ACC);
  d.drawString("for Cardputer ADV", 112, 74);
  d.setTextColor(C_DIM);
  d.drawString(l1, 112, 92);
  d.drawString(l2, 112, 106);
}

// ============================================================ screens
static const char* TABN[] = {"Home", "Genres", "Library", "Player"};
static const char* FILT[] = {"songs", "albums", "artists", "playlists", "videos"};
static int filt = 0;

static void drawTopBar() {
  cv.fillRect(0, 0, W, TOPH, C_SURF);
  bool sub = stk[tab].size() > 1;
  if (sub) {
    char b[60];
    snprintf(b, sizeof(b), "< %s", cur().title);
    txtFit(b, 4, TOPH / 2, 170, F10, C_ACC, middle_left);
    if (cur().az) text("A-Z", 176, TOPH / 2, F10, C_LIME, middle_left);
  } else {
    int x = 4;
    cv.setFont(F10);
    for (int i = 0; i < 4; i++) {
      int w = cv.textWidth(TABN[i]);
      text(TABN[i], x, TOPH / 2, F10, i == tab ? C_ACC : C_DIM, middle_left);
      if (i == tab) cv.fillRect(x, TOPH - 2, w, 2, C_ACC);
      x += w + 10;
    }
  }
  char b[8];
  snprintf(b, sizeof(b), "%d%%", (int)M5Cardputer.Power.getBatteryLevel());
  text(b, W - 4, TOPH / 2, F10, C_DIM, middle_right);
  if (busyJobs > 0) {  // tiny activity dots instead of freezing the screen
    int ph = (millis() / 160) % 3;
    for (int i = 0; i < 3; i++) cv.fillCircle(W - 40 + i * 6, TOPH / 2, 2, i == ph ? C_ACC : C_SURF2);
  }
}
static void drawMini() {
  NowPlaying n = snap();
  if (!n.valid || !n.id[0]) return;
  int y = H - MINIH;
  cv.fillRect(0, y, W, MINIH, C_SURF);
  uint32_t p = posMsOf(n) / 1000;
  if (n.d) cv.fillRect(0, y, (int)((uint64_t)W * min(p, n.d) / n.d), 2, C_ACC);
  if (n.play) { cv.fillRect(6, y + 6, 3, 8, C_ACC); cv.fillRect(11, y + 6, 3, 8, C_ACC); }
  else cv.fillTriangle(6, y + 5, 6, y + 15, 14, y + 10, C_ACC);
  char b[100];
  snprintf(b, sizeof(b), "%s - %s", n.t, n.u);
  txtFit(b, 22, y + 10, W - 28, F10, C_TXT, middle_left);
}

// rows (search results, playlists, queue...)
static float rowAx = 0, rowSelAx = 0;  // animated list position / highlight, in rows
static const void* rowKey = nullptr;
static void drawRows(std::vector<Item>& items, int& sel, int& top, int y0, int y1, int playing) {
  int rows = max(3, (y1 - y0) / 32);                 // always at least 3 rows on screen
  const int RH = max(28, (y1 - y0) / rows);          // row height fills the space exactly
  if (items.empty()) { text(busyJobs > 0 ? "Loading..." : "Nothing here", W / 2, (y0 + y1) / 2, F12, C_DIM, middle_center); return; }
  if (sel < 0) sel = 0;
  if (sel >= (int)items.size()) sel = items.size() - 1;
  if (sel < top) top = sel;
  if (sel >= top + rows) top = sel - rows + 1;
  if (top < 0) top = 0;
  if (rowKey != &items) { rowKey = &items; rowAx = top; rowSelAx = sel; }  // new screen: no slide
  float k = 1.0f - expf(-20.0f * frameDt), k2 = 1.0f - expf(-30.0f * frameDt);
  rowAx += (top - rowAx) * k;
  rowSelAx += (sel - rowSelAx) * k2;
  if (fabsf(top - rowAx) < 0.02f) rowAx = top;
  if (fabsf(sel - rowSelAx) < 0.02f) rowSelAx = sel;
  if (rowAx != top || rowSelAx != sel) animNow = true;
  int first = (int)floorf(rowAx);
  int yoff = (int)lroundf((rowAx - first) * RH);
  cv.setClipRect(0, y0, W, y1 - y0);
  int hy = y0 + (int)lroundf((rowSelAx - rowAx) * RH);  // the highlight glides to the selected row
  cv.fillRoundRect(2, hy, W - 9, RH - 2, 5, C_SEL);
  cv.fillRect(2, hy + 5, 2, RH - 12, C_ACC);
  int pad = (RH - 30) / 2;
  for (int r = 0; r <= rows; r++) {  // one extra row so the next one slides in
    int idx = first + r;
    if (idx >= (int)items.size()) break;
    Item& it = items[idx];
    int y = y0 + r * RH - yoff;
    if (y >= y1 || y + RH <= y0) continue;
    if (it.k == 'H') { txtFit(it.t, 8, y + RH / 2, W - 20, F12, C_ACC, middle_left); continue; }
    drawThumb(it.h, 30, 8, y + pad);
    bool now = idx == playing;
    int tw = W - 50 - (it.d ? 30 : 4);
    txtFit(it.t, 44, y + pad + 1, tw, F12, now ? C_ACC : C_TXT, top_left);
    const char* sub = it.u[0] ? it.u : (it.k == 'a' ? "Album" : it.k == 'p' ? "Playlist" : it.k == 'r' ? "Artist" : it.k == 'q' ? "Show" : "");
    txtFit(sub, 44, y + pad + 16, tw, F10, C_DIM, top_left);
    if (it.d) { char t[12]; fmtTime(it.d, t); text(t, W - 8, y + pad + 8, F10, C_DIM, top_right); }
  }
  cv.clearClipRect();
  for (int idx = top + rows; idx < min((int)items.size(), top + rows + 4); idx++)  // covers of the rows about to appear
    if (items[idx].k != 'H') prefetchThumb(items[idx].h, 30);
  for (int idx = max(0, top - 3); idx < top; idx++)
    if (items[idx].k != 'H') prefetchThumb(items[idx].h, 30);
  int total = items.size();
  if (total > rows) {
    int bh = max(8, (y1 - y0) * rows / total);
    int by = y0 + (int)((y1 - y0 - bh) * rowAx / max(1, total - rows));
    cv.fillRect(W - 4, y0, 2, y1 - y0, C_SURF);
    cv.fillRect(W - 4, by, 2, bh, C_ACC);
  }
}

// ---- horizontal carousel (Home shelves and Library lists share it): 64px covers, smooth sliding
static void shelfWindow(Screen& s, int off) {  // keep the selection inside the first 3 slots, the 4th is a peek
  if (off < s.top) s.top = off;
  if (off >= s.top + 3) s.top = off - 2;
  if (s.top < 0) s.top = 0;
}
static void drawCarousel(Screen& s, int first, int cnt, int off, int y) {
  float k = 1.0f - expf(-16.0f * frameDt), k2 = 1.0f - expf(-28.0f * frameDt);
  s.ax += (s.top - s.ax) * k;
  s.ar += (off - s.ar) * k2;
  if (fabsf(s.top - s.ax) < 0.015f) s.ax = s.top;
  if (fabsf(off - s.ar) < 0.015f) s.ar = off;
  if (s.ax != s.top || s.ar != off) animNow = true;
  int lo = max(0, (int)floorf(s.ax) - 1), hi = min(cnt - 1, (int)ceilf(s.ax) + 4);
  cv.setClipRect(0, y - 4, W - 8, 72);
  for (int idx = lo; idx <= hi; idx++) {
    int x = 12 + (int)lroundf((idx - s.ax) * 70.0f);
    if (x >= W || x < -64) continue;
    drawThumb(s.items[first + idx].h, 64, x, y);
  }
  int rx = 12 + (int)lroundf((s.ar - s.ax) * 70.0f);
  cv.drawRoundRect(rx - 2, y - 2, 68, 68, 6, C_ACC);
  cv.drawRoundRect(rx - 3, y - 3, 70, 70, 7, C_ACC);
  cv.clearClipRect();
  static const int ORDER[] = {4, 5, 6, 7, -1, -2, -3};  // covers are ready just before they slide in (ahead first, then a few behind)
  for (int o : ORDER) {
    int idx = s.top + o;
    if (idx >= 0 && idx < cnt && (idx < lo || idx > hi)) prefetchThumb(s.items[first + idx].h, 64);
  }
}
static void drawSelInfo(Item& sel, int y0) {
  txtFit(sel.t, 12, y0 + 85, W - 30, F12, C_TXT, top_left);
  const char* sub = sel.u[0] ? sel.u : (sel.k == 'a' ? "Album" : sel.k == 'p' ? "Playlist" : sel.k == 'r' ? "Artist" : sel.k == 'q' ? "Show" : "");
  txtFit(sub, 12, y0 + 99, W - 30, F10, C_DIM, top_left);
}

// home: one shelf at a time, big covers, sliding sideways inside a shelf
static int hdrOf(Screen& s, int idx) { while (idx >= 0 && s.items[idx].k != 'H') idx--; return idx; }
static int secCount(Screen& s, int h) { int c = 0; for (int j = h + 1; j < (int)s.items.size() && s.items[j].k != 'H'; j++) c++; return c; }
static void drawHome(Screen& s, int y0, int y1) {
  if (s.items.empty()) {
    for (int i = 0; i < 3; i++) cv.fillRoundRect(12 + i * 70, y0 + 20, 64, 64, 6, C_SURF);  // skeleton while loading
    text(busyJobs > 0 ? "Loading..." : "Nothing here", W / 2, y0 + 8, F10, C_DIM, middle_center);
    return;
  }
  if (s.sel < 0 || s.sel >= (int)s.items.size()) s.sel = firstSelectable(s);
  int h = hdrOf(s, s.sel);
  if (h < 0) {  // page without shelf headers: treat it as one flat shelf
    s.lay = LAY_SHELF;
    return;
  }
  int cnt = secCount(s, h), off = s.sel - (h + 1);
  if (cnt <= 0 || off < 0) {  // shelf not loaded yet (fetched when you get near it): title + skeleton
    txtFit(s.items[h].t, 12, y0 + 7, 190, F12, C_ACC, middle_left);
    for (int i = 0; i < 3; i++) cv.fillRoundRect(12 + i * 70, y0 + 16, 64, 64, 6, C_SURF);
    text("Loading...", 12, y0 + 90, F10, C_DIM, top_left);
    s.lastHdr = -1;
    return;
  }
  bool snapNow = false;
  if (s.lastHdr != h) { s.lastHdr = h; s.top = 0; snapNow = true; }
  shelfWindow(s, off);
  if (snapNow) { s.ax = s.top; s.ar = off; }
  txtFit(s.items[h].t, 12, y0 + 7, 170, F12, C_ACC, middle_left);
  char c[14];
  snprintf(c, sizeof(c), "%d/%d", off + 1, cnt);
  text(c, W - 14, y0 + 7, F10, C_DIM, middle_right);
  drawCarousel(s, h + 1, cnt, off, y0 + 16);
  drawSelInfo(s.items[s.sel], y0);
  int secs = 0, mine = 0;  // dots on the right edge: which shelf we are on
  for (int j = 0; j < (int)s.items.size(); j++) if (s.items[j].k == 'H') { if (j == h) mine = secs; secs++; }
  if (secs <= 10) {
    int dy0 = (y0 + y1) / 2 - secs * 3;
    for (int i = 0; i < secs; i++) cv.fillCircle(W - 5, dy0 + i * 6, 2, i == mine ? C_ACC : C_SURF2);
  } else {  // many shelves: a thin position bar instead of dots
    int bh = max(6, (y1 - y0 - 8) / secs), by = y0 + 4 + (y1 - y0 - 8 - bh) * mine / max(1, secs - 1);
    cv.fillRect(W - 4, y0 + 4, 2, y1 - y0 - 8, C_SURF2);
    cv.fillRect(W - 4, by, 2, bh, C_ACC);
  }
}
// library lists (playlists, songs, albums...): the same look as a Home shelf, one long row
static void drawShelf(Screen& s, int y0, int y1) {
  if (s.items.empty()) {
    for (int i = 0; i < 3; i++) cv.fillRoundRect(12 + i * 70, y0 + 20, 64, 64, 6, C_SURF);
    text(busyJobs > 0 ? "Loading..." : "Nothing here", W / 2, y0 + 8, F10, C_DIM, middle_center);
    return;
  }
  int cnt = s.items.size();
  if (s.sel < 0 || s.sel >= cnt) s.sel = 0;
  bool snapNow = s.lastHdr != 0;
  if (snapNow) s.lastHdr = 0;
  shelfWindow(s, s.sel);
  if (snapNow) { s.ax = s.top; s.ar = s.sel; }
  char c[24];
  snprintf(c, sizeof(c), "%d/%d%s", s.sel + 1, cnt, s.nextOff >= 0 ? "+" : "");
  text(c, W - 14, y0 + 7, F10, C_DIM, middle_right);
  drawCarousel(s, 0, cnt, s.sel, y0 + 16);
  drawSelInfo(s.items[s.sel], y0);
}

// tiles: genres (coloured boxes) and the library (icons). Always two rows on screen.
static void drawTiles(Screen& s, int y0, int y1, bool icons, bool focused) {
  const int cols = 3, tw = 74, gap = 4, left = 5, rows = 2;
  int tileH = min(52, (y1 - y0 - gap) / rows - gap + gap);
  if (tileH < 30) tileH = 30;
  int total = s.items.size();
  if (total == 0) { text(busyJobs > 0 ? "Loading..." : "Nothing here", W / 2, (y0 + y1) / 2, F10, C_DIM, middle_center); return; }
  if (s.sel < 0 || s.sel >= total) s.sel = 0;
  int selRow = s.sel / cols;
  if (selRow < s.top) s.top = selRow;
  if (selRow >= s.top + rows) s.top = selRow - rows + 1;
  if (s.top < 0) s.top = 0;
  // the grid slides one row at a time instead of jumping
  float k = 1.0f - expf(-18.0f * frameDt);
  s.ax += (s.top - s.ax) * k;
  if (fabsf(s.top - s.ax) < 0.02f) s.ax = s.top;
  if (s.ax != s.top) animNow = true;
  int r0 = max(0, (int)floorf(s.ax)), r1 = (int)ceilf(s.ax) + rows;
  cv.setClipRect(0, y0, W, y1 - y0);
  for (int r = r0; r <= r1; r++)
    for (int c = 0; c < cols; c++) {
      int idx = r * cols + c;
      if (idx >= total) break;
      Item& it = s.items[idx];
      int x = left + c * (tw + gap), y = y0 + (int)lroundf((r - s.ax) * (tileH + gap));
      uint16_t bg = icons ? C_SURF : (it.col ? it.col : C_SURF2);
      cv.fillRoundRect(x, y, tw, tileH, 7, bg);
      if (icons) {
        glyph(it.d, x + tw / 2, y + tileH / 2 - 7, C_ACC);
        txtFit(it.t, x + tw / 2, y + tileH - 10, tw - 6, F10, C_TXT, middle_center);
      } else {
        txtFit(it.t, x + tw / 2, y + tileH / 2, tw - 8, F12, C_TXT, middle_center);
      }
      if (focused && idx == s.sel) { cv.drawRoundRect(x, y, tw, tileH, 7, C_TXT); cv.drawRoundRect(x + 1, y + 1, tw - 2, tileH - 2, 6, C_TXT); }
    }
  cv.clearClipRect();
  int tr = (total + cols - 1) / cols;
  if (tr > rows) {
    int bh = max(8, (y1 - y0) * rows / tr), by = y0 + (y1 - y0 - bh) * s.top / max(1, tr - rows);
    cv.fillRect(W - 3, by, 2, bh, C_ACC);
  }
}

// search box: opened with F on Home. Closes on F (empty box), ` or after Enter.
static void drawSearchPanel(int y) {
  cv.fillRoundRect(4, y, W - 14, 24, 6, C_SEL);
  cv.drawRoundRect(4, y, W - 14, 24, 6, C_ACC);
  char shown[60];
  bool blink = (millis() / 500) % 2 == 0;
  snprintf(shown, sizeof(shown), "%s%s", query, blink ? "|" : " ");
  txtFit(shown, 12, y + 12, W - 30, F12, C_TXT, middle_left);
  int x = 6, cy = y + 40;  // what to search for (Tab changes it)
  cv.setFont(F10);
  for (int i = 0; i < 5; i++) {
    int w = cv.textWidth(FILT[i]) + 10;
    cv.fillRoundRect(x, cy, w, 16, 8, i == filt ? C_ACC : C_SURF);
    text(FILT[i], x + w / 2, cy + 8, F10, i == filt ? C_BG : C_DIM, middle_center);
    x += w + 3;
  }
}

// player: big cover on the left, only music info on the right
static char artKey[16];
static bool canvasArt = false;
static void drawPlayerMain() {
  NowPlaying n = snap();
  if (!n.valid || !n.id[0]) {
    drawTurtle(cv, W / 2, 58, 0.8f);
    text(audioSt == 2 ? "Nothing playing" : "Connecting...", W / 2, 112, F12, C_DIM, middle_center);
    canvasArt = false;
    return;
  }
  // draw() clears the whole canvas every frame, so the cover must be redrawn every frame too
  // (the old "draw once" cache made it vanish after the first frame).
  bool discOk = false;
  if (discMode) {
    if (!discSp && millis() > discRetryAt) {  // build the label sprite only when there is RAM for it
      static const int SIZES[] = {122, 104, 88};
      for (int sz : SIZES) {
        if (!memOk(sz * sz * 2 + 30000, sz * sz * 2 + 1500)) continue;
        M5Canvas* sp = new (std::nothrow) M5Canvas(&M5Cardputer.Display);
        if (!sp) continue;
        sp->setColorDepth(16);
        if (!sp->createSprite(sz, sz)) { delete sp; continue; }
        discSp = sp;
        DISC_D = sz;
        discFor[0] = 0;
        break;
      }
      if (!discSp) discRetryAt = millis() + 8000;
    }
    discOk = discSp != nullptr;
  }
  if (discOk) {
    prefetchThumb(n.h, 135);  // asks for the cover if it is not in RAM yet
    char key[22];
    snprintf(key, sizeof(key), "%s_135", n.h);
    Th* t = n.h[0] ? thFind(key) : nullptr;
    bool have = t && t->d && t->len;
    if (have) t->used = millis();
    if (have && strcmp(discFor, n.h) != 0) {  // new track: cut the label out of the middle of the cover
      const int R = DISC_D / 2;
      discSp->fillSprite(DISC_KEY);
      discSp->drawJpg(t->d, t->len, 0, 0, DISC_D, DISC_D, (135 - DISC_D) / 2, (135 - DISC_D) / 2);
      for (int y = 0; y < DISC_D; y++) {  // outside of the circle becomes transparent
        float dy = y - (R - 0.5f), r2 = (float)R * R - dy * dy;
        int dx = r2 > 0 ? (int)sqrtf(r2) : 0;
        int xl = R - dx, xr = R + dx;
        if (xl > 0) discSp->drawFastHLine(0, y, xl, DISC_KEY);
        if (xr < DISC_D) discSp->drawFastHLine(xr, y, DISC_D - xr, DISC_KEY);
      }
      cpy(discFor, sizeof(discFor), n.h);
    }
    cv.fillRect(0, 0, 135, 135, C_BG);
    cv.fillCircle(67, 67, 66, 0x10A2);                // the record: only a thin dark rim around the cover
    if (have && strcmp(discFor, n.h) == 0) {
      if (n.play) { discAngle += 100.0f * frameDt; if (discAngle >= 360.0f) discAngle -= 360.0f; animNow = true; }
      discSp->pushRotateZoom(&cv, 67.0f, 67.0f, discAngle, 1.0f, 1.0f, DISC_KEY);
    } else drawTurtle(cv, 67, 67, 0.7f);              // cover not loaded yet
    canvasArt = true;
    cpy(artKey, sizeof(artKey), n.h);
  } else {
    if (!discMode && discSp) destroyDisc();
    cv.fillRect(0, 0, 135, 135, C_SURF);
    bool ok = drawThumb(n.h, 135, 0, 0);
    if (!ok) drawTurtle(cv, 67, 67, 0.9f);
    canvasArt = ok;
    cpy(artKey, sizeof(artKey), n.h);
  }
  cv.fillRect(135, 0, 105, 135, C_BG);
  const int x = 144, w = 90;
  wrapText(n.t, x, 6, w, 3, 17, F14, C_TXT);
  txtFit(n.u, x, 62, w, F10, C_DIM, top_left);
  uint32_t p = posMsOf(n) / 1000;
  int by = 88;
  cv.fillRoundRect(x, by, w, 4, 2, C_SURF2);
  if (n.d) cv.fillRoundRect(x, by, (int)((uint64_t)w * min(p, n.d) / n.d), 4, 2, C_ACC);
  char a[12], b[12];
  fmtTime(p, a);
  if (n.d) fmtTime(n.d, b); else strcpy(b, "--:--");
  text(a, x, by + 8, F10, C_TXT, top_left);
  text(b, x + w, by + 8, F10, C_DIM, top_right);
  glyph(n.out == 'p' ? 10 : 11, x + 8, 120, C_ACC);
  glyph(8, x + 40, 120, n.shuf ? C_ACC : C_SURF2);
  glyph(9, x + 66, 120, n.rep ? C_ACC : C_SURF2);
  if (n.rep == 2) text("1", x + 66, 112, F10, C_ACC, middle_center);
  if (audioSt != 2 && n.out == 'c') cv.fillCircle(x + w - 2, 116, 3, C_LIME);  // audio link is (re)connecting
}
// Split s into rows no wider than w pixels, breaking at spaces (or inside a word that is too long for a row).
// If there is more text than maxLines rows, the last row ends with "..".
static int wrapLines(const char* s, int w, const lgfx::IFont* f, char out[][60], int maxLines) {
  cv.setFont(f);
  fitFont = f;
  int n = 0;
  const char* p = s;
  while (*p && n < maxLines) {
    while (*p == ' ') p++;
    if (!*p) break;
    char buf[60];
    int i = 0, lastSp = -1;
    while (p[i] && i < 56) {
      buf[i] = p[i];
      buf[i + 1] = 0;
      if (cv.textWidth(buf) > w) break;
      if (p[i] == ' ') lastSp = i;
      i++;
    }
    int take = !p[i] ? i : (lastSp > 0 ? lastSp : (i > 0 ? i : 1));
    memcpy(out[n], p, take);
    out[n][take] = 0;
    p += take;
    n++;
  }
  while (*p == ' ') p++;
  if (*p && n > 0) {  // text left over: mark the cut
    char* l = out[n - 1];
    int len = strlen(l);
    while (len > 2 && cv.textWidth(l) + cv.textWidth("..") > w) l[--len] = 0;
    while (len > 0 && l[len - 1] == ' ') l[--len] = 0;
    strcat(l, "..");
  }
  return n;
}
static void drawLyrics() {
  NowPlaying n = snap();
  if (!lyrLoaded) { text("Loading lyrics...", W / 2, H / 2, F12, C_DIM, middle_center); return; }
  if (lyr.empty()) { text("No lyrics found", W / 2, H / 2, F12, C_DIM, middle_center); return; }
  int c = 0;
  if (lyrSynced) {
    uint32_t ms = posMsOf(n) + 300 + lyrOffset;
    for (size_t i = 0; i < lyr.size(); i++) if (lyr[i].t <= ms) c = i;
  } else {
    lyrScroll = constrain(lyrScroll, 0, (int)lyr.size() - 1);
    c = lyrScroll;
  }
  // Long lines are split into several rows at word boundaries (the old version cut them off with "..").
  // The current line is the biggest (up to 4 rows), its neighbours are smaller (up to 2 rows / 1 row).
  const int LH_C = 17, LH_S = 12, GAP = 7;
  char cl[4][60];
  int nc = wrapLines(lyr[c].s, W - 16, F14, cl, 4);
  int hc = max(nc, 1) * LH_C;
  int top = 67 - hc / 2;
  if (top < 3) top = 3;
  for (int li = 0; li < nc; li++) text(cl[li], W / 2, top + li * LH_C + LH_C / 2, F14, C_TXT, middle_center);
  char nl[2][60];
  int yEnd = top - GAP;  // lines before the current one, stacked upwards
  for (int d = -1; d >= -2; d--) {
    int i = c + d;
    if (i < 0) break;
    int k = wrapLines(lyr[i].s, W - 16, F10, nl, d == -1 ? 2 : 1);
    if (k == 0) continue;
    int h = k * LH_S;
    if (yEnd - h < 2) break;
    for (int li = 0; li < k; li++) text(nl[li], W / 2, yEnd - h + li * LH_S + LH_S / 2, F10, d == -1 ? C_DIM : C_SURF2, middle_center);
    yEnd -= h + 4;
  }
  int yStart = top + hc + GAP;  // lines after it, stacked downwards
  for (int d = 1; d <= 2; d++) {
    int i = c + d;
    if (i >= (int)lyr.size()) break;
    int k = wrapLines(lyr[i].s, W - 16, F10, nl, d == 1 ? 2 : 1);
    if (k == 0) continue;
    int h = k * LH_S;
    if (yStart + h > H - 4) break;
    for (int li = 0; li < k; li++) text(nl[li], W / 2, yStart + li * LH_S + LH_S / 2, F10, d == 1 ? C_DIM : C_SURF2, middle_center);
    yStart += h + 4;
  }
  if (lyrSynced && n.d) cv.fillRect(0, H - 2, (int)((uint64_t)W * min(posMsOf(n) / 1000, n.d) / n.d), 2, C_ACC);
}
static void drawMenu() {
  int w = 130, h = 4 * 18 + 8, x = (W - w) / 2, y = (H - h) / 2;
  cv.fillRoundRect(x, y, w, h, 6, C_SURF);
  cv.drawRoundRect(x, y, w, h, 6, C_ACC);
  for (int i = 0; i < 4; i++) {
    if (i == menuSel) cv.fillRoundRect(x + 4, y + 4 + i * 18, w - 8, 17, 3, C_SEL);
    text(MENUN[i], x + 10, y + 13 + i * 18, F12, i == menuSel ? C_ACC : C_TXT, middle_left);
  }
}
static void drawHelp() {
  cv.fillRoundRect(4, 4, W - 8, H - 8, 8, C_SURF);
  cv.drawRoundRect(4, 4, W - 8, H - 8, 8, C_ACC);
  const char* L[9];
  int n = 0;
  if (tab == T_PLAYER && pview == PV_LYRICS) { L[n++] = "Lyrics"; L[n++] = ", /   shift sync earlier / later"; L[n++] = "; .   volume       l  back"; }
  else if (tab == T_PLAYER && pview == PV_QUEUE) { L[n++] = "Queue"; L[n++] = "; .   move      Enter  play it"; L[n++] = "q   back"; }
  else if (tab == T_PLAYER) {
    L[n++] = "Player";
    L[n++] = "Space play/pause   n p  next/prev";
    L[n++] = ", /  seek 10s      ; .  volume";
    L[n++] = "v  disc / cover view";
    L[n++] = "s shuffle  r repeat  o output";
    L[n++] = "l lyrics  q queue  m menu";
  } else if (tab == T_HOME) {
    L[n++] = "Home";
    L[n++] = "; .  shelf      , /  cover";
    L[n++] = "Enter play / open     m  menu";
    L[n++] = "f  search (f again: close)";
  } else if (tab == T_SEARCH) {
    L[n++] = "Genres";
    L[n++] = "; . , /  move    Enter  open";
    L[n++] = "Del  back";
  } else {
    L[n++] = "Library";
    L[n++] = "; . , /  move    Enter  open";
    L[n++] = "a  sort A-Z    Shift+letter  jump";
  }
  L[n++] = "Tab next tab   [ ]  brightness";
  L[n++] = "GO button  screen off / on";
  if (n < 8) L[n++] = "- =  volume    o  phone/Cardputer";
  for (int i = 0; i < n; i++) text(L[i], 12, 12 + i * 11, i == 0 ? F12 : F10, i == 0 ? C_ACC : C_TXT, top_left);
  char d[70];
  snprintf(d, sizeof(d), "heap %uK/%uK  %s  %ddBm  SD %s", (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMinFreeHeap() / 1024), resetName(), (int)WiFi.RSSI(), sdOk ? "ok" : "NO");
  text(d, 12, H - 16, F10, C_DIM, top_left);
}

static void draw() {
  frameDt = constrain((millis() - lastDraw) / 1000.0f, 0.005f, 0.05f);
  animNow = false;
  sdLoadsLeft = 2;
  cv.fillSprite(C_BG);
  NowPlaying n = snap();
  bool mini = n.valid && n.id[0] && tab != T_PLAYER;
  int y1 = H - (mini ? MINIH : 0);
  if (tab == T_PLAYER) {
    if (pview == PV_QUEUE) { canvasArt = false; drawTopBar(); drawRows(qscr.items, qscr.sel, qscr.top, TOPH + 2, H, qcur); }
    else if (pview == PV_LYRICS) { canvasArt = false; drawLyrics(); }
    else { cv.fillRect(0, 0, 0, 0, C_BG); drawPlayerMain(); }
  } else {
    canvasArt = false;
    drawTopBar();
    Screen& s = cur();
    int y0 = TOPH + 2;
    if (tab == T_HOME && searchOpen && stk[T_HOME].size() == 1) drawSearchPanel(y0 + 4);
    else if (s.lay == LAY_HOME) { drawHome(s, y0, y1); if (s.lay == LAY_SHELF) drawShelf(s, y0, y1); }
    else if (s.lay == LAY_SHELF) drawShelf(s, y0, y1);
    else if (s.lay == LAY_TILES) drawTiles(s, y0, y1, false, true);
    else if (s.lay == LAY_ICONS) drawTiles(s, y0, y1, true, true);
    else drawRows(s.items, s.sel, s.top, y0, y1, -1);
    drawMini();
  }
  if (millis() < jumpUntil) {
    cv.fillRoundRect(W / 2 - 22, H / 2 - 22, 44, 44, 8, C_SURF);
    cv.drawRoundRect(W / 2 - 22, H / 2 - 22, 44, 44, 8, C_ACC);
    char b[2] = {jumpCh, 0};
    text(b, W / 2, H / 2, FB, C_ACC, middle_center);
  }
  if (millis() < overlayUntil) {  // volume / brightness bar
    cv.fillRoundRect(40, H - 34, W - 80, 20, 8, C_SURF);
    text(overlayLabel, 50, H - 24, F10, C_TXT, middle_left);
    int bw = W - 80 - 80;
    cv.fillRoundRect(100, H - 26, bw, 4, 2, C_SURF2);
    cv.fillRoundRect(100, H - 26, bw * overlayVal / max(1, overlayMax), 4, 2, C_ACC);
  }
  if (menuOpen) drawMenu();
  if (millis() < toastUntil) {
    cv.setFont(F10);
    int w = cv.textWidth(toastMsg) + 16;
    cv.fillRoundRect((W - w) / 2, H - MINIH - 26, w, 16, 8, C_ACC);
    text(toastMsg, W / 2, H - MINIH - 18, F10, C_BG, middle_center);
  }
  if (helpOn) drawHelp();
  cv.pushSprite(0, 0);
  lastDraw = millis();
  dirty = animNow;  // keep drawing frames while something is sliding
}

// ============================================================ Wi-Fi: scan, pick, remember, auto-connect
struct Net { char ssid[33]; int rssi; bool open; };
static std::vector<Net> nets;
static char kSsid[6][33], kPass[6][65];
static int kCount = 0;

static void loadKnown() {
  kCount = min(6, (int)prefs.getInt("wn", 0));
  for (int i = 0; i < kCount; i++) {
    char k[8];
    snprintf(k, sizeof(k), "s%d", i);
    strlcpy(kSsid[i], prefs.getString(k, "").c_str(), sizeof(kSsid[i]));
    snprintf(k, sizeof(k), "p%d", i);
    strlcpy(kPass[i], prefs.getString(k, "").c_str(), sizeof(kPass[i]));
  }
}
static void saveKnown(const char* ssid, const char* pass) {
  int at = -1;
  for (int i = 0; i < kCount; i++) if (strcmp(kSsid[i], ssid) == 0) at = i;
  if (at < 0) { if (kCount < 6) kCount++; at = kCount - 1; }
  for (int i = at; i > 0; i--) { strcpy(kSsid[i], kSsid[i - 1]); strcpy(kPass[i], kPass[i - 1]); }
  strlcpy(kSsid[0], ssid, sizeof(kSsid[0]));
  strlcpy(kPass[0], pass, sizeof(kPass[0]));
  prefs.putInt("wn", kCount);
  for (int i = 0; i < kCount; i++) {
    char k[8];
    snprintf(k, sizeof(k), "s%d", i);
    prefs.putString(k, kSsid[i]);
    snprintf(k, sizeof(k), "p%d", i);
    prefs.putString(k, kPass[i]);
  }
}
static bool isKnown(const char* ssid) {
  for (int i = 0; i < kCount; i++) if (strcmp(kSsid[i], ssid) == 0) return true;
  return false;
}
static void scanNets() {
  nets.clear();
  int n = WiFi.scanNetworks(false, true);
  for (int i = 0; i < n && nets.size() < 14; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (auto& e : nets) if (s == e.ssid) dup = true;
    if (dup) continue;
    Net x;
    strlcpy(x.ssid, s.c_str(), sizeof(x.ssid));
    x.rssi = WiFi.RSSI(i);
    x.open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    nets.push_back(x);
  }
  WiFi.scanDelete();
  std::sort(nets.begin(), nets.end(), [](const Net& a, const Net& b) { return a.rssi > b.rssi; });
}
static bool tryConnect(const char* ssid, const char* pass, uint32_t ms) {
  WiFi.disconnect();
  delay(100);
  WiFi.begin(ssid, pass[0] ? pass : nullptr);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < ms) delay(200);
  return WiFi.status() == WL_CONNECTED;
}
static bool connectKnown() {
  loadKnown();
  if (!kCount) return false;
  splash("Scanning Wi-Fi...", "");
  scanNets();
  for (auto& n : nets)
    for (int i = 0; i < kCount; i++)
      if (strcmp(n.ssid, kSsid[i]) == 0) {
        splash("Connecting...", n.ssid);
        if (tryConnect(kSsid[i], kPass[i], 12000)) return true;
      }
  return false;
}
static void drawWifiList(int sel, int top, const char* msg) {
  cv.fillSprite(C_BG);
  cv.fillRect(0, 0, W, TOPH, C_SURF);
  text("Wi-Fi networks", 6, TOPH / 2, F10, C_ACC, middle_left);
  for (int r = 0; r < 5; r++) {
    int i = top + r;
    if (i >= (int)nets.size()) break;
    int y = TOPH + 3 + r * 21;
    if (i == sel) cv.fillRoundRect(3, y, W - 6, 20, 5, C_SEL);
    int bars = nets[i].rssi > -60 ? 3 : nets[i].rssi > -75 ? 2 : 1;
    for (int b = 0; b < 3; b++) cv.fillRect(10 + b * 4, y + 15 - b * 4 - 3, 3, 4 + b * 4, b < bars ? C_ACC : C_SURF2);
    txtFit(nets[i].ssid, 30, y + 10, W - 80, F12, C_TXT, middle_left);
    if (isKnown(nets[i].ssid)) text("saved", W - 10, y + 10, F10, C_LIME, middle_right);
    else if (!nets[i].open) text("locked", W - 10, y + 10, F10, C_DIM, middle_right);
  }
  if (nets.empty()) text("No networks found", W / 2, 60, F12, C_DIM, middle_center);
  text(msg, W / 2, H - 8, F10, C_DIM, middle_center);
  cv.pushSprite(0, 0);
}
// Blocks until connected (or cancelled when cancelable). Remembers the network.
static bool wifiPicker(bool cancelable) {
  loadKnown();
  char msg[40] = "Scanning...";
  nets.clear();
  drawWifiList(0, 0, msg);
  scanNets();
  strcpy(msg, "Enter connect   r rescan");
  int sel = 0, top = 0;
  for (;;) {
    if (sel < top) top = sel;
    if (sel >= top + 5) top = sel - 4;
    drawWifiList(sel, top, msg);
    M5Cardputer.update();
    auto& kb = M5Cardputer.Keyboard;
    if (!(kb.isChange() && kb.isPressed())) { delay(20); continue; }
    auto ks = kb.keysState();
    bool pick = ks.enter;
    for (char c : ks.word) {
      if (c == ';' && sel > 0) sel--;
      else if (c == '.' && sel + 1 < (int)nets.size()) sel++;
      else if (c == 'r') { strcpy(msg, "Scanning..."); drawWifiList(sel, top, msg); scanNets(); sel = 0; top = 0; strcpy(msg, "Enter connect   r rescan"); }
      else if (c == '`' && cancelable) return false;
    }
    if (!pick || nets.empty()) continue;
    Net& n = nets[sel];
    char pass[65] = "";
    bool known = false;
    for (int i = 0; i < kCount; i++) if (strcmp(kSsid[i], n.ssid) == 0) { strcpy(pass, kPass[i]); known = true; }
    if (!n.open && !known) {  // ask for the password
      int len = 0;
      bool show = false, back = false;
      for (;;) {
        cv.fillSprite(C_BG);
        text(n.ssid, W / 2, 24, F14, C_ACC, middle_center);
        cv.fillRoundRect(10, 52, W - 20, 26, 6, C_SURF);
        char shown[70];
        if (show) strlcpy(shown, pass, sizeof(shown));
        else { int m = min(len, 60); memset(shown, '*', m); shown[m] = 0; }
        txtFit(shown, 16, 65, W - 40, F12, C_TXT, middle_left);
        text("Enter connect   Tab show   ` back", W / 2, 100, F10, C_DIM, middle_center);
        cv.pushSprite(0, 0);
        M5Cardputer.update();
        if (!(kb.isChange() && kb.isPressed())) { delay(20); continue; }
        auto k2 = kb.keysState();
        for (char c : k2.word) if (c == '`') back = true; else if (c >= 32 && c < 127 && len < 63) { pass[len++] = c; pass[len] = 0; }
        if (k2.del && len) pass[--len] = 0;
        if (k2.tab) show = !show;
        if (back) break;
        if (k2.enter) break;
      }
      if (back) continue;
    }
    splash("Connecting...", n.ssid);
    if (tryConnect(n.ssid, pass, 20000)) { saveKnown(n.ssid, pass); return true; }
    strcpy(msg, "Could not connect. Wrong password?");
    if (known) { /* keep the saved entry, user may retry */ }
  }
}

// ============================================================ phone discovery, pairing
static bool pingServer(const char* base) {
  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(2000);
  char url[100];
  snprintf(url, sizeof(url), "%s/ping", base);
  if (!http.begin(url)) return false;
  int c = http.GET();
  http.end();
  return c == 200;
}
static bool discoverServer() {
  if (SERVER_HOST[0]) { snprintf(serverBase, sizeof(serverBase), "http://%s:%d", SERVER_HOST, SERVER_PORT); return true; }
  String last = prefs.getString("srv", "");
  if (last.length()) {
    snprintf(serverBase, sizeof(serverBase), "http://%s:%d", last.c_str(), SERVER_PORT);
    if (pingServer(serverBase)) return true;
  }
  WiFiUDP udp;
  udp.begin(0);
  for (int tries = 0; tries < 4; tries++) {
    udp.beginPacket(WiFi.broadcastIP(), DISCOVERY_PORT);
    udp.print("TURTLETONE?");
    udp.endPacket();
    udp.beginPacket(WiFi.gatewayIP(), DISCOVERY_PORT);  // phone hotspot: the phone is the gateway
    udp.print("TURTLETONE?");
    udp.endPacket();
    uint32_t t0 = millis();
    while (millis() - t0 < 800) {
      int n = udp.parsePacket();
      if (n > 0) {
        char buf[40] = {0};
        udp.read(buf, min(n, 39));
        if (strncmp(buf, "TURTLETONE!:", 12) == 0) {
          String ip = udp.remoteIP().toString();
          snprintf(serverBase, sizeof(serverBase), "http://%s:%d", ip.c_str(), atoi(buf + 12));
          prefs.putString("srv", ip);
          udp.stop();
          return true;
        }
      }
      delay(10);
    }
  }
  udp.stop();
  return false;
}
static void goPairing(const char* why) {
  tokBuf[0] = 0;
  prefs.putString("tok", "");
  pairCode[0] = 0;
  cpy(pairMsg, sizeof(pairMsg), why);
  appState = ST_PAIR;
  dirty = true;
}
static void drawPair() {
  cv.fillSprite(C_BG);
  drawTurtle(cv, 28, 40, 0.55f);
  text("Connect to your phone", 58, 6, F14, C_TXT, top_left);
  text("App > Settings > Integrations", 58, 26, F10, C_DIM, top_left);
  text("> Connect your Cardputer ADV", 58, 38, F10, C_DIM, top_left);
  char shown[24] = "";
  int len = strlen(pairCode), p = 0;
  for (int i = 0; i < 8; i++) {
    shown[p++] = i < len ? pairCode[i] : '_';
    if (i == 3) { shown[p++] = ' '; shown[p++] = ' '; }
    else if (i < 7) shown[p++] = ' ';
  }
  shown[p] = 0;
  cv.fillRoundRect(20, 62, W - 40, 28, 6, C_SURF);
  text(shown, W / 2, 76, FB, C_ACC, middle_center);
  text(pairMsg[0] ? pairMsg : "Type the 8-digit code, then Enter", W / 2, 100, F10, pairMsg[0] ? C_LIME : C_DIM, top_center);
  cv.pushSprite(0, 0);
}
static void claimCode() {
  cpy(pairMsg, sizeof(pairMsg), "Connecting...");
  drawPair();
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(8000);
  char url[160];
  snprintf(url, sizeof(url), "%s/pair/claim?code=%s&name=Cardputer-ADV", serverBase, pairCode);
  if (!http.begin(url)) { cpy(pairMsg, sizeof(pairMsg), "Phone not reachable"); return; }
  int code = http.GET();
  if (code != 200) { http.end(); cpy(pairMsg, sizeof(pairMsg), "Phone not reachable"); return; }
  JsonDocument doc;
  deserializeJson(doc, http.getStream());
  http.end();
  if (doc["token"].is<const char*>()) {
    cpy(tokBuf, sizeof(tokBuf), doc["token"] | "");
    prefs.putString("tok", tokBuf);
    pairMsg[0] = 0;
    appState = ST_RUN;
    homeAt = millis();
    jobScreen(T_HOME, 1, "/home", "Home", LAY_HOME, 0);
    dirty = true;
  } else {
    pairCode[0] = 0;
    cpy(pairMsg, sizeof(pairMsg), "Wrong or expired code");
  }
}
static void pairLoop() {
  auto& kb = M5Cardputer.Keyboard;
  if (kb.isChange() && kb.isPressed()) {
    auto ks = kb.keysState();
    int len = strlen(pairCode);
    for (char c : ks.word) if (c >= '0' && c <= '9' && len < 8) { pairCode[len++] = c; pairCode[len] = 0; }
    if (ks.del && len) pairCode[len - 1] = 0;
    if (ks.enter) { if (len == 8) claimCode(); else cpy(pairMsg, sizeof(pairMsg), "Code has 8 digits"); }
    drawPair();
  }
  static uint32_t lastP = 0;
  if (millis() - lastP > 600) { lastP = millis(); drawPair(); }
}

// ============================================================ actions
static void urlEnc(const char* s, char* o, size_t n) {
  size_t p = 0;
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; s[i] && p + 4 < n; i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o[p++] = c;
    else { o[p++] = '%'; o[p++] = hex[c >> 4]; o[p++] = hex[c & 15]; }
  }
  o[p] = 0;
}
static void pushScreen(const char* path, const char* title, int lay) {
  if (stk[tab].size() >= (size_t)MAXDEPTH) { toast("Too deep, go back"); return; }
  jobScreen(tab, 0, path, title, lay, 0);
}
static void applyVol() { M5Cardputer.Speaker.setVolume(vol * 240 / max(1, volMax)); }
static void changeVol(int d) {  // the phone gets the same level (and the other way round, see loop())
  vol = constrain(vol + d, 0, volMax);
  applyVol();
  overlay("Volume", vol, volMax);
  volHold = millis() + 1500;  // ignore the phone's old value for a moment
  volSendPending = true;
  volSaveAt = millis() + 2000;  // flash is written once the key is released, not on every step
}
static void changeBright(int d) {
  bright = constrain(bright + d * 25, 20, 255);
  M5Cardputer.Display.setBrightness(bright);
  overlay("Light", bright, 255);
  prefs.putInt("br", bright);
}
static void seekRel(int sec) {
  NowPlaying n = snap();
  if (!n.id[0]) return;
  long t = (long)posMsOf(n) + 500 + sec * 1000L;
  if (t < 0) t = 0;
  char b[32];
  snprintf(b, sizeof(b), "c=seek&v=%ld", t);
  jobCmd(b);
}
static void powerOff() {
  splash("Bye", "");
  HTTPClient http;  // tell the phone first so it takes the sound back instantly
  if (beginReq(http, "/cmd?c=bye", 1500, 1500)) { http.GET(); http.end(); }
  delay(300);
  M5Cardputer.Power.powerOff();
}
static void playFromList(Screen& s, int idx) {
  std::vector<int> songs;
  int pos = -1;
  for (size_t i = 0; i < s.items.size(); i++)
    if (s.items[i].k == 's') { if ((int)i == idx) pos = songs.size(); songs.push_back(i); }
  if (pos < 0) return;
  int from = pos >= 20 ? pos : 0, to = min((int)songs.size(), from + 30);
  char b[400];
  int p = snprintf(b, sizeof(b), "c=playq&i=%d&ids=", pos - from);
  for (int j = from; j < to && p < (int)sizeof(b) - 16; j++) p += snprintf(b + p, sizeof(b) - p, "%s%s", j > from ? "," : "", s.items[songs[j]].id);
  jobCmd(b);
  toast("Playing");
}
static void openItem(Screen& s, int idx) {
  if (idx < 0 || idx >= (int)s.items.size()) return;
  Item it = s.items[idx];
  char p[60];
  switch (it.k) {
    case 's': playFromList(s, idx); break;
    case 'a': snprintf(p, sizeof(p), "/album?id=%s", it.id); pushScreen(p, it.t, tab == T_LIB ? LAY_SHELF : LAY_ROWS); break;
    case 'p': snprintf(p, sizeof(p), "/playlist?id=%s", it.id); pushScreen(p, it.t, tab == T_LIB ? LAY_SHELF : LAY_ROWS); break;
    case 'q': snprintf(p, sizeof(p), "/podcast?id=%s", it.id); pushScreen(p, it.t, LAY_ROWS); break;
    case 'r': snprintf(p, sizeof(p), "/artist?id=%s", it.id); pushScreen(p, it.t, tab == T_LIB ? LAY_HOME : LAY_ROWS); break;
    case 'e':
      if (strcmp(it.id, "!wifi") == 0) { wifiPicker(true); dirty = true; }
      else if (strcmp(it.id, "!off") == 0) powerOff();
      else {
        int lay = LAY_ROWS;
        if (strncmp(it.id, "/mood?", 6) == 0) lay = LAY_HOME;
        else if (tab == T_LIB) lay = strcmp(it.id, "/history") == 0 ? LAY_HOME : LAY_SHELF;
        pushScreen(it.id, it.t, lay);
      }
      break;
    default: break;
  }
}
static void homeMove(Screen& s, int dx, int dy) {
  int sz = s.items.size();
  if (!sz) return;
  int h = hdrOf(s, s.sel);
  if (h < 0) return;
  int off = max(0, s.sel - (h + 1));
  if (dx) {
    int n = s.sel + dx;
    if (n > h && n < sz && s.items[n].k != 'H') s.sel = n;
  }
  if (dy > 0) {
    int nh = h + 1;
    while (nh < sz && s.items[nh].k != 'H') nh++;
    if (nh < sz) { int c = secCount(s, nh); if (c > 0) s.sel = nh + 1 + min(off, c - 1); else if (s.items[nh].d > 0) s.sel = nh; }
  } else if (dy < 0) {
    int ph = h - 1;
    while (ph >= 0 && s.items[ph].k != 'H') ph--;
    if (ph >= 0) { int c = secCount(s, ph); if (c > 0) s.sel = ph + 1 + min(off, c - 1); else if (s.items[ph].d > 0) s.sel = ph; }
  }
}
// Home shelves: fetch the shelf under the cursor and its two neighbours, drop far ones to keep RAM bounded.
static void trimHome(Screen& s, int cur, int nh, int ph) {
  int best = -1, bd = -1;
  for (int i = 0; i < (int)s.items.size(); i++)
    if (s.items[i].k == 'H' && i != cur && i != nh && i != ph && secCount(s, i) > 0) {
      int d = abs(i - cur);
      if (d > bd) { bd = d; best = i; }
    }
  if (best < 0) return;
  int c = secCount(s, best);
  s.items.erase(s.items.begin() + best + 1, s.items.begin() + best + 1 + c);
  if (s.sel > best) s.sel -= c;
  if (s.lastHdr > best) s.lastHdr -= c;
}
// While nothing else is going on, download the covers of the list on screen into the SD cache, nearest first.
// RAM is not touched (a job just writes the file), so scrolling later is instant even far from where you are.
static uint32_t pfAt = 0;
static void idlePrefetch() {
  if (!sdOk || appState != ST_RUN || busyJobs > 0 || millis() < pfAt || millis() < pfPause || tab > T_LIB || menuOpen) return;
  if (uxQueueSpacesAvailable(jobQ) < 8) return;
  Screen& s = cur();
  if (s.spilled || s.items.empty() || s.sel < 0) return;
  int sz = (s.lay == LAY_HOME || s.lay == LAY_SHELF) ? 64 : (s.lay == LAY_ROWS ? 30 : 0);
  if (!sz) return;
  int n = s.items.size();
  for (int d = 0; d < 80; d++) {  // 0, -1, +1, -2, +2 ... around the selection
    int idx = s.sel + ((d & 1) ? -((d + 1) / 2) : d / 2);
    if (idx < 0 || idx >= n) continue;
    Item& it = s.items[idx];
    if (it.k == 'H' || !it.h[0] || it.th) continue;
    it.th = 1;
    Job j;
    memset(&j, 0, sizeof(j));
    j.t = J_THUMB;
    j.mode = 1;
    j.sz = sz;
    snprintf(j.key, sizeof(j.key), "%s_%d", it.h, sz);
    postJob(j);
    pfAt = millis() + ((np.out == 'c' && audioSt == 2) ? 700 : 200);  // gentler while the Cardputer streams the music
    return;
  }
}
static void ensureHomeSections() {
  if (tab != T_HOME || stk[T_HOME].size() != 1 || secBusy || millis() < secFail) return;
  Screen& s = stk[T_HOME][0];
  if (s.spilled || s.items.empty() || strcmp(s.path, "/home") != 0 || s.sel < 0 || s.sel >= (int)s.items.size()) return;
  int h = hdrOf(s, s.sel);
  if (h < 0) return;
  int nh = h + 1, sz = s.items.size();
  while (nh < sz && s.items[nh].k != 'H') nh++;
  if (nh >= sz) nh = -1;
  int ph = h - 1;
  while (ph >= 0 && s.items[ph].k != 'H') ph--;
  int cand[3] = {h, nh, ph};
  for (int c : cand) {
    if (c < 0 || s.items[c].d <= 0 || secCount(s, c) > 0) continue;
    int g = 0, i = 0;
    if (sscanf(s.items[c].id, "%d:%d", &g, &i) != 2) continue;
    if (uxQueueSpacesAvailable(jobQ) < 4) return;
    if (s.items.size() + s.items[c].d > s.items.capacity()) {  // make room by dropping the farthest loaded shelf
      trimHome(s, h, nh, ph);
      if (s.items.size() + s.items[c].d > s.items.capacity()) return;
      h = hdrOf(s, s.sel);
      c = -1;
      for (int q = 0; q < (int)s.items.size(); q++) if (s.items[q].k == 'H') { int gg = 0, ii = 0; if (sscanf(s.items[q].id, "%d:%d", &gg, &ii) == 2 && gg == g && ii == i) { c = q; break; } }
      if (c < 0) return;
    }
    Job j;
    memset(&j, 0, sizeof(j));
    j.t = J_SEC;
    snprintf(j.path, sizeof(j.path), "/homesec?g=%d&i=%d", g, i);
    strlcpy(j.key, s.items[c].id, sizeof(j.key));
    secBusy = true;
    postJob(j);
    return;
  }
}
static void loadMoreIfNear(Screen& s, int near) {  // next page of a long playlist / library
  if (s.nextOff < 0 || moreBusy || (int)s.items.size() - 1 - s.sel > near) return;
  if (uxQueueSpacesAvailable(jobQ) < 4) return;
  Job j;
  memset(&j, 0, sizeof(j));
  j.t = J_MORE; j.tab = tab; j.idx = stk[tab].size() - 1;
  snprintf(j.path, sizeof(j.path), "%s%co=%d", s.path, strchr(s.path, '?') ? '&' : '?', s.nextOff);
  moreBusy = true;
  postJob(j);
  s.nextOff = -1;
}
static void moveSel(int dx, int dy) {
  if (menuOpen) { if (dy) menuSel = (menuSel + dy + 4) % 4; dirty = true; return; }
  if (tab == T_PLAYER) {
    if (pview == PV_QUEUE) { if (dy) qscr.sel = constrain(qscr.sel + dy, 0, max(0, (int)qscr.items.size() - 1)); }
    else if (pview == PV_LYRICS) { if (dy) { lyrScroll += dy; changeVol(-dy); } }
    else if (dy) changeVol(-dy);
    dirty = true;
    return;
  }
  Screen& s = cur();
  int sz = s.items.size();
  if (!sz) return;
  if (s.lay == LAY_HOME) homeMove(s, dx, dy);
  else if (s.lay == LAY_TILES || s.lay == LAY_ICONS) s.sel = constrain(s.sel + dx + dy * 3, 0, sz - 1);
  else if (s.lay == LAY_SHELF) {  // left/right one cover, up/down a page of 4
    s.sel = constrain(s.sel + dx + dy * 4, 0, sz - 1);
    loadMoreIfNear(s, 8);
  }
  else if (dy) {
    int n = s.sel + dy;
    while (n >= 0 && n < sz && s.items[n].k == 'H') n += dy;
    if (n >= 0 && n < sz) s.sel = n;
    loadMoreIfNear(s, 4);
  }
  dirty = true;
}
static void jumpLetter(char c) {
  if (tab == T_PLAYER) return;
  Screen& s = cur();
  char u = toupper(c);
  for (size_t i = 0; i < s.items.size(); i++)
    if (s.items[i].k != 'H' && s.items[i].t[0] && toupper(s.items[i].t[0]) == u) { s.sel = i; break; }
  jumpCh = u;
  jumpUntil = millis() + 700;
}
static void toggleAZ() {
  if (tab == T_PLAYER) return;
  Screen& s = cur();
  if (s.lay != LAY_ROWS) return;
  s.az = !s.az;
  std::vector<Item> v;
  for (auto& it : s.items) if (it.k != 'H') v.push_back(it);
  if (s.az) std::stable_sort(v.begin(), v.end(), [](const Item& a, const Item& b) { return strcasecmp(a.t, b.t) < 0; });
  else std::stable_sort(v.begin(), v.end(), [](const Item& a, const Item& b) { return a.ord < b.ord; });
  s.items = v;
  s.sel = 0; s.top = 0;
  toast(s.az ? "Sorted A-Z" : "Original order");
}
static void openMenuFor(const Item& it) {
  if (it.k != 's') { toast("Menu: songs only"); return; }
  menuItem = it; menuSel = 0; menuOpen = true;
}
static void doSearch() {
  char enc[130], path[170];
  urlEnc(query, enc, sizeof(enc));
  snprintf(path, sizeof(path), "/search?q=%s&f=%s", enc, FILT[filt]);
  jobScreen(T_HOME, 0, path, "Results", LAY_ROWS, 1);  // results open as a screen on Home; Back returns
  searchOpen = false;
}
static bool isTyping() {
  return tab == T_HOME && searchOpen && !menuOpen && stk[T_HOME].size() == 1;
}
static void switchTab(int t) {
  tab = t;
  pview = PV_MAIN;
  menuOpen = false;
  searchOpen = false;
  if (t == T_SEARCH && stk[T_SEARCH][0].items.empty() && !stk[T_SEARCH][0].spilled && busyJobs == 0) jobScreen(T_SEARCH, 1, "/moods", "Genres", LAY_TILES, 0);
  dirty = true;
}
static void goBack() {
  if (tab == T_PLAYER) {
    if (pview != PV_MAIN) pview = PV_MAIN; else switchTab(T_HOME);
  } else if (searchOpen) {
    searchOpen = false;
  } else if (stk[tab].size() > 1) {
    stk[tab].pop_back();
    Screen& t = stk[tab].back();
    if (t.spilled && !unspillScreen(t, tab, (int)stk[tab].size() - 1)) jobScreen(tab, 3, t.path, t.title, t.lay, t.kind);
  }
  dirty = true;
}
static void ensureLyrics() {
  NowPlaying n = snap();
  if (!n.id[0]) return;
  if (strcmp(lyrFor, n.id) == 0 && lyrLoaded) return;
  if (strcmp(lyrFor, n.id) == 0 && !lyrLoaded && busyJobs > 0) return;  // already asked
  cpy(lyrFor, sizeof(lyrFor), n.id);
  lyr.clear();
  lyrLoaded = false;
  Job j;
  memset(&j, 0, sizeof(j));
  j.t = J_LYRICS;
  snprintf(j.path, sizeof(j.path), "/lyrics?id=%s", n.id);
  postJob(j);
}
static void activate() {
  if (menuOpen) {
    menuOpen = false;
    char b[60];
    if (menuSel == 0) { snprintf(b, sizeof(b), "c=addq&id=%s&next=1", menuItem.id); jobCmd(b); toast("Plays next"); }
    else if (menuSel == 1) { snprintf(b, sizeof(b), "c=addq&id=%s", menuItem.id); jobCmd(b); toast("Added to queue"); }
    else if (menuSel == 2) { snprintf(b, sizeof(b), "c=radio&id=%s", menuItem.id); jobCmd(b); toast("Radio started"); }
    return;
  }
  if (tab == T_PLAYER) {
    if (pview == PV_QUEUE && !qscr.items.empty()) {
      char b[40];
      snprintf(b, sizeof(b), "c=playidx&v=%u", (unsigned)qscr.items[qscr.sel].ord);
      jobCmd(b);
      pview = PV_MAIN;
    } else jobCmd("c=toggle");
    return;
  }
  Screen& s = cur();
  if (s.items.empty()) return;
  if (s.items[s.sel].k == 'H') return;
  openItem(s, s.sel);
}

// ============================================================ keys
static bool hasChar(const std::vector<char>& w, char c) { for (char x : w) if (x == c) return true; return false; }
static void wakeScreen() { screenOff = false; M5Cardputer.Display.setBrightness(bright); dirty = true; }
static void handleKeys() {
  auto& kb = M5Cardputer.Keyboard;
  if (!(kb.isChange() && kb.isPressed())) return;
  auto ks = kb.keysState();
  lastKeyMs = millis();
  if (screenOff) { wakeScreen(); return; }
  dirty = true;
  if (helpOn) { helpOn = false; return; }
  bool typing = isTyping();
  if (ks.tab && !typing) { switchTab((tab + 1) % 4); return; }
  if (typing) {
    if (ks.fn && hasChar(ks.word, 'h')) { helpOn = true; return; }
    if (ks.tab) { filt = (filt + 1) % 5; return; }  // (Tab is handled above: only reached when it is not a tab switch)
    int len = strlen(query);
    for (char c : ks.word) {
      if (c == '`') { searchOpen = false; return; }
      if ((c == 'f' || c == 'F') && len == 0) { searchOpen = false; return; }  // F again on an empty box closes it
      if (c >= 32 && c < 127 && len < 40) { query[len++] = c; query[len] = 0; }
    }
    if (ks.del) { if (len) query[len - 1] = 0; else searchOpen = false; }
    if (ks.enter) { if (len) doSearch(); else searchOpen = false; }
    return;
  }
  if (ks.enter) { activate(); return; }
  if (ks.del) {
    if (menuOpen) menuOpen = false;
    else goBack();
    return;
  }
  bool space = ks.space || hasChar(ks.word, ' ');
  if (space) { jobCmd("c=toggle"); return; }
  for (char c : ks.word) {
    if (c == ';' || c == '.') continue;  // handled by pollNav (with key repeat)
    if (c >= 'A' && c <= 'Z') { jumpLetter(c); continue; }
    switch (c) {
      case 'h': helpOn = true; break;
      case '`': if (menuOpen) menuOpen = false; else goBack(); break;
      case ',':
        if (tab == T_PLAYER && pview == PV_MAIN) seekRel(-10);
        else if (tab == T_PLAYER && pview == PV_LYRICS) { lyrOffset -= 250; overlay("Sync", (int)(lyrOffset / 250) + 8, 16); }
        else if (tab == T_PLAYER) goBack();
        else if (cur().lay == LAY_ROWS) goBack();
        else moveSel(-1, 0);
        break;
      case '/':
        if (tab == T_PLAYER && pview == PV_MAIN) seekRel(10);
        else if (tab == T_PLAYER && pview == PV_LYRICS) { lyrOffset += 250; overlay("Sync", (int)(lyrOffset / 250) + 8, 16); }
        else if (tab == T_PLAYER) activate();
        else if (cur().lay == LAY_ROWS) activate();
        else moveSel(1, 0);
        break;
      case 'n': jobCmd("c=next"); break;
      case 'p': jobCmd("c=prev"); break;
      case '=': case '+': changeVol(1); break;
      case '-': case '_': changeVol(-1); break;
      case '[': changeBright(-1); break;
      case ']': changeBright(1); break;
      case 's': jobCmd("c=shuffle"); toast("Shuffle"); break;
      case 'r': jobCmd("c=repeat"); toast("Repeat"); break;
      case 'o': {
        NowPlaying n = snap();
        jobCmd(n.out == 'p' ? "c=output&v=card" : "c=output&v=phone");
        toast(n.out == 'p' ? "Sound on Cardputer" : "Sound on phone");
        break;
      }
      case 'v':  // Player: round spinning disc <-> rectangular cover
        if (tab == T_PLAYER && pview == PV_MAIN) {
          discMode = !discMode;
          discRetryAt = 0;
          if (!discMode) destroyDisc();
          prefs.putInt("disc", discMode ? 1 : 0);
          overlayUntil = 0;
          toast(discMode ? "Disc view" : "Cover view");
          dirty = true;
        }
        break;
      case 'l': switchTab(T_PLAYER); pview = pview == PV_LYRICS ? PV_MAIN : PV_LYRICS; if (pview == PV_LYRICS) ensureLyrics(); break;
      case 'q': {
        switchTab(T_PLAYER);
        pview = pview == PV_QUEUE ? PV_MAIN : PV_QUEUE;
        if (pview == PV_QUEUE) { Job j; memset(&j, 0, sizeof(j)); j.t = J_QUEUE; postJob(j); }
        break;
      }
      case 'a': toggleAZ(); break;
      case 'f':  // open the search box (Home only)
        if (tab == T_HOME && stk[T_HOME].size() == 1) { searchOpen = true; query[0] = 0; }
        break;
      case 'm':
        if (tab == T_PLAYER) {
          NowPlaying n = snap();
          if (n.id[0]) { Item it; memset(&it, 0, sizeof(it)); cpy(it.id, sizeof(it.id), n.id); cpy(it.t, sizeof(it.t), n.t); it.k = 's'; openMenuFor(it); }
        } else if (!cur().items.empty()) openMenuFor(cur().items[cur().sel]);
        break;
      case '1': switchTab(T_HOME); break;
      case '2': switchTab(T_SEARCH); break;
      case '3': switchTab(T_LIB); break;
      case '4': switchTab(T_PLAYER); break;
      default: break;
    }
  }
}
static void pollNav() {  // ';' up, '.' down, hold to repeat
  auto& kb = M5Cardputer.Keyboard;
  if (isTyping() || screenOff || helpOn) return;
  int dir = 0;
  if (kb.isKeyPressed(';')) dir = -1; else if (kb.isKeyPressed('.')) dir = 1;
  static int last = 0;
  static uint32_t t0 = 0, tr = 0;
  if (dir != last) { last = dir; t0 = tr = millis(); if (dir) moveSel(0, dir); }
  else if (dir && millis() - t0 > 350 && millis() - tr > 80) { tr = millis(); moveSel(0, dir); }
  // ',' '/' : hold to keep scrolling along shelves, grids and tiles (on plain lists they mean back / open)
  int dx = 0;
  if (tab != T_PLAYER && !menuOpen && cur().lay != LAY_ROWS) {
    if (kb.isKeyPressed(',')) dx = -1; else if (kb.isKeyPressed('/')) dx = 1;
  }
  static int lastX = 0;
  static uint32_t x0 = 0, xr = 0;
  if (dx != lastX) { lastX = dx; x0 = xr = millis(); }  // first step is done by handleKeys
  else if (dx && millis() - x0 > 320 && millis() - xr > 75) { xr = millis(); moveSel(dx, 0); }
}

// ============================================================ boot
static void initScreens() {
  for (int i = 0; i < 3; i++) { Screen s; stk[i].push_back(s); }
  cpy(stk[T_HOME][0].title, 32, "Home");
  stk[T_HOME][0].lay = LAY_HOME;
  cpy(stk[T_SEARCH][0].title, 32, "Genres");
  stk[T_SEARCH][0].lay = LAY_TILES;
  cpy(stk[T_LIB][0].title, 32, "Library");
  stk[T_LIB][0].lay = LAY_ICONS;
  struct L { const char* t; const char* id; int g; };
  const L lb[] = {{"Playlists", "/libplaylists", 0}, {"Liked", "/playlist?id=LM", 1}, {"Songs", "/libsongs", 2},
                  {"Albums", "/libalbums", 3}, {"Artists", "/libartists", 4}, {"History", "/history", 5},
                  {"Wi-Fi", "!wifi", 6}, {"Power off", "!off", 7}};
  for (auto& l : lb) {
    Item it;
    memset(&it, 0, sizeof(it));
    cpy(it.t, sizeof(it.t), l.t);
    cpy(it.id, sizeof(it.id), l.id);
    it.k = 'e';
    it.d = l.g;
    stk[T_LIB][0].items.push_back(it);
  }
}
static void wifiWatch() {
  static uint32_t lostAt = 0, lastCheck = 0;
  if (millis() - lastCheck < 3000) return;
  lastCheck = millis();
  if (WiFi.status() == WL_CONNECTED) { lostAt = 0; return; }
  if (!lostAt) lostAt = millis();
  toast("Wi-Fi lost, reconnecting...");
  if (millis() - lostAt > 6000) WiFi.reconnect();
  if (millis() - lostAt > 40000) {  // give up on the old connection: scan and pick a known network
    if (!connectKnown()) wifiPicker(false);
    lostAt = 0;
  }
}

static void wipeDir(const char* dir) {  // deletes the files (and files in sub-folders); folders stay
  if (!sdOk) return;
  File d = SD.open(dir);
  if (!d) return;
  char path[96];
  for (int n = 0; n < 600; n++) {
    File f = d.openNextFile();
    if (!f) break;
    bool isDir = f.isDirectory();
    snprintf(path, sizeof(path), "%s/%s", dir, f.name());
    f.close();
    if (isDir) wipeDir(path); else SD.remove(path);
  }
  d.close();
}
void setup() {
  auto cfg = M5.config();
  M5Cardputer.begin(cfg, true);
  M5Cardputer.Display.setRotation(1);
  uiMux = xSemaphoreCreateMutex();
  npMux = xSemaphoreCreateMutex();
  sdMux = xSemaphoreCreateMutex();
  jobQ = xQueueCreate(14, sizeof(Job));
  np.out = 'c';
  prefs.begin("tt", false);
  std::set_new_handler(noMemHandler);
  vol = constrain(prefs.getInt("vol", 8), 0, volMax);
  discMode = prefs.getInt("disc", 0) != 0;
  bright = prefs.getInt("br", 120);
  M5Cardputer.Display.setBrightness(bright);
  applyVol();
  // Repeated crashes in a row (panic / watchdog / brown-out): clear the caches once, they are the only thing
  // that could be damaged. Counter is reset after 45 s of normal running.
  {
    esp_reset_reason_t rr0 = esp_reset_reason();
    bool bad = rr0 == ESP_RST_PANIC || rr0 == ESP_RST_INT_WDT || rr0 == ESP_RST_TASK_WDT || rr0 == ESP_RST_WDT || rr0 == ESP_RST_BROWNOUT;
    int old = prefs.getInt("crash", 0);
    crashCount = bad ? old + 1 : 0;
    if (crashCount != old) prefs.putInt("crash", crashCount);
  }
  cv.setColorDepth(16);
  cv.createSprite(W, H);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_15dBm);  // lower radio peaks: fewer brown-outs on battery
  strlcpy(tokBuf, prefs.getString("tok", "").c_str(), sizeof(tokBuf));

  splash("Starting...", "");
  delay(700);
  SPI.begin(40, 39, 14, 12);  // SD card pins on the Cardputer
  sdOk = SD.begin(12, SPI, 20000000) || SD.begin(12, SPI, 10000000) || SD.begin(12, SPI, 4000000);
  if (sdOk) {
    SD.mkdir("/tt"); SD.mkdir("/tt/t3"); SD.mkdir("/tt/sc");
    wipeDir("/tt/sc");  // parked screens only make sense inside one session: never trust leftovers
    if (crashCount >= 2) {  // it keeps resetting: start with clean caches
      splash("Cleaning cache...", "after repeated resets");
      wipeDir("/tt/t3");  // (the 256 sub-folders stay, their files go)
      crashCount = 0;
      prefs.putInt("crash", 0);
    }
  }

  if (!connectKnown()) wifiPicker(false);
  for (;;) {
    splash("Finding your phone...", "Open Turtletone app");
    if (discoverServer()) break;
    splash("Phone not found", "same Wi-Fi? app open?");
    delay(2500);
  }
  strlcpy(baseBuf, serverBase, sizeof(baseBuf));
  initScreens();
  xTaskCreatePinnedToCore(audioTask, "audio", 8192, NULL, 5, NULL, 0);
  xTaskCreatePinnedToCore(workerTask, "worker", 12288, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(stateTask, "state", 8192, NULL, 2, NULL, 0);

  if (tokBuf[0] == 0) { goPairing(""); return; }
  splash("Signing in...", "");
  JsonDocument doc;
  if (getJson("/whoami", doc, 8000) == 401) { goPairing("Session expired. Pair again."); return; }
  appState = ST_RUN;
  homeAt = millis();
  jobScreen(T_HOME, 1, "/home", "Home", LAY_HOME, 0);
  dirty = true;
}

void loop() {
  M5Cardputer.update();
  if (M5Cardputer.BtnA.wasPressed()) {  // GO button: screen off / on
    if (screenOff) wakeScreen();
    else { screenOff = true; M5Cardputer.Display.setBrightness(0); }
  }
  if (appState == ST_PAIR) { pairLoop(); delay(5); return; }
  if (appState != ST_RUN) return;
  if (needRepair) { needRepair = false; goPairing("Session expired. Pair again."); return; }
  wifiWatch();
  xSemaphoreTake(uiMux, portMAX_DELAY);
  handleKeys();
  pollNav();
  if (stateChanged) {
    stateChanged = false;
    dirty = true;
    NowPlaying n = snap();
    if (strcmp(n.id, lyrFor) != 0) { lyr.clear(); lyrLoaded = false; lyrScroll = 0; lyrFor[0] = 0; if (tab == T_PLAYER && pview == PV_LYRICS) ensureLyrics(); }
  }
  if (tab == T_PLAYER && pview == PV_LYRICS && !lyrLoaded) ensureLyrics();
  for (int t = 0; t < 3; t++)  // never let a stale selection point outside its list (one of the crash sources)
    for (auto& sc : stk[t]) if (!sc.spilled && sc.sel >= (int)sc.items.size()) sc.sel = sc.items.empty() ? 0 : (int)sc.items.size() - 1;
  if (tab == T_HOME && stk[T_HOME].size() == 1 && !searchOpen && !menuOpen && appState == ST_RUN &&
      busyJobs == 0 && millis() - homeAt > HOME_REFRESH_MS && millis() - lastKeyMs > 3000) {
    homeAt = millis();  // set first so a failed refresh is retried only after the next interval
    jobScreen(T_HOME, 4, "/home", "Home", LAY_HOME, 0);
  }
  if (volIn >= 0) {  // the phone changed its volume (or answered): follow it
    int v = volIn, vm = volInMax;
    volIn = -1;
    if (vm > 0 && vm != volMax) { vol = constrain(vol * vm / max(1, volMax), 0, vm); volMax = vm; }
    if (millis() > volHold && v != vol) {
      vol = constrain(v, 0, volMax);
      applyVol();
      overlay("Volume", vol, volMax);
      volSaveAt = millis() + 2000;
    }
  }
  if (volSendPending && millis() - volSendAt > 120) {
    volSendPending = false;
    volSendAt = millis();
    char q[24];
    snprintf(q, sizeof(q), "c=vol&v=%d", vol);
    jobCmd(q);
  }
  if (volSaveAt && millis() > volSaveAt) { volSaveAt = 0; prefs.putInt("vol", vol); }
  if (crashCount && millis() > 45000) { crashCount = 0; prefs.putInt("crash", 0); }
  ensureHomeSections();
  idlePrefetch();
  static uint32_t lastHeap = 0;
  if (millis() - lastHeap > 2000) {  // memory guard: never let the heap run dry
    lastHeap = millis();
    uint32_t fh = ESP.getFreeHeap();
    if (fh < 20000) thEvict(true); else if (fh < 42000) thEvict(false);
  }
  if (!screenOff) {
    bool playing = np.play;
    uint32_t tick = (tab == T_PLAYER && pview == PV_LYRICS && lyrSynced) ? 200 : (playing ? 500 : 1000);
    if (millis() < toastUntil || millis() < overlayUntil || busyJobs > 0 || isTyping()) tick = min(tick, (uint32_t)250);
    if (dirty || millis() - lastDraw > tick) draw();
  }
  xSemaphoreGive(uiMux);
  delay(dirty ? 1 : 6);  // while something slides, no idle gap between frames
}
