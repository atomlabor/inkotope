// Home Assistant REST & Template API for Inkotope:
// Fetches states via /api/template and runs actions via /api/services asynchronously in a worker task.
// URL and long-lived access token are stored in device NVS, never compiled into the firmware.
#include "inkapp.h"
#include "inkapp_ha.h"

#include <deque>
#include <mutex>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#ifdef USE_API
#include "esphome/components/api/api_server.h"
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif
#ifdef USE_ESP32
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace esphome {
namespace inkapp {

static const char *const TAG = "inkapp.ha";
static const char *const TRENNER = "\xE2\x90\x9E";

struct HaLink {
  std::string entity, attr;
  std::function<void(const std::string &)> set;
  std::string last;
  bool have{false};
};
struct HaJob {
  int kind;  // 0 C++ poll, 1 service call, 2 Lua template query
  std::string path, body;
};

static std::vector<HaLink> g_links;
static std::string g_url, g_token;
static bool g_cfg_loaded = false;
static std::mutex g_mx;
static std::deque<HaJob> g_jobs;
static PsString g_result;
static bool g_result_da = false;
static int g_status_code = 0;
static std::string g_fehler;
static bool g_remote = false;
static uint32_t g_weg_seit = 0;
static uint32_t g_naechste = 0;
static bool g_abfrage_laeuft = false;
static uint32_t g_letzte_ok = 0;

static bool g_lua_busy = false;
static bool g_lua_done = false;
static int g_lua_status = 0;
static PsString g_lua_resp;
static std::string g_lua_err;

#ifdef USE_ESP32
static TaskHandle_t g_task = nullptr;
#endif

static void cfg_laden_() {
  if (g_cfg_loaded || g_self_app() == nullptr)
    return;
  std::string u = g_self_app()->pref_get("ha_url");
  std::string t = g_self_app()->pref_get("ha_token");
  while (!u.empty() && u.back() == '/')
    u.pop_back();
  {
    std::lock_guard<std::mutex> lk(g_mx);
    g_url = std::move(u);
    g_token = std::move(t);
  }
  g_cfg_loaded = true;
}

static std::string json_esc_(const std::string &s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if ((unsigned char) c < 0x20) {
          char b[8];
          snprintf(b, sizeof(b), "\\u%04x", c);
          o += b;
        } else {
          o += c;
        }
    }
  }
  return o;
}

static std::string vorlage_() {
  std::string t;
  for (size_t i = 0; i < g_links.size(); i++) {
    if (i)
      t += TRENNER;
    auto &l = g_links[i];
    if (l.attr.empty())
      t += "{{ states('" + l.entity + "') }}";
    else
      t += "{{ state_attr('" + l.entity + "','" + l.attr + "') }}";
  }
  return t;
}

#ifdef USE_ESP32
static void worker_(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    for (;;) {
      HaJob j;
      std::string url, token;
      {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_jobs.empty())
          break;
        j = std::move(g_jobs.front());
        g_jobs.pop_front();
        url = g_url;
        token = g_token;
      }
      int status = 0;
      PsString resp;
      std::string err;
      std::string hdr = "Authorization: Bearer " + token + "\nContent-Type: application/json\nUser-Agent: Inkotope/1.1";
      http_request(url + j.path, "POST", j.body, hdr, 12000, status, resp, err);
      std::lock_guard<std::mutex> lk(g_mx);
      if (j.kind == 2) {
        g_lua_status = status;
        g_lua_resp = std::move(resp);
        g_lua_err = std::move(err);
        g_lua_busy = false;
        g_lua_done = true;
      } else {
        g_status_code = status;
        g_fehler = err;
        if (j.kind == 0) {
          g_result = std::move(resp);
          g_result_da = true;
        } else if (status < 200 || status >= 300) {
          ESP_LOGW(TAG, "Action %s: HTTP %d %s", j.path.c_str(), status, err.c_str());
        }
      }
    }
  }
}
#endif

static void einreihen_(HaJob j) {
#ifdef USE_ESP32
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_jobs.size() > 12)
      g_jobs.pop_front();
    g_jobs.push_back(std::move(j));
  }
  if (g_task == nullptr)
    xTaskCreatePinnedToCore(worker_, "ha_worker", 10240, nullptr, 2, &g_task, 0);
  else
    xTaskNotifyGive(g_task);
#endif
}

static void abfragen_() {
  if (g_links.empty() || g_abfrage_laeuft)
    return;
  g_abfrage_laeuft = true;
  einreihen_({0, "/api/template", "{\"template\":\"" + json_esc_(vorlage_()) + "\"}"});
}

