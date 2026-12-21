#include "inkapp.h"
#include "inkapp_sd.h"
#include "inkapp_wifi.h"
#include "inkapp_ha.h"
#include "inkapp_web.h"
#include "esphome/core/application.h"
#include "esphome/core/defines.h"
#ifdef USE_TIME_TIMEZONE
#include "esphome/components/time/posix_tz.h"
#endif
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/components/json/json_util.h"
#include <cmath>
#include <cstring>
#include <algorithm>
#include <ctime>

#ifdef USE_ESP32
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_http_client.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#if __has_include(<esp_crt_bundle.h>)
#include <esp_crt_bundle.h>
#define INKAPP_CRT_BUNDLE 1
#endif
#else
#include <random>
#endif
#ifdef USE_ARDUINO
#include <esp32-hal-cpu.h>
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif

namespace esphome {
namespace inkapp {

static const char *const TAG = "inkapp";
static InkApp *g_self = nullptr;  // NOLINT


using display::TextAlign;

// ---------------------------------------------------------------- Hilfen

static inline Color col_(int c) { return c ? display::COLOR_OFF : display::COLOR_ON; }  // 1 = schwarz

static uint32_t fnv1a_(const std::string &s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) {
    h ^= c;
    h *= 16777619u;
  }
  return h;
}

static std::string key_(char prefix, const std::string &app, const std::string &k) {
  char b[16];
  snprintf(b, sizeof(b), "%c%08x", prefix, (unsigned) fnv1a_(app + "\x1f" + k));
  return b;
}

static void *ia_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
  auto *self = static_cast<InkApp *>(ud);
  size_t old = ptr ? osize : 0;
  if (nsize == 0) {
    if (ptr) {
      self->mem_ -= old;
      free(ptr);
    }
    return nullptr;
  }
  if (self->mem_ - old + nsize > self->mem_limit_)
    return nullptr;
#ifdef USE_ESP32
  void *p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p == nullptr)
    p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_8BIT);
#else
  void *p = realloc(ptr, nsize);
#endif
  if (p != nullptr)
    self->mem_ = self->mem_ - old + nsize;
  return p;
}

static void ia_hook(lua_State *L, lua_Debug *) {
  InkApp *s = g_self;
  if (s == nullptr)
    return;
  if (s->deadline_ != 0 && (int32_t) (millis() - s->deadline_) > 0)
    luaL_error(L, ink_de() ? "Zeitlimit überschritten (%d s)" : "Time limit exceeded (%d s)",
               (int) ((millis() - s->call_start_) / 1000));
  App.feed_wdt();
}

static int l_traceback(lua_State *L) {
  const char *msg = lua_tostring(L, 1);
  if (msg == nullptr)
    msg = "Fehler";
  luaL_traceback(L, L, msg, 1);
  return 1;
}

// ---------------------------------------------------------------- Zeichnen (Grundfunktionen)

static display::Display *it_() {
  if (g_self == nullptr)
    return nullptr;
  return g_self->target_ != nullptr ? g_self->target_ : g_self->it_;
}

static std::vector<display::Display *> &canvases_() {
  static std::vector<display::Display *> v;
  return v;
}
bool Canvas::is_canvas(display::Display *d) {
  for (auto *c : canvases_())
    if (c == d)
      return true;
  return false;
}
void Canvas::hspan(int x, int y, int w, bool on) {
  if (y < 0 || y >= this->h_)
    return;
  if (x < 0) {
    w += x;
    x = 0;
  }
  if (x + w > this->w_)
    w = this->w_ - x;
  if (w <= 0)
    return;
  // Bits laufen zeilenübergreifend (LSB zuerst); Bit gesetzt = schwarz (nicht "on")
  size_t i = (size_t) y * this->w_ + x, e = i + w;
  uint8_t *b = this->buf_;
  while (i < e && (i & 7)) {
    if (on) b[i >> 3] &= ~(1 << (i & 7)); else b[i >> 3] |= (1 << (i & 7));
    i++;
  }
  size_t nb = (e - i) >> 3;
  if (nb) {
    memset(b + (i >> 3), on ? 0x00 : 0xFF, nb);
    i += nb << 3;
  }
  while (i < e) {
    if (on) b[i >> 3] &= ~(1 << (i & 7)); else b[i >> 3] |= (1 << (i & 7));
    i++;
  }
}

