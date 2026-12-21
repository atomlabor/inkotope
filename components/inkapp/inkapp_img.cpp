// Bilder von der SD-Karte (JPEG, PNG, BMP) für die InkApp-Laufzeit: einpassen, Graustufen,
// Floyd-Steinberg auf Schwarzweiß, Ergebnis als Ebene (ctx.layers) für g:image().
#include "inkapp_sd.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cstring>
#include <new>

#if __has_include(<JPEGDEC.h>)
#include <JPEGDEC.h>
#define INKAPP_JPEG 1
#endif
#if __has_include(<pngle.h>)
#include <pngle.h>
#define INKAPP_PNG 1
#endif

namespace esphome {
namespace inkapp {

static const char *const TAG = "inkapp.bild";

template<class T> static T *ps_alloc_(size_t n) {
#ifdef USE_ESP32
  void *p = heap_caps_calloc(n, sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p == nullptr)
    p = heap_caps_calloc(n, sizeof(T), MALLOC_CAP_8BIT);
#else
  void *p = calloc(n, sizeof(T));
#endif
  return static_cast<T *>(p);
}

// Sammelt Pixel der Quelle (beliebig groß) gemittelt in das Zielraster
struct Sink {
  int sw{0}, sh{0};    // Quelle (nach Drehung)
  int rw{0}, rh{0};    // Quelle roh (vor Drehung)
  int tw{0}, th{0};    // Ziel
  int orient{1};       // EXIF 1..8
  bool fill{false};    // true: Ziel ganz bedecken (danach mittig zuschneiden)
  int ow{0}, oh{0};    // Originalgröße (nach Drehung)
  // Sparsam: 3 Byte je Zielpixel statt 6 (vorher uint32 + uint16). Bei 800×480 sind das
  // 768 KB + 384 KB statt 1,5 MB + 768 KB am Stück – wichtig, wenn das PSRAM zerstückelt ist.
  uint16_t *sum{nullptr};
  uint8_t *cnt{nullptr};
  int *mapx{nullptr}, *mapy{nullptr};
  uint32_t rows{0};

