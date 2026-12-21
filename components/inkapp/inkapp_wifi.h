#pragma once
#include <string>
struct lua_State;
namespace esphome {
namespace inkapp {
void wifi_boot();
void wifi_register(lua_State *L);
bool wifi_enabled();
std::string wifi_ip();
std::string ink_tr(const std::string &msg);
void wifi_set_enabled(bool on);  // WLAN aus/an (Schnellleiste); merkt sich die eigenen Netze
}  // namespace inkapp
}  // namespace esphome