Canvas::Canvas(int w, int h) : w_(w), h_(h) {
  canvases_().push_back(this);
  size_t n = ((size_t) w * h + 7) / 8;
#ifdef USE_ESP32
  this->buf_ = (uint8_t *) heap_caps_calloc(n, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  this->buf_ = (uint8_t *) calloc(n, 1);
#endif
}
Canvas::~Canvas() {
  auto &v = canvases_();
  v.erase(std::remove(v.begin(), v.end(), (display::Display *) this), v.end());
  free(this->buf_);
}

// Eine Zeile Weiß bzw. Schwarz als RGB565: geht über den schnellen Blockweg des E-Paper-Treibers
static const uint8_t *span_row_(bool white) {
  static uint8_t *w = nullptr, *b = nullptr;
  if (w == nullptr) {
    w = (uint8_t *) malloc(800 * 2);
    b = (uint8_t *) malloc(800 * 2);
    if (w) memset(w, 0xFF, 800 * 2);
    if (b) memset(b, 0x00, 800 * 2);
  }
  return white ? w : b;
}

void fast_fill(display::Display &it, int x, int y, int w, int h, Color c) {
  if (w <= 0 || h <= 0)
    return;
  if (Canvas::is_canvas(&it) && !it.get_clipping().is_set()) {
    auto &cv = static_cast<Canvas &>(it);
    for (int r = 0; r < h; r++)
      cv.hspan(x, y + r, w, c.is_on());
    return;
  }
  const int W = it.get_width(), H = it.get_height();
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x;
  if (y + h > H) h = H - y;
  if (w <= 0 || h <= 0)
    return;
  const uint8_t *row = span_row_(display::color_to_mono(c) != 0);
  if (row == nullptr || w > 800 || it.get_clipping().is_set()) {
    it.filled_rectangle(x, y, w, h, c);
    return;
  }
  for (int r = 0; r < h; r++)
    it.draw_pixels_at(x, y + r, w, 1, row, display::COLOR_BITNESS_565, true);
}

static int inset_(int r, int row);
void fast_rrect(display::Display &it, int x, int y, int w, int h, int r, Color c) {
  if (w <= 0 || h <= 0)
    return;
  r = std::max(0, std::min(r, std::min(w, h) / 2));
  if (r == 0) {
    fast_fill(it, x, y, w, h, c);
    return;
  }
  for (int row = 0; row < r; row++) {
    int d = inset_(r, row);
    fast_fill(it, x + d, y + row, w - 2 * d, 1, c);
    fast_fill(it, x + d, y + h - 1 - row, w - 2 * d, 1, c);
  }
  fast_fill(it, x, y + r, w, h - 2 * r, c);
}
void Canvas::fill(Color c) { memset(this->buf_, c.is_on() ? 0x00 : 0xFF, ((size_t) this->w_ * this->h_ + 7) / 8); }
void Canvas::draw_pixel_at(int x, int y, Color c) {
  if (x < 0 || y < 0 || x >= this->w_ || y >= this->h_)
    return;
  size_t i = (size_t) y * this->w_ + x;
  if (c.is_on())
    this->buf_[i >> 3] &= ~(1 << (i & 7));
  else
    this->buf_[i >> 3] |= (1 << (i & 7));
}

static void hline_(display::Display *it, int x, int y, int w, Color c) {
  if (w > 0)
    fast_fill(*it, x, y, w, 1, c);
}

static void fill_rect_(display::Display *it, int x, int y, int w, int h, Color c) {
  if (w > 0 && h > 0)
    fast_fill(*it, x, y, w, h, c);
}

// Einrückung einer Rundung in Zeile `row` (0 = oberste Zeile der Rundung)
static int inset_(int r, int row) {
  if (r <= 0 || row >= r)
    return 0;
  float dy = r - row - 0.5f;
  float dx = r - sqrtf(std::max(0.0f, (float) r * r - dy * dy));
  return (int) (dx + 0.5f);
}

static void rrect_(display::Display *it, int x, int y, int w, int h, int r, Color c, bool fill, int lw) {
  if (w <= 0 || h <= 0)
    return;
  r = std::max(0, std::min(r, std::min(w, h) / 2));
  if (fill || lw * 2 >= std::min(w, h)) {
    for (int row = 0; row < h; row++) {
      int d = std::max(inset_(r, row), inset_(r, h - 1 - row));
      hline_(it, x + d, y + row, w - 2 * d, c);
    }
    return;
  }
  lw = std::max(1, lw);
  int ri = std::max(0, r - lw);
  for (int row = 0; row < h; row++) {
    int d = std::max(inset_(r, row), inset_(r, h - 1 - row));
    if (row < lw || row >= h - lw) {
      hline_(it, x + d, y + row, w - 2 * d, c);
    } else {
      int ir = row - lw, ih = h - 2 * lw;
      int di = std::max(inset_(ri, ir), inset_(ri, ih - 1 - ir));
      int left_end = lw + di;
      hline_(it, x + d, y + row, std::max(1, left_end - d), c);
      hline_(it, x + w - left_end, y + row, std::max(1, left_end - d), c);
    }
  }
}

static void circle_(display::Display *it, int cx, int cy, int r, Color c, bool fill, int lw) {
  if (r <= 0) {
    it->draw_pixel_at(cx, cy, c);
    return;
  }
  lw = std::max(1, lw);
  int ri = r - lw;
  for (int dy = -r; dy <= r; dy++) {
    float fy = dy + 0.0f;
    int xo = (int) (sqrtf(std::max(0.0f, (r + 0.5f) * (r + 0.5f) - fy * fy)));
    if (fill || ri < 0 || std::abs(dy) > ri) {
      hline_(it, cx - xo, cy + dy, 2 * xo + 1, c);
    } else {
      int xi = (int) (sqrtf(std::max(0.0f, (ri + 0.5f) * (ri + 0.5f) - fy * fy)));
      hline_(it, cx - xo, cy + dy, std::max(1, xo - xi), c);
      hline_(it, cx + xi + 1, cy + dy, std::max(1, xo - xi), c);
    }
  }
}

static void line_(display::Display *it, int x1, int y1, int x2, int y2, Color c, int lw) {
  if (lw <= 1) {
    it->line(x1, y1, x2, y2, c);
    return;
  }
  bool steep = std::abs(y2 - y1) > std::abs(x2 - x1);
  int a = -(lw - 1) / 2;
  for (int i = 0; i < lw; i++) {
    int o = a + i;
    if (steep)
      it->line(x1 + o, y1, x2 + o, y2, c);
    else
      it->line(x1, y1 + o, x2, y2 + o, c);
  }
}

static void poly_fill_(display::Display *it, const std::vector<int> &p, Color c) {
  int n = p.size() / 2;
  if (n < 3)
    return;
  int ymin = p[1], ymax = p[1];
  for (int i = 0; i < n; i++) {
    ymin = std::min(ymin, p[2 * i + 1]);
    ymax = std::max(ymax, p[2 * i + 1]);
  }
  ymin = std::max(ymin, -1);
  ymax = std::min(ymax, 2000);
  std::vector<float> xs;
  for (int y = ymin; y <= ymax; y++) {
    xs.clear();
    float sy = y + 0.5f;
    for (int i = 0; i < n; i++) {
      int j = (i + 1) % n;
      float ax = p[2 * i], ay = p[2 * i + 1], bx = p[2 * j], by = p[2 * j + 1];
      if ((ay <= sy && by > sy) || (by <= sy && ay > sy))
        xs.push_back(ax + (sy - ay) * (bx - ax) / (by - ay));
    }
    std::sort(xs.begin(), xs.end());
    for (size_t k = 0; k + 1 < xs.size(); k += 2) {
      int xa = (int) ceilf(xs[k] - 0.5f), xb = (int) floorf(xs[k + 1] - 0.5f);
      hline_(it, xa, y, xb - xa + 1, c);
    }
  }
}

static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static void pattern_(display::Display *it, int x, int y, int w, int h, int kind, int dens, Color c) {
  if (dens <= 0 || w <= 0 || h <= 0)
    return;
  if (dens >= 100) {
    fill_rect_(it, x, y, w, h, c);
    return;
  }
  int sp = std::max(2, std::min(16, (int) lroundf(100.0f / dens)));
  int lim = (dens * 16 + 50) / 100;
  for (int yy = y; yy < y + h; yy++) {
    if (kind == 1 || kind == 2) {
      if (((yy - y) % sp) == 0) {
        hline_(it, x, yy, w, c);
        continue;
      }
    }
    for (int xx = x; xx < x + w; xx++) {
      bool on;
      switch (kind) {
        case 1:
          on = false;
          break;
        case 2:
          on = ((xx - x) % sp) == 0;
          break;
        case 3:
          on = ((xx + yy) % sp) == 0;
          break;
        default:
          on = BAYER[yy & 3][xx & 3] < lim;
      }
      if (on)
        it->draw_pixel_at(xx, yy, c);
    }
  }
}

#define IT_OR_RETURN \
  display::Display *it = it_(); \
  if (it == nullptr) \
    return 0;

static int l_clear(lua_State *L) {
  IT_OR_RETURN
  it->fill(col_((int) luaL_optinteger(L, 1, 0)));
  return 0;
}
static int l_rrect(lua_State *L) {
  IT_OR_RETURN
  rrect_(it, luaL_checkinteger(L, 1), luaL_checkinteger(L, 2), luaL_checkinteger(L, 3), luaL_checkinteger(L, 4),
         luaL_optinteger(L, 5, 0), col_(luaL_optinteger(L, 6, 1)), lua_toboolean(L, 7), luaL_optinteger(L, 8, 1));
  return 0;
}
static int l_circle(lua_State *L) {
  IT_OR_RETURN
  circle_(it, luaL_checkinteger(L, 1), luaL_checkinteger(L, 2), luaL_checkinteger(L, 3), col_(luaL_optinteger(L, 4, 1)),
          lua_toboolean(L, 5), luaL_optinteger(L, 6, 1));
  return 0;
}
static int l_line(lua_State *L) {
  IT_OR_RETURN
  line_(it, luaL_checkinteger(L, 1), luaL_checkinteger(L, 2), luaL_checkinteger(L, 3), luaL_checkinteger(L, 4),
        col_(luaL_optinteger(L, 5, 1)), luaL_optinteger(L, 6, 1));
  return 0;
}
static int l_poly(lua_State *L) {
  IT_OR_RETURN
  luaL_checktype(L, 1, LUA_TTABLE);
  std::vector<int> p;
  lua_Integer n = luaL_len(L, 1);
  for (lua_Integer i = 1; i <= n; i++) {
    lua_geti(L, 1, i);
    p.push_back((int) lua_tointeger(L, -1));
    lua_pop(L, 1);
  }
  Color c = col_(luaL_optinteger(L, 2, 1));
  bool fill = lua_toboolean(L, 3);
  int lw = luaL_optinteger(L, 4, 1);
  bool closed = lua_toboolean(L, 5);
  if (fill) {
    poly_fill_(it, p, c);
    return 0;
  }
  int k = p.size() / 2;
  for (int i = 0; i + 1 < k; i++)
    line_(it, p[2 * i], p[2 * i + 1], p[2 * i + 2], p[2 * i + 3], c, lw);
  if (closed && k > 2)
    line_(it, p[2 * k - 2], p[2 * k - 1], p[0], p[1], c, lw);
  return 0;
}
static int l_pattern(lua_State *L) {
  IT_OR_RETURN
  pattern_(it, luaL_checkinteger(L, 1), luaL_checkinteger(L, 2), luaL_checkinteger(L, 3), luaL_checkinteger(L, 4),
           luaL_optinteger(L, 5, 0), luaL_optinteger(L, 6, 50), col_(luaL_optinteger(L, 7, 1)));
  return 0;
}
static font::Font *font_at_(lua_State *L, int idx) {
  lua_Integer i = luaL_checkinteger(L, idx);
  if (g_self == nullptr || i < 1 || i > (lua_Integer) g_self->fonts_.size())
    luaL_error(L, ink_de() ? "ungültige Schrift" : "invalid font");
  return g_self->fonts_[i - 1].font;
}
static int l_text(lua_State *L) {
  IT_OR_RETURN
  font::Font *f = font_at_(L, 1);
  it->print(luaL_checkinteger(L, 2), luaL_checkinteger(L, 3), f, col_(luaL_optinteger(L, 5, 1)), TextAlign::TOP_LEFT,
            luaL_checkstring(L, 4));
  return 0;
}
static int l_measure(lua_State *L) {
  font::Font *f = font_at_(L, 1);
  const char *s = luaL_checkstring(L, 2);
  int w = 0, xo = 0, bl = 0, h = 0;
  if (*s)
    f->measure(s, &w, &xo, &bl, &h);
  lua_pushinteger(L, w);
  return 1;
}
static int l_clip(lua_State *L) {
  IT_OR_RETURN
  it->start_clipping(display::Rect(luaL_checkinteger(L, 1), luaL_checkinteger(L, 2), luaL_checkinteger(L, 3),
                                   luaL_checkinteger(L, 4)));
  return 0;
}
static int l_unclip(lua_State *L) {
  IT_OR_RETURN
  it->end_clipping();
  return 0;
}
static int l_screen(lua_State *L) {
  // immer den echten Bildschirm (mit aktueller Drehung), auch außerhalb von on_draw
  display::Display *d = g_self ? g_self->screen_display() : nullptr;
  int w = 800, h = 480;
  if (d != nullptr) {
    w = d->get_width();
    h = d->get_height();
  }
  lua_pushinteger(L, w);
  lua_pushinteger(L, h);
  return 2;
}
static int l_fonts(lua_State *L) {
  lua_newtable(L);
  int i = 0;
  for (auto &fe : g_self->fonts_) {
    i++;
    lua_newtable(L);
    lua_pushinteger(L, i);
    lua_setfield(L, -2, "idx");
    lua_pushinteger(L, fe.px);
    lua_setfield(L, -2, "px");
    lua_pushboolean(L, fe.bold);
    lua_setfield(L, -2, "bold");
    lua_pushinteger(L, std::max(fe.font->get_height(), fe.px));
    lua_setfield(L, -2, "height");
    lua_pushstring(L, fe.family.c_str());
    lua_setfield(L, -2, "family");
    lua_rawseti(L, -2, i);
  }
  return 1;
}

// ---------------------------------------------------------------- System (Grundfunktionen)

static int l_millis(lua_State *L) {
  lua_pushinteger(L, (lua_Integer) millis());
  return 1;
}
static int l_now(lua_State *L) {
  time_t t = ::time(nullptr);
  struct tm tm {};
  localtime_r(&t, &tm);
  lua_newtable(L);
  lua_pushinteger(L, (lua_Integer) t);
  lua_setfield(L, -2, "epoch");
  lua_pushinteger(L, tm.tm_year + 1900);
  lua_setfield(L, -2, "year");
  lua_pushinteger(L, tm.tm_mon + 1);
  lua_setfield(L, -2, "month");
  lua_pushinteger(L, tm.tm_mday);
  lua_setfield(L, -2, "day");
  lua_pushinteger(L, tm.tm_hour);
  lua_setfield(L, -2, "hour");
  lua_pushinteger(L, tm.tm_min);
  lua_setfield(L, -2, "min");
  lua_pushinteger(L, tm.tm_min);
  lua_setfield(L, -2, "minute");
  lua_pushinteger(L, tm.tm_sec);
  lua_setfield(L, -2, "sec");
  lua_pushinteger(L, tm.tm_sec);
  lua_setfield(L, -2, "second");
  lua_pushinteger(L, tm.tm_wday + 1);
  lua_setfield(L, -2, "wday");
  lua_pushinteger(L, tm.tm_yday + 1);
  lua_setfield(L, -2, "yday");
  lua_pushboolean(L, t > 1600000000);
  lua_setfield(L, -2, "valid");
  return 1;
}
static uint32_t rnd32_() {
#ifdef USE_ESP32
  return esp_random();
#else
  static std::random_device rd;
  return rd();
#endif
}
static int l_random_bytes(lua_State *L) {
  int n = luaL_checkinteger(L, 1);
  std::string s;
  s.resize(n);
  for (int i = 0; i < n; i += 4) {
    uint32_t r = rnd32_();
    for (int k = 0; k < 4 && i + k < n; k++)
      s[i + k] = (char) ((r >> (8 * k)) & 0xFF);
  }
  lua_pushlstring(L, s.data(), s.size());
  return 1;
}
static int l_log(lua_State *L) {
  ESP_LOGI("app", "[%s] %s", g_self->app_id_.c_str(), luaL_optstring(L, 1, ""));
  return 0;
}
static int l_battery(lua_State *L) {
  if (g_self->battery_cb_) {
    float v = g_self->battery_cb_();
    if (!std::isnan(v)) {
      lua_pushinteger(L, (lua_Integer) lroundf(v));
      return 1;
    }
  }
  lua_pushnil(L);
  return 1;
}
static int l_wifi(lua_State *L) {
#ifdef USE_WIFI
  lua_pushboolean(L, wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected());
#else
  lua_pushboolean(L, false);
#endif
  return 1;
}
static int l_extend(lua_State *L) {
  g_self->extend(luaL_optinteger(L, 1, 2000));
  return 0;
}
static int l_source(lua_State *L) {
  std::string p = luaL_checkstring(L, 1);
  while (!p.empty() && (p[0] == '/' || p[0] == '.'))
    p.erase(0, 1);
  auto it = g_self->files_.find(p);
  if (it == g_self->files_.end() && !g_self->sd_dir_.empty()) {
    // App von der SD-Karte: Datei jetzt nachladen und merken
    PsString data;
    std::string err;
    if (sd_read(g_self->sd_dir_ + "/" + p, data, 0, 4 * 1024 * 1024, err)) {
      g_self->files_[p] = std::move(data);
      it = g_self->files_.find(p);
    }
  }
  if (it == g_self->files_.end()) {
    lua_pushnil(L);
    return 1;
  }
  lua_pushlstring(L, it->second.data(), it->second.size());
  return 1;
}
static int l_state_save(lua_State *L) {
  size_t n;
  const char *s = luaL_checklstring(L, 1, &n);
  lua_pushboolean(L, g_self->store_set(key_('s', g_self->app_id_, ""), std::string(s, n)));
  return 1;
}
static int l_store_get(lua_State *L) {
  std::string out;
  if (g_self->store_get(key_('k', g_self->app_id_, luaL_checkstring(L, 1)), out))
    lua_pushlstring(L, out.data(), out.size());
  else
    lua_pushnil(L);
  return 1;
}
// Geräteweite Einstellungen (z. B. Tastatursprache), für alle Apps gleich
static int l_pref_get(lua_State *L) {
  std::string out;
  if (g_self->store_get(key_('k', "__geraet", luaL_checkstring(L, 1)), out))
    lua_pushlstring(L, out.data(), out.size());
  else
    lua_pushnil(L);
  return 1;
}
static int l_pref_set(lua_State *L) {
  size_t n;
  const char *s = luaL_checklstring(L, 2, &n);
  lua_pushboolean(L, n <= 512 && g_self->store_set(key_('k', "__geraet", luaL_checkstring(L, 1)), std::string(s, n)));
  return 1;
}
// Bewegungssensor: einschalten (Ereignis "shake" als Taste) und aktuelle Werte lesen
static int l_motion_enable(lua_State *L) {
  g_self->motion_wanted_ = lua_toboolean(L, 1);
  return 0;
}
static int l_motion_read(lua_State *L) {
  for (int i = 0; i < 3; i++) lua_pushnumber(L, g_self->motion_[i]);
  return 3;
}
static int l_store_set(lua_State *L) {
  size_t n;
  const char *s = luaL_checklstring(L, 2, &n);
  if (n > 64 * 1024) {
    lua_pushnil(L);
    lua_pushstring(L, "limit_exceeded");
    return 2;
  }
  bool ok = g_self->store_set(key_('k', g_self->app_id_, luaL_checkstring(L, 1)), std::string(s, n));
  if (!ok) {
    lua_pushnil(L);
    lua_pushstring(L, "io_error");
    return 2;
  }
  lua_pushboolean(L, true);
  return 1;
}
static int l_store_del(lua_State *L) {
  lua_pushboolean(L, g_self->store_del(key_('k', g_self->app_id_, luaL_checkstring(L, 1))));
  return 1;
}
static int l_net(lua_State *L) {
  bool ok = g_self->submit_net(luaL_checkstring(L, 1), luaL_optstring(L, 2, "GET"), luaL_optstring(L, 3, ""),
                               luaL_optstring(L, 4, ""), luaL_optinteger(L, 5, 15000));
  if (!ok) {
    lua_pushnil(L);
    lua_pushstring(L, "busy");
    return 2;
  }
  lua_pushboolean(L, true);
  return 1;
}

static int l_layer_new(lua_State *L) {
  int w = luaL_checkinteger(L, 1), h = luaL_checkinteger(L, 2);
  size_t bytes = ((size_t) w * h + 7) / 8;
  if (w < 1 || h < 1 || w > 2400 || h > 2400 || g_self->layers_.size() >= 48 ||
      g_self->layer_bytes_ + bytes > 2048 * 1024) {
    lua_pushnil(L);
    lua_pushstring(L, "limit_exceeded");
    return 2;
  }
  auto *c = new Canvas(w, h);
  if (!c->ok()) {
    delete c;
    lua_pushnil(L);
    lua_pushstring(L, "out_of_memory");
    return 2;
  }
  int id = g_self->next_layer_++;
  ESP_LOGD(TAG, "Ebene %d: %dx%d", id, w, h);
  g_self->layers_[id] = c;
  g_self->layer_bytes_ += bytes;
  lua_pushinteger(L, id);
  return 1;
}
static Canvas *layer_at_(lua_State *L, int idx) {
  auto it = g_self->layers_.find((int) luaL_checkinteger(L, idx));
  return it == g_self->layers_.end() ? nullptr : it->second;
}
static int l_layer_free(lua_State *L) {
  int id = luaL_checkinteger(L, 1);
  auto it = g_self->layers_.find(id);
  if (it != g_self->layers_.end()) {
    if (g_self->target_ == it->second)
      g_self->target_ = nullptr;
    g_self->layer_bytes_ -= ((size_t) it->second->w_ * it->second->h_ + 7) / 8;
    delete it->second;
    g_self->layers_.erase(it);
  }
  return 0;
}
static int l_target(lua_State *L) {
  int id = luaL_optinteger(L, 1, 0);
  if (id == 0) {
    g_self->target_ = nullptr;
    return 0;
  }
  Canvas *c = layer_at_(L, 1);
  g_self->target_ = c;
  lua_pushboolean(L, c != nullptr);
  return 1;
}
// Ebene (Ausschnitt) deckend auf das aktuelle Ziel kopieren, zeilenweise in Läufen gleicher Farbe
static int l_blit(lua_State *L) {
  Canvas *c = layer_at_(L, 1);
  display::Display *it = it_();
  if (c == nullptr || it == nullptr) {
    lua_pushboolean(L, false);
    return 1;
  }
  int x = luaL_checkinteger(L, 2), y = luaL_checkinteger(L, 3);
  int sx = luaL_optinteger(L, 4, 0), sy = luaL_optinteger(L, 5, 0);
  int w = luaL_optinteger(L, 6, c->w_), h = luaL_optinteger(L, 7, c->h_);
  bool inv = lua_toboolean(L, 8);
  if (sx < 0) { x -= sx; w += sx; sx = 0; }
  if (sy < 0) { y -= sy; h += sy; sy = 0; }
  w = std::min(w, c->w_ - sx);
  h = std::min(h, c->h_ - sy);
  for (int j = 0; j < h; j++) {
    int i = 0;
    while (i < w) {
      bool b = c->black(sx + i, sy + j) != inv;
      int k = i + 1;
      while (k < w && (c->black(sx + k, sy + j) != inv) == b)
        k++;
      it->horizontal_line(x + i, y + j, k - i, col_(b ? 1 : 0));
      i = k;
    }
  }
  lua_pushboolean(L, true);
  return 1;
}

static int l_orientation(lua_State *L);
static int l_launch_arg(lua_State *L) {
  std::string a = g_self->take_launch_arg();
  if (a.empty())
    lua_pushnil(L);
  else
    lua_pushlstring(L, a.data(), a.size());
  return 1;
}
// shelf_put(pfad, titel, prozent [, ebene]) – Buch fürs Menü-Regal merken (Cover wird kopiert)
static int l_shelf_put(lua_State *L) {
  Canvas *cover = nullptr;
  if (lua_isinteger(L, 4)) {
    auto it = g_self->layers_.find((int) lua_tointeger(L, 4));
    if (it != g_self->layers_.end()) {
      Canvas *src = it->second;
      cover = new Canvas(src->w_, src->h_);
      if (cover->ok())
        memcpy(cover->buf_, src->buf_, ((size_t) src->w_ * src->h_ + 7) / 8);
      else {
        delete cover;
        cover = nullptr;
      }
    }
  }
  g_self->shelf_put(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), (int) luaL_optinteger(L, 3, -1), cover);
  return 0;
}
static int l_shelf_remove(lua_State *L) {
  g_self->shelf_remove(luaL_checkstring(L, 1));
  return 0;
}
// shelf_list() – Pfade, Titel, Stand, hat_cover
static int l_shelf_list(lua_State *L) {
  lua_newtable(L);
  int i = 0;
  for (auto &b : g_self->shelf()) {
    lua_createtable(L, 0, 4);
    lua_pushstring(L, b.path.c_str());
    lua_setfield(L, -2, "path");
    lua_pushstring(L, b.title.c_str());
    lua_setfield(L, -2, "title");
    lua_pushinteger(L, b.pct);
    lua_setfield(L, -2, "pct");
    lua_pushboolean(L, b.cover != nullptr);
    lua_setfield(L, -2, "cover");
    lua_rawseti(L, -2, ++i);
  }
  return 1;
}
// layer_save(ebene, pfad) – Ebene als 1-Bit-BMP auf die SD-Karte (Cover-Zwischenspeicher)
static int l_layer_save(lua_State *L) {
  auto it = g_self->layers_.find((int) luaL_checkinteger(L, 1));
  if (it == g_self->layers_.end()) {
    lua_pushnil(L);
    lua_pushstring(L, "invalid_handle");
    return 2;
  }
  Canvas *c = it->second;
  const int w = c->w_, h = c->h_;
  const uint32_t stride = ((w + 31) / 32) * 4;
  const uint32_t img = stride * h, off = 14 + 40 + 8, total = off + img;
  PsString b;
  b.resize(total);
  auto put16 = [&](size_t o, uint32_t v) { b[o] = v & 255; b[o + 1] = (v >> 8) & 255; };
  auto put32 = [&](size_t o, uint32_t v) { put16(o, v & 0xFFFF); put16(o + 2, v >> 16); };
  memset(&b[0], 0, total);
  b[0] = 'B';
  b[1] = 'M';
  put32(2, total);
  put32(10, off);
  put32(14, 40);
  put32(18, w);
  put32(22, h);
  put16(26, 1);
  put16(28, 1);
  put32(34, img);
  put32(46, 2);
  // Palette: 0 = weiß, 1 = schwarz
  b[54] = (char) 255; b[55] = (char) 255; b[56] = (char) 255;
  for (int y = 0; y < h; y++) {
    size_t row = off + (size_t) (h - 1 - y) * stride;
    for (int x = 0; x < w; x++)
      if (c->black(x, y))
        b[row + (x >> 3)] |= (char) (0x80 >> (x & 7));
  }
  std::string err;
  bool ok = sd_write_file(luaL_checkstring(L, 2), b.data(), b.size(), err);
  if (!ok) {
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
  }
  lua_pushboolean(L, true);
  return 1;
}
static int l_launch(lua_State *L) {
  g_self->launch(luaL_checkstring(L, 1));
  return 0;
}

