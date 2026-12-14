#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>
struct lua_State;
namespace esphome {
namespace inkapp {
class InkApp;
InkApp *g_self_app();
void ha_link(const std::string &entity, const std::string &attr, std::function<void(const std::string &)> set);
void ha_loop();
bool ha_remote();
void ha_poll_soon(uint32_t ms);
void ha_call(const std::string &service, const std::vector<std::pair<std::string, std::string>> &data);
std::string ha_status();
void ha_reload_config();
bool ha_configure(std::string url, std::string token);
void ha_register(lua_State *L);
}  // namespace inkapp
}  // namespace esphome
