-- WLAN – Netze suchen und speichern, z. B. den Handy-Hotspot für unterwegs.
-- Die Sticky merkt sich bis zu 8 Netze zusätzlich zum Heimnetz aus der Einrichtung und
-- verbindet sich von selbst mit dem stärksten bekannten Netz in Reichweite.
-- atomlabor.de

local C
local zones = {}
local view = "list"       -- list | net | ha
local netze = {}          -- Suchergebnis
local fertig = false
local gesucht = false
local page = 1
local sel = nil           -- gewähltes Netz {ssid, secure, saved, rssi}
local meldung = nil
local poll = nil

local function zone(x, y, w, h, fn) zones[#zones + 1] = { x = x, y = y, w = w, h = h, fn = fn } end

local function balken(g, x, y, rssi, c)
  local stufen = rssi >= -55 and 4 or rssi >= -65 and 3 or rssi >= -75 and 2 or 1
  for i = 1, 4 do
    local bh = 6 + i * 5
    local bx = x + (i - 1) * 8
    if i <= stufen then g:rect(bx, y + 26 - bh, 6, bh, { fill = true, color = c })
    else g:rect(bx, y + 26 - bh, 6, bh, { color = c }) end
  end
end

local function abfragen()
  local f, l = C.wifi.results()
  fertig = f
  netze = l or {}
  if not fertig then
    poll = C:after(1000, function(ctx) abfragen(); ctx:invalidate() end)
  else
    poll = nil
  end
end

local function suchen()
  if poll then C:cancel(poll) end
  C.wifi.scan()
  gesucht = true
  fertig = false
  page = 1
  poll = C:after(1500, function(ctx) abfragen(); ctx:invalidate() end)
end

local function knopf(g, x, y, w, h, text, fn, dunkel)
  g:rect(x, y, w, h, { radius = 12, line_width = 2, fill = dunkel and true or nil })
  g:text(x, y, w, h, text, { font = C.fonts:size(20, { bold = true }), align = "center", valign = "middle", color = dunkel and 0 or 15 })
  zone(x, y, w, h, fn)
end

local function speichern(ssid, pw)
  local ok, err = C.wifi:save(ssid, pw)
  if ok then
    meldung = "„" .. ssid .. "“ gespeichert. Ist es in Reichweite und kein anderes bekanntes Netz verbunden, wechselt die Sticky dorthin."
  else
    meldung = "Nicht gespeichert: " .. tostring(err)
  end
  view = "list"
  abfragen()
end

local function passwort(ssid)
  C.input:text({ title = "WLAN-Passwort", hint = "für „" .. ssid .. "“ (8 bis 63 Zeichen)", secret = true, max_bytes = 63, ok_label = "OK" },
    function(ctx, pw)
      if pw then speichern(ssid, pw) end
      ctx:invalidate()
    end)
end

local function verstecktes()
  C.input:text({ title = "Name des Netzes (SSID)", max_bytes = 32, no_caps = true, ok_label = "Weiter" },
    function(ctx, ssid)
      if ssid and ssid ~= "" then passwort(ssid) end
      ctx:invalidate()
    end)
end

local function draw_status(g, W, m, y)
  local st = C.wifi.status() or {}
  local h = 86
  g:rect(m, y, W - 2 * m, h, { radius = 14, line_width = 3 })
  local bf = C.fonts:size(24, { bold = true })
  local sf = C.fonts:size(17)
  if st.enabled == false then
    g:text(m + 16, y + 10, W - 2 * m - 32, 30, "WLAN ist aus", { font = bf })
    g:text(m + 16, y + 48, W - 2 * m - 32, 24, "Einschalten hier oder in der Leiste oben", { font = sf })
  elseif st.connected then
    g:text(m + 16, y + 10, W - 2 * m - 80, 30, "Verbunden: " .. (st.ssid or "?"), { font = bf })
    g:text(m + 16, y + 48, W - 2 * m - 80, 24, (st.ip and ("IP " .. st.ip .. " · ") or "") .. (st.rssi or "?") .. " dBm", { font = sf })
    balken(g, W - m - 52, y + 28, st.rssi or -90, 15)
  else
    g:text(m + 16, y + 10, W - 2 * m - 32, 30, "Nicht verbunden", { font = bf })
    g:text(m + 16, y + 48, W - 2 * m - 32, 24, "sucht nach bekannten Netzen …", { font = sf })
  end
  return y + h
end

-- ---------- Home Assistant von unterwegs
local function ha_adresse()
  local cfg = C.ha.config() or {}
  C.input:text({ title = "Adresse von Home Assistant", text = cfg.url ~= "" and cfg.url or "https://", max_bytes = 120,
                 no_caps = true, hint = "z. B. https://homeassistant.example.com", ok_label = "OK" },
    function(ctx, t)
      if t then
        C.ha:set("url", t)
        meldung = "Adresse gespeichert."
      end
      ctx:invalidate()
    end)
end

local function ha_token_tippen()
  C.input:text({ title = "Langlebiger Zugriffstoken", secret = true, max_bytes = 400, no_caps = true,
                 hint = "Home Assistant → Profil → Sicherheit → Langlebige Zugriffstoken", ok_label = "OK" },
    function(ctx, t)
      if t and #t > 20 then
        C.ha:set("token", t)
        meldung = "Token gespeichert."
      elseif t then
        meldung = "Das ist zu kurz für einen Token."
      end
      ctx:invalidate()
    end)
end

local function ha_token_sd()
  if not C.sd:available() then meldung = "Keine SD-Karte gefunden."; return end
  local t, err = C.sd:read("/ha_token.txt")
  if not t then meldung = "Auf der Karte liegt keine Datei ha_token.txt."; return end
  t = t:gsub("%s+", "")
  if #t < 20 then meldung = "ha_token.txt enthält keinen Token."; return end
  C.ha:set("token", t)
  C.sd:remove("/ha_token.txt")
  meldung = "Token von der SD-Karte übernommen, die Datei ist gelöscht."
end

local function draw_ha(g, W, H)
  local m = 12
  knopf(g, m, m, 130, 48, "‹ WLAN", function() view = "list"; meldung = nil end)
  g:text(m + 146, m, W - 2 * m - 146, 48, "Home Assistant unterwegs", { font = C.fonts:size(24, { bold = true }), valign = "middle" })
  local cfg = C.ha.config() or {}
  local sf = C.fonts:size(19)
  local bf = C.fonts:size(22, { bold = true })
  local y = m + 64
  g:text(m, y, W - 2 * m, 72,
    "Ist die Sticky nicht im Heimnetz, holt sie die Werte selbst über diese Adresse und schaltet auch darüber. " ..
    "Dafür braucht sie einen langlebigen Zugriffstoken.", { font = sf, wrap = true })
  y = y + 80
  local zw = W - 2 * m
  g:rect(m, y, zw, 60, { radius = 12, line_width = 2 })
  g:text(m + 14, y + 6, "Adresse", { font = C.fonts:size(15) })
  g:text(m + 14, y + 26, zw - 28, 28, cfg.url ~= "" and cfg.url or "noch keine", { font = bf })
  zone(m, y, zw, 60, ha_adresse)
  y = y + 70
  g:rect(m, y, zw, 60, { radius = 12, line_width = 2 })
  g:text(m + 14, y + 6, "Token", { font = C.fonts:size(15) })
  g:text(m + 14, y + 26, zw - 28, 28, cfg.token and "gespeichert" or "fehlt", { font = bf })
  y = y + 70
  g:text(m, y, zw, 28, "Status: " .. (cfg.status or "?"), { font = C.fonts:size(19, { bold = true }) })
  y = y + 34
  if meldung then g:text(m, y, zw, 46, meldung, { font = C.fonts:size(17, { bold = true }), wrap = true }); end
  local by = H - m - 56
  local bw = (W - 2 * m - 10) // 2
  knopf(g, m, by, bw, 56, "Token von SD-Karte", ha_token_sd, true)
  knopf(g, m + bw + 10, by, bw, 56, "Token eintippen", ha_token_tippen)
end

local function draw_list(g, W, H)
  local m = 12
  g:text(m, m + 4, "WLAN", { font = C.fonts:size(28, { bold = true }) })
  local bw = W > H and 170 or 140
  knopf(g, W - m - bw, m, bw, 48, fertig and "Neu suchen" or "sucht …", suchen)
  knopf(g, W - m - 2 * bw - 10, m, bw, 48, "Verborgenes", verstecktes)
  local y = draw_status(g, W, m, m + 60) + 10
  do
    local cfg = C.ha.config() or {}
    local hf = C.fonts:size(17, { bold = true })
    g:rect(m, y, W - 2 * m, 40, { radius = 10, line_width = 2 })
    g:text(m + 14, y, W - 2 * m - 28, 40, "Home Assistant unterwegs: " .. (cfg.status or "?") .. "  ›",
      { font = hf, valign = "middle" })
    zone(m, y, W - 2 * m, 40, function() view = "ha"; meldung = nil end)
    y = y + 50
  end
  local st = C.wifi.status() or {}
  if st.enabled == false then
    knopf(g, m, y, W - 2 * m, 56, "WLAN einschalten", function()
      C.wifi:enable(true)
      C:after(4000, function(ctx) suchen(); ctx:invalidate() end)
    end, true)
    return
  end
  if meldung then
    local mf = C.fonts:size(17, { bold = true })
    local _, n = g:text(m + 4, y, W - 2 * m - 8, 46, meldung, { font = mf, wrap = true })
    y = y + 50
  end
  local rh = 64
  local fuss = 40
  local proseite = math.max(1, (H - y - fuss) // (rh + 6))
  local seiten = math.max(1, (#netze + proseite - 1) // proseite)
  if page > seiten then page = seiten end
  if #netze == 0 then
    g:text(m, y + 10, W - 2 * m, 40, fertig and gesucht and "Keine Netze gefunden." or "Suche läuft …", { font = C.fonts:size(22) })
  end
  local tf = C.fonts:size(22, { bold = true })
  local sf = C.fonts:size(15)
  for k = 1, proseite do
    local n = netze[(page - 1) * proseite + k]
    if not n then break end
    local ny = y + (k - 1) * (rh + 6)
    g:rect(m, ny, W - 2 * m, rh, { radius = 12, line_width = n.saved and 3 or 1 })
    balken(g, m + 14, ny + 18, n.rssi, 15)
    g:text(m + 60, ny + 8, W - 2 * m - 76, 28, n.ssid, { font = tf })
    local info = (n.secure and "gesichert" or "offen") .. (n.saved and " · gespeichert" or "")
    g:text(m + 60, ny + 38, W - 2 * m - 76, 20, info, { font = sf })
    zone(m, ny, W - 2 * m, rh, function()
      sel = n
      meldung = nil
      if n.saved then view = "net"
      elseif n.secure then passwort(n.ssid)
      else speichern(n.ssid, "") end
    end)
  end
  local fy = H - fuss + 6
  local hinweis = seiten > 1 and string.format("Seite %d/%d · wischen · ", page, seiten) or ""
  g:text(m, fy, W - 2 * m, 30, hinweis .. "Bekannte Netze wählt die Sticky selbst nach Signalstärke.",
    { font = C.fonts:size(15), align = "center", valign = "middle" })
end

local function draw_net(g, W, H)
  local m = 12
  knopf(g, m, m, 130, 48, "‹ Netze", function() view = "list" end)
  local n = sel or {}
  g:text(m, m + 70, W - 2 * m, 40, n.ssid or "", { font = C.fonts:size(32, { bold = true }) })
  local portal = false
  for _, s in ipairs(C.wifi.saved() or {}) do if s.ssid == n.ssid and s.portal then portal = true end end
  local st = C.wifi.status() or {}
  local txt = portal and "Heimnetz aus der Einrichtung." or "Gespeichertes Netz."
  if st.connected and st.ssid == n.ssid then txt = txt .. " Gerade verbunden." end
  g:text(m, m + 120, W - 2 * m, 80, txt, { font = C.fonts:size(22), wrap = true })
  local y = H - m - 60
  local bw = (W - 2 * m - 10) // 2
  knopf(g, m, y, bw, 56, "Passwort ändern", function() passwort(n.ssid) end, true)
  if portal then
    g:text(m + bw + 10, y, bw, 56, "bleibt gespeichert", { font = C.fonts:size(17), align = "center", valign = "middle" })
  else
    knopf(g, m + bw + 10, y, bw, 56, "Vergessen", function()
      local ok, err = C.wifi:forget(n.ssid)
      meldung = ok and ("„" .. n.ssid .. "“ vergessen.") or ("Geht nicht: " .. tostring(err))
      view = "list"
      abfragen()
    end)
  end
end

function on_draw(ctx, g)
  zones = {}
  local W, H = ctx.screen.width, ctx.screen.height
  if view == "net" then draw_net(g, W, H)
  elseif view == "ha" then draw_ha(g, W, H)
  else draw_list(g, W, H) end
end

function on_input(ctx, ev)
  if ev.type == "key" then
    if ev.phase == "up" and ev.key == "back" and view ~= "list" then view = "list"; ctx:invalidate(); return true end
    return false
  end
  if ev.type ~= "pointer" or ev.phase ~= "up" then return false end
  if view == "list" and (ev.gesture == "swipe_left" or ev.gesture == "swipe_up") then page = page + 1; ctx:invalidate(); return true end
  if view == "list" and (ev.gesture == "swipe_right" or ev.gesture == "swipe_down") then page = math.max(1, page - 1); ctx:invalidate(); return true end
  for i = #zones, 1, -1 do
    local z = zones[i]
    if ev.x >= z.x and ev.x < z.x + z.w and ev.y >= z.y and ev.y < z.y + z.h then
      z.fn()
      ctx:invalidate()
      return true
    end
  end
  return false
end

function on_load(ctx)
  C = ctx
  suchen()
end