static const luaL_Reg SYS_FUNCS[] = {
    {"clear", l_clear},     {"rrect", l_rrect},         {"circle", l_circle},     {"line", l_line},
    {"poly", l_poly},       {"pattern", l_pattern},     {"text", l_text},         {"measure", l_measure},
    {"clip", l_clip},       {"unclip", l_unclip},       {"screen", l_screen},     {"fonts", l_fonts},
    {"millis", l_millis},   {"now", l_now},             {"random_bytes", l_random_bytes},
    {"log", l_log},         {"battery", l_battery},     {"wifi", l_wifi},         {"extend", l_extend},
    {"source", l_source},   {"state_save", l_state_save}, {"store_get", l_store_get},
    {"store_set", l_store_set}, {"store_del", l_store_del}, {"net", l_net},
    {"pref_get", l_pref_get}, {"pref_set", l_pref_set},
    {"motion_enable", l_motion_enable}, {"motion_read", l_motion_read},
    {"orientation", l_orientation}, {"layer_new", l_layer_new}, {"layer_free", l_layer_free}, {"target", l_target}, {"blit", l_blit},
    {"launch", l_launch},   {"launch_arg", l_launch_arg}, {"shelf_put", l_shelf_put},
    {"shelf_remove", l_shelf_remove}, {"shelf_list", l_shelf_list}, {"layer_save", l_layer_save},
    {nullptr, nullptr}};

