// WLAN für Apps: Netze suchen, mehrere Netze speichern (z. B. Zuhause und Handy-Hotspot), verbinden.
// Das Netz aus dem Einrichtungsportal bleibt immer das erste; die eigenen Netze liegen im NVS
// (Namensraum "inkwifi") und werden beim Start und nach jeder Änderung als weitere Netze an
// die ESPHome-WLAN-Komponente gehängt. Die sucht dann selbst das stärkste bekannte Netz aus.
#include "inkapp_wifi.h"
#include "inkapp_lua.h"

#include <string>
#include <vector>
#include <algorithm>

#include "esphome/core/log.h"
#include "esphome/core/hal.h"

#if defined(USE_ESP32) && defined(USE_WIFI)
#include "esphome/components/wifi/wifi_component.h"
#include <esp_wifi.h>
#include <esp_event.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#define INK_WIFI 1
#ifdef USE_API
#include "esphome/components/api/api_server.h"
#endif
#endif

namespace esphome {
namespace inkapp {

static const char *const TAG = "inkapp.wlan";

struct Netz {
  std::string ssid, pw;
};
struct Gesehen {
  std::string ssid;
  int rssi;
  bool auth;
};

static std::vector<Netz> g_netze;          // eigene Netze (ohne das aus dem Portal)
static std::string g_portal_ssid, g_portal_pw;
static std::vector<Gesehen> g_gesehen;     // letztes Suchergebnis
static bool g_suche = false;               // eigene Suche läuft
static uint32_t g_suche_seit = 0;
static uint32_t g_suche_fertig = 0;        // millis() der letzten fertigen Suche (0 = nie)
static const int MAX_NETZE = 8;

#ifdef INK_WIFI
static SemaphoreHandle_t g_lock = nullptr;
static volatile bool g_meine = false;      // die laufende Suche haben wir gestartet
static std::vector<Gesehen> g_roh;         // im Ereignis-Task gefüllt
static volatile bool g_roh_da = false;

static void nvs_laden_() {
  g_netze.clear();
  nvs_handle_t h;
  if (nvs_open("inkwifi", NVS_READONLY, &h) != ESP_OK)
    return;
  size_t n = 0;
  if (nvs_get_blob(h, "netze", nullptr, &n) == ESP_OK && n > 0 && n < 4096) {
    std::string b(n, '\0');
    if (nvs_get_blob(h, "netze", &b[0], &n) == ESP_OK) {
      // Format: ssid \0 pw \0 ssid \0 pw \0 ...
      size_t p = 0;
      while (p < b.size()) {
        size_t a = b.find('\0', p);
        if (a == std::string::npos) break;
        size_t c = b.find('\0', a + 1);
        if (c == std::string::npos) break;
        Netz x{b.substr(p, a - p), b.substr(a + 1, c - a - 1)};
        if (!x.ssid.empty() && (int) g_netze.size() < MAX_NETZE)
          g_netze.push_back(x);
        p = c + 1;
      }
    }
  }
  nvs_close(h);
}

static bool nvs_sichern_() {
  std::string b;
  for (auto &x : g_netze) {
    b += x.ssid;
    b.push_back('\0');
    b += x.pw;
    b.push_back('\0');
  }
  nvs_handle_t h;
  if (nvs_open("inkwifi", NVS_READWRITE, &h) != ESP_OK)
    return false;
  esp_err_t e = b.empty() ? nvs_erase_key(h, "netze") : nvs_set_blob(h, "netze", b.data(), b.size());
  if (e == ESP_ERR_NVS_NOT_FOUND)
    e = ESP_OK;
  if (e == ESP_OK)
    e = nvs_commit(h);
  nvs_close(h);
  return e == ESP_OK;
}

// Alle Netze an die WLAN-Komponente geben: Portal-Netz zuerst, dann die eigenen
static void anwenden_(bool verbinden) {
  auto *w = wifi::global_wifi_component;
  if (w == nullptr)
    return;
  std::vector<Netz> alle;
  if (!g_portal_ssid.empty())
    alle.push_back({g_portal_ssid, g_portal_pw});
  for (auto &x : g_netze)
    if (x.ssid != g_portal_ssid)
      alle.push_back(x);
  if (alle.empty())
    return;
  w->clear_sta();
  w->init_sta(alle.size());
  for (auto &x : alle) {
    wifi::WiFiAP ap;
    ap.set_ssid(x.ssid);
    ap.set_password(x.pw);
    w->add_sta(ap);
  }
  ESP_LOGI(TAG, "%u bekannte Netze", (unsigned) alle.size());
  if (verbinden && !w->is_connected())
    w->start_scanning();
}

static void scan_fertig_(void *, esp_event_base_t, int32_t, void *) {
  if (!g_meine)
    return;  // Suche der WLAN-Komponente: die Ergebnisse gehören ihr
  g_meine = false;
  uint16_t n = 0;
  esp_wifi_scan_get_ap_num(&n);
  std::vector<Gesehen> v;
  if (n > 0) {
    n = std::min<uint16_t>(n, 40);
    auto *rec = (wifi_ap_record_t *) calloc(n, sizeof(wifi_ap_record_t));
    if (rec != nullptr && esp_wifi_scan_get_ap_records(&n, rec) == ESP_OK) {
      for (int i = 0; i < n; i++) {
        const char *s = (const char *) rec[i].ssid;
        if (*s == 0)
          continue;  // verstecktes Netz
        v.push_back({std::string(s, strnlen(s, 32)), rec[i].rssi, rec[i].authmode != WIFI_AUTH_OPEN});
      }
    } else {
      esp_wifi_clear_ap_list();
    }
    free(rec);
  }
  if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
    g_roh = std::move(v);
    g_roh_da = true;
    xSemaphoreGive(g_lock);
  }
}
#endif

void wifi_boot() {
#ifdef INK_WIFI
  g_lock = xSemaphoreCreateMutex();
  esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, scan_fertig_, nullptr);
  auto *w = wifi::global_wifi_component;
  if (w != nullptr) {
    auto ap = w->get_sta();
    g_portal_ssid = std::string(ap.get_ssid().c_str(), ap.get_ssid().size());
    g_portal_pw = std::string(ap.get_password().c_str(), ap.get_password().size());
  }
  nvs_laden_();
  if (!g_netze.empty())
    anwenden_(false);
#endif
}

