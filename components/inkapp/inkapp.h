#pragma once
// InkApp-Laufzeit für die reTerminal Sticky: Lua-Apps im Stil der Xteink-InkApps.
// Apps sind fest eingebaut oder kommen aus Home Assistant (/local/sticky/apps/).

#include "esphome/core/component.h"
#include "esphome/components/display/display.h"
#include "esphome/components/font/font.h"
#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "inkapp_lua.h"

#ifdef USE_ESP32
#include <esp_heap_caps.h>
#endif

namespace esphome {
namespace inkapp {

// Speicher im PSRAM (8 MB) statt im knappen internen RAM: für App-Dateien und Netzantworten
template<class T> struct PsAlloc {
  using value_type = T;
  PsAlloc() = default;
  template<class U> PsAlloc(const PsAlloc<U> &) {}
  T *allocate(size_t n) {
#ifdef USE_ESP32
    void *p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == nullptr)
      p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_8BIT);
#else
    void *p = malloc(n * sizeof(T));
#endif
    return static_cast<T *>(p);
  }
  void deallocate(T *p, size_t) { free(p); }
};
template<class T, class U> bool operator==(const PsAlloc<T> &, const PsAlloc<U> &) { return true; }
template<class T, class U> bool operator!=(const PsAlloc<T> &, const PsAlloc<U> &) { return false; }
using PsString = std::basic_string<char, std::char_traits<char>, PsAlloc<char>>;

// Offscreen-Ebene (ctx.layers): 1 Bit pro Pixel im PSRAM, zeichnet wie ein Display
class Canvas : public display::Display {
 public:
  Canvas(int w, int h);
  virtual ~Canvas();
  bool ok() const { return this->buf_ != nullptr; }
  void update() override {}
  void fill(Color c) override;
  void draw_pixel_at(int x, int y, Color c) override;
  void hspan(int x, int y, int w, bool on);   // schnell, ohne Clipping
  static bool is_canvas(display::Display *d);
  display::DisplayType get_display_type() override { return display::DISPLAY_TYPE_BINARY; }
  int get_width_internal() override { return this->w_; }
  int get_height_internal() override { return this->h_; }
  inline bool black(int x, int y) const {
    return (this->buf_[(y * this->w_ + x) >> 3] >> ((y * this->w_ + x) & 7)) & 1;
  }
  int w_, h_;
  uint8_t *buf_{nullptr};
};

// HTTP(S)-Anfrage (blockierend, nur aus Hintergrund-Tasks aufrufen)
bool http_request(const std::string &url, const std::string &method, const std::string &body,
                  const std::string &headers, int timeout, int &status, PsString &resp, std::string &err);

// Schnelles Füllen: Flächen zeilenweise in einem Rutsch statt Pixel für Pixel (E-Paper-Puffer bzw. Ebene)
void fast_fill(display::Display &it, int x, int y, int w, int h, Color c);
void fast_rrect(display::Display &it, int x, int y, int w, int h, int r, Color c);

struct FontEntry {
  font::Font *font;
  int px;
  bool bold;
  std::string family;  // "" = Standard (Inter), sonst z. B. "lexend"
};

struct AppInfo {
  std::string id, name, version, desc, entry{"index.lua"};
  std::vector<std::string> files;
  const char *builtin_src{nullptr};  // eingebauter Quelltext (index.lua)
  std::vector<std::pair<std::string, const char *>> builtin_files;  // weitere eingebaute Dateien
  bool remote{false};                // liegt (auch) in Home Assistant
  int orientation{0};                // 0 egal, 1 hochkant, 2 quer
  std::string sd_dir;                // liegt auf der SD-Karte (z. B. "/apps/foo")
};

// Bücherregal fürs Menü: zuletzt gelesene Bücher (Titel und Stand in NVS, Cover im PSRAM)
struct ShelfItem {
  std::string path, title;
  int pct{0};
  Canvas *cover{nullptr};
};

struct Job {
  int kind{0};  // 1 Liste, 2 App-Dateien, 3 Netzanfrage
  std::string url, method, body, headers;
  int timeout{8000};
  std::vector<std::string> files;
  // Ergebnis
  int status{0};
  PsString resp;
  std::string err;
  std::map<std::string, PsString> out;
};