// ---------------------------------------------------------------- Speicher (NVS)

#ifdef USE_ESP32
bool InkApp::store_get(const std::string &key, std::string &out) {
  nvs_handle_t h;
  if (nvs_open("inkapp", NVS_READONLY, &h) != ESP_OK)
    return false;
  size_t len = 0;
  esp_err_t e = nvs_get_blob(h, key.c_str(), nullptr, &len);
  if (e == ESP_OK) {
    out.resize(len);
    e = len ? nvs_get_blob(h, key.c_str(), &out[0], &len) : ESP_OK;
  }
  nvs_close(h);
  return e == ESP_OK;
}
bool InkApp::store_set(const std::string &key, const std::string &val) {
  nvs_handle_t h;
  if (nvs_open("inkapp", NVS_READWRITE, &h) != ESP_OK)
    return false;
  esp_err_t e = nvs_set_blob(h, key.c_str(), val.data(), val.size());
  if (e == ESP_OK)
    e = nvs_commit(h);
  nvs_close(h);
  if (e != ESP_OK)
    ESP_LOGW(TAG, "Speichern fehlgeschlagen: %s", esp_err_to_name(e));
  return e == ESP_OK;
}
bool InkApp::store_del(const std::string &key) {
  nvs_handle_t h;
  if (nvs_open("inkapp", NVS_READWRITE, &h) != ESP_OK)
    return false;
  esp_err_t e = nvs_erase_key(h, key.c_str());
  nvs_commit(h);
  nvs_close(h);
  return e == ESP_OK;
}
#else
static std::map<std::string, std::string> &host_store_() {
  static std::map<std::string, std::string> m;
  return m;
}
bool InkApp::store_get(const std::string &key, std::string &out) {
  auto it = host_store_().find(key);
  if (it == host_store_().end())
    return false;
  out = it->second;
  return true;
}
bool InkApp::store_set(const std::string &key, const std::string &val) {
  host_store_()[key] = val;
  return true;
}
bool InkApp::store_del(const std::string &key) { return host_store_().erase(key) > 0; }
#endif

// ---------------------------------------------------------------- Netz (eigener Task)

#ifdef USE_ESP32
static bool http_(const std::string &url, const std::string &method, const std::string &body,
                  const std::string &headers, int timeout, int &status, PsString &resp, std::string &err) {
  status = 0;
  resp.clear();
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  cfg.timeout_ms = std::max(1000, std::min(60000, timeout));
  cfg.buffer_size = 2048;
  cfg.buffer_size_tx = 1024;
#ifdef INKAPP_CRT_BUNDLE
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
#endif
  esp_http_client_handle_t c = esp_http_client_init(&cfg);
  if (c == nullptr) {
    err = "io_error";
    return false;
  }
  esp_http_client_method_t m = HTTP_METHOD_GET;
  if (method == "POST")
    m = HTTP_METHOD_POST;
  else if (method == "PUT")
    m = HTTP_METHOD_PUT;
  else if (method == "DELETE")
    m = HTTP_METHOD_DELETE;
  else if (method == "PATCH")
    m = HTTP_METHOD_PATCH;
  else if (method == "HEAD")
    m = HTTP_METHOD_HEAD;
  esp_http_client_set_method(c, m);
  size_t a = 0;
  while (a < headers.size()) {
    size_t e = headers.find('\n', a);
    std::string line = headers.substr(a, e == std::string::npos ? std::string::npos : e - a);
    size_t colon = line.find(':');
    if (colon != std::string::npos) {
      std::string k = line.substr(0, colon), v = line.substr(colon + 1);
      while (!v.empty() && v[0] == ' ')
        v.erase(0, 1);
      esp_http_client_set_header(c, k.c_str(), v.c_str());
    }
    if (e == std::string::npos)
      break;
    a = e + 1;
  }
  esp_err_t e = esp_http_client_open(c, body.size());
  if (e != ESP_OK) {
    err = e == ESP_ERR_HTTP_CONNECT ? "no_network" : "io_error";
    esp_http_client_cleanup(c);
    return false;
  }
  if (!body.empty())
    esp_http_client_write(c, body.data(), body.size());
  esp_http_client_fetch_headers(c);
  status = esp_http_client_get_status_code(c);
  char buf[1024];
  int n;
  while ((n = esp_http_client_read(c, buf, sizeof(buf))) > 0) {
    resp.append(buf, n);
    if (resp.size() > 512 * 1024) {
      err = "limit_exceeded";
      break;
    }
  }
  if (n < 0 && err.empty())
    err = "timeout";
  esp_http_client_close(c);
  esp_http_client_cleanup(c);
  return err.empty();
}

bool http_request(const std::string &url, const std::string &method, const std::string &body,
                  const std::string &headers, int timeout, int &status, PsString &resp, std::string &err) {
  return http_(url, method, body, headers, timeout, status, resp, err);
}

static void worker_(void *arg) {
  auto *s = static_cast<InkApp *>(arg);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (s->job_state_.load() != 1)
      continue;
    s->job_state_.store(2);
    s->run_job_();
    s->job_state_.store(3);
  }
}

void InkApp::run_job_() {
  Job &j = this->job_;
  j.err.clear();
  j.out.clear();
  if (j.kind == 2) {
    for (auto &f : j.files) {
      PsString body;
      std::string err;
      int st = 0;
      if (!http_(j.url + f, "GET", "", "", j.timeout, st, body, err)) {
        j.err = err + " (" + f + ")";
        return;
      }
      if (st != 200) {
        j.err = "HTTP " + std::to_string(st) + " (" + f + ")";
        return;
      }
      j.out[f] = std::move(body);
    }
    j.status = 200;
    return;
  }
  http_(j.url, j.method, j.body, j.headers, j.timeout, j.status, j.resp, j.err);
}
#else
void InkApp::run_job_() {
  this->job_.status = 0;
  this->job_.err = "no_network";
}
#endif

static bool submit_(InkApp *s) {
#ifdef USE_ESP32
  s->job_state_.store(1);
  if (s->task_ptr() != nullptr)
    xTaskNotifyGive((TaskHandle_t) s->task_ptr());
#else
  s->run_job_();
  s->job_state_.store(3);
#endif
  return true;
}