std::string wifi_ip() {
#ifdef INK_WIFI
  auto *w = wifi::global_wifi_component;
  if (w == nullptr || !w->is_connected())
    return "";
  for (auto &ip : w->get_ip_addresses()) {
    if (ip.is_set() && ip.is_ip4()) {
      char b[network::IP_ADDRESS_BUFFER_SIZE];
      return ip.str_to(b);
    }
  }
  return "";
#else
  return "192.168.178.57";
#endif
}

bool wifi_enabled() {
#ifdef INK_WIFI
  auto *w = wifi::global_wifi_component;
  return w != nullptr && !w->is_disabled();
#else
  static bool an = true;
  return an;
#endif
}

void wifi_set_enabled(bool on) {
#ifdef INK_WIFI
  auto *w = wifi::global_wifi_component;
  if (w == nullptr || on == !w->is_disabled())
    return;
  if (on) {
    w->enable();       // lädt nur das Netz aus der Einrichtung neu …
    anwenden_(false);  // … also die eigenen Netze wieder dazu
#ifdef USE_API
    if (api::global_api_server != nullptr)
      api::global_api_server->set_reboot_timeout(15 * 60 * 1000);
#endif
    ESP_LOGI(TAG, "WLAN an");
  } else {
#ifdef USE_API
    // ohne WLAN kein Home Assistant: sonst startet ESPHome nach 15 min ohne Verbindung neu
    if (api::global_api_server != nullptr)
      api::global_api_server->set_reboot_timeout(0);
#endif
    w->disable();
    ESP_LOGI(TAG, "WLAN aus");
  }
#endif
}

// Ergebnisse einsammeln (aus Lua-Aufrufen, also im Hauptprogramm)
static void sammeln_() {
#ifdef INK_WIFI
  if (g_roh_da && xSemaphoreTake(g_lock, 0) == pdTRUE) {
    g_gesehen = std::move(g_roh);
    g_roh.clear();
    g_roh_da = false;
    xSemaphoreGive(g_lock);
    g_suche = false;
    g_suche_fertig = millis();
  }
  if (g_suche && millis() - g_suche_seit > 12000) {
    // Keine eigene Suche möglich (die WLAN-Komponente sucht gerade selbst): deren Ergebnisse nehmen
    g_suche = false;
    g_meine = false;
    auto *w = wifi::global_wifi_component;
    if (w != nullptr) {
      std::vector<Gesehen> v;
      for (auto &r : w->get_scan_result())
        if (r.get_ssid().size() > 0)
          v.push_back({std::string(r.get_ssid().c_str(), r.get_ssid().size()), r.get_rssi(), r.get_with_auth()});
      g_gesehen = v;
    }
    g_suche_fertig = millis();
  }
#endif
}