  bool setup(int raw_w, int raw_h, int maxw, int maxh, int orientation) {
    rw = raw_w;
    rh = raw_h;
    orient = orientation;
    if (orient < 1 || orient > 8)
      orient = 1;
    bool swap = orient >= 5;
    sw = swap ? rh : rw;
    sh = swap ? rw : rh;
    if (sw <= 0 || sh <= 0)
      return false;
    double s = fill ? std::max((double) maxw / sw, (double) maxh / sh)
                    : std::min((double) maxw / sw, (double) maxh / sh);
    if (s > 1.0)
      s = std::min(s, 4.0);  // kleine Bilder höchstens vierfach vergrößern
    tw = std::max(1, (int) (sw * s + 0.5));
    th = std::max(1, (int) (sh * s + 0.5));
    if (fill) {   // beim Füllen darf eine Seite überstehen, aber nicht ausufern
      tw = std::min(tw, maxw * 3);
      th = std::min(th, maxh * 3);
    } else {
      tw = std::min(tw, maxw);
      th = std::min(th, maxh);
    }
    sum = ps_alloc_<uint16_t>((size_t) tw * th);
    cnt = ps_alloc_<uint8_t>((size_t) tw * th);
    mapx = ps_alloc_<int>(sw);
    mapy = ps_alloc_<int>(sh);
    if (!sum || !cnt || !mapx || !mapy)
      return false;
    for (int x = 0; x < sw; x++)
      mapx[x] = std::min(tw - 1, (int) ((int64_t) x * tw / sw));
    for (int y = 0; y < sh; y++)
      mapy[y] = std::min(th - 1, (int) ((int64_t) y * th / sh));
    return true;
  }
  ~Sink() {
    free(sum);
    free(cnt);
    free(mapx);
    free(mapy);
  }
  // Pixel in Rohkoordinaten
  inline void put(int x, int y, uint8_t g) {
    if (x < 0 || y < 0 || x >= rw || y >= rh)
      return;
    int ox = x, oy = y;
    // alle acht EXIF-Ausrichtungen (2/4/5/7 = gespiegelt, z. B. Selfies)
    switch (orient) {
      case 2: ox = rw - 1 - x; break;
      case 3: ox = rw - 1 - x; oy = rh - 1 - y; break;
      case 4: oy = rh - 1 - y; break;
      case 5: ox = y; oy = x; break;
      case 6: ox = rh - 1 - y; oy = x; break;
      case 7: ox = rh - 1 - y; oy = rw - 1 - x; break;
      case 8: ox = y; oy = rw - 1 - x; break;
      default: break;
    }
    if (ox < 0 || oy < 0 || ox >= sw || oy >= sh)
      return;
    size_t i = (size_t) mapy[oy] * tw + mapx[ox];
    if (cnt[i] < 255 && sum[i] <= 65535 - 255) {   // bei sehr großen Quellen reicht die Stichprobe
      sum[i] += g;
      cnt[i]++;
    }
  }
  // Ziel ausfüllen (bei Vergrößerung bleiben Lücken: vom Nachbarn übernehmen).
  // Ergebnis landet in cnt (kein zusätzlicher Puffer nötig); gibt cnt als Graustufenbild zurück.
  uint8_t *finish() {
    const size_t n = (size_t) tw * th;
    for (size_t i = 0; i < n; i++) sum[i] = cnt[i] ? (uint16_t) (sum[i] / cnt[i]) : 0xFFFF;
    for (int y = 0; y < th; y++) {
      for (int x = 0; x < tw; x++) {
        size_t i = (size_t) y * tw + x;
        uint16_t v = sum[i];
        if (v == 0xFFFF) {
          int sx = std::min(sw - 1, (int) ((int64_t) x * sw / tw));
          int sy = std::min(sh - 1, (int) ((int64_t) y * sh / th));
          size_t j = (size_t) mapy[sy] * tw + mapx[sx];
          v = sum[j] == 0xFFFF ? 255 : sum[j];
        }
        cnt[i] = (uint8_t) v;
      }
    }
    return cnt;
  }
};

static inline uint8_t lum_(uint8_t r, uint8_t g, uint8_t b) { return (uint8_t) ((r * 77 + g * 150 + b * 29) >> 8); }

// ---------------------------------------------------------------- JPEG

#ifdef INKAPP_JPEG
static int jpeg_draw_(JPEGDRAW *d) {
  auto *s = static_cast<Sink *>(d->pUser);
  const uint8_t *p = reinterpret_cast<const uint8_t *>(d->pPixels);
  for (int y = 0; y < d->iHeight; y++) {
    for (int x = 0; x < d->iWidthUsed; x++)
      s->put(d->x + x, d->y + y, p[y * d->iWidth + x]);
  }
  if ((++s->rows & 7) == 0)
    App.feed_wdt();
  return 1;
}

static bool decode_jpeg_(PsString &data, int maxw, int maxh, Sink &sink, std::string &err) {
  void *mem = ps_alloc_<uint8_t>(sizeof(JPEGDEC));
  if (mem == nullptr) {
    err = "kein Speicher";
    return false;
  }
  auto *j = new (mem) JPEGDEC();
  bool ok = false;
  if (!j->openRAM(reinterpret_cast<uint8_t *>(&data[0]), (int) data.size(), jpeg_draw_)) {
    err = "JPEG nicht lesbar";
  } else {
    int w = j->getWidth(), h = j->getHeight();
    int orient = j->getOrientation();
    if (orient < 1 || orient > 8)
      orient = 1;
    bool swap = orient >= 5;
    int fw = swap ? h : w, fh = swap ? w : h;
    // so stark verkleinern lassen, dass es gerade noch größer als das Ziel bleibt
    int opt = 0, div = 1;
    double need = sink.fill ? std::max((double) maxw / fw, (double) maxh / fh)
                            : std::min((double) maxw / fw, (double) maxh / fh);
    if (need <= 1.0 / 8) { opt = JPEG_SCALE_EIGHTH; div = 8; }
    else if (need <= 1.0 / 4) { opt = JPEG_SCALE_QUARTER; div = 4; }
    else if (need <= 1.0 / 2) { opt = JPEG_SCALE_HALF; div = 2; }
    if (j->getJPEGType() == JPEG_MODE_PROGRESSIVE) { opt = JPEG_SCALE_EIGHTH; div = 8; }
    sink.ow = fw;
    sink.oh = fh;
    j->setPixelType(EIGHT_BIT_GRAYSCALE);
    j->setUserPointer(&sink);
    ESP_LOGI(TAG, "JPEG %dx%d, Drehung %d, Maßstab 1/%d", w, h, orient, div);
    if (!sink.setup((w + div - 1) / div, (h + div - 1) / div, maxw, maxh, orient)) {
      err = "kein Speicher";
    } else if (j->decode(0, 0, opt) != 1) {
      err = "JPEG-Fehler " + std::to_string(j->getLastError());
    } else {
      ok = true;
    }
    j->close();
  }
  j->~JPEGDEC();
  free(mem);
  return ok;
}
#endif

// ---------------------------------------------------------------- PNG

#ifdef INKAPP_PNG
struct PngCtx {
  Sink *sink;
  int maxw, maxh;
  bool ok;
  uint32_t n;
  bool zu_gross{false};
  uint32_t w{0}, h{0};
};
static void png_init_(pngle_t *p, uint32_t w, uint32_t h) {
  auto *c = static_cast<PngCtx *>(pngle_get_user_data(p));
  c->w = w;
  c->h = h;
  if ((uint64_t) w * h > 6000000ULL) {   // PNG wird ohne Vorskalierung Pixel für Pixel dekodiert
    c->zu_gross = true;
    c->ok = false;
    return;
  }
  c->ok = c->sink->setup((int) w, (int) h, c->maxw, c->maxh, 1);
}
static void png_draw_(pngle_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t rgba[4]) {
  auto *c = static_cast<PngCtx *>(pngle_get_user_data(p));
  if (!c->ok)
    return;
  // Transparenz auf Weiß
  uint8_t g = lum_(rgba[0], rgba[1], rgba[2]);
  g = (uint8_t) ((g * rgba[3] + 255 * (255 - rgba[3])) / 255);
  for (uint32_t yy = 0; yy < h; yy++)
    for (uint32_t xx = 0; xx < w; xx++)
      c->sink->put((int) (x + xx), (int) (y + yy), g);
  if ((++c->n & 0x3fff) == 0)
    App.feed_wdt();
}

static bool decode_png_(PsString &data, int maxw, int maxh, Sink &sink, std::string &err) {
  pngle_t *p = pngle_new();
  if (p == nullptr) {
    err = "kein Speicher";
    return false;
  }
  PngCtx c{&sink, maxw, maxh, false, 0};
  uint32_t t_png = millis();
  pngle_set_user_data(p, &c);
  pngle_set_init_callback(p, png_init_);
  pngle_set_draw_callback(p, png_draw_);
  size_t pos = 0;
  bool ok = true;
  while (pos < data.size()) {
    size_t n = std::min<size_t>(1024, data.size() - pos);
    int r = pngle_feed(p, data.data() + pos, n);
    if (r < 0) {
      err = std::string("PNG-Fehler: ") + pngle_error(p);
      ok = false;
      break;
    }
    if (r == 0)
      break;
    pos += r;
    if (c.zu_gross) {
      char b[120];
      snprintf(b, sizeof(b), "PNG zu groß (%ux%u). Bitte als JPG speichern oder über die Weboberfläche verkleinert hochladen",
               (unsigned) c.w, (unsigned) c.h);
      err = b;
      ok = false;
      break;
    }
    if (millis() - t_png > 20000) {
      err = "PNG braucht zu lange (über 20 s) – bitte als JPG speichern";
      ok = false;
      break;
    }
    if ((pos & 0xffff) < 1024)
      App.feed_wdt();
  }
  if (ok && !c.ok) {
    err = "PNG unvollständig oder zu groß";
    ok = false;
  }
  pngle_destroy(p);
  return ok;
}
#endif

// ---------------------------------------------------------------- BMP

static bool decode_bmp_(PsString &data, int maxw, int maxh, Sink &sink, std::string &err) {
  const uint8_t *b = reinterpret_cast<const uint8_t *>(data.data());
  size_t n = data.size();
  auto u16 = [&](size_t o) { return o + 2 <= n ? (uint32_t) (b[o] | (b[o + 1] << 8)) : 0u; };
  auto u32 = [&](size_t o) { return o + 4 <= n ? (uint32_t) (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | ((uint32_t) b[o + 3] << 24)) : 0u; };
  if (n < 54 || b[0] != 'B' || b[1] != 'M') {
    err = "kein BMP";
    return false;
  }
  uint32_t off = u32(10), hs = u32(14);
  int32_t w = (int32_t) u32(18), h = (int32_t) u32(22);
  int bpp = u16(28);
  uint32_t comp = u32(30);
  bool top = h < 0;
  if (h < 0)
    h = -h;
  if (w <= 0 || h <= 0 || w > 20000 || h > 20000 || (comp != 0 && comp != 3) ||
      (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)) {
    err = "BMP-Format nicht unterstützt (" + std::to_string(bpp) + " Bit)";
    return false;
  }
  uint8_t pal[256];
  for (int i = 0; i < 256; i++) {
    size_t po = 14 + hs + i * 4;
    pal[i] = po + 3 <= n ? lum_(b[po + 2], b[po + 1], b[po]) : (uint8_t) i;
  }
  size_t stride = (((size_t) w * bpp + 31) / 32) * 4;
  if (off + stride * h > n) {
    err = "BMP unvollständig";
    return false;
  }
  if (!sink.setup(w, h, maxw, maxh, 1)) {
    err = "kein Speicher";
    return false;
  }
  for (int y = 0; y < h; y++) {
    const uint8_t *row = b + off + stride * (top ? y : h - 1 - y);
    for (int x = 0; x < w; x++) {
      uint8_t g;
      switch (bpp) {
        case 1: g = pal[(row[x >> 3] >> (7 - (x & 7))) & 1]; break;
        case 4: g = pal[(row[x >> 1] >> ((x & 1) ? 0 : 4)) & 15]; break;
        case 8: g = pal[row[x]]; break;
        case 16: {
          uint16_t v = row[x * 2] | (row[x * 2 + 1] << 8);
          g = lum_(((v >> 10) & 31) << 3, ((v >> 5) & 31) << 3, (v & 31) << 3);
          break;
        }
        case 24: g = lum_(row[x * 3 + 2], row[x * 3 + 1], row[x * 3]); break;
        default: g = lum_(row[x * 4 + 2], row[x * 4 + 1], row[x * 4]); break;
      }
      sink.put(x, y, g);
    }
    if ((y & 15) == 0)
      App.feed_wdt();
  }
  return true;
}

// ---------------------------------------------------------------- Graustufen -> Schwarzweiß

static void dither_(uint8_t *gray, int w, int h, Canvas *c) {
  // Kontrast strecken (1 %/99 %), damit Fotos auf dem Papier nicht flau werden
  uint32_t hist[256] = {0};
  size_t total = (size_t) w * h;
  for (size_t i = 0; i < total; i++)
    hist[gray[i]]++;
  size_t acc = 0;
  int lo = 0, hi = 255;
  for (int i = 0; i < 256; i++) {
    acc += hist[i];
    if (acc >= total / 100) {
      lo = i;
      break;
    }
  }
  acc = 0;
  for (int i = 255; i >= 0; i--) {
    acc += hist[i];
    if (acc >= total / 100) {
      hi = i;
      break;
    }
  }
  if (hi - lo < 32) {
    lo = 0;
    hi = 255;
  }
  int16_t *err0 = ps_alloc_<int16_t>(w + 2), *err1 = ps_alloc_<int16_t>(w + 2);
  if (err0 == nullptr || err1 == nullptr) {
    free(err0);
    free(err1);
    return;
  }
  for (int y = 0; y < h; y++) {
    memset(err1, 0, (w + 2) * sizeof(int16_t));
    bool rtl = y & 1;  // Schlangenlinie: weniger Muster
    for (int k = 0; k < w; k++) {
      int x = rtl ? w - 1 - k : k;
      int v = ((int) gray[(size_t) y * w + x] - lo) * 255 / (hi - lo);
      v += err0[x + 1] / 16;
      int out = v < 128 ? 0 : 255;
      int e = v - out;
      if (out == 0)
        c->buf_[((size_t) y * w + x) >> 3] |= 1 << (((size_t) y * w + x) & 7);
      int d = rtl ? -1 : 1;
      err0[x + 1 + d] += e * 7;
      err1[x + 1 - d] += e * 3;
      err1[x + 1] += e * 5;
      err1[x + 1 + d] += e * 1;
    }
    std::swap(err0, err1);
    if ((y & 15) == 0)
      App.feed_wdt();
  }
  free(err0);
  free(err1);
}

// ---------------------------------------------------------------- Lua: img_load(pfad, maxw, maxh)

static int fail_(lua_State *L, const std::string &e) {
  lua_pushnil(L);
  lua_pushstring(L, ink_tr(e).c_str());
  return 2;
}

static int decode_push_(lua_State *L, PsString &data, const std::string &path, int maxw, int maxh, uint32_t t0, bool fill = false);

// Laden und Dekodieren laufen in C++ und können Sekunden dauern. Die Zeit nicht von der
// Lua-Zeitgrenze abziehen, sonst bricht die App direkt danach mit "Zeitlimit" ab.
static int gutschreiben_(InkApp *app, uint32_t t0, int r) {
  if (app != nullptr && app->deadline_ != 0) {
    app->deadline_ += millis() - t0;
    if ((int32_t) (app->deadline_ - (millis() + 2000)) < 0)
      app->deadline_ = millis() + 2000;
  }
  return r;
}

int l_img_load(lua_State *L) {
  std::string path = luaL_checkstring(L, 1);
  int maxw = std::max(16, std::min(2400, (int) luaL_optinteger(L, 2, 800)));
  int maxh = std::max(16, std::min(2400, (int) luaL_optinteger(L, 3, 480)));
  const bool fill = lua_toboolean(L, 4);
  InkApp *app = inkapp_current();
  if (app == nullptr || app->layers_.size() >= 48)
    return fail_(L, "limit_exceeded");
  uint32_t t0 = millis();
  PsString data;
  std::string err;
  if (!sd_read(path, data, 0, 12 * 1024 * 1024, err)) {
#ifdef USE_ESP32
    if (err.find("Speicher") != std::string::npos || err.find("memory") != std::string::npos)
      err = "Datei zu groß für den freien Speicher (größter Block " +
            std::to_string(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024) + " KB) – bitte verkleinert hochladen";
#endif
    return gutschreiben_(app, t0, fail_(L, err));
  }
  return gutschreiben_(app, t0, decode_push_(L, data, path, maxw, maxh, t0, fill));
}

// Bild aus einem ZIP/EPUB: img_zip(pfad, off, method, csize, size, crc, maxw, maxh)
int l_img_zip(lua_State *L) {
  std::string path = luaL_checkstring(L, 1);
  uint32_t off = (uint32_t) luaL_checkinteger(L, 2);
  uint16_t method = (uint16_t) luaL_checkinteger(L, 3);
  uint32_t csize = (uint32_t) luaL_checkinteger(L, 4);
  uint32_t size = (uint32_t) luaL_checkinteger(L, 5);
  uint32_t crc = (uint32_t) luaL_optinteger(L, 6, 0);
  int maxw = std::max(16, std::min(2400, (int) luaL_optinteger(L, 7, 800)));
  int maxh = std::max(16, std::min(2400, (int) luaL_optinteger(L, 8, 480)));
  InkApp *app = inkapp_current();
  if (app == nullptr || app->layers_.size() >= 48)
    return fail_(L, "limit_exceeded");
  uint32_t t0 = millis();
  PsString data;
  std::string err;
  if (!sd_zip_read(path, off, method, csize, size, crc, data, err))
    return gutschreiben_(app, t0, fail_(L, err));
  return gutschreiben_(app, t0, decode_push_(L, data, path, maxw, maxh, t0));
}

static int decode_push_(lua_State *L, PsString &data, const std::string &path, int maxw, int maxh, uint32_t t0, bool fill) {
  InkApp *app = inkapp_current();
  std::string err;
  if (data.size() < 8)
    return fail_(L, "Datei leer");
  const uint8_t *b = reinterpret_cast<const uint8_t *>(data.data());
  // Bei Speichermangel mit kleinerem Ziel erneut versuchen (100 %, 75 %, 50 %)
  static const int stufen[] = {100, 75, 50};
  Sink *sink = nullptr;
  bool ok = false;
  int cw_fill = maxw, ch_fill = maxh;   // Zielgröße beim Füllen (Ausschnitt)
  for (int st : stufen) {
    const int mw = std::max(16, maxw * st / 100), mh = std::max(16, maxh * st / 100);
    delete sink;
    sink = new Sink();
    sink->fill = fill;
    cw_fill = mw;
    ch_fill = mh;
    err.clear();
    if (b[0] == 0xFF && b[1] == 0xD8) {
#ifdef INKAPP_JPEG
      ok = decode_jpeg_(data, mw, mh, *sink, err);
#else
      err = "JPEG wird nicht unterstützt";
#endif
    } else if (b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') {
#ifdef INKAPP_PNG
      ok = decode_png_(data, mw, mh, *sink, err);
#else
      err = "PNG wird nicht unterstützt";
#endif
    } else if (b[0] == 'B' && b[1] == 'M') {
      ok = decode_bmp_(data, mw, mh, *sink, err);
    } else {
      err = "Bildformat unbekannt (JPEG, PNG oder BMP)";
    }
    if (ok || err != "kein Speicher")
      break;
    ESP_LOGW(TAG, "%s: zu wenig Speicher bei %d %%, versuche kleiner", path.c_str(), st);
  }
  data.clear();
  data.shrink_to_fit();
  if (!ok) {
    delete sink;
#ifdef USE_ESP32
    if (err == "kein Speicher") {
      char b2[96];
      snprintf(b2, sizeof(b2), "kein Speicher (PSRAM frei %u KB, größter Block %u KB)",
               (unsigned) (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
               (unsigned) (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
      err = b2;
      ESP_LOGW(TAG, "%s: %s", path.c_str(), err.c_str());
    }
#endif
    return fail_(L, err);
  }
  uint8_t *grau = sink->finish();
  int stw = sink->tw, sth = sink->th;
  if (fill && (stw > cw_fill || sth > ch_fill)) {
    // mittig auf die Zielgröße zuschneiden (in place, Ziel liegt immer vor der Quelle)
    const int cw = std::min(stw, cw_fill), ch = std::min(sth, ch_fill);
    const int ox = (stw - cw) / 2, oy = (sth - ch) / 2;
    for (int y = 0; y < ch; y++)
      memmove(grau + (size_t) y * cw, grau + (size_t) (y + oy) * stw + ox, cw);
    stw = cw;
    sth = ch;
  }
  auto *c = new Canvas(stw, sth);
  if (!c->ok()) {
    delete c;
    delete sink;
    return fail_(L, "kein Speicher");
  }
  dither_(grau, stw, sth, c);
  const int ssw = sink->sw, ssh = sink->sh;
  const int sow = sink->ow ? sink->ow : ssw, soh = sink->oh ? sink->oh : ssh;
  delete sink;
  int id = app->next_layer_++;
  app->layers_[id] = c;
  app->layer_bytes_ += ((size_t) stw * sth + 7) / 8;
  ESP_LOGI(TAG, "%s: %dx%d -> %dx%d in %u ms", path.c_str(), ssw, ssh, stw, sth, (unsigned) (millis() - t0));
  lua_pushinteger(L, id);
  lua_pushinteger(L, stw);
  lua_pushinteger(L, sth);
  lua_pushinteger(L, sow);
  lua_pushinteger(L, soh);
  return 5;
}

}  // namespace inkapp
}  // namespace esphome