bool InkApp::submit_net(const std::string &url, const std::string &method, const std::string &body,
                        const std::string &headers, int timeout) {
  if (this->job_state_.load() != 0)
    return false;
  this->job_ = Job{};
  this->job_.kind = 3;
  this->job_.url = url;
  this->job_.method = method;
  this->job_.body = body;
  this->job_.headers = headers;
  this->job_.timeout = timeout;
  return submit_(this);
}

void InkApp::extend(int ms) {
  if (this->deadline_ == 0)
    return;
  uint32_t want = millis() + (uint32_t) std::max(0, std::min(ms, 11000));
  uint32_t hard = this->call_start_ + 30000;
  if ((int32_t) (want - this->deadline_) > 0)
    this->deadline_ = want;
  if ((int32_t) (this->deadline_ - hard) > 0)
    this->deadline_ = hard;
}

// ---------------------------------------------------------------- Komponente

void InkApp::add_builtin(const char *id, const char *name, const char *version, const char *desc, const char *src) {
  AppInfo a;
  a.id = id;
  a.name = name;
  a.version = version;
  a.desc = desc;
  a.builtin_src = src;
  a.files = {"index.lua"};
  this->builtins_.push_back(a);
  this->apps_ = this->builtins_;
}

void InkApp::add_builtin_file(const char *id, const char *path, const char *src) {
  for (auto &b : this->builtins_)
    if (b.id == id)
      b.builtin_files.push_back({path, src});
  this->apps_ = this->builtins_;
}

void InkApp::set_builtin_orientation(const char *id, int o) {
  for (auto &b : this->builtins_)
    if (b.id == id)
      b.orientation = o;
  this->apps_ = this->builtins_;
}

static int l_orientation(lua_State *L) {
  const char *o = luaL_optstring(L, 1, "auto");
  int w = 0;
  if (strncmp(o, "portrait", 8) == 0) w = 1;
  else if (strncmp(o, "landscape", 9) == 0) w = 2;
  g_self->want_orientation(w);
  return 0;
}

void InkApp::setup() {
  g_self = this;
  this->shelf_load_();
  this->shelf_covers_load_();
  wifi_boot();
  web_register();
  this->apps_ = this->builtins_;
  this->catalogue_status_ = "eingebaute Apps";
#ifdef USE_ESP32
  TaskHandle_t h = nullptr;
  xTaskCreatePinnedToCore(worker_, "inkapp_net", 10240, this, 2, &h, 0);
  this->task_ = h;
#endif
}

void InkApp::dump_config() {
  ESP_LOGCONFIG(TAG, "InkApp-Laufzeit (Lua %s)", LUA_RELEASE);
  ESP_LOGCONFIG(TAG, "  Apps aus Home Assistant: %s", this->base_url_.empty() ? "aus" : this->base_url_.c_str());
  ESP_LOGCONFIG(TAG, "  Eingebaute Apps: %u, Schriften: %u", (unsigned) this->builtins_.size(),
                (unsigned) this->fonts_.size());
}

void InkApp::refresh_catalogue() {
  if (this->base_url_.empty()) {
    this->apps_ = this->builtins_;
    this->add_sd_apps_(this->apps_);
    this->catalogue_status_ = "eingebaute Apps";
    return;
  }
  if (this->job_state_.load() != 0) {
    this->catalogue_wanted_ = true;
    return;
  }
  this->catalogue_wanted_ = false;
  this->catalogue_loading_ = true;
  this->catalogue_status_ = "suche Apps in Home Assistant …";
  this->job_ = Job{};
  this->job_.kind = 1;
  this->job_.url = this->base_url_ + "apps.json";
  this->job_.method = "GET";
  this->job_.timeout = 5000;
  submit_(this);
}

bool sd_app_info_(const std::string &dir, AppInfo &a);

bool InkApp::start(const std::string &id) {
  if (this->L_ != nullptr)
    this->stop();
  this->error_.clear();
  const AppInfo *a = nullptr;
  for (auto &x : this->apps_)
    if (x.id == id)
      a = &x;
  if (a == nullptr)
    for (auto &x : this->builtins_)
      if (x.id == id)
        a = &x;
  AppInfo sd_tmp;
  if (a == nullptr && !id.empty() && id[0] == '/') {
    // SD-Ordner direkt starten (aus dem Dateibrowser)
    std::string dir = id;
    while (dir.size() > 1 && dir.back() == '/')
      dir.pop_back();
    sd_app_info_(dir, sd_tmp);
    a = &sd_tmp;
  }
  if (a == nullptr) {
    ESP_LOGW(TAG, "App %s unbekannt", id.c_str());
    return false;
  }
  this->sd_dir_.clear();
  this->app_id_ = a->id;
  this->cur_orientation_ = a->orientation;
  this->want_orientation(a->orientation);
  this->cur_name_ = a->name;
  this->cur_version_ = a->version;
  this->cur_entry_ = a->entry;
  this->files_.clear();
  if (!a->sd_dir.empty()) {
    PsString src;
    std::string err;
    this->sd_dir_ = a->sd_dir;
    if (!sd_read(a->sd_dir + "/" + a->entry, src, 0, 4 * 1024 * 1024, err)) {
      this->fail_("Konnte " + a->sd_dir + "/" + a->entry + " nicht von der SD-Karte lesen: " + err);
      return false;
    }
    this->files_[a->entry] = std::move(src);
    ESP_LOGI(TAG, "%s von der SD-Karte (%s)", a->id.c_str(), a->sd_dir.c_str());
    this->begin_();
    return true;
  }
  if (a->remote && !this->base_url_.empty()) {
    this->loading_ = true;
    this->pending_id_ = a->id;
    this->pending_files_ = a->files;
    this->request_redraw_(false);
    return true;
  }
  if (a->builtin_src == nullptr) {
    this->fail_("App hat keinen Quelltext");
    return false;
  }
  this->files_[a->entry] = a->builtin_src;
  for (auto &f : a->builtin_files)
    this->files_[f.first] = f.second;
  this->begin_();
  return true;
}

static uint32_t g_cpu_vorher = 0;  // NOLINT
static void cpu_schnell_(bool an) {
#if defined(USE_ARDUINO) && defined(USE_ESP32)
  if (an) {
    if (g_cpu_vorher == 0)
      g_cpu_vorher = getCpuFrequencyMhz();
    if (getCpuFrequencyMhz() < 240) {
      setCpuFrequencyMhz(240);
      ESP_LOGI(TAG, "Takt 240 MHz für die App");
    }
  } else if (g_cpu_vorher != 0) {
    setCpuFrequencyMhz(g_cpu_vorher);
    ESP_LOGI(TAG, "Takt zurück auf %u MHz", (unsigned) g_cpu_vorher);
    g_cpu_vorher = 0;
  }
#endif
}

void InkApp::begin_() {
  g_self = this;
  cpu_schnell_(true);
  this->loading_ = false;
  this->mem_ = 0;
  lua_State *L = lua_newstate(ia_alloc, this);
  if (L == nullptr) {
    this->fail_("Kein Speicher für Lua");
    return;
  }
  this->L_ = L;
  luaL_requiref(L, "_G", luaopen_base, 1);
  luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
  luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
  luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
  luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
  luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1);
  lua_settop(L, 0);
  lua_pushnil(L);
  lua_setglobal(L, "dofile");
  lua_pushnil(L);
  lua_setglobal(L, "loadfile");
  // Zufall aus der Hardware
  lua_getglobal(L, "math");
  lua_getfield(L, -1, "randomseed");
  lua_pushinteger(L, (lua_Integer) rnd32_());
  lua_pushinteger(L, (lua_Integer) rnd32_());
  lua_pcall(L, 2, 0, 0);
  lua_settop(L, 0);
  lua_sethook(L, ia_hook, LUA_MASKCOUNT, 2000);
  lua_newtable(L);
  luaL_setfuncs(L, SYS_FUNCS, 0);
  sd_register(L);
  wifi_register(L);
  ha_register(L);
  lua_setglobal(L, "__sys");

  lua_pushcfunction(L, l_traceback);
  if (luaL_loadbuffer(L, this->prelude_, strlen(this->prelude_), "@prelude") != LUA_OK) {
    std::string m = lua_tostring(L, -1);
    this->fail_(m);
    return;
  }
  this->call_start_ = millis();
  this->deadline_ = this->call_start_ + 3000;
  int rc = lua_pcall(L, 0, 0, 1);
  this->deadline_ = 0;
  if (rc != LUA_OK) {
    std::string m = lua_tostring(L, -1);
    this->fail_(m);
    return;
  }
  lua_settop(L, 0);
  std::string state;
  bool has_state = this->store_get(key_('s', this->app_id_, ""), state);
  lua_pushstring(L, this->cur_entry_.c_str());
  lua_pushstring(L, this->app_id_.c_str());
  lua_pushstring(L, this->cur_version_.c_str());
  if (has_state)
    lua_pushlstring(L, state.data(), state.size());
  else
    lua_pushnil(L);
  ESP_LOGI(TAG, "Starte %s %s", this->app_id_.c_str(), this->cur_version_.c_str());
  if (this->dispatch_("start", 4, 15000, nullptr))
    ESP_LOGI(TAG, "%s läuft, Lua-Speicher %u kB", this->app_id_.c_str(), (unsigned) (this->mem_ / 1024));