// ------------------------------------------------------------------ Lua
// sys.wifi_scan() -> true | nil, Meldung
static int l_wifi_scan(lua_State *L) {
#ifdef INK_WIFI
  sammeln_();
  if (g_suche) {
    lua_pushboolean(L, 1);
    return 1;
  }
  wifi_scan_config_t c{};
  c.show_hidden = false;
  c.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  c.scan_time.active.min = 80;
  c.scan_time.active.max = 200;
  g_meine = true;
  esp_err_t e = esp_wifi_scan_start(&c, false);
  g_suche = true;
  g_suche_seit = millis();
  if (e != ESP_OK) {
    // läuft schon eine Suche der WLAN-Komponente: deren Ergebnis abwarten
    g_meine = false;
    ESP_LOGD(TAG, "Suche nicht gestartet: %s", esp_err_to_name(e));
    g_suche_seit = millis() - 8000;  // in 4 s deren Ergebnisse nehmen
  }
  lua_pushboolean(L, 1);
  return 1;
#else
  g_suche = true;
  g_suche_seit = millis();
  lua_pushboolean(L, 1);
  return 1;
#endif
}

// sys.wifi_results() -> fertig(bool), { {ssid=, rssi=, secure=, saved=}, ... }
static int l_wifi_results(lua_State *L) {
  sammeln_();
#ifndef INK_WIFI
  if (g_suche && millis() - g_suche_seit > 1500) {  // Testumgebung: ein paar ausgedachte Netze
    g_gesehen = {{"FRITZ!Box 7590 KL", -48, true}, {"Jens iPhone", -55, true}, {"Telekom_FON", -71, false},
                 {"Nachbar-WLAN", -83, true}};
    g_suche = false;
    g_suche_fertig = millis();
  }
#endif
  lua_pushboolean(L, !g_suche);
  // gleiche Namen zusammenfassen (stärkstes Signal), sortiert nach Stärke
  std::vector<Gesehen> v;
  for (auto &g : g_gesehen) {
    auto it = std::find_if(v.begin(), v.end(), [&](const Gesehen &x) { return x.ssid == g.ssid; });
    if (it == v.end())
      v.push_back(g);
    else if (g.rssi > it->rssi)
      it->rssi = g.rssi;
  }
  std::sort(v.begin(), v.end(), [](const Gesehen &a, const Gesehen &b) { return a.rssi > b.rssi; });
  lua_createtable(L, v.size(), 0);
  int i = 1;
  for (auto &g : v) {
    lua_createtable(L, 0, 4);
    lua_pushstring(L, g.ssid.c_str());
    lua_setfield(L, -2, "ssid");
    lua_pushinteger(L, g.rssi);
    lua_setfield(L, -2, "rssi");
    lua_pushboolean(L, g.auth);
    lua_setfield(L, -2, "secure");
    bool saved = g.ssid == g_portal_ssid ||
                 std::any_of(g_netze.begin(), g_netze.end(), [&](const Netz &n) { return n.ssid == g.ssid; });
    lua_pushboolean(L, saved);
    lua_setfield(L, -2, "saved");
    lua_rawseti(L, -2, i++);
  }
  return 2;
}

// sys.wifi_status() -> { connected=, ssid=, ip=, rssi= }
static int l_wifi_status(lua_State *L) {
  lua_createtable(L, 0, 5);
  lua_pushboolean(L, wifi_enabled());
  lua_setfield(L, -2, "enabled");
#ifdef INK_WIFI
  auto *w = wifi::global_wifi_component;
  bool c = w != nullptr && w->is_connected();
  lua_pushboolean(L, c);
  lua_setfield(L, -2, "connected");
  if (c) {
    char b[wifi::SSID_BUFFER_SIZE];
    lua_pushstring(L, w->wifi_ssid_to(b));
    lua_setfield(L, -2, "ssid");
    lua_pushinteger(L, w->wifi_rssi());
    lua_setfield(L, -2, "rssi");
    auto ips = w->get_ip_addresses();
    for (auto &ip : ips) {
      if (ip.is_set() && ip.is_ip4()) {
        char ib[network::IP_ADDRESS_BUFFER_SIZE];
        lua_pushstring(L, ip.str_to(ib));
        lua_setfield(L, -2, "ip");
        break;
      }
    }
  }
#else
  lua_pushboolean(L, 1);
  lua_setfield(L, -2, "connected");
  lua_pushstring(L, "FRITZ!Box 7590 KL");
  lua_setfield(L, -2, "ssid");
  lua_pushinteger(L, -48);
  lua_setfield(L, -2, "rssi");
  lua_pushstring(L, "192.168.178.57");
  lua_setfield(L, -2, "ip");
#endif
  return 1;
}

