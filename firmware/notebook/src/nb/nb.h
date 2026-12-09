// 肥鱼笔记本 on FEIYU-8's core (D8): the core is used as it is, from feiyu-game, never copied or
// changed; this layer plugs in through the router, the bus, the console and the memory lender.
#pragma once

namespace fy::nb {
constexpr const char *FIRST_ROUTE = "home";   // 今天 (D27); the core's ROUTE_HOME, Fn+M
constexpr const char *ROUTE_SETTINGS = "settings";   // Fn+S anywhere (D30)
constexpr const char *ROUTE_PHONE = "phone";         // the phone setup, from settings (D31)
constexpr const char *ROUTE_FEIYU = "feiyu";  // her page: Tab or G0 tapped anywhere opens and closes it (D27)
void registerNotebook();   // before App::begin: pages, commands, the per-frame hook
void afterBegin();         // after App::begin: memory parts, the recording task, the first round
}  // namespace fy::nb