#ifdef USE_ESP32
  ESP_LOGI(TAG, "Frei: intern %u kB, PSRAM %u kB", (unsigned) (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned) (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
#endif
  this->request_redraw_(true);
}

bool InkApp::dispatch_(const char *what, int nargs, uint32_t budget, bool *handled) {
  lua_State *L = this->L_;
  if (L == nullptr)
    return false;
  int base = lua_gettop(L) - nargs;
  lua_pushcfunction(L, l_traceback);
  lua_insert(L, base + 1);
  lua_getglobal(L, "__call");
  lua_insert(L, base + 2);
  lua_pushstring(L, what);
  lua_insert(L, base + 3);
  this->call_start_ = millis();
  this->deadline_ = this->call_start_ + budget;
  if (this->deadline_ == 0)
    this->deadline_ = 1;
  int rc = lua_pcall(L, nargs + 1, 5, base + 1);
  this->deadline_ = 0;
  if (rc != LUA_OK) {
    const char *m = lua_tostring(L, -1);
    std::string msg = m ? m : "Fehler";
    if (rc == LUA_ERRMEM)
      msg = "Zu wenig Speicher";
    lua_settop(L, base);
    sd_release();
    this->fail_(msg);
    return false;
  }
  bool h = lua_toboolean(L, base + 2);
  bool d = lua_toboolean(L, base + 3);
  bool f = lua_toboolean(L, base + 4);
  int64_t nd = lua_tointeger(L, base + 5);
  bool q = lua_toboolean(L, base + 6);
  lua_settop(L, base);
  sd_release();  // Karte nach jedem App-Aufruf abmelden (geteilter Bus mit dem Display)
  this->next_deadline_ = nd;
  if (handled != nullptr)
    *handled = h;
  if (d)
    this->request_redraw_(f);
  if (q)
    this->quit_pending_ = true;
  return true;
}

void InkApp::close_() {
  if (this->L_ != nullptr) {
    lua_close(this->L_);
    this->L_ = nullptr;
  }
  this->mem_ = 0;
  this->next_deadline_ = -1;
  this->files_.clear();
  cpu_schnell_(false);
  this->target_ = nullptr;
  for (auto &l : this->layers_)
    delete l.second;
  this->layers_.clear();
  this->layer_bytes_ = 0;
}

void InkApp::fail_(const std::string &msg) {
  sd_release();
  ESP_LOGE(TAG, "%s: %s", this->app_id_.c_str(), msg.c_str());
  this->close_();
  this->loading_ = false;
  this->error_ = msg.size() > 700 ? msg.substr(0, 700) + " …" : msg;
  if (this->error_.empty())
    this->error_ = "Unbekannter Fehler";
  this->request_redraw_(false);
}

void InkApp::stop() {
  if (this->L_ != nullptr)
    this->dispatch_("leave", 0, 5000, nullptr);
  this->close_();
  this->error_.clear();
  this->loading_ = false;
  this->pending_id_.clear();
  this->quit_pending_ = false;
  this->want_redraw_ = false;
  this->want_orientation(0);
  this->return_to_.clear();
  this->motion_wanted_ = false;
}

void InkApp::finish_() {
  std::string back = this->return_to_;
  this->stop();
  if (!back.empty()) {
    // aus einer anderen App gestartet (z. B. SD-Karte): dorthin zurück
    this->start(back);
    this->request_redraw_(true);
    return;
  }
  if (this->quit_cb_)
    this->quit_cb_();
}

std::string InkApp::sd_status() { return sd_status_text(); }
InkApp *inkapp_current() { return g_self; }

// ---------------------------------------------------------------- Zeitzonen
namespace {
struct TzDef {
  const char *name;
  const char *off;
  int16_t std_min;      // UTC-Versatz in Minuten, östlich positiv
  uint8_t dst;          // 0 keine Sommerzeit, 1 EU, 2 USA/Kanada, 3 Australien (Süd-Ost), 4 Neuseeland
};
const TzDef TZ[] = {
    {"Auto", "", 0, 0},
    {"UTC", "UTC", 0, 0},
    {"London · Dublin · Lisbon", "UTC+0/+1", 0, 1},
    {"Berlin · Paris · Amsterdam", "UTC+1/+2", 60, 1},
    {"Athens · Helsinki · Kyiv", "UTC+2/+3", 120, 1},
    {"Istanbul · Moscow", "UTC+3", 180, 0},
    {"Dubai", "UTC+4", 240, 0},
    {"India", "UTC+5:30", 330, 0},
    {"Bangkok · Jakarta", "UTC+7", 420, 0},
    {"China · Singapore · Perth", "UTC+8", 480, 0},
    {"Tokyo · Seoul", "UTC+9", 540, 0},
    {"Brisbane", "UTC+10", 600, 0},
    {"Sydney · Melbourne", "UTC+10/+11", 600, 3},
    {"Auckland", "UTC+12/+13", 720, 4},
    {"Honolulu", "UTC-10", -600, 0},
    {"Anchorage", "UTC-9/-8", -540, 2},
    {"Los Angeles · Vancouver", "UTC-8/-7", -480, 2},
    {"Denver · Calgary", "UTC-7/-6", -420, 2},
    {"Phoenix", "UTC-7", -420, 0},
    {"Chicago · Mexico City", "UTC-6/-5", -360, 2},
    {"New York · Toronto", "UTC-5/-4", -300, 2},
    {"São Paulo · Buenos Aires", "UTC-3", -180, 0},
    {"Johannesburg · Cairo", "UTC+2", 120, 0},
};
constexpr int TZ_N = sizeof(TZ) / sizeof(TZ[0]);
}  // namespace

int tz_count() { return TZ_N; }
const char *tz_name(int idx) { return (idx >= 0 && idx < TZ_N) ? TZ[idx].name : "?"; }
const char *tz_offset(int idx) { return (idx >= 0 && idx < TZ_N) ? TZ[idx].off : ""; }

void tz_apply(int idx) {
#ifdef USE_TIME_TIMEZONE
  using namespace esphome::time;
  static ParsedTimezone automatisch{};
  static ParsedTimezone eigen{};
  static bool aktiv = false;
  auto gleich = [](const ParsedTimezone &a, const ParsedTimezone &b) {
    return a.std_offset_seconds == b.std_offset_seconds && a.dst_offset_seconds == b.dst_offset_seconds &&
           a.dst_start.type == b.dst_start.type && a.dst_start.month == b.dst_start.month &&
           a.dst_end.month == b.dst_end.month && a.dst_start.time_seconds == b.dst_start.time_seconds;
  };
  if (idx <= 0 || idx >= TZ_N) {
    if (aktiv)
      set_global_tz(automatisch);
    aktiv = false;
    return;
  }
  const TzDef &d = TZ[idx];
  ParsedTimezone tz{};
  tz.std_offset_seconds = -d.std_min * 60;   // POSIX: westlich positiv
  tz.dst_offset_seconds = tz.std_offset_seconds - 3600;
  auto regel = [](DSTRule &r, uint8_t monat, uint8_t woche, int32_t sek) {
    r.type = DSTRuleType::MONTH_WEEK_DAY;
    r.month = monat;
    r.week = woche;
    r.day_of_week = 0;   // Sonntag
    r.day = 0;
    r.time_seconds = sek;
  };
  switch (d.dst) {
    case 1: {   // EU: letzter Sonntag März/Oktober, 01:00 UTC
      const int32_t lokal = 3600 + d.std_min * 60;
      regel(tz.dst_start, 3, 5, lokal);
      regel(tz.dst_end, 10, 5, lokal + 3600);
      break;
    }
    case 2:   // USA/Kanada: 2. Sonntag März, 1. Sonntag November, 02:00 lokal
      regel(tz.dst_start, 3, 2, 7200);
      regel(tz.dst_end, 11, 1, 7200);
      break;
    case 3:   // Australien: 1. Sonntag Oktober bis 1. Sonntag April
      regel(tz.dst_start, 10, 1, 7200);
      regel(tz.dst_end, 4, 1, 10800);
      break;
    case 4:   // Neuseeland: letzter Sonntag September bis 1. Sonntag April
      regel(tz.dst_start, 9, 5, 7200);
      regel(tz.dst_end, 4, 1, 10800);
      break;
    default:
      tz.dst_offset_seconds = tz.std_offset_seconds;
      break;
  }
  const ParsedTimezone &jetzt = get_global_tz();
  if (!aktiv || !gleich(jetzt, eigen))
    automatisch = jetzt;   // Vorgabe bzw. von Home Assistant gesetzt – für „Auto" merken
  eigen = tz;
  aktiv = true;
  if (!gleich(jetzt, tz))
    set_global_tz(tz);
#endif
}

bool ink_de() {
  static bool de = false;
  static uint32_t stand = 0;
  if (g_self != nullptr && (stand == 0 || millis() - stand > 2000)) {   // NVS nicht bei jedem Aufruf lesen
    de = g_self->pref_get("lang") == "de";
    stand = millis() | 1;
  }
  return de;
}

std::string ink_tr(const std::string &msg) {
  if (ink_de() || msg.empty())
    return msg;
  // Längere Wendungen zuerst, damit Teilstücke nicht vorher ersetzt werden
  static const char *const paare[][2] = {
      {"Bitte als JPG speichern oder über die Weboberfläche verkleinert hochladen",
       "Please save it as JPG or upload a resized copy through the web interface"},
      {"PNG braucht zu lange (über 20 s) – bitte als JPG speichern", "PNG takes too long (over 20 s) – please save it as JPG"},
      {"Datei zu groß für den freien Speicher", "File too large for the free memory"},
      {"bitte verkleinert hochladen", "please upload a smaller copy"},
      {"Bildformat unbekannt (JPEG, PNG oder BMP)", "Unknown image format (JPEG, PNG or BMP)"},
      {"Höchstens 8 Netze – erst eins entfernen", "At most 8 networks – remove one first"},
      {"wird aus Home Assistant geladen …", "loading from Home Assistant …"},
      {"ZIP-Verfahren nicht unterstützt", "ZIP compression method not supported"},
      {"PNG unvollständig oder zu groß", "PNG incomplete or too large"},
      {"BMP-Format nicht unterstützt", "BMP format not supported"},
      {"JPEG wird nicht unterstützt", "JPEG is not supported"},
      {"PNG wird nicht unterstützt", "PNG is not supported"},
      {"Zeitlimit überschritten", "Time limit exceeded"},
      {"Kein Speicher für Lua", "Not enough memory for Lua"},
      {"Ordner nicht lesbar", "Folder not readable"},
      {"Ordner nicht leer", "Folder not empty"},
      {"zu tief verschachtelt", "nested too deeply"},
      {"unbekannter Auftrag", "unknown job"},
      {"die Wurzel bleibt", "the root folder cannot be changed"},
      {"nicht verschiebbar", "cannot be moved"},
      {"nicht schreibbar", "not writable"},
      {"nicht löschbar", "cannot be deleted"},
      {"nicht gefunden", "not found"},
      {"nicht lesbar", "not readable"},
      {"ungültige Schrift", "invalid font"},
      {"ungültiger Pfad", "invalid path"},
      {"ungültiger Bereich", "invalid range"},
      {"ungültiges Ziel", "invalid target"},
      {"Netzname ungültig", "invalid network name"},
      {"ZIP beschädigt", "ZIP damaged"},
      {"Eintrag zu groß", "entry too large"},
      {"Prüfsumme falsch", "checksum mismatch"},
      {"BMP unvollständig", "BMP incomplete"},
      {"PNG zu groß", "PNG too large"},
      {"JPEG-Fehler", "JPEG error"},
      {"kein Speicher", "out of memory"},
      {"PSRAM frei", "PSRAM free"},
      {"größter Block", "largest block"},
      {"kein ZIP", "not a ZIP file"},
      {"ist abgestürzt", "has crashed"},
  };
  std::string s = msg;
  for (auto &p : paare) {
    const size_t n = strlen(p[0]);
    size_t pos = 0;
    while ((pos = s.find(p[0], pos)) != std::string::npos) {
      s.replace(pos, n, p[1]);
      pos += strlen(p[1]);
    }
  }
  return s;
}

// ---------------------------------------------------------------- Bücherregal

static const char *const SHELF_KEY = "regal";
void InkApp::shelf_save_() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (auto &b : this->shelf_) {
    JsonObject o = arr.add<JsonObject>();
    o["p"] = b.path;
    o["t"] = b.title;
    o["s"] = b.pct;
  }
  std::string out;
  serializeJson(doc, out);
  static std::string last;  // NOLINT  nur bei Änderung in den Flash schreiben
  if (out == last)
    return;
  last = out;
  this->store_set(SHELF_KEY, out);
}
void InkApp::shelf_load_() {
  if (!this->shelf_.empty())
    return;
  std::string in;
  if (!this->store_get(SHELF_KEY, in) || in.empty())
    return;
  JsonDocument doc = json::parse_json(reinterpret_cast<const uint8_t *>(in.data()), in.size());
  for (JsonObject o : doc.as<JsonArray>()) {
    ShelfItem b;
    b.path = o["p"] | "";
    b.title = o["t"] | "";
    b.pct = o["s"] | 0;
    if (!b.path.empty())
      this->shelf_.push_back(b);
  }
}
// Cover fürs Menü-Regal aus dem Zwischenspeicher der SD-App (/.sticky/cover/<hash>.bmp)
void InkApp::shelf_covers_load_() {
  bool any = false;
  for (auto &b : this->shelf_)
    if (b.cover == nullptr)
      any = true;
  if (!any || !sd_ready(true))
    return;
  int n = 0;
  for (auto &b : this->shelf_) {
    if (b.cover != nullptr)
      continue;
    uint32_t h = 5381;
    for (unsigned char c : b.path)
      h = h * 33 + c;
    char f[48];
    snprintf(f, sizeof(f), "/.sticky/cover/%08x.bmp", (unsigned) h);
    if (sd_exists(f)) {
      b.cover = sd_load_cover(f);
      if (b.cover)
        n++;
    }
  }
  sd_release();
  ESP_LOGI(TAG, "Bücherregal: %u Bücher, %d Cover geladen", (unsigned) this->shelf_.size(), n);
}

