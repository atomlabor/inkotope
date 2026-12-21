// SD-Karte (FAT über SPI am Display-Bus), Dateizugriff und ZIP/Inflate für die InkApp-Laufzeit.
#include "inkapp_sd.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef USE_ESP32
#include <esp_heap_caps.h>
#include <esp_vfs_fat.h>
#include <driver/sdspi_host.h>
#include <driver/spi_common.h>
#include <sdmmc_cmd.h>
#include <driver/gpio.h>
#endif

namespace esphome {
namespace inkapp {

static const char *const TAG = "inkapp.sd";

#ifdef USE_ESP32
static const char *const SD_ROOT = "/sd";
static sdmmc_card_t *g_card = nullptr;  // NOLINT
static const gpio_num_t SD_CS = GPIO_NUM_8;     // Chip-Select der Karte
static const gpio_num_t SD_POWER = GPIO_NUM_10; // Versorgung des Kartenslots (high = an)
static bool g_need_reset = false;               // NOLINT
// Takt: am geteilten Bus mit dem Display gab es bei 10 und 20 MHz Bitfehler, also vorsichtig
// anfangen und nach jedem Übertragungsfehler weiter halbieren (bis 1 MHz)
static int g_freq_khz = 10000;                  // NOLINT

// Nach dem Abmelden lässt der SDSPI-Treiber CS offen (Eingang ohne Pull-up). Dann liest eine
// gerade eingesteckte Karte den Display-Verkehr als Befehle mit und hängt sich auf.
// Deshalb CS selbst wieder fest auf high legen.
static void cs_high_() {
  gpio_config_t c{};
  c.pin_bit_mask = 1ULL << SD_CS;
  c.mode = GPIO_MODE_OUTPUT;
  c.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&c);
  gpio_set_level(SD_CS, 1);
}

// Karte kurz stromlos machen. Die Intenso-Karte (Controller "asdfg") lässt sich nach dem Abmelden
// nicht wieder anmelden (CMD0/CMD8 ohne Antwort, 0x107/0x108) und liest direkt nach dem Einschalten
// den ersten Sektor falsch. Darum vor jedem Einbinden: Strom aus, Strom an, Karte hochfahren lassen.
// CS ist währenddessen low, sonst speist der Pull-up die stromlose Karte über ihren CS-Pin.
static void power_cycle_(uint32_t off_ms, uint32_t settle_ms) {
  ESP_LOGD(TAG, "Kartenslot aus und wieder an");
  gpio_set_level(SD_CS, 0);
  gpio_set_level(SD_POWER, 0);
  delay(off_ms);
  App.feed_wdt();
  gpio_set_level(SD_POWER, 1);
  delay(5);
  gpio_set_level(SD_CS, 1);
  delay(settle_ms);
  App.feed_wdt();
}
#else
static std::string host_root_() {
  const char *e = getenv("INKAPP_SD");
  return e ? e : "sd";
}
#endif
static bool g_mounted = false;                 // NOLINT
static uint32_t g_last_try = 0;                // NOLINT
static bool g_tried = false;                   // NOLINT
static std::string g_status = "noch nicht geprüft";  // NOLINT
static uint32_t g_gen = 0;                     // NOLINT  zählt Kartenwechsel
static uint32_t g_serial = 0;                  // NOLINT  Seriennummer der zuletzt gesehenen Karte
static bool g_removed = false;                 // NOLINT
static uint32_t g_last_check = 0;              // NOLINT

static void sd_lost_();

// Das E-Paper (BUSY = GPIO18, high = es schaltet gerade die Pixel) zieht beim Umschalten Strom
// aus derselben 3,3-V-Schiene. Seeed liest die Karte deshalb nie während eines Refreshs –
// wir warten auch, bis das Display fertig ist (höchstens 6 s).
static bool panel_busy_() {
#ifdef USE_ESP32
  return gpio_get_level(GPIO_NUM_18) == 1;
#else
  return false;
#endif
}
static void wait_panel_() {
  if (!panel_busy_())
    return;
  uint32_t t = millis();
  while (panel_busy_() && millis() - t < 2000) {
    delay(5);
    App.feed_wdt();
  }
  delay(20);  // Spannung erholen lassen
}

// Steckt die Karte noch? (SPI: Statusabfrage CMD13, kostet unter 1 ms)
static bool card_alive_() {
#ifdef USE_ESP32
  return g_card != nullptr && sdmmc_get_status(g_card) == ESP_OK;
#else
  struct stat st {};
  return stat(host_root_().c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static void fmt_gb_(char *b, size_t n, uint64_t bytes) {
  double gb = bytes / 1e9;
  if (gb >= 10)
    snprintf(b, n, "%.0f GB", gb);
  else
    snprintf(b, n, "%.1f GB", gb);
  for (char *p = b; *p; p++)
    if (*p == '.')
      *p = ',';
}

static void update_status_() {
  if (!g_mounted)
    return;
#ifdef USE_ESP32
  // Kartengröße statt freiem Platz: den freien Platz zu ermitteln kann bei großen Karten den ganzen
  // FAT lesen (Sekunden, Watchdog) – das sparen wir uns
  if (g_card != nullptr) {
    char a[24];
    fmt_gb_(a, sizeof(a), (uint64_t) g_card->csd.capacity * g_card->csd.sector_size);
    g_status = std::string("bereit · ") + a;
  } else {
    g_status = "bereit";
  }
#else
  g_status = "bereit (Testordner)";
#endif
}

// Kartenschalter im Slot: GPIO11 ist low, wenn eine Karte steckt (Pull-up intern, auf der Platine fehlt er).
// Gefunden bei Sticky OS und Markus Staubs Sticky-Firmware (beide MIT).
static bool card_in_() {
#ifdef USE_ESP32
  static bool init = false;
  if (!init) {
    gpio_config_t c{};
    c.pin_bit_mask = 1ULL << GPIO_NUM_11;
    c.mode = GPIO_MODE_INPUT;
    c.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&c);
    init = true;
    delay(2);
  }
  return gpio_get_level(GPIO_NUM_11) == 0;
#else
  return true;
#endif
}

bool sd_ready(bool force) {
  if (!card_in_()) {
    if (g_mounted) {
      ESP_LOGI(TAG, "SD-Karte herausgenommen");
#ifdef USE_ESP32
      if (g_card != nullptr)
        esp_vfs_fat_sdcard_unmount(SD_ROOT, g_card);
      g_card = nullptr;
      cs_high_();
#endif
      g_removed = true;
    }
    g_mounted = false;
    g_tried = false;
    g_status = "keine Karte";
    return false;
  }
  wait_panel_();
  if (g_mounted) {
    // Karte gezogen oder getauscht? Höchstens alle 1,5 s nachsehen
    if (!force && millis() - g_last_check < 1500)
      return true;
    g_last_check = millis();
    if (card_alive_())
      return true;
    ESP_LOGW(TAG, "SD-Karte entfernt");
    sd_lost_();
    g_removed = true;
    force = true;  // gleich neu versuchen (neue Karte?)
  }
  if (g_tried && !force && millis() - g_last_try < 5000)
    return false;
  g_tried = true;
  g_last_try = millis();
#ifdef USE_ESP32
  uint32_t t0 = millis();
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;  // derselbe Bus wie das Display (ESPHome hat ihn schon eingerichtet)
  host.max_freq_khz = g_freq_khz;
  gpio_set_pull_mode(GPIO_NUM_12, GPIO_PULLUP_ONLY);  // MISO der Karte (DO) braucht einen Pull-up
  sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
  slot.gpio_cs = GPIO_NUM_8;
  slot.host_id = SPI2_HOST;
  esp_vfs_fat_sdmmc_mount_config_t mc{};
  mc.format_if_mount_failed = false;
  mc.max_files = 4;
  mc.allocation_unit_size = 16 * 1024;
  // Immer frisch starten: Strom aus/an, dann einbinden. Klappt das nicht, länger stromlos und
  // länger hochfahren lassen; beim dritten Mal zusätzlich langsamer takten.
  static const uint32_t OFF[3] = {120, 300, 600};
  static const uint32_t SETTLE[3] = {80, 250, 500};
  esp_err_t e = ESP_FAIL;
  int versuch = 0;
  for (; versuch < 3; versuch++) {
    if (versuch == 2)
      host.max_freq_khz = 2500;
    cs_high_();
    power_cycle_(OFF[versuch], SETTLE[versuch]);
    g_card = nullptr;
    e = esp_vfs_fat_sdspi_mount(SD_ROOT, &host, &slot, &mc, &g_card);
    if (e == ESP_OK)
      break;
    g_card = nullptr;
    ESP_LOGW(TAG, "Einbinden, Versuch %d: %s", versuch + 1, esp_err_to_name(e));
    // ganz ohne Antwort und schon beim zweiten Mal: da steckt wohl wirklich keine Karte
    if (versuch == 1 && e == ESP_ERR_TIMEOUT)
      break;
  }
  if (e != ESP_OK) {
    g_card = nullptr;
    cs_high_();
    g_need_reset = true;
    if (e == ESP_FAIL)
      g_status = "nicht lesbar (FAT32?)";
    else if (e == ESP_ERR_TIMEOUT || e == ESP_ERR_INVALID_RESPONSE || e == ESP_ERR_NOT_FOUND)
      g_status = "keine Karte";
    else
      g_status = std::string("Fehler ") + esp_err_to_name(e);
    ESP_LOGW(TAG, "SD-Karte nicht eingehängt: %s (%s)", esp_err_to_name(e), g_status.c_str());
    return false;
  }
  g_need_reset = false;
  if (versuch > 0)
    ESP_LOGI(TAG, "SD-Karte eingehängt im %d. Versuch (%u ms)", versuch + 1, (unsigned) (millis() - t0));
  ESP_LOGD(TAG, "SD-Karte eingehängt: %s, %d kHz", g_card->cid.name, g_card->real_freq_khz);
  ESP_LOGD(TAG, "Karte %s, %llu MB", g_card->cid.name,
           (unsigned long long) ((uint64_t) g_card->csd.capacity * g_card->csd.sector_size / (1024 * 1024)));
#else
  struct stat st {};
  if (stat(host_root_().c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
    g_status = "keine Karte";
    return false;
  }
#endif
  g_mounted = true;
#ifdef USE_ESP32
  uint32_t serial = (uint32_t) g_card->cid.serial;
#else
  uint32_t serial = 1;
#endif
  bool neu = serial != g_serial || g_removed || g_gen == 0;
  if (neu)
    g_gen++;
  g_serial = serial;
  g_removed = false;
  g_last_check = millis();
  // freien Platz nur einmal je Karte ermitteln (kann den ganzen FAT durchlesen – Sekunden)
  if (neu) {
    update_status_();
#ifdef USE_ESP32
    ESP_LOGI(TAG, "SD-Karte eingehängt: %s, %d kHz, %s", g_card->cid.name, g_card->real_freq_khz, g_status.c_str());
#endif
  }
  return true;
}

// nach einem Fehler: Karte vielleicht gezogen – beim nächsten Zugriff neu einhängen
static void sd_lost_() {  // NOLINT
#ifdef USE_ESP32
  if (g_card != nullptr) {
    esp_vfs_fat_sdcard_unmount(SD_ROOT, g_card);
    g_card = nullptr;
    if (g_freq_khz > 2500) {
      g_freq_khz = std::max(2500, g_freq_khz / 2);
      ESP_LOGW(TAG, "Übertragungsfehler: SD-Takt jetzt %d kHz", g_freq_khz);
    }
  }
  cs_high_();
  g_need_reset = true;
#endif
  g_mounted = false;
  g_tried = false;
  g_status = "keine Karte";
}

// Nach jedem App-Aufruf abmelden: zwischen zwei Zugriffen spricht das Display auf demselben Bus,
// danach liefert die Karte ohne frische Anmeldung bei manchen Sektoren falsche Daten (wie bei Seeed:
// einbinden, lesen, abmelden, erst dann das Display auffrischen).
static bool g_hold = false;  // laufender Upload: Karte eingehängt lassen
void sd_release() {
  if (!g_mounted || g_hold)
    return;
#ifdef USE_ESP32
  if (g_card != nullptr) {
    esp_vfs_fat_sdcard_unmount(SD_ROOT, g_card);
    g_card = nullptr;
  }
  cs_high_();
#endif
  g_mounted = false;
  g_tried = false;
}

bool sd_zip_read(const std::string &rel, uint32_t off, uint16_t method, uint32_t csize, uint32_t size, uint32_t crc,
                 PsString &out, std::string &err);



// Die Karte liest per DMA. In den PSRAM darf sie nicht direkt schreiben (der Cache sieht dann
// alte Daten: "data CRC failed"), also immer über einen kleinen Puffer im internen RAM.
static char *dma_buf_() {
  static char *b = nullptr;
  if (b == nullptr) {
#ifdef USE_ESP32
    b = (char *) heap_caps_malloc(4096, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
#else
    b = (char *) malloc(4096);
#endif
  }
  return b;
}
static size_t fread_safe_(char *dst, size_t n, FILE *f) {
  char *b = dma_buf_();
  if (b == nullptr)
    return 0;
  size_t got = 0;
  while (got < n) {
    size_t w = std::min<size_t>(4096, n - got);
    size_t r = fread(b, 1, w, f);
    memcpy(dst + got, b, r);
    got += r;
    if (r < w)
      break;
    App.feed_wdt();
  }
  return got;
}
static size_t fwrite_safe_(const char *src, size_t n, FILE *f) {
  char *b = dma_buf_();
  if (b == nullptr)
    return 0;
  size_t put = 0;
  while (put < n) {
    size_t w = std::min<size_t>(4096, n - put);
    memcpy(b, src + put, w);
    size_t r = fwrite(b, 1, w, f);
    put += r;
    if (r < w)
      break;
    App.feed_wdt();
  }
  return put;
}

// Datei öffnen; bei anderen Fehlern als "gibt es nicht" Karte neu einbinden und noch einmal
static FILE *open_(const std::string &abs, const char *mode, std::string &err) {
  FILE *f = fopen(abs.c_str(), mode);
  if (f != nullptr)
    return f;
  int e = errno;
  ESP_LOGW(TAG, "fopen(%s, %s) fehlgeschlagen: errno %d (%s), Pfadlänge %u", abs.c_str(), mode, e, strerror(e),
           (unsigned) abs.size());
  struct stat st {};
  bool exists = stat(abs.c_str(), &st) == 0;
  if (e != ENOENT || exists) {
    if (e == ENOENT)
      ESP_LOGW(TAG, "Datei ist im Verzeichnis, lässt sich aber nicht öffnen – Karte neu einbinden");
    sd_lost_();
    if (sd_ready(true)) {
      f = fopen(abs.c_str(), mode);
      if (f != nullptr)
        return f;
      e = errno;
      ESP_LOGW(TAG, "zweiter Versuch: errno %d (%s)", e, strerror(e));
    }
  }
  err = e == ENOENT ? "nicht gefunden" : std::string("nicht lesbar: ") + strerror(e) + " (" + std::to_string(e) + ")";
  return nullptr;
}

const std::string &sd_status_text() { return g_status; }

bool sd_path(const std::string &rel, std::string &abs) {
  std::string p;
  // normalisieren: "/" trennt, keine "..", doppelte Striche weg
  size_t i = 0;
  std::vector<std::string> parts;
  while (i <= rel.size()) {
    size_t e = rel.find('/', i);
    if (e == std::string::npos)
      e = rel.size();
    std::string s = rel.substr(i, e - i);
    if (s == "..")
      return false;
    if (!s.empty() && s != ".")
      parts.push_back(s);
    i = e + 1;
  }
#ifdef USE_ESP32
  abs = SD_ROOT;
#else
  abs = host_root_();
#endif
  for (auto &s : parts)
    abs += "/" + s;
  return true;
}

bool sd_exists(const std::string &rel, bool *is_dir) {
  std::string abs;
  if (!sd_ready() || !sd_path(rel, abs))
    return false;
  struct stat st {};
  if (stat(abs.c_str(), &st) != 0)
    return false;
  if (is_dir)
    *is_dir = S_ISDIR(st.st_mode);
  return true;
}

bool sd_list(const std::string &rel, std::vector<SdEntry> &out, std::string &err) {
  std::string abs;
  if (!sd_ready()) {
    err = g_status;
    return false;
  }
  if (!sd_path(rel, abs)) {
    err = "ungültiger Pfad";
    return false;
  }
  DIR *d = opendir(abs.c_str());
  if (d == nullptr) {
    err = errno == ENOENT ? "nicht gefunden" : "Ordner nicht lesbar";
    if (errno == EIO)
      sd_lost_();
    return false;
  }
  struct dirent *de;
  int n = 0;
  while ((de = readdir(d)) != nullptr && n < 1000) {
    if (de->d_name[0] == '.' && (de->d_name[1] == 0 || (de->d_name[1] == '.' && de->d_name[2] == 0)))
      continue;
    SdEntry e;
    e.name = de->d_name;
    e.size = 0;
    std::string full = abs + "/" + e.name;
    struct stat st {};
    if (stat(full.c_str(), &st) == 0) {
      e.dir = S_ISDIR(st.st_mode);
      e.size = e.dir ? 0 : (uint32_t) st.st_size;
      e.mtime = st.st_mtime > 0 ? (uint32_t) st.st_mtime : 0;
    } else {
      e.dir = de->d_type == DT_DIR;
    }
    out.push_back(e);
    if ((++n & 15) == 0)
      App.feed_wdt();
  }
  closedir(d);
  return true;
}

// Lesen in Stücken über einen DMA-fähigen Puffer im internen RAM
static bool sd_read_once_(const std::string &rel, PsString &out, size_t off, size_t max, std::string &err) {
  std::string abs;
  if (!sd_ready()) {
    err = g_status;
    return false;
  }
  if (!sd_path(rel, abs)) {
    err = "ungültiger Pfad";
    return false;
  }
  FILE *f = open_(abs, "rb", err);
  if (f == nullptr)
    return false;
  if (off > 0 && fseek(f, (long) off, SEEK_SET) != 0) {
    fclose(f);
    err = "Lesefehler";
    return false;
  }
  const size_t CH = 4096;
  char *buf = dma_buf_();
  if (buf == nullptr) {
    fclose(f);
    err = "kein Speicher";
    return false;
  }
  bool ok = true;
  size_t left = max;
  while (left > 0) {
    size_t want = std::min(CH, left);
    size_t n = fread(buf, 1, want, f);
    if (n > 0)
      out.append(buf, n);
    if (n < want) {
      if (ferror(f)) {
        ok = false;
        err = "Lesefehler";
      }
      break;
    }
    left -= n;
    App.feed_wdt();
  }
  fclose(f);
  if (!ok)
    sd_lost_();
  return ok;
}

// Lesen mit einem zweiten Versuch nach einem Übertragungsfehler (Karte neu eingebunden)
bool sd_read(const std::string &rel, PsString &out, size_t off, size_t max, std::string &err) {
  size_t before = out.size();
  if (sd_read_once_(rel, out, off, max, err))
    return true;
  if (err != "Lesefehler" || !sd_ready(true))
    return false;
  ESP_LOGW(TAG, "Lesefehler bei %s, zweiter Versuch", rel.c_str());
  out.resize(before);
  err.clear();
  return sd_read_once_(rel, out, off, max, err);
}

static bool sd_write_(const std::string &rel, const char *data, size_t n, bool append, std::string &err) {
  std::string abs;
  if (!sd_ready()) {
    err = g_status;
    return false;
  }
  if (!sd_path(rel, abs)) {
    err = "ungültiger Pfad";
    return false;
  }
  FILE *f = open_(abs, append ? "ab" : "wb", err);
  if (f == nullptr)
    return false;
  size_t pos = 0;
  bool ok = true;
  while (pos < n) {
    size_t w = std::min<size_t>(4096, n - pos);
    if (fwrite_safe_(data + pos, w, f) != w) {
      ok = false;
      err = "Schreibfehler (Karte voll?)";
      break;
    }
    pos += w;
    App.feed_wdt();
  }
  if (fclose(f) != 0 && ok) {
    ok = false;
    err = "Schreibfehler";
  }
  update_status_();
  return ok;
}

bool sd_write_file(const std::string &rel, const char *data, size_t n, std::string &err) {
  std::string abs;
  if (!sd_ready() || !sd_path(rel, abs)) {
    err = g_status;
    return false;
  }
  size_t slash = abs.rfind('/');
  if (slash != std::string::npos && slash > 0) {
    struct stat st {};
    std::string dir = abs.substr(0, slash);
    if (stat(dir.c_str(), &st) != 0) {
      // Ordner anlegen (Schritt für Schritt)
      for (size_t i = 1; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == '/')
          mkdir(dir.substr(0, i).c_str(), 0775);
    }
  }
  return sd_write_(rel, data, n, false, err);
}

static bool mkdirs_(const std::string &abs) {
  std::string root;
  sd_path("/", root);
  if (abs.size() <= root.size())
    return true;  // Kartenwurzel gibt es immer (stat() darauf geht bei FAT nicht)
  struct stat st {};
  if (stat(abs.c_str(), &st) == 0)
    return S_ISDIR(st.st_mode);
  size_t slash = abs.rfind('/');
  if (slash != std::string::npos && slash > 0) {
    std::string parent = abs.substr(0, slash);
    if (!mkdirs_(parent))
      return false;
  }
  return mkdir(abs.c_str(), 0775) == 0 || errno == EEXIST;
}

// ---------------------------------------------------------------- Inflate (RFC 1951, nach "puff")

namespace {
struct Inf {
  const uint8_t *in;
  size_t inlen, inpos;
  uint8_t *out;
  size_t outlen, outpos;
  uint32_t bitbuf;
  int bitcnt;
  int err;
};
struct Huff {
  short count[16];
  short symbol[288];
};

int bits_(Inf *s, int need) {
  uint32_t val = s->bitbuf;
  while (s->bitcnt < need) {
    uint32_t b = 0;
    if (s->inpos < s->inlen)
      b = s->in[s->inpos++];
    else
      s->err = 2;
    val |= b << s->bitcnt;
    s->bitcnt += 8;
  }
  s->bitbuf = val >> need;
  s->bitcnt -= need;
  return (int) (val & ((1u << need) - 1));
}

int stored_(Inf *s) {
  s->bitbuf = 0;
  s->bitcnt = 0;
  if (s->inpos + 4 > s->inlen)
    return -1;
  unsigned len = s->in[s->inpos] | (s->in[s->inpos + 1] << 8);
  unsigned nlen = s->in[s->inpos + 2] | (s->in[s->inpos + 3] << 8);
  s->inpos += 4;
  if (len != (~nlen & 0xffff))
    return -2;
  if (s->inpos + len > s->inlen || s->outpos + len > s->outlen)
    return -3;
  memcpy(s->out + s->outpos, s->in + s->inpos, len);
  s->inpos += len;
  s->outpos += len;
  return 0;
}

int decode_(Inf *s, const Huff *h) {
  int code = 0, first = 0, index = 0;
  for (int len = 1; len <= 15; len++) {
    code |= bits_(s, 1);
    int count = h->count[len];
    if (code - count < first)
      return h->symbol[index + (code - first)];
    index += count;
    first += count;
    first <<= 1;
    code <<= 1;
  }
  return -10;
}

int construct_(Huff *h, const short *length, int n) {
  for (int len = 0; len <= 15; len++)
    h->count[len] = 0;
  for (int sym = 0; sym < n; sym++)
    h->count[length[sym]]++;
  if (h->count[0] == n)
    return 0;
  int left = 1;
  for (int len = 1; len <= 15; len++) {
    left <<= 1;
    left -= h->count[len];
    if (left < 0)
      return left;
  }
  short offs[16];
  offs[1] = 0;
  for (int len = 1; len < 15; len++)
    offs[len + 1] = offs[len] + h->count[len];
  for (int sym = 0; sym < n; sym++)
    if (length[sym] != 0)
      h->symbol[offs[length[sym]]++] = sym;
  return left;
}

int codes_(Inf *s, const Huff *lencode, const Huff *distcode) {
  static const short LENS[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static const short LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  static const short DISTS[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                  193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  static const short DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
  int sym;
  uint32_t n = 0;
  do {
    sym = decode_(s, lencode);
    if (sym < 0 || s->err)
      return -10;
    if (sym < 256) {
      if (s->outpos >= s->outlen)
        return -1;
      s->out[s->outpos++] = (uint8_t) sym;
    } else if (sym > 256) {
      sym -= 257;
      if (sym >= 29)
        return -10;
      size_t len = LENS[sym] + bits_(s, LEXT[sym]);
      int ds = decode_(s, distcode);
      if (ds < 0 || ds >= 30)
        return -10;
      size_t dist = DISTS[ds] + bits_(s, DEXT[ds]);
      if (dist > s->outpos)
        return -11;
      if (s->outpos + len > s->outlen)
        return -1;
      uint8_t *o = s->out + s->outpos;
      for (size_t i = 0; i < len; i++)
        o[i] = o[(ptrdiff_t) i - (ptrdiff_t) dist];
      s->outpos += len;
    }
    if ((++n & 0xffff) == 0)
      App.feed_wdt();
  } while (sym != 256);
  return 0;
}

int fixed_(Inf *s) {
  static Huff lencode, distcode;
  static bool built = false;
  if (!built) {
    short lengths[288];
    int sym = 0;
    for (; sym < 144; sym++) lengths[sym] = 8;
    for (; sym < 256; sym++) lengths[sym] = 9;
    for (; sym < 280; sym++) lengths[sym] = 7;
    for (; sym < 288; sym++) lengths[sym] = 8;
    construct_(&lencode, lengths, 288);
    for (sym = 0; sym < 30; sym++) lengths[sym] = 5;
    construct_(&distcode, lengths, 30);
    built = true;
  }
  return codes_(s, &lencode, &distcode);
}

int dynamic_(Inf *s) {
  static const short ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  short lengths[320];
  Huff lencode, distcode;
  int nlen = bits_(s, 5) + 257;
  int ndist = bits_(s, 5) + 1;
  int ncode = bits_(s, 4) + 4;
  if (nlen > 286 || ndist > 30)
    return -3;
  int index;
  for (index = 0; index < ncode; index++) lengths[ORDER[index]] = bits_(s, 3);
  for (; index < 19; index++) lengths[ORDER[index]] = 0;
  if (construct_(&lencode, lengths, 19) != 0)
    return -4;
  index = 0;
  while (index < nlen + ndist) {
    int sym = decode_(s, &lencode);
    if (sym < 0 || s->err)
      return -10;
    if (sym < 16) {
      lengths[index++] = sym;
    } else {
      int len = 0;
      if (sym == 16) {
        if (index == 0)
          return -5;
        len = lengths[index - 1];
        sym = 3 + bits_(s, 2);
      } else if (sym == 17) {
        sym = 3 + bits_(s, 3);
      } else {
        sym = 11 + bits_(s, 7);
      }
      if (index + sym > nlen + ndist)
        return -6;
      while (sym--) lengths[index++] = len;
    }
  }
  if (lengths[256] == 0)
    return -9;
  int err = construct_(&lencode, lengths, nlen);
  if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1))
    return -7;
  err = construct_(&distcode, lengths + nlen, ndist);
  if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1))
    return -8;
  return codes_(s, &lencode, &distcode);
}
}  // namespace

// liefert die Anzahl der erzeugten Bytes oder -1
static long inflate_raw_(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen) {
  Inf s{};
  s.in = in;
  s.inlen = inlen;
  s.out = out;
  s.outlen = outlen;
  int last, err;
  do {
    last = bits_(&s, 1);
    int type = bits_(&s, 2);
    if (type == 0)
      err = stored_(&s);
    else if (type == 1)
      err = fixed_(&s);
    else if (type == 2)
      err = dynamic_(&s);
    else
      err = -1;
    if (err != 0 || s.err)
      return -1;
  } while (!last);
  return (long) s.outpos;
}

// ---------------------------------------------------------------- ZIP

static uint16_t le16_(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t le32_(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t) p[3] << 24); }

static bool file_size_(FILE *f, long &n) {
  if (fseek(f, 0, SEEK_END) != 0)
    return false;
  n = ftell(f);
  return n >= 0;
}

struct ZipEntry {
  std::string name;
  uint32_t size, csize, off, crc;
  uint16_t method;
};

static uint32_t crc32_(const uint8_t *p, size_t n) {
  static uint32_t tab[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++)
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      tab[i] = c;
    }
    init = true;
  }
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++)
    c = tab[(c ^ p[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

static bool zip_dir_(const std::string &rel, std::vector<ZipEntry> &out, std::string &err) {
  std::string abs;
  if (!sd_ready() || !sd_path(rel, abs)) {
    err = g_status;
    return false;
  }
  FILE *f = open_(abs, "rb", err);
  if (f == nullptr)
    return false;
  long size = 0;
  if (!file_size_(f, size) || size < 22) {
    fclose(f);
    err = "kein ZIP";
    return false;
  }
  long tail = std::min<long>(size, 65536 + 22);
  PsString t;
  t.resize(tail);
  fseek(f, size - tail, SEEK_SET);
  if (fread_safe_(&t[0], tail, f) != (size_t) tail) {
    fclose(f);
    err = "Lesefehler";
    return false;
  }
  const uint8_t *b = reinterpret_cast<const uint8_t *>(t.data());
  long eocd = -1;
  for (long i = tail - 22; i >= 0; i--)
    if (b[i] == 'P' && b[i + 1] == 'K' && b[i + 2] == 5 && b[i + 3] == 6) {
      eocd = i;
      break;
    }
  if (eocd < 0) {
    uint8_t head[4] = {0, 0, 0, 0};
    fseek(f, 0, SEEK_SET);
    size_t hn = fread(head, 1, 4, f);
    fclose(f);
    char hx[48];
    snprintf(hx, sizeof(hx), "kein ZIP (Anfang %02X %02X %02X %02X, %ld Bytes)", head[0], head[1], head[2], head[3], size);
    err = hn == 4 ? hx : "kein ZIP";
    ESP_LOGW(TAG, "%s: %s", rel.c_str(), err.c_str());
    return false;
  }
  uint16_t count = le16_(b + eocd + 10);
  uint32_t cdsize = le32_(b + eocd + 12), cdoff = le32_(b + eocd + 16);
  if ((long) cdoff + (long) cdsize > size || cdsize > 4 * 1024 * 1024) {
    fclose(f);
    err = "ZIP beschädigt";
    return false;
  }
  PsString cd;
  cd.resize(cdsize);
  fseek(f, cdoff, SEEK_SET);
  size_t got = fread_safe_(&cd[0], cdsize, f);
  fclose(f);
  if (got != cdsize) {
    err = "Lesefehler";
    return false;
  }
  const uint8_t *p = reinterpret_cast<const uint8_t *>(cd.data());
  size_t pos = 0;
  for (int i = 0; i < count && pos + 46 <= cdsize; i++) {
    if (le32_(p + pos) != 0x02014b50)
      break;
    ZipEntry e;
    e.method = le16_(p + pos + 10);
    e.crc = le32_(p + pos + 16);
    e.csize = le32_(p + pos + 20);
    e.size = le32_(p + pos + 24);
    uint16_t nl = le16_(p + pos + 28), xl = le16_(p + pos + 30), cl = le16_(p + pos + 32);
    e.off = le32_(p + pos + 42);
    if (pos + 46 + nl > cdsize)
      break;
    e.name.assign(reinterpret_cast<const char *>(p + pos + 46), nl);
    out.push_back(std::move(e));
    pos += 46 + nl + xl + cl;
  }
  return true;
}

static bool zip_read_(const std::string &rel, uint32_t off, uint16_t method, uint32_t csize, uint32_t size,
                      uint32_t crc, PsString &out, std::string &err) {
  std::string abs;
  if (!sd_ready() || !sd_path(rel, abs)) {
    err = g_status;
    return false;
  }
  if (size > 8 * 1024 * 1024 || csize > 8 * 1024 * 1024) {
    err = "Eintrag zu groß";
    return false;
  }
  FILE *f = open_(abs, "rb", err);
  if (f == nullptr)
    return false;
  uint8_t h[30];
  if (fseek(f, off, SEEK_SET) != 0 || fread(h, 1, 30, f) != 30 || le32_(h) != 0x04034b50) {
    fclose(f);
    err = "ZIP beschädigt";
    return false;
  }
  fseek(f, off + 30 + le16_(h + 26) + le16_(h + 28), SEEK_SET);
  PsString comp;
  comp.resize(csize);
  size_t got = 0;
  while (got < csize) {
    size_t n = fread_safe_(&comp[got], std::min<size_t>(4096, csize - got), f);
    if (n == 0)
      break;
    got += n;
    App.feed_wdt();
  }
  fclose(f);
  if (got != csize) {
    err = "Lesefehler";
    return false;
  }
  if (method == 0) {
    out = std::move(comp);
    if (crc != 0 && crc32_(reinterpret_cast<const uint8_t *>(out.data()), out.size()) != crc) {
      err = "Prüfsumme falsch";
      out.clear();
      return false;
    }
    return true;
  }
  if (method != 8) {
    err = "ZIP-Verfahren nicht unterstützt";
    return false;
  }
  out.resize(size);
  long n = inflate_raw_(reinterpret_cast<const uint8_t *>(comp.data()), csize,
                        reinterpret_cast<uint8_t *>(&out[0]), size);
  if (n < 0) {
    err = "Entpacken fehlgeschlagen";
    out.clear();
    return false;
  }
  out.resize(n);
  if (crc != 0 && crc32_(reinterpret_cast<const uint8_t *>(out.data()), out.size()) != crc) {
    ESP_LOGW(TAG, "ZIP-Eintrag in %s: Prüfsumme falsch", rel.c_str());
    err = "Prüfsumme falsch";
    out.clear();
    return false;
  }
  return true;
}

bool sd_zip_read(const std::string &rel, uint32_t off, uint16_t method, uint32_t csize, uint32_t size, uint32_t crc,
                 PsString &out, std::string &err) {
  if (zip_read_(rel, off, method, csize, size, crc, out, err))
    return true;
  if (err == "nicht gefunden" || err == "Eintrag zu groß" || err == "ZIP-Verfahren nicht unterstützt")
    return false;
  ESP_LOGW(TAG, "ZIP-Eintrag aus %s: %s, zweiter Versuch", rel.c_str(), err.c_str());
  sd_lost_();
  out.clear();
  err.clear();
  return sd_ready(true) && zip_read_(rel, off, method, csize, size, crc, out, err);
}

Canvas *sd_load_cover(const std::string &rel) {
  PsString b;
  std::string err;
  if (!sd_read(rel, b, 0, 64 * 1024, err) || b.size() < 62 || b[0] != 'B' || b[1] != 'M')
    return nullptr;
  const uint8_t *p = reinterpret_cast<const uint8_t *>(b.data());
  uint32_t off = le32_(p + 10);
  int32_t w = (int32_t) le32_(p + 18), h = (int32_t) le32_(p + 22);
  if (le16_(p + 28) != 1 || w <= 0 || w > 400 || h == 0 || h > 600 || h < -600)
    return nullptr;
  bool top = h < 0;
  if (top)
    h = -h;
  // Palette: Eintrag 1 schwarz?
  bool one_black = p[54 + 4] < 128;
  size_t stride = (((size_t) w + 31) / 32) * 4;
  if (off + stride * h > b.size())
    return nullptr;
  auto *c = new Canvas(w, h);
  if (!c->ok()) {
    delete c;
    return nullptr;
  }
  for (int y = 0; y < h; y++) {
    const uint8_t *row = p + off + stride * (top ? y : h - 1 - y);
    for (int x = 0; x < w; x++) {
      bool bit = (row[x >> 3] >> (7 - (x & 7))) & 1;
      if (bit == one_black) {
        size_t i = (size_t) y * w + x;
        c->buf_[i >> 3] |= 1 << (i & 7);
      }
    }
  }
  return c;
}

// ---------------------------------------------------------------- Lua

static int fail_(lua_State *L, const std::string &err) {
  lua_pushnil(L);
  lua_pushstring(L, ink_tr(err).c_str());
  return 2;
}

static int l_panel_busy(lua_State *L) {
  lua_pushboolean(L, panel_busy_());
  return 1;
}
static int l_sd_status(lua_State *L) {
  bool force = lua_toboolean(L, 1);
  // Nachsehen nur, wenn das Display gerade nicht umschaltet (sonst Stand von eben)
  bool ok;
  if (!force && panel_busy_())
    ok = g_gen > 0 && g_status != "keine Karte";  // Stand von eben
  else
    ok = sd_ready(force);
  lua_pushboolean(L, ok);
  lua_pushstring(L, g_status.c_str());
  lua_pushinteger(L, g_gen);
  return 3;
}

static int l_fs_list(lua_State *L) {
  std::vector<SdEntry> v;
  std::string err;
  if (!sd_list(luaL_optstring(L, 1, "/"), v, err))
    return fail_(L, err);
  lua_createtable(L, (int) v.size(), 0);
  int i = 0;
  for (auto &e : v) {
    lua_createtable(L, 0, 3);
    lua_pushlstring(L, e.name.data(), e.name.size());
    lua_setfield(L, -2, "name");
    lua_pushboolean(L, e.dir);
    lua_setfield(L, -2, "dir");
    lua_pushinteger(L, e.size);
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, e.mtime);
    lua_setfield(L, -2, "mtime");
    lua_rawseti(L, -2, ++i);
  }
  return 1;
}

static int l_fs_stat(lua_State *L) {
  std::string abs;
  if (!sd_ready())
    return fail_(L, g_status);
  if (!sd_path(luaL_checkstring(L, 1), abs))
    return fail_(L, "ungültiger Pfad");
  struct stat st {};
  if (stat(abs.c_str(), &st) != 0)
    return fail_(L, "nicht gefunden");
  lua_createtable(L, 0, 2);
  lua_pushboolean(L, S_ISDIR(st.st_mode));
  lua_setfield(L, -2, "dir");
  lua_pushinteger(L, (lua_Integer) st.st_size);
  lua_setfield(L, -2, "size");
  lua_pushinteger(L, st.st_mtime > 0 ? (lua_Integer) st.st_mtime : 0);
  lua_setfield(L, -2, "mtime");
  return 1;
}

// Datei oder Ordner (rekursiv) kopieren; Ziel darf nicht im Quellordner liegen
static bool copy_any_(const std::string &a, const std::string &b, int tiefe, std::string &err) {
  struct stat st {};
  if (stat(a.c_str(), &st) != 0) {
    err = "nicht gefunden";
    return false;
  }
  if (S_ISDIR(st.st_mode)) {
    if (tiefe > 8) {
      err = "zu tief verschachtelt";
      return false;
    }
    if (b.compare(0, a.size() + 1, a + "/") == 0) {
      err = "Ziel liegt im Ordner selbst";
      return false;
    }
    mkdir(b.c_str(), 0775);
    DIR *d = opendir(a.c_str());
    if (d == nullptr) {
      err = "Ordner nicht lesbar";
      return false;
    }
    std::vector<std::string> namen;
    while (struct dirent *e = readdir(d))
      if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
        namen.push_back(e->d_name);
    closedir(d);
    for (auto &n : namen)
      if (!copy_any_(a + "/" + n, b + "/" + n, tiefe + 1, err))
        return false;
    return true;
  }
  FILE *in = open_(a, "rb", err);
  if (in == nullptr)
    return false;
  FILE *out = open_(b, "wb", err);
  if (out == nullptr) {
    fclose(in);
    return false;
  }
  static char *buf = nullptr;
  if (buf == nullptr)
    buf = (char *) malloc(16 * 1024);
  bool ok = buf != nullptr;
  size_t n;
  while (ok && (n = fread_safe_(buf, 16 * 1024, in)) > 0) {
    if (fwrite_safe_(buf, n, out) != n) {
      err = "Schreibfehler (Karte voll?)";
      ok = false;
    }
    App.feed_wdt();
  }
  fclose(in);
  fclose(out);
  if (!ok)
    unlink(b.c_str());
  return ok;
}

// sys.fs_copy(von, nach) -> true | nil, Meldung
static int l_fs_copy(lua_State *L) {
  std::string a, b, err;
  if (!sd_ready())
    return fail_(L, g_status);
  if (!sd_path(luaL_checkstring(L, 1), a) || !sd_path(luaL_checkstring(L, 2), b) || a.size() <= 3)
    return fail_(L, "ungültiger Pfad");
  if (a == b)
    return fail_(L, "Quelle und Ziel sind gleich");
  struct stat st {};
  if (stat(b.c_str(), &st) == 0)
    return fail_(L, "Ziel gibt es schon");
  if (!copy_any_(a, b, 0, err))
    return fail_(L, err);
  update_status_();
  lua_pushboolean(L, true);
  return 1;
}

static int l_fs_read(lua_State *L) {
  const char *p = luaL_checkstring(L, 1);
  lua_Integer off = luaL_optinteger(L, 2, 0);
  lua_Integer len = luaL_optinteger(L, 3, 2 * 1024 * 1024);
  if (off < 0 || len < 0)
    return fail_(L, "ungültiger Bereich");
  if (len > 4 * 1024 * 1024)
    len = 4 * 1024 * 1024;
  PsString out;
  std::string err;
  if (!sd_read(p, out, (size_t) off, (size_t) len, err))
    return fail_(L, err);
  lua_pushlstring(L, out.data(), out.size());
  return 1;
}

static int l_fs_write(lua_State *L) {
  size_t n;
  const char *p = luaL_checkstring(L, 1);
  const char *d = luaL_checklstring(L, 2, &n);
  std::string err;
  if (!sd_write_(p, d, n, lua_toboolean(L, 3), err))
    return fail_(L, err);
  lua_pushboolean(L, true);
  return 1;
}

static int l_fs_remove(lua_State *L) {
  std::string abs;
  if (!sd_ready())
    return fail_(L, g_status);
  if (!sd_path(luaL_checkstring(L, 1), abs) || abs.size() <= 3)
    return fail_(L, "ungültiger Pfad");
  struct stat st {};
  if (stat(abs.c_str(), &st) != 0)
    return fail_(L, "nicht gefunden");
  int r = S_ISDIR(st.st_mode) ? rmdir(abs.c_str()) : unlink(abs.c_str());
  if (r != 0)
    return fail_(L, S_ISDIR(st.st_mode) ? "Ordner nicht leer" : "nicht löschbar");
  update_status_();
  lua_pushboolean(L, true);
  return 1;
}

static int l_fs_mkdir(lua_State *L) {
  std::string abs;
  if (!sd_ready())
    return fail_(L, g_status);
  if (!sd_path(luaL_checkstring(L, 1), abs))
    return fail_(L, "ungültiger Pfad");
  if (!mkdirs_(abs))
    return fail_(L, "Ordner nicht anlegbar");
  lua_pushboolean(L, true);
  return 1;
}

static int l_fs_rename(lua_State *L) {
  std::string a, b;
  if (!sd_ready())
    return fail_(L, g_status);
  if (!sd_path(luaL_checkstring(L, 1), a) || !sd_path(luaL_checkstring(L, 2), b))
    return fail_(L, "ungültiger Pfad");
  if (rename(a.c_str(), b.c_str()) != 0)
    return fail_(L, "Umbenennen fehlgeschlagen");
  lua_pushboolean(L, true);
  return 1;
}

static int l_zip_list(lua_State *L) {
  std::vector<ZipEntry> v;
  std::string err;
  const char *p = luaL_checkstring(L, 1);
  if (!zip_dir_(p, v, err)) {
    if (err == "nicht gefunden" || err.rfind("kein ZIP", 0) == 0)
      return fail_(L, err);
    ESP_LOGW(TAG, "ZIP-Verzeichnis von %s: %s, zweiter Versuch", p, err.c_str());
    sd_lost_();
    v.clear();
    err.clear();
    if (!sd_ready(true) || !zip_dir_(p, v, err))
      return fail_(L, err.empty() ? g_status : err);
  }
  lua_createtable(L, (int) v.size(), 0);
  int i = 0;
  for (auto &e : v) {
    lua_createtable(L, 0, 5);
    lua_pushlstring(L, e.name.data(), e.name.size());
    lua_setfield(L, -2, "name");
    lua_pushinteger(L, e.size);
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, e.csize);
    lua_setfield(L, -2, "csize");
    lua_pushinteger(L, e.off);
    lua_setfield(L, -2, "off");
    lua_pushinteger(L, e.method);
    lua_setfield(L, -2, "method");
    lua_pushinteger(L, e.crc);
    lua_setfield(L, -2, "crc");
    lua_rawseti(L, -2, ++i);
  }
  return 1;
}

static int l_zip_read(lua_State *L) {
  const char *p = luaL_checkstring(L, 1);
  uint32_t off = (uint32_t) luaL_checkinteger(L, 2);
  uint16_t method = (uint16_t) luaL_checkinteger(L, 3);
  uint32_t csize = (uint32_t) luaL_checkinteger(L, 4);
  uint32_t size = (uint32_t) luaL_checkinteger(L, 5);
  uint32_t crc = (uint32_t) luaL_optinteger(L, 6, 0);
  PsString out;
  std::string err;
  if (!zip_read_(p, off, method, csize, size, crc, out, err)) {
    if (err == "nicht gefunden" || err == "Eintrag zu groß" || err == "ZIP-Verfahren nicht unterstützt")
      return fail_(L, err);
    ESP_LOGW(TAG, "ZIP-Eintrag aus %s: %s, zweiter Versuch", p, err.c_str());
    sd_lost_();
    out.clear();
    err.clear();
    if (!sd_ready(true) || !zip_read_(p, off, method, csize, size, crc, out, err))
      return fail_(L, err.empty() ? g_status : err);
  }
  lua_pushlstring(L, out.data(), out.size());
  return 1;
}

void sd_register(lua_State *L) {
  static const luaL_Reg F[] = {{"sd_status", l_sd_status}, {"fs_list", l_fs_list},   {"fs_stat", l_fs_stat},
                               {"fs_read", l_fs_read},     {"fs_write", l_fs_write}, {"fs_remove", l_fs_remove},
                               {"fs_mkdir", l_fs_mkdir},   {"fs_rename", l_fs_rename}, {"fs_copy", l_fs_copy}, {"zip_list", l_zip_list},
                               {"zip_read", l_zip_read},   {"img_load", l_img_load}, {"img_zip", l_img_zip}, {"panel_busy", l_panel_busy},
                               {nullptr, nullptr}};
  luaL_setfuncs(L, F, 0);
}


// ------------------------------------------------------------------ Aufträge der Datei-Weboberfläche
static SdJob *volatile g_job = nullptr;

bool sd_job_submit(SdJob *j) {
  if (g_job != nullptr)
    return false;
  j->done = false;
  g_job = j;
  return true;
}

static std::string json_str_(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += (char) c;
    } else if (c < 0x20) {
      char b[8];
      snprintf(b, sizeof(b), "\\u%04x", c);
      o += b;
    } else {
      o += (char) c;
    }
  }
  return o + "\"";
}