class InkApp : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::LATE; }

  // Konfiguration
  void set_display(display::Display *d) { this->display_ = d; }
  display::Display *screen_display() const { return this->it_ != nullptr ? this->it_ : this->display_; }
  void add_font(font::Font *f, int px, bool bold, const char *family = "") { this->fonts_.push_back({f, px, bold, family}); }
  void set_base_url(const std::string &u) { this->base_url_ = u; }
  void set_prelude(const char *p) { this->prelude_ = p; }
  void set_memory_limit(size_t b) { this->mem_limit_ = b; }
  void add_builtin(const char *id, const char *name, const char *version, const char *desc, const char *src);
  void add_builtin_file(const char *id, const char *path, const char *src);
  void set_redraw_callback(std::function<bool(bool)> cb) { this->redraw_cb_ = std::move(cb); }
  void set_quit_callback(std::function<void()> cb) { this->quit_cb_ = std::move(cb); }
  void set_battery_callback(std::function<float()> cb) { this->battery_cb_ = std::move(cb); }
  void set_catalogue_callback(std::function<void()> cb) { this->catalogue_cb_ = std::move(cb); }
  // App wünscht eine Lage: 0 egal, 1 hochkant, 2 quer
  void set_orientation_callback(std::function<void(int)> cb) { this->orient_cb_ = std::move(cb); }
  void set_builtin_orientation(const char *id, int o);
  void want_orientation(int o) {
    if (o != this->orient_now_ && this->orient_cb_) this->orient_cb_(o);
    this->orient_now_ = o;
  }

  // App-Liste
  void refresh_catalogue();
  bool catalogue_busy() const { return this->catalogue_loading_; }
  const std::vector<AppInfo> &apps() const { return this->apps_; }
  const std::string &catalogue_status() const { return this->catalogue_status_; }

  // Laufende App
  bool start(const std::string &id);
  void stop();                       // on_leave, Zustand speichern, beenden
  bool active() const { return this->L_ != nullptr || this->loading_ || !this->error_.empty(); }
  bool running() const { return this->L_ != nullptr; }
  // Bewegungssensor für Apps: die App schaltet ihn ein, die YAML liefert Werte und das Ereignis "shake"
  bool motion_wanted_{false};
  float motion_[3]{0.0f, 0.0f, 0.0f};   // Schwerkraft in g, Bildschirmachsen (x rechts, y unten, z aus dem Bild)
  const std::string &current_name() const { return this->cur_name_; }
  const std::string &current_id() const { return this->app_id_; }
  // aus einer App heraus eine andere starten (id oder SD-Ordner "/apps/x"); danach zurück
  void launch(const std::string &target) { this->launch_pending_ = target; }
  // SD-Karte: Kurzstatus fürs Menü
  std::string sd_status();
  // Bücherregal
  const std::vector<ShelfItem> &shelf() const { return this->shelf_; }
  void draw_cover(display::Display &it, int idx, int x, int y, int w, int h, bool invert = false);
  // Startwunsch für die nächste App (z. B. "shelf" oder "open:/buecher/x.epub"), liest die App einmal aus
  void set_launch_arg(const std::string &a) { this->launch_arg_ = a; }
  std::string take_launch_arg() {
    std::string a = std::move(this->launch_arg_);
    this->launch_arg_.clear();
    return a;
  }
  void shelf_put(const std::string &path, const std::string &title, int pct, Canvas *cover);
  void shelf_remove(const std::string &path);
  void draw(display::Display &it);   // ganzer Bildschirm
  void pointer(const char *phase, int x, int y, const char *gesture);
  // Geräteweite Einstellungen (NVS)
  std::string pref_get(const std::string &k);
  bool pref_set(const std::string &k, const std::string &v);
  // Home Assistant von unterwegs (inkapp_ha.cpp)
  void ha_link(const std::string &entity, const std::string &attr, std::function<void(const std::string &)> set);
  bool ha_remote() const;
  bool ha_configure(const std::string &url, const std::string &token);
  std::string ha_state() const;
  void ha_call(const std::string &service, const std::vector<std::pair<std::string, std::string>> &data);
  // Adresse im WLAN ("192.168.…", leer ohne Verbindung) und letzte Aktion im Datei-Browser
  std::string local_ip() const;
  const std::string &web_last() const;
  // WLAN an/aus (Schnellleiste)
  bool wifi_on() const;
  void wifi_toggle();
  // Fingerspur für Handschrift: beim Aufsetzen beginnen, beim Bewegen ergänzen; das "up"-Ereignis bekommt sie als points
  void stroke_begin(int x, int y) {
    this->stroke_.clear();
    this->stroke_add(x, y);
  }
  void stroke_add(int x, int y) {
    if (this->stroke_.size() >= 2 * 600)
      return;
    if (!this->stroke_.empty()) {
      int dx = x - this->stroke_[this->stroke_.size() - 2], dy = y - this->stroke_.back();
      if (dx * dx + dy * dy < 9)
        return;  // unter 3 Pixeln: nichts Neues
    }
    this->stroke_.push_back((int16_t) x);
    this->stroke_.push_back((int16_t) y);
  }
  void key(const char *key, const char *phase);
  void back();                       // Zurück: App fragt, sonst beenden

  // für die Lua-Grundfunktionen
  display::Display *it_{nullptr};
  display::Display *target_{nullptr};       // gerade bemalte Ebene (nullptr = Bildschirm)
  std::map<int, Canvas *> layers_;
  int next_layer_{1};
  size_t layer_bytes_{0};
  std::vector<FontEntry> fonts_;
  size_t mem_{0};
  size_t mem_limit_{2 * 1024 * 1024};
  uint32_t deadline_{0};
  uint32_t call_start_{0};
  std::string app_id_;
  std::map<std::string, PsString> files_;
  std::vector<int16_t> stroke_;
  std::string sd_dir_;  // App von der SD-Karte: Dateien bei Bedarf nachladen
  std::function<float()> battery_cb_;
  bool submit_net(const std::string &url, const std::string &method, const std::string &body,
                  const std::string &headers, int timeout);
  bool store_get(const std::string &key, std::string &out);
  bool store_set(const std::string &key, const std::string &val);
  bool store_del(const std::string &key);
  void extend(int ms);

  // Hintergrund-Arbeiter (Netz)
  std::atomic<int> job_state_{0};  // 0 frei, 1 wartet, 2 läuft, 3 fertig
  Job job_;
  void run_job_();
  void *task_ptr() const { return this->task_; }

 protected:
  bool dispatch_(const char *what, int nargs, uint32_t budget, bool *handled);
  void begin_();
  void fail_(const std::string &msg);
  void close_();
  void request_redraw_(bool full) {
    this->want_redraw_ = true;
    this->want_full_ |= full;
  }
  void job_done_();
  void finish_();
  font::Font *font_near_(int px, bool bold);
  void draw_message_(display::Display &it, const std::string &title, const std::string &text);

  display::Display *display_{nullptr};
  const char *prelude_{nullptr};
  std::string base_url_;
  std::vector<AppInfo> builtins_;
  std::vector<AppInfo> apps_;
  std::string catalogue_status_;
  bool catalogue_loading_{false};

  lua_State *L_{nullptr};
  bool loading_{false};
  std::string error_;
  std::string cur_name_, cur_version_, cur_entry_;
  std::string pending_id_;
  std::vector<std::string> pending_files_;
  bool pending_sent_{false};
  bool quit_pending_{false};
  bool catalogue_wanted_{false};
  std::function<void()> catalogue_cb_;
  std::function<void(int)> orient_cb_;
  int orient_now_{0};
  int cur_orientation_{0};
  int64_t next_deadline_{-1};
  bool want_redraw_{false};
  bool want_full_{false};
  std::function<bool(bool)> redraw_cb_;
  std::function<void()> quit_cb_;
  void *task_{nullptr};
  std::string launch_pending_;
  std::string launch_arg_;
  std::vector<ShelfItem> shelf_;
  void shelf_save_();
  void shelf_load_();
  void shelf_covers_load_();
  std::string return_to_;
  void add_sd_apps_(std::vector<AppInfo> &list);
};

// Oberflächensprache (Einstellung "lang"): true = Deutsch. Meldungen der Firmware sind intern
// deutsch; ink_tr() übersetzt sie für die englische Oberfläche, bevor sie Apps oder Nutzer sehen.
bool ink_de();
std::string ink_tr(const std::string &msg);

// Zeitzone (Einstellungen › Zeit & Anzeige). 0 = automatisch (Firmware-Vorgabe bzw. von Home Assistant),
// sonst ein Eintrag aus der eingebauten Liste. tz_apply() beim Start, bei Änderung und jede Minute aufrufen.
int tz_count();
const char *tz_name(int idx);
const char *tz_offset(int idx);
void tz_apply(int idx);

}  // namespace inkapp
}  // namespace esphome