void InkApp::shelf_put(const std::string &path, const std::string &title, int pct, Canvas *cover) {
  ShelfItem item;
  item.path = path;
  for (auto it = this->shelf_.begin(); it != this->shelf_.end(); ++it) {
    if (it->path == path) {
      item = *it;
      this->shelf_.erase(it);
      break;
    }
  }
  if (!title.empty())
    item.title = title;
  if (pct >= 0)
    item.pct = pct;
  if (cover != nullptr) {
    delete item.cover;
    item.cover = cover;
  }
  this->shelf_.insert(this->shelf_.begin(), item);
  ESP_LOGD(TAG, "Regal: %s (%u Einträge)", path.c_str(), (unsigned) this->shelf_.size());
  while (this->shelf_.size() > 10) {
    delete this->shelf_.back().cover;
    this->shelf_.pop_back();
  }
  this->shelf_save_();
}
void InkApp::shelf_remove(const std::string &path) {
  for (auto it = this->shelf_.begin(); it != this->shelf_.end(); ++it) {
    if (it->path == path) {
      delete it->cover;
      this->shelf_.erase(it);
      this->shelf_save_();
      return;
    }
  }
}
void InkApp::draw_cover(display::Display &it, int idx, int x, int y, int w, int h, bool invert) {
  if (idx < 0 || idx >= (int) this->shelf_.size() || this->shelf_[idx].cover == nullptr)
    return;
  Canvas *c = this->shelf_[idx].cover;
  const int ox = x + (w - c->w_) / 2, oy = y + (h - c->h_) / 2;
  for (int j = 0; j < c->h_ && j < h; j++)
    for (int i = 0; i < c->w_ && i < w; i++)
      it.draw_pixel_at(ox + i, oy + j, (c->black(i, j) != invert) ? display::COLOR_OFF : display::COLOR_ON);
}

// Ordner einer SD-App lesen: manifest.json (InkApp-Format) ist optional
bool sd_app_info_(const std::string &dir, AppInfo &a) {
  std::string name = dir.substr(dir.rfind('/') + 1);
  a.id = "sd:" + name;
  a.name = name;
  a.sd_dir = dir;
  PsString man;
  std::string err;
  if (sd_exists(dir + "/manifest.json") && sd_read(dir + "/manifest.json", man, 0, 64 * 1024, err) && !man.empty()) {
    JsonDocument doc = json::parse_json(reinterpret_cast<const uint8_t *>(man.data()), man.size());
    JsonObject o = doc.as<JsonObject>();
    if (!o.isNull()) {
      std::string nm = o["name"] | (o["display_name"] | (o["title"] | ""));
      if (!nm.empty())
        a.name = nm;
      a.version = o["version"] | "";
      a.desc = o["description"] | (o["desc"] | "");
      a.entry = o["entry"] | (o["main"] | "index.lua");
      std::string ori = o["orientation"] | "";
      if (ori.empty())
        ori = o["display"]["orientation"] | "";
      a.orientation = ori.rfind("portrait", 0) == 0 ? 1 : (ori.rfind("landscape", 0) == 0 ? 2 : 0);
    }
  }
  return sd_exists(dir + "/" + a.entry);
}

// Apps auf der SD-Karte: /apps/<ordner>/index.lua, optional manifest.json
void InkApp::add_sd_apps_(std::vector<AppInfo> &list) {
  std::vector<SdEntry> dirs;
  std::string err;
  if (!sd_ready() || !sd_list("/apps", dirs, err)) {
    sd_release();
    return;
  }
  int n = 0;
  for (auto &d : dirs) {
    if (!d.dir)
      continue;
    std::string dir = "/apps/" + d.name;
    AppInfo a;
    if (!sd_app_info_(dir, a))
      continue;
    a.desc = a.desc.empty() ? std::string("von der SD-Karte") : a.desc;
    a.files = {a.entry};
    list.push_back(a);
    n++;
  }
  if (n)
    ESP_LOGI(TAG, "%d App(s) auf der SD-Karte", n);
  sd_release();
}

void InkApp::job_done_() {
  Job j = std::move(this->job_);
  this->job_ = Job{};
  this->job_state_.store(0);
  if (j.kind == 1) {
    this->catalogue_loading_ = false;
    std::vector<AppInfo> list = this->builtins_;
    int remote = 0;
    if (!j.err.empty() || j.status != 200) {
      this->catalogue_status_ = j.err.empty() ? "keine Apps in Home Assistant (HTTP " + std::to_string(j.status) + ")"
                                              : "Home Assistant nicht erreichbar";
    } else {
      JsonDocument doc = json::parse_json(reinterpret_cast<const uint8_t *>(j.resp.data()), j.resp.size());
      JsonVariant root = doc.as<JsonVariant>();
      JsonArray arr = root.is<JsonArray>() ? root.as<JsonArray>() : root["apps"].as<JsonArray>();
      for (JsonObject o : arr) {
        std::string id = o["id"] | "";
        if (id.empty())
          continue;
        AppInfo a;
        a.id = id;
        a.name = o["name"] | id.c_str();
        a.version = o["version"] | "";
        a.desc = o["description"] | (o["desc"] | "");
        a.entry = o["entry"] | "index.lua";
        std::string ori = o["orientation"] | "";
        a.orientation = ori.rfind("portrait", 0) == 0 ? 1 : (ori.rfind("landscape", 0) == 0 ? 2 : 0);
        for (JsonVariant f : o["files"].as<JsonArray>())
          a.files.push_back(f.as<std::string>());
        if (a.files.empty())
          a.files.push_back(a.entry);
        a.remote = true;
        bool merged = false;
        for (auto &b : list) {
          if (b.id == a.id) {
            a.builtin_src = b.builtin_src;
            if (a.version.empty())
              a.version = b.version;
            b = a;
            merged = true;
          }
        }
        if (!merged)
          list.push_back(a);
        remote++;
      }
      this->catalogue_status_ = remote ? std::to_string(remote) + " aus Home Assistant" : "keine Apps in apps.json";
    }
    this->add_sd_apps_(list);
    this->apps_ = list;
    if (this->catalogue_cb_)
      this->catalogue_cb_();
    return;
  }
  if (j.kind == 2) {
    if (this->pending_id_ != this->app_id_)
      return;  // inzwischen abgebrochen
    this->pending_id_.clear();
    if (j.err.empty()) {
      this->files_ = std::move(j.out);
      ESP_LOGI(TAG, "%s aus Home Assistant geladen (%u Dateien)", this->app_id_.c_str(), (unsigned) this->files_.size());
      this->begin_();
      return;
    }
    const char *src = nullptr;
    for (auto &b : this->builtins_)
      if (b.id == this->app_id_)
        src = b.builtin_src;
    if (src != nullptr) {
      ESP_LOGW(TAG, "%s: Laden aus Home Assistant fehlgeschlagen (%s), nehme eingebaute Version", this->app_id_.c_str(),
               j.err.c_str());
      this->files_.clear();
      this->files_["index.lua"] = src;
      this->cur_entry_ = "index.lua";
      this->begin_();
      return;
    }
    this->fail_("Konnte die App nicht aus Home Assistant laden: " + j.err);
    return;
  }
  if (j.kind == 3 && this->L_ != nullptr) {
    lua_pushinteger(this->L_, j.status);
    lua_pushlstring(this->L_, j.resp.data(), j.resp.size());
    if (j.err.empty())
      lua_pushnil(this->L_);
    else
      lua_pushstring(this->L_, j.err.c_str());
    this->dispatch_("net", 3, 8000, nullptr);
  }
}