static bool rm_rf_(const std::string &abs, int tiefe) {
  struct stat st {};
  if (stat(abs.c_str(), &st) != 0)
    return false;
  if (!S_ISDIR(st.st_mode))
    return unlink(abs.c_str()) == 0;
  if (tiefe > 6)
    return false;
  DIR *d = opendir(abs.c_str());
  if (d != nullptr) {
    std::vector<std::string> namen;
    while (struct dirent *e = readdir(d)) {
      if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
        namen.push_back(e->d_name);
    }
    closedir(d);
    for (auto &n : namen) {
      App.feed_wdt();
      rm_rf_(abs + "/" + n, tiefe + 1);
    }
  }
  return rmdir(abs.c_str()) == 0;
}

// ZIP mit App (manifest.json + Startdatei, sonst index.lua) nach /apps/<name>/ entpacken
static bool install_zip_(const std::string &rel, std::string &msg) {
  std::vector<ZipEntry> ents;
  std::string err;
  if (!zip_dir_(rel, ents, err)) {
    msg = "kein ZIP: " + err;
    return false;
  }
  std::string prefix, app_id;
  bool found = false;
  for (auto &e : ents) {
    size_t n = e.name.size();
    if (n < 13 || e.name.compare(n - 13, 13, "manifest.json") != 0)
      continue;
    std::string p = e.name.substr(0, n - 13);
    if (!p.empty() && p.back() != '/')
      continue;
    if (found && p.size() >= prefix.size())
      continue;
    PsString mj;
    std::string id, entry = "index.lua";
    if (zip_read_(rel, e.off, e.method, e.csize, e.size, e.crc, mj, err)) {
      std::string m(mj.data(), mj.size());
      auto feld = [&](const char *k) -> std::string {
        size_t a = m.find(std::string("\"") + k + "\"");
        if (a == std::string::npos) return "";
        a = m.find(':', a);
        if (a == std::string::npos) return "";
        a = m.find('"', a);
        if (a == std::string::npos) return "";
        size_t b = m.find('"', a + 1);
        return b == std::string::npos ? "" : m.substr(a + 1, b - a - 1);
      };
      if (!feld("entry").empty()) entry = feld("entry");
      id = feld("app_id");
    }
    bool has_entry = false;
    for (auto &x : ents)
      if (x.name == p + entry) has_entry = true;
    if (has_entry) {
      prefix = p;
      app_id = id;
      found = true;
    }
  }
  if (!found) {
    for (auto &e : ents) {
      size_t n = e.name.size();
      if (n < 9 || e.name.compare(n - 9, 9, "index.lua") != 0)
        continue;
      std::string p = e.name.substr(0, n - 9);
      if ((p.empty() || p.back() == '/') && (!found || p.size() < prefix.size())) {
        prefix = p;
        found = true;
      }
    }
  }
  if (!found) {
    msg = "keine App im Archiv (manifest.json oder index.lua fehlt)";
    return false;
  }
  std::string name = app_id;
  if (name.empty()) {
    name = rel.substr(rel.find_last_of('/') + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
  }
  for (auto &c : name)
    if (!(isalnum((unsigned char) c) || c == '-' || c == '_' || c == '.' || c == ' ')) c = '_';
  std::string dest = "/apps/" + name;
  int files = 0;
  for (auto &e : ents) {
    if (e.name.compare(0, prefix.size(), prefix) != 0 || e.name.empty() || e.name.back() == '/')
      continue;
    std::string r = e.name.substr(prefix.size());
    if (r.find("..") != std::string::npos)
      continue;
    PsString data;
    if (!zip_read_(rel, e.off, e.method, e.csize, e.size, e.crc, data, err)) {
      msg = "Fehler bei " + r + ": " + err;
      return false;
    }
    std::string target = dest + "/" + r, abs;
    if (sd_path(target.substr(0, target.find_last_of('/')), abs))
      mkdirs_(abs);
    if (!sd_write_file(target, data.data(), data.size(), err)) {
      msg = "Schreibfehler bei " + r + ": " + err;
      return false;
    }
    files++;
    App.feed_wdt();
  }
  msg = "App „" + name + "“ installiert (" + std::to_string(files) + " Dateien)";
  return true;
}

// To-Do-Liste kam per Browser: ist sie an die Uhr geheftet, den Text dort gleich mitziehen
static void todo_pin_aus_datei_(const std::string &text) {
  InkApp *a = inkapp_current();
  if (a == nullptr || a->pref_get("uhr_pin_art") != "todo")
    return;
  std::string pin = "To-Do";
  int offen = 0;
  size_t p = 0;
  while (p <= text.size()) {
    size_t e = text.find('\n', p);
    std::string z = text.substr(p, e == std::string::npos ? std::string::npos : e - p);
    p = (e == std::string::npos) ? text.size() + 1 : e + 1;
    z.erase(std::remove(z.begin(), z.end(), '\r'), z.end());
    size_t b = z.find_first_not_of(" \t");
    if (b == std::string::npos) continue;
    z = z.substr(b);
    bool fertig = false;
    if (z.size() >= 3 && z[0] == '[' && z[2] == ']') {
      fertig = (z[1] == 'x' || z[1] == 'X');
      z = z.substr(3);
      b = z.find_first_not_of(" \t");
      z = b == std::string::npos ? "" : z.substr(b);
    }
    if (z.empty() || fertig) continue;
    pin += "\n\xE2\x80\xA2 " + z;   // •
    offen++;
  }
  if (offen == 0) pin += "\nAlles erledigt";
  if (pin.size() > 500) {
    pin.resize(500);
    while (!pin.empty() && ((unsigned char) pin.back() & 0xC0) == 0x80) pin.pop_back();
    if (!pin.empty() && ((unsigned char) pin.back() & 0xC0) == 0xC0) pin.pop_back();
  }
  a->pref_set("uhr_pin", pin);
}

static uint32_t g_hold_seit = 0;
static std::string g_web_last;
const std::string &sd_web_last() { return g_web_last; }
static void web_merken_(const SdJob *j, bool ok, const std::string &msg) {
  static const char *const was[] = {"", "", "hochgeladen", "gelöscht", "Ordner angelegt", "verschoben", "kopiert", ""};
  if (j->kind < 2 || j->kind > 6)
    return;
  std::string n = j->path.substr(j->path.find_last_of('/') + 1);
  g_web_last = n + (ok ? std::string(" ") + was[j->kind] : " – " + msg);
  if (ok && j->kind == 2 && msg.find("installiert") != std::string::npos)
    g_web_last = msg;
}  // Download: Karte zwischen den Stücken eingehängt lassen

static void job_fertig_(SdJob *j, bool ok, const std::string &msg, bool halten = false) {
  web_merken_(j, ok, msg);
  j->ok = ok;
  j->msg = msg;
  g_hold = halten;
  g_hold_seit = millis();
  if (!halten)
    sd_release();
  g_job = nullptr;
  j->done = true;
}

void sd_job_step() {
  SdJob *j = g_job;
  if (j == nullptr) {
    // abgebrochener Download: Karte nach 8 s ohne nächstes Stück wieder freigeben
    if (g_hold && millis() - g_hold_seit > 8000) {
      g_hold = false;
      sd_release();
    }
    return;
  }
  std::string abs, err;
  if (j->kind != 2 || j->fp == nullptr) {
    if (!sd_ready(true)) {
      if (j->fp) { fclose((FILE *) j->fp); j->fp = nullptr; }
      job_fertig_(j, false, g_status);
      return;
    }
  }
  if (!sd_path(j->path, abs)) {
    job_fertig_(j, false, "ungültiger Pfad");
    return;
  }
  switch (j->kind) {
    case 1: {
      std::vector<SdEntry> v;
      if (!sd_list(j->path, v, err)) {
        job_fertig_(j, false, err);
        return;
      }
      std::sort(v.begin(), v.end(), [](const SdEntry &a, const SdEntry &b) {
        if (a.dir != b.dir) return a.dir;
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
      });
      std::string o = "{\"ok\":true,\"dir\":" + json_str_(j->path) + ",\"status\":" + json_str_(g_status) + ",\"items\":[";
      bool erst = true;
      for (auto &e : v) {
        if (!e.name.empty() && e.name[0] == '.') continue;  // .sticky und Co. ausblenden
        if (!erst) o += ",";
        erst = false;
        o += "{\"n\":" + json_str_(e.name) + ",\"d\":" + (e.dir ? "1" : "0") + ",\"s\":" + std::to_string(e.size) + "}";
      }
      o += "]}";
      job_fertig_(j, true, o);
      return;
    }
    case 3: {
      if (abs.size() <= 4) {
        job_fertig_(j, false, "die Wurzel bleibt");
        return;
      }
      bool ok = rm_rf_(abs, 0);
      update_status_();
      job_fertig_(j, ok, ok ? "gelöscht" : "nicht löschbar");
      return;
    }
    case 4: {
      bool ok = mkdirs_(abs);
      job_fertig_(j, ok, ok ? "Ordner angelegt" : "Ordner nicht anlegbar");
      return;
    }
    case 5:
    case 6: {
      std::string ziel;
      if (!sd_path(j->to, ziel) || ziel.size() <= 4) {
        job_fertig_(j, false, "ungültiges Ziel");
        return;
      }
      struct stat st {};
      if (stat(ziel.c_str(), &st) == 0) {
        job_fertig_(j, false, "Ziel gibt es schon");
        return;
      }
      if (ziel.compare(0, abs.size() + 1, abs + "/") == 0) {
        job_fertig_(j, false, "Ziel liegt im Ordner selbst");
        return;
      }
      bool ok;
      if (j->kind == 5) {
        ok = rename(abs.c_str(), ziel.c_str()) == 0;
        if (!ok) err = "nicht verschiebbar";
      } else {
        ok = copy_any_(abs, ziel, 0, err);
      }
      update_status_();
      job_fertig_(j, ok, ok ? (j->kind == 5 ? "verschoben" : "kopiert") : err);
      return;
    }
    case 7: {
      FILE *f = open_(abs, "rb", err);
      if (f == nullptr) {
        job_fertig_(j, false, err);
        return;
      }
      struct stat st {};
      fstat(fileno(f), &st);
      j->total = st.st_size;
      size_t n = j->off < j->total ? std::min<size_t>(32 * 1024, j->total - j->off) : 0;
      j->data.resize(n);
      bool ok = true;
      if (n > 0) {
        fseek(f, j->off, SEEK_SET);
        ok = fread_safe_(&j->data[0], n, f) == n;
      }
      fclose(f);
      bool weiter = ok && j->off + n < j->total;
      job_fertig_(j, ok, ok ? "" : "Lesefehler", weiter);
      return;
    }
    case 2: {
      std::string tmp = abs + ".part";
      if (j->fp == nullptr) {
        g_hold = true;
        mkdirs_(abs.substr(0, abs.find_last_of('/')));
        FILE *f = open_(tmp, "wb", err);
        if (f == nullptr) {
          job_fertig_(j, false, "nicht schreibbar: " + err);
          return;
        }
        j->fp = f;
        j->pos = 0;
        ESP_LOGI(TAG, "Upload %s (%u Bytes)", j->path.c_str(), (unsigned) j->data.size());
      }
      FILE *f = (FILE *) j->fp;
      // je Durchlauf höchstens 64 KB: Anzeige und Touch laufen weiter
      size_t n = std::min<size_t>(64 * 1024, j->data.size() - j->pos);
      if (n > 0 && fwrite_safe_(j->data.data() + j->pos, n, f) != n) {
        fclose(f);
        j->fp = nullptr;
        unlink(tmp.c_str());
        job_fertig_(j, false, "Schreibfehler (Karte voll?)");
        return;
      }
      j->pos += n;
      if (j->pos < j->data.size())
        return;
      fclose(f);
      j->fp = nullptr;
      unlink(abs.c_str());
      if (rename(tmp.c_str(), abs.c_str()) != 0) {
        unlink(tmp.c_str());
        job_fertig_(j, false, "Umbenennen fehlgeschlagen");
        return;
      }
      update_status_();
      std::string msg = "gespeichert";
      bool ok = true;
      std::string low = j->path;
      for (auto &c : low) c = tolower((unsigned char) c);
      if (low.rfind("/apps/", 0) == 0 && low.size() > 4 && low.compare(low.size() - 4, 4, ".zip") == 0) {
        ok = install_zip_(j->path, msg);
        if (ok) {
          unlink(abs.c_str());
          if (auto *a = inkapp_current()) a->refresh_catalogue();
        }
      }
      if (low == "/notizen/todos.txt")
        todo_pin_aus_datei_(std::string(j->data.data(), j->data.size()));
      ESP_LOGI(TAG, "Upload %s: %s", j->path.c_str(), msg.c_str());
      job_fertig_(j, ok, msg);
      return;
    }
  }
  job_fertig_(j, false, "unbekannter Auftrag");
}

}  // namespace inkapp
}  // namespace esphome