static void anwenden_(const PsString &r) {
  std::vector<std::string> teile;
  size_t a = 0;
  const size_t tl = strlen(TRENNER);
  for (;;) {
    size_t e = r.find(TRENNER, a);
    teile.emplace_back(r.data() + a, (e == PsString::npos ? r.size() : e) - a);
    if (e == PsString::npos)
      break;
    a = e + tl;
  }
  if (teile.size() != g_links.size()) {
    ESP_LOGW(TAG, "Response mismatch: %u instead of %u values", (unsigned) teile.size(), (unsigned) g_links.size());
    return;
  }
  int neu = 0;
  for (size_t i = 0; i < teile.size(); i++) {
    auto &l = g_links[i];
    std::string v = teile[i];
    while (!v.empty() && (v.back() == ' ' || v.back() == '\n'))
      v.pop_back();
    if (v == "None")
      v = "unknown";
    if (l.have && l.last == v)
      continue;
    l.last = v;
    l.have = true;
    neu++;
    l.set(v);
  }
  ESP_LOGI(TAG, "Fetched values via %s, %d changed", g_url.c_str(), neu);
}

void ha_link(const std::string &entity, const std::string &attr, std::function<void(const std::string &)> set) {
  g_links.push_back({entity, attr, std::move(set), "", false});
}

void ha_loop() {
  cfg_laden_();
  const uint32_t now = millis();
  bool api_ok = false, wlan_ok = false;
#ifdef USE_API
  api_ok = api::global_api_server != nullptr && api::global_api_server->is_connected();
#endif
#ifdef USE_WIFI
  wlan_ok = wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected();
#endif
  if (api_ok) {
    g_weg_seit = 0;
    g_remote = false;
    for (auto &l : g_links)
      l.have = false;
  } else {
    if (g_weg_seit == 0)
      g_weg_seit = now;
    #ifdef USE_API
    const uint32_t wait_ms = 45000;
#else
    const uint32_t wait_ms = 3000;
#endif
    bool r = wlan_ok && !g_url.empty() && !g_token.empty() && now - g_weg_seit > wait_ms;
    if (r && !g_remote) {
      g_naechste = now;
    }
    g_remote = r;
  }
  if (g_remote && !g_abfrage_laeuft && (int32_t) (now - g_naechste) >= 0) {
    g_naechste = now + 60000;
    abfragen_();
  }
  PsString r;
  bool da = false;
  int st = 0;
  std::string err;
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_result_da) {
      r = std::move(g_result);
      g_result_da = false;
      da = true;
      st = g_status_code;
      err = g_fehler;
    }
  }
  if (da) {
    g_abfrage_laeuft = false;
    if (st >= 200 && st < 300 && err.empty()) {
      g_letzte_ok = now;
      anwenden_(r);
    } else if (st == 401 || st == 403) {
      g_naechste = now + 5 * 60000;
    }
  }
}

bool ha_remote() { return g_remote; }

void ha_poll_soon(uint32_t ms) {
  if (g_remote)
    g_naechste = millis() + ms;
}

void ha_call(const std::string &service, const std::vector<std::pair<std::string, std::string>> &data) {
  if (!g_remote)
    return;
  size_t p = service.find('.');
  if (p == std::string::npos)
    return;
  std::string body = "{";
  for (size_t i = 0; i < data.size(); i++) {
    if (i)
      body += ",";
    body += "\"" + json_esc_(data[i].first) + "\":\"" + json_esc_(data[i].second) + "\"";
  }
  body += "}";
  einreihen_({1, "/api/services/" + service.substr(0, p) + "/" + service.substr(p + 1), body});
  ha_poll_soon(1500);
}

std::string ha_status() {
  cfg_laden_();
  if (g_url.empty() || g_token.empty())
    return "not configured";
  if (!g_remote)
    return "ready (URL & token saved)";
  std::lock_guard<std::mutex> lk(g_mx);
  if (g_status_code == 401)
    return "token rejected (401)";
  if (g_status_code == 403)
    return "blocked (403)";
  if (g_letzte_ok != 0 && millis() - g_letzte_ok < 180000)
    return "active via " + g_url;
  if (!g_fehler.empty())
    return "error: " + g_fehler;
  if (g_status_code != 0)
    return "error: HTTP " + std::to_string(g_status_code);
  return "connecting...";
}

void ha_reload_config() { g_cfg_loaded = false; }