void InkApp::loop() {
  ha_loop();
  sd_job_step();
  if (this->job_state_.load() == 3)
    this->job_done_();
  if (this->job_state_.load() == 0) {
    if (!this->pending_id_.empty() && this->loading_ && this->pending_id_ == this->app_id_ && !this->pending_sent_) {
      this->job_ = Job{};
      this->job_.kind = 2;
      this->job_.url = this->base_url_ + this->pending_id_ + "/";
      this->job_.files = this->pending_files_;
      this->job_.timeout = 8000;
      this->pending_sent_ = true;
      submit_(this);
    } else if (this->catalogue_wanted_) {
      this->refresh_catalogue();
    }
  }
  if (this->job_state_.load() == 0)
    this->pending_sent_ = false;
  if (this->L_ != nullptr && this->next_deadline_ >= 0 &&
      (int32_t) (millis() - (uint32_t) this->next_deadline_) >= 0) {
    lua_pushinteger(this->L_, (lua_Integer) millis());
    this->dispatch_("pump", 1, 8000, nullptr);
  }
  if (!this->launch_pending_.empty()) {
    std::string t = std::move(this->launch_pending_);
    this->launch_pending_.clear();
    std::string back = this->app_id_;
    this->quit_pending_ = false;
    this->stop();
    if (this->start(t))
      this->return_to_ = back;
    else if (!back.empty() && this->error_.empty())
      this->start(back);
    else
      this->return_to_ = back;
    this->request_redraw_(true);
    return;
  }
  if (this->quit_pending_) {
    this->quit_pending_ = false;
    this->finish_();
    return;
  }
  if (this->want_redraw_ && this->redraw_cb_) {
    if (this->redraw_cb_(this->want_full_)) {
      this->want_redraw_ = false;
      this->want_full_ = false;
    }
  }
}

// ---------------------------------------------------------------- Eingaben

static void push_event_(lua_State *L, const char *type, const char *k1, const char *v1, const char *k2,
                        const char *v2) {
  lua_newtable(L);
  lua_pushstring(L, type);
  lua_setfield(L, -2, "type");
  if (k1 && v1) {
    lua_pushstring(L, v1);
    lua_setfield(L, -2, k1);
  }
  if (k2 && v2) {
    lua_pushstring(L, v2);
    lua_setfield(L, -2, k2);
  }
}

void InkApp::pointer(const char *phase, int x, int y, const char *gesture) {
  if (this->L_ == nullptr) {
    if (!this->error_.empty() && strcmp(phase, "up") == 0)
      this->finish_();
    return;
  }
  push_event_(this->L_, "pointer", "phase", phase, "gesture", (gesture && *gesture) ? gesture : nullptr);
  lua_pushinteger(this->L_, x);
  lua_setfield(this->L_, -2, "x");
  lua_pushinteger(this->L_, y);
  lua_setfield(this->L_, -2, "y");
  if (strcmp(phase, "up") == 0) {
    if (this->stroke_.size() >= 4) {
      lua_createtable(this->L_, this->stroke_.size(), 0);
      for (size_t i = 0; i < this->stroke_.size(); i++) {
        lua_pushinteger(this->L_, this->stroke_[i]);
        lua_rawseti(this->L_, -2, i + 1);
      }
      lua_setfield(this->L_, -2, "points");
    }
    this->stroke_.clear();
  }
  this->dispatch_("input", 1, 8000, nullptr);
}

bool InkApp::wifi_on() const { return wifi_enabled(); }
InkApp *g_self_app() { return g_self; }
std::string InkApp::local_ip() const { return wifi_ip(); }
const std::string &InkApp::web_last() const { return sd_web_last(); }
std::string InkApp::pref_get(const std::string &k) {
  std::string out;
  if (!this->store_get(key_('k', "__geraet", k), out))
    out.clear();
  return out;
}
bool InkApp::pref_set(const std::string &k, const std::string &v) { return this->store_set(key_('k', "__geraet", k), v); }
void InkApp::ha_link(const std::string &entity, const std::string &attr, std::function<void(const std::string &)> set) {
  ::esphome::inkapp::ha_link(entity, attr, std::move(set));
}
bool InkApp::ha_remote() const { return ::esphome::inkapp::ha_remote(); }
bool InkApp::ha_configure(const std::string &url, const std::string &token) {
  return ::esphome::inkapp::ha_configure(url, token);
}
std::string InkApp::ha_state() const { return ::esphome::inkapp::ha_status(); }
void InkApp::ha_call(const std::string &service, const std::vector<std::pair<std::string, std::string>> &data) {
  ::esphome::inkapp::ha_call(service, data);
}
void InkApp::wifi_toggle() { wifi_set_enabled(!wifi_enabled()); }

void InkApp::key(const char *key, const char *phase) {
  if (this->L_ == nullptr) {
    if (!this->error_.empty() && strcmp(phase, "up") == 0)
      this->finish_();
    return;
  }
  push_event_(this->L_, "key", "key", key, "phase", phase);
  this->dispatch_("input", 1, 8000, nullptr);
}

void InkApp::back() {
  if (this->L_ == nullptr) {
    this->finish_();
    return;
  }
  push_event_(this->L_, "key", "key", "back", "phase", "down");
  this->dispatch_("input", 1, 8000, nullptr);
  if (this->L_ == nullptr)
    return;
  bool handled = false;
  push_event_(this->L_, "key", "key", "back", "phase", "up");
  if (!this->dispatch_("input", 1, 8000, &handled))
    return;
  if (!handled)
    this->finish_();
}

// ---------------------------------------------------------------- Anzeige

font::Font *InkApp::font_near_(int px, bool bold) {
  font::Font *best = nullptr;
  int bd = 1 << 30;
  for (auto &f : this->fonts_) {
    if (!f.family.empty())
      continue;
    int d = std::abs(f.px - px) * 2 + (f.bold == bold ? 0 : 9);
    if (d < bd) {
      bd = d;
      best = f.font;
    }
  }
  return best;
}

void InkApp::draw_message_(display::Display &it, const std::string &title, const std::string &text) {
  const int w = it.get_width(), h = it.get_height();
  font::Font *ft = this->font_near_(32, true), *fx = this->font_near_(20, false), *fs = this->font_near_(17, false);
  if (ft == nullptr)
    return;
  it.fill(display::COLOR_ON);
  const int m = 40;
  int y = h / 4;
  it.print(w / 2, y, ft, display::COLOR_OFF, TextAlign::TOP_CENTER, title.c_str());
  y += ft->get_height() + 24;
  // Text umbrechen
  std::vector<std::string> lines;
  std::string cur, word;
  auto width = [&](const std::string &s) {
    int ww = 0, xo, bl, hh;
    if (!s.empty())
      fx->measure(s.c_str(), &ww, &xo, &bl, &hh);
    return ww;
  };
  auto flush_word = [&]() {
    if (word.empty())
      return;
    std::string t = cur.empty() ? word : cur + " " + word;
    if (width(t) <= w - 2 * m || cur.empty())
      cur = t;
    else {
      lines.push_back(cur);
      cur = word;
    }
    word.clear();
  };
  for (char c : text) {
    if (c == ' ' || c == '\t')
      flush_word();
    else if (c == '\n') {
      flush_word();
      lines.push_back(cur);
      cur.clear();
    } else
      word += c;
  }
  flush_word();
  if (!cur.empty())
    lines.push_back(cur);
  const int lh = fx->get_height() + 4;
  for (auto &l : lines) {
    if (y + lh > h - 70)
      break;
    it.print(w / 2, y, fx, display::COLOR_OFF, TextAlign::TOP_CENTER, l.c_str());
    y += lh;
  }
  it.print(w / 2, h - 40, fs, display::COLOR_OFF, TextAlign::BOTTOM_CENTER,
           ink_de() ? "Antippen oder OK lang = zurück zur App-Liste" : "Tap or hold OK = back to the app list");
}

void InkApp::draw(display::Display &it) {
  this->it_ = &it;
  if (this->L_ != nullptr) {
    uint32_t t0 = millis();
    this->target_ = nullptr;
    this->dispatch_("draw", 0, 6000, nullptr);
    uint32_t dt = millis() - t0;
    if (dt > 400)
      ESP_LOGI(TAG, "%s: Zeichnen dauerte %u ms", this->app_id_.c_str(), (unsigned) dt);
    this->want_redraw_ = false;  // gerade gezeichnet
    this->want_full_ = false;
  }
  this->it_ = nullptr;
  if (this->L_ == nullptr) {
    if (this->loading_)
      this->draw_message_(it, this->cur_name_, ink_tr("wird aus Home Assistant geladen …"));
    else if (!this->error_.empty())
      this->draw_message_(it, this->cur_name_ + (ink_de() ? " ist abgestürzt" : " has crashed"), ink_tr(this->error_));
  }
}

}  // namespace inkapp
}  // namespace esphome
