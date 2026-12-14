-- Rechner – Taschenrechner für die reTerminal Sticky
-- Tasten nach dem Vorbild des Braun ET66 (Dieter Rams, Dietrich Lubs): Speicher, Prozent, Wurzel.
-- atomlabor.de

local C
local zones = {}
local acc, op, cur = nil, nil, "0"   -- Zwischenstand, offene Rechenart, Eingabe (Text)
local neu = true                      -- nächste Ziffer beginnt eine neue Zahl
local last_op, last_val = nil, nil    -- für wiederholtes =
local mem = 0
local verlauf = ""                    -- Zeile über dem Ergebnis
local fehler = false

local function zone(x, y, w, h, fn) zones[#zones + 1] = { x = x, y = y, w = w, h = h, fn = fn } end

local function zahl(s) return tonumber((s:gsub(",", "."))) or 0 end

local function fmt(v)
  if v ~= v or v == math.huge or v == -math.huge then return nil end
  if math.abs(v) < 1e-12 then v = 0 end
  local s
  if math.abs(v) >= 1e12 then s = string.format("%.6e", v)
  else
    s = string.format("%.10f", v):gsub("0+$", ""):gsub("%.$", "")
    -- höchstens 12 Stellen anzeigen
    local ganz = s:match("^%-?(%d+)") or ""
    local platz = 12 - #ganz
    if platz < 0 then s = string.format("%.6e", v)
    elseif s:find("%.") then
      s = string.format("%." .. math.max(0, platz) .. "f", v):gsub("0+$", ""):gsub("%.$", "")
    end
  end
  if s == "-0" then s = "0" end
  return (s:gsub("%.", ","))
end

local SYM = { ["+"] = "+", ["-"] = "–", ["*"] = "×", ["/"] = "÷" }

local function rechne(a, o, b)
  if o == "+" then return a + b end
  if o == "-" then return a - b end
  if o == "*" then return a * b end
  if o == "/" then if b == 0 then return nil end return a / b end
  return b
end

local function setze(v)
  local s = fmt(v)
  if not s then fehler = true; cur = "Fehler"; return end
  cur = s
end

local function clear()
  acc, op, cur, neu, last_op, last_val, verlauf, fehler = nil, nil, "0", true, nil, nil, "", false
end

local function ziffer(d)
  if fehler then clear() end
  if neu then cur = "0"; neu = false end
  if d == "," then
    if not cur:find(",") then cur = cur .. "," end
    return
  end
  local stellen = #cur:gsub("[^%d]", "")
  if stellen >= 12 then return end
  if cur == "0" then cur = d elseif cur == "-0" then cur = "-" .. d else cur = cur .. d end
end

local function rechenart(o)
  if fehler then return end
  local v = zahl(cur)
  if acc ~= nil and op and not neu then
    local r = rechne(acc, op, v)
    if not r then fehler = true; cur = "Fehler"; return end
    acc = r
    setze(r)
  elseif acc == nil or not op or not neu then
    acc = v
  end
  op = o
  neu = true
  last_op = nil
  verlauf = fmt(acc) .. " " .. SYM[o]
end

local function gleich()
  if fehler then return end
  local v = zahl(cur)
  if op and acc ~= nil then
    local r = rechne(acc, op, v)
    verlauf = fmt(acc) .. " " .. SYM[op] .. " " .. fmt(v) .. " ="
    last_op, last_val = op, v
    if not r then fehler = true; cur = "Fehler"; op = nil; acc = nil; return end
    setze(r)
    acc, op = nil, nil
  elseif last_op then
    local r = rechne(v, last_op, last_val)
    verlauf = fmt(v) .. " " .. SYM[last_op] .. " " .. fmt(last_val) .. " ="
    if not r then fehler = true; cur = "Fehler"; return end
    setze(r)
  end
  neu = true
end

local function prozent()
  if fehler then return end
  local v = zahl(cur)
  if acc ~= nil and (op == "+" or op == "-") then v = acc * v / 100
  else v = v / 100 end
  setze(v)
  neu = true
end

local function wurzel()
  if fehler then return end
  local v = zahl(cur)
  if v < 0 then fehler = true; cur = "Fehler"; return end
  verlauf = "Wurzel aus " .. fmt(v)
  setze(math.sqrt(v))
  neu = true
end

local function vorzeichen()
  if fehler then return end
  if cur:sub(1, 1) == "-" then cur = cur:sub(2) elseif cur ~= "0" then cur = "-" .. cur end
end

local function zurueck()
  if fehler then clear(); return end
  if neu then return end
  cur = cur:sub(1, -2)
  if cur == "" or cur == "-" then cur = "0" end
end

local TASTEN = {
  { { "C", "clear" }, { "+/–", "pm" }, { "%", "pct" }, { "√", "sqrt" }, { "÷", "/" } },
  { { "7" }, { "8" }, { "9" }, { "MR", "mr" }, { "×", "*" } },
  { { "4" }, { "5" }, { "6" }, { "M–", "m-" }, { "–", "-" } },
  { { "1" }, { "2" }, { "3" }, { "M+", "m+" }, { "+", "+" } },
  { { "0" }, { ",", "," }, { "⌫", "back" }, { "MC", "mc" }, { "=", "=" } },
}

local function druck(code)
  if code:match("^%d$") or code == "," then ziffer(code)
  elseif code == "clear" then clear()
  elseif code == "pm" then vorzeichen()
  elseif code == "pct" then prozent()
  elseif code == "sqrt" then wurzel()
  elseif code == "back" then zurueck()
  elseif code == "=" then gleich()
  elseif code == "mr" then if fehler then clear() end; cur = fmt(mem); neu = true
  elseif code == "mc" then mem = 0
  elseif code == "m+" or code == "m-" then
    if not fehler then
      if op and acc ~= nil and not neu then gleich() end
      local v = zahl(cur)
      mem = mem + (code == "m+" and v or -v)
      neu = true
    end
  else rechenart(code) end
  C.state.mem = mem
end

-- Wurzelzeichen und Rücktaste selbst zeichnen (nicht in jeder Schrift)
local function wurzel_zeichen(g, cx, cy, c)
  g:polyline({ cx - 18, cy + 2, cx - 12, cy - 2, cx - 4, cy + 14, cx + 4, cy - 16, cx + 20, cy - 16 }, { color = c, line_width = 3 })
end
local function rueck_zeichen(g, cx, cy, c)
  local s = 16
  g:polyline({ cx - s, cy, cx - s // 2, cy - 12, cx + s, cy - 12, cx + s, cy + 12, cx - s // 2, cy + 12, cx - s, cy }, { color = c, line_width = 3 })
  g:line(cx - 3, cy - 6, cx + 8, cy + 6, { color = c, line_width = 3 })
  g:line(cx - 3, cy + 6, cx + 8, cy - 6, { color = c, line_width = 3 })
end

function on_draw(ctx, g)
  zones = {}
  local W, H = ctx.screen.width, ctx.screen.height
  local quer = W > H
  local m = 10
  -- Anzeige
  local dh = quer and 128 or 190
  g:rect(m, m, W - 2 * m, dh, { radius = 14, line_width = 3 })
  local kf = ctx.fonts:size(19, { bold = true })
  if mem ~= 0 then
    g:rect(m + 14, m + 12, 36, 26, { radius = 6, fill = true })
    g:text(m + 14, m + 12, 36, 26, "M", { font = kf, align = "center", valign = "middle", color = 0 })
  end
  if verlauf ~= "" then
    g:text(m + 60, m + 12, W - 2 * m - 76, 28, verlauf, { font = ctx.fonts:size(22), align = "right" })
  end
  if op and neu and not fehler then
    g:text(m + 14, m + dh - 44, SYM[op], { font = ctx.fonts:size(32, { bold = true }) })
  end
  local zw = W - 2 * m - 70
  local f
  for _, px in ipairs({ 88, 56, 40, 32 }) do
    f = ctx.fonts:size(px, { bold = true })
    if f:measure(cur) <= zw and f.height <= dh - 44 then break end
  end
  g:text(m + 50, m + dh - f.height - 6, zw, f.height, cur, { font = f, align = "right" })
  -- Tasten
  local top = m + dh + 12
  local gap = 8
  local kw = (W - 2 * m - 4 * gap) // 5
  local kh = (H - top - m - 4 * gap) // 5
  local tf = ctx.fonts:size(kh >= 80 and 40 or 32, { bold = true })
  local sf = ctx.fonts:size(24, { bold = true })
  for r, reihe in ipairs(TASTEN) do
    for c, t in ipairs(reihe) do
      local x = m + (c - 1) * (kw + gap)
      local y = top + (r - 1) * (kh + gap)
      local code = t[2] or t[1]
      local dunkel = code == "=" or code == "clear"
      local rechen = code == "+" or code == "-" or code == "*" or code == "/"
      g:rect(x, y, kw, kh, { radius = 14, line_width = rechen and 4 or 2, fill = dunkel and true or nil })
      local col = dunkel and 0 or 15
      local cx, cy = x + kw // 2, y + kh // 2
      if code == "sqrt" then wurzel_zeichen(g, cx, cy, col)
      elseif code == "back" then rueck_zeichen(g, cx, cy, col)
      else
        local lab = t[1]
        g:text(x, y, kw, kh, lab, { font = #lab > 1 and lab ~= "÷" and lab ~= "×" and lab ~= "–" and sf or tf,
          align = "center", valign = "middle", color = col })
      end
      zone(x, y, kw, kh, code)
    end
  end
end

function on_input(ctx, ev)
  if ev.type == "key" then
    if ev.phase == "up" and ev.key == "back" then return false end
    return false
  end
  if ev.type ~= "pointer" or ev.phase ~= "up" then return false end
  for _, z in ipairs(zones) do
    if ev.x >= z.x and ev.x < z.x + z.w and ev.y >= z.y and ev.y < z.y + z.h then
      if z.fn == "back" and ev.gesture == "long" then clear() else druck(z.fn) end
      ctx:invalidate()
      return true
    end
  end
  return false
end

function on_load(ctx)
  C = ctx
  mem = tonumber(ctx.state.mem) or 0
end