bool ha_configure(std::string url, std::string token) {
  auto trim = [](std::string &v) {
    while (!v.empty() && (v.back() == ' ' || v.back() == '\n' || v.back() == '\r'))
      v.pop_back();
    while (!v.empty() && (v[0] == ' ' || v[0] == '\n'))
      v.erase(0, 1);
  };
  trim(url);
  trim(token);
  if (token.rfind("Bearer ", 0) == 0)
    token = token.substr(7);
  bool ok = g_self_app() != nullptr;
  if (ok && !url.empty()) {
    while (!url.empty() && url.back() == '/')
      url.pop_back();
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)
      url = "https://" + url;
    ok = g_self_app()->pref_set("ha_url", url);
  }
  if (ok && !token.empty()) {
    ok = token.size() > 20 && g_self_app()->pref_set("ha_token", token);
  }
  ha_reload_config();
  return ok;
}

}  // namespace inkapp
}  // namespace esphome

#include "inkapp_lua.h"
namespace esphome {
namespace inkapp {

static int l_ha_config(lua_State *L) {
  cfg_laden_();
  lua_createtable(L, 0, 4);
  lua_pushstring(L, g_url.c_str());
  lua_setfield(L, -2, "url");
  lua_pushboolean(L, !g_token.empty());
  lua_setfield(L, -2, "token");
  lua_pushstring(L, ha_status().c_str());
  lua_setfield(L, -2, "status");
  lua_pushboolean(L, g_remote);
  lua_setfield(L, -2, "remote");
  return 1;
}

static int l_ha_set(lua_State *L) {
  std::string k = luaL_checkstring(L, 1), v = luaL_checkstring(L, 2);
  while (!v.empty() && (v.back() == ' ' || v.back() == '\n' || v.back() == '\r' || (v.back() == '/' && k == "url")))
    v.pop_back();
  while (!v.empty() && (v[0] == ' ' || v[0] == '\n'))
    v.erase(0, 1);
  if (k != "url" && k != "token") {
    lua_pushnil(L);
    lua_pushstring(L, "unknown_setting");
    return 2;
  }
  if (k == "url" && !v.empty() && v.rfind("https://", 0) != 0 && v.rfind("http://", 0) != 0)
    v = "https://" + v;
  bool ok = g_self_app() != nullptr && g_self_app()->pref_set("ha_" + k, v);
  ha_reload_config();
  lua_pushboolean(L, ok);
  return 1;
}

static int l_ha_call(lua_State *L) {
  cfg_laden_();
  if (g_url.empty() || g_token.empty()) {
    lua_pushnil(L);
    lua_pushstring(L, "not_configured");
    return 2;
  }
  std::string service = luaL_checkstring(L, 1);
  std::string body = luaL_optstring(L, 2, "{}");
  size_t p = service.find('.');
  if (p == std::string::npos || p == 0 || p + 1 >= service.size()) {
    lua_pushnil(L);
    lua_pushstring(L, "invalid_service");
    return 2;
  }
  einreihen_({1, "/api/services/" + service.substr(0, p) + "/" + service.substr(p + 1), std::move(body)});
  lua_pushboolean(L, true);
  return 1;
}

static int l_ha_query(lua_State *L) {
  cfg_laden_();
  if (g_url.empty() || g_token.empty()) {
    lua_pushnil(L);
    lua_pushstring(L, "not_configured");
    return 2;
  }
  std::string tpl = luaL_checkstring(L, 1);
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_lua_busy) {
      lua_pushnil(L);
      lua_pushstring(L, "busy");
      return 2;
    }
    g_lua_busy = true;
    g_lua_done = false;
    g_lua_resp.clear();
    g_lua_err.clear();
    g_lua_status = 0;
  }
  einreihen_({2, "/api/template", "{\"template\":\"" + json_esc_(tpl) + "\"}"});
  lua_pushboolean(L, true);
  return 1;
}

static int l_ha_result(lua_State *L) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (!g_lua_done) {
    lua_pushboolean(L, false);
    return 1;
  }
  g_lua_done = false;
  bool ok = g_lua_err.empty() && g_lua_status >= 200 && g_lua_status < 300;
  lua_pushboolean(L, true);
  lua_pushboolean(L, ok);
  lua_pushinteger(L, g_lua_status);
  lua_pushlstring(L, g_lua_resp.data(), g_lua_resp.size());
  if (g_lua_err.empty())
    lua_pushnil(L);
  else
    lua_pushstring(L, g_lua_err.c_str());
  g_lua_resp.clear();
  g_lua_err.clear();
  return 5;
}

void ha_register(lua_State *L) {
  static const luaL_Reg F[] = {
      {"ha_config", l_ha_config},
      {"ha_set", l_ha_set},
      {"ha_call", l_ha_call},
      {"ha_query", l_ha_query},
      {"ha_result", l_ha_result},
      {nullptr, nullptr},
  };
  luaL_setfuncs(L, F, 0);
}
}  // namespace inkapp
}  // namespace esphome