// sys.wifi_saved() -> { {ssid=, portal=bool}, ... }
static int l_wifi_saved(lua_State *L) {
  lua_newtable(L);
  int i = 1;
  if (!g_portal_ssid.empty()) {
    lua_createtable(L, 0, 2);
    lua_pushstring(L, g_portal_ssid.c_str());
    lua_setfield(L, -2, "ssid");
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "portal");
    lua_rawseti(L, -2, i++);
  }
  for (auto &x : g_netze) {
    if (x.ssid == g_portal_ssid)
      continue;
    lua_createtable(L, 0, 2);
    lua_pushstring(L, x.ssid.c_str());
    lua_setfield(L, -2, "ssid");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "portal");
    lua_rawseti(L, -2, i++);
  }
  return 1;
}

// sys.wifi_save(ssid, passwort) -> true | nil, Meldung
static int l_wifi_save(lua_State *L) {
  std::string s = luaL_checkstring(L, 1), p = luaL_optstring(L, 2, "");
  if (s.empty() || s.size() > 32) {
    lua_pushnil(L);
    lua_pushstring(L, ink_tr("Netzname ungültig").c_str());
    return 2;
  }
  if (!p.empty() && (p.size() < 8 || p.size() > 63)) {
    lua_pushnil(L);
    lua_pushstring(L, "Passwort muss 8 bis 63 Zeichen haben");
    return 2;
  }
  if (s == g_portal_ssid) {
    // Heimnetz mit neuem Passwort: so speichern, als käme es aus dem Einrichtungsportal
    g_portal_pw = p;
#ifdef INK_WIFI
    if (wifi::global_wifi_component != nullptr)
      wifi::global_wifi_component->save_wifi_sta(s, p);
    anwenden_(true);
#endif
    lua_pushboolean(L, 1);
    return 1;
  }
  auto it = std::find_if(g_netze.begin(), g_netze.end(), [&](const Netz &n) { return n.ssid == s; });
  if (it != g_netze.end()) {
    it->pw = p;
  } else {
    if ((int) g_netze.size() >= MAX_NETZE) {
      lua_pushnil(L);
      lua_pushstring(L, ink_tr("Höchstens 8 Netze – erst eins entfernen").c_str());
      return 2;
    }
    g_netze.push_back({s, p});
  }
#ifdef INK_WIFI
  if (!nvs_sichern_()) {
    lua_pushnil(L);
    lua_pushstring(L, "Speichern fehlgeschlagen");
    return 2;
  }
  anwenden_(true);
#endif
  ESP_LOGI(TAG, "Netz gespeichert: %s", s.c_str());
  lua_pushboolean(L, 1);
  return 1;
}

// sys.wifi_forget(ssid) -> true | nil, Meldung
static int l_wifi_forget(lua_State *L) {
  std::string s = luaL_checkstring(L, 1);
  if (s == g_portal_ssid) {
    lua_pushnil(L);
    lua_pushstring(L, "Das Heimnetz aus der Einrichtung bleibt");
    return 2;
  }
  auto it = std::remove_if(g_netze.begin(), g_netze.end(), [&](const Netz &n) { return n.ssid == s; });
  if (it == g_netze.end()) {
    lua_pushnil(L);
    lua_pushstring(L, "nicht gespeichert");
    return 2;
  }
  g_netze.erase(it, g_netze.end());
#ifdef INK_WIFI
  nvs_sichern_();
  anwenden_(false);
#endif
  lua_pushboolean(L, 1);
  return 1;
}

// sys.wifi_enable(bool)
static int l_wifi_enable(lua_State *L) {
  wifi_set_enabled(lua_toboolean(L, 1));
  lua_pushboolean(L, 1);
  return 1;
}

void wifi_register(lua_State *L) {
  static const luaL_Reg F[] = {{"wifi_scan", l_wifi_scan},     {"wifi_results", l_wifi_results},
                               {"wifi_status", l_wifi_status}, {"wifi_saved", l_wifi_saved},
                               {"wifi_save", l_wifi_save},     {"wifi_forget", l_wifi_forget},
                               {"wifi_enable", l_wifi_enable},
                               {nullptr, nullptr}};
  luaL_setfuncs(L, F, 0);
}

}  // namespace inkapp
}  // namespace esphome
