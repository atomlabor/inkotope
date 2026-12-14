-- InkApp Runtime Layer for Inkotope (Seeed Studio reTerminal Sticky)
-- Provides ctx, g, fonts, JSON, i18n, and require on top of firmware primitives (__sys).
local sys = __sys
__sys = nil
local floor, max, min = math.floor, math.max, math.min
local ulen, uoff = utf8.len, utf8.offset

-- ---------------------------------------------------------------- JSON
local json = {}
do
  local esc = { ['"'] = '\\"', ['\\'] = '\\\\', ['\b'] = '\\b', ['\f'] = '\\f',
                ['\n'] = '\\n', ['\r'] = '\\r', ['\t'] = '\\t' }
  local function enc(v, out, depth)
    if depth > 40 then error("json: nesting too deep") end
    local t = type(v)
    if t == "nil" then out[#out + 1] = "null"
    elseif t == "boolean" then out[#out + 1] = v and "true" or "false"
    elseif t == "number" then
      if v ~= v or v == math.huge or v == -math.huge then out[#out + 1] = "null"
      elseif math.type(v) == "integer" then out[#out + 1] = tostring(v)
      elseif v == floor(v) and v > -1e15 and v < 1e15 then out[#out + 1] = string.format("%d", v)
      else out[#out + 1] = string.format("%.14g", v) end
    elseif t == "string" then
      out[#out + 1] = '"' .. v:gsub('[%c"\\]', function(c)
        return esc[c] or string.format("\\u%04x", c:byte())
      end) .. '"'
    elseif t == "table" then
      local n = #v
      local arr = n > 0
      if arr then
        for k in pairs(v) do
          if math.type(k) ~= "integer" or k < 1 or k > n then arr = false; break end
        end
      end
      if arr then
        out[#out + 1] = "["
        for i = 1, n do
          if i > 1 then out[#out + 1] = "," end
          enc(v[i], out, depth + 1)
        end
        out[#out + 1] = "]"
      else
        out[#out + 1] = "{"
        local first = true
        for k, x in pairs(v) do
          if type(x) ~= "function" and type(x) ~= "userdata" then
            if not first then out[#out + 1] = "," end
            first = false
            enc(tostring(k), out, depth + 1)
            out[#out + 1] = ":"
            enc(x, out, depth + 1)
          end
        end
        out[#out + 1] = "}"
      end
    else
      out[#out + 1] = "null"
    end
  end
  function json.encode(v)
    local out = {}
    enc(v, out, 0)
    return table.concat(out)
  end

  local function decode(s)
    local pos = 1
    local function ws() pos = s:find("[^ \t\r\n]", pos) or (#s + 1) end
    local val
    local function str()
      pos = pos + 1
      local buf = {}
      while true do
        local a, b = s:find('["\\]', pos)
        if not a then error("json: unterminated string") end
        buf[#buf + 1] = s:sub(pos, a - 1)
        if s:sub(a, a) == '"' then pos = a + 1; break end
        local c = s:sub(a + 1, a + 1)
        if c == "u" then
          local cp = tonumber(s:sub(a + 2, a + 5), 16) or 63
          pos = a + 6
          if cp >= 0xD800 and cp <= 0xDBFF and s:sub(pos, pos + 1) == "\\u" then
            local lo = tonumber(s:sub(pos + 2, pos + 5), 16) or 0
            cp = 0x10000 + (cp - 0xD800) * 0x400 + (lo - 0xDC00)
            pos = pos + 6
          end
          buf[#buf + 1] = utf8.char(cp)
        else
          local m = { b = "\b", f = "\f", n = "\n", r = "\r", t = "\t" }
          buf[#buf + 1] = m[c] or c
          pos = a + 2
        end
      end
      return table.concat(buf)
    end
    function val()
      ws()
      local c = s:sub(pos, pos)
      if c == "{" then
        local t = {}
        pos = pos + 1; ws()
        if s:sub(pos, pos) == "}" then pos = pos + 1; return t end
        while true do
          ws()
          if s:sub(pos, pos) ~= '"' then error("json: key expected") end
          local k = str()
          ws()
          if s:sub(pos, pos) ~= ":" then error("json: ':' expected") end
          pos = pos + 1
          t[k] = val()
          ws()
          local d = s:sub(pos, pos)
          pos = pos + 1
          if d == "}" then return t end
          if d ~= "," then error("json: ',' expected") end
        end
      elseif c == "[" then
        local t = {}
        pos = pos + 1; ws()
        if s:sub(pos, pos) == "]" then pos = pos + 1; return t end
        while true do
          t[#t + 1] = val()
          ws()
          local d = s:sub(pos, pos)
          pos = pos + 1
          if d == "]" then return t end
          if d ~= "," then error("json: ',' expected") end
        end
      elseif c == '"' then return str()
      elseif s:sub(pos, pos + 3) == "true" then pos = pos + 4; return true
      elseif s:sub(pos, pos + 4) == "false" then pos = pos + 5; return false
      elseif s:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil
      else
        local a, b = s:find("^-?%d+%.?%d*[eE]?[-+]?%d*", pos)
        if not a then error("json: unexpected char at " .. pos) end
        pos = b + 1
        return math.tointeger(tonumber(s:sub(a, b))) or tonumber(s:sub(a, b))
      end
    end
    local r = val()
    return r
  end
  function json.decode(s)
    if type(s) ~= "string" then return nil, "invalid_argument" end
    local ok, r = pcall(decode, s)
    if ok then return r end
    return nil, r
  end
end

-- ---------------------------------------------------------------- Fonts
local Font = {}
Font.__index = Font
local fontlist = sys.fonts()
local fontobj = {}
for _, f in ipairs(fontlist) do
  fontobj[f.idx] = setmetatable({ idx = f.idx, px = f.px, bold = f.bold, height = f.height, family = f.family,
                                  line_height = f.height, size = f.px }, Font)
end

local function pick_font(px, bold, family)
  local best, bd
  family = family or ""
  local have = false
  for _, f in ipairs(fontlist) do if (f.family or "") == family then have = true end end
  if not have then family = "" end
  for _, f in ipairs(fontlist) do
    local d = math.abs(f.px - px) * 2 + ((f.bold == (bold and true or false)) and 0 or 9)
    if (f.family or "") ~= family then d = d + 10000 end
    if f.px > px then d = d + 1 end
    if not bd or d < bd then best, bd = f, d end
  end
  return fontobj[best.idx]
end

function Font:measure(text)
  text = tostring(text or "")
  if text == "" then return 0, self.height end
  local w = 0
  for line in (text .. "\n"):gmatch("(.-)\n") do w = max(w, sys.measure(self.idx, line)) end
  return w, self.height
end

local function cut(f, s, w, tail)
  tail = tail or ""
  if sys.measure(f.idx, s .. tail) <= w then return s .. tail, "" end
  local n = ulen(s) or #s
  local lo, hi = 0, n
  while lo < hi do
    local mid = (lo + hi + 1) // 2
    local p = s:sub(1, (uoff(s, mid + 1) or (#s + 1)) - 1)
    if sys.measure(f.idx, p .. tail) <= w then lo = mid else hi = mid - 1 end
  end
  local e = (uoff(s, lo + 1) or (#s + 1)) - 1
  return s:sub(1, e) .. tail, s:sub(e + 1)
end

local function wrap(f, text, w)
  local lines = {}
  for para in (tostring(text) .. "\n"):gmatch("(.-)\n") do
    if para == "" then lines[#lines + 1] = "" else
      local cur = ""
      for word in para:gmatch("%S+") do
        local t = cur == "" and word or (cur .. " " .. word)
        if sys.measure(f.idx, t) <= w then cur = t
        else
          if cur ~= "" then lines[#lines + 1] = cur end
          cur = word
          while sys.measure(f.idx, cur) > w do
            local a, rest = cut(f, cur, w)
            if a == "" then break end
            lines[#lines + 1] = a
            cur = rest
          end
        end
      end
      lines[#lines + 1] = cur
    end
  end
  return lines
end

function Font:layout(text, w)
  local lines = wrap(self, text, w)
  return lines, #lines * self.height
end

function Font:ellipsize(text, w) return (cut(self, tostring(text), w, "…")) end

local fonts = {}
function fonts:size(px, opts)
  local bold = type(opts) == "table" and opts.bold or opts == true
  local fam = type(opts) == "table" and opts.family or nil
  return pick_font(px or 20, bold, fam)
end
fonts.small = pick_font(17, false)
fonts.medium = pick_font(20, false)
fonts.large = pick_font(28, true)
fonts.list = fontlist

-- ---------------------------------------------------------------- Drawing
local function col(c, d)
  if c == nil then c = d end
  if c == true then return 1 end
  if c == false then return 0 end
  return (tonumber(c) or 15) >= 8 and 1 or 0
end
local function int(v) return floor((tonumber(v) or 0) + 0.5) end

local G = {}
G.__index = G
local g = setmetatable({}, G)

function G:clear(c) sys.clear(col(c, 0)) end
function G:size() return sys.screen() end

local function opt(o)
  if type(o) == "number" or type(o) == "boolean" then return { color = o } end
  return o or {}
end

function G:line(x1, y1, x2, y2, o)
  o = opt(o)
  sys.line(int(x1), int(y1), int(x2), int(y2), col(o.color, 15), int(o.line_width or o.width or 1))
end

function G:rect(x, y, w, h, o)
  o = opt(o)
  local r = int(o.radius or 0)
  local lw = int(o.line_width or 1)
  local fill = o.fill
  if fill ~= nil and fill ~= false then
    local fc = (fill == true) and col(o.color, 15) or col(fill, 15)
    sys.rrect(int(x), int(y), int(w), int(h), r, fc, true, 0)
    if fill ~= true and o.color ~= nil and col(o.color) ~= fc then
      sys.rrect(int(x), int(y), int(w), int(h), r, col(o.color), false, lw)
    end
  else
    sys.rrect(int(x), int(y), int(w), int(h), r, col(o.color, 15), false, lw)
  end
end

function G:circle(cx, cy, r, o)
  o = opt(o)
  local fill = o.fill
  if fill ~= nil and fill ~= false then
    local fc = (fill == true) and col(o.color, 15) or col(fill, 15)
    sys.circle(int(cx), int(cy), int(r), fc, true, 0)
    if fill ~= true and o.color ~= nil and col(o.color) ~= fc then
      sys.circle(int(cx), int(cy), int(r), col(o.color), false, int(o.line_width or 1))
    end
  else
    sys.circle(int(cx), int(cy), int(r), col(o.color, 15), false, int(o.line_width or 1))
  end
end

function G:arc(cx, cy, r, a0, a1, o)
  o = opt(o)
  local pts = {}
  local steps = max(4, int(math.abs(a1 - a0) / 6))
  for i = 0, steps do
    local a = math.rad(a0 + (a1 - a0) * i / steps)
    pts[#pts + 1] = int(cx + r * math.cos(a)); pts[#pts + 1] = int(cy + r * math.sin(a))
  end
  sys.poly(pts, col(o.color, 15), false, int(o.line_width or 1), false)
end

local function flat(pts)
  if type(pts[1]) == "table" then
    local f = {}
    for _, p in ipairs(pts) do f[#f + 1] = int(p.x or p[1]); f[#f + 1] = int(p.y or p[2]) end
    return f
  end
  local f = {}
  for i = 1, #pts do f[i] = int(pts[i]) end
  return f
end

function G:polyline(pts, o)
  o = opt(o)
  sys.poly(flat(pts), col(o.color, 15), false, int(o.line_width or 1), o.closed and true or false)
end

function G:polygon(pts, o)
  o = opt(o)
  local p = flat(pts)
  local fill = o.fill
  if fill == nil then fill = true end
  if fill ~= false then
    local fc = (fill == true) and col(o.color, 15) or col(fill, 15)
    sys.poly(p, fc, true, 0, true)
    if fill ~= true and o.color ~= nil and col(o.color) ~= fc then
      sys.poly(p, col(o.color), false, int(o.line_width or 1), true)
    end
  else
    sys.poly(p, col(o.color, 15), false, int(o.line_width or 1), true)
  end
end

function G:pattern(x, y, w, h, o)
  o = o or {}
  local kinds = { dot = 0, line = 1, cross = 2, diagonal = 3 }
  sys.pattern(int(x), int(y), int(w), int(h), kinds[o.kind or "dot"] or 0,
              max(0, min(100, int(o.density or 50))), col(o.color, 15))
end

function G:clip(x, y, w, h) sys.clip(int(x), int(y), int(w), int(h)) end
function G:unclip() sys.unclip() end

function G:text(x, y, a, b, c, d)
  local text, o, w, h
  if type(a) == "number" and type(b) == "number" then w, h, text, o = a, b, c, d
  else text, o = a, b end
  o = o or {}
  text = tostring(text == nil and "" or text)
  local f = o.font
  if type(f) == "number" then f = pick_font(f, o.bold) end
  if not f and o.size then f = pick_font(o.size, o.bold) end
  f = f or (o.bold and pick_font(20, true)) or fonts.medium
  w = w or o.w or o.width
  h = h or o.h or o.height
  local c = col(o.color, 15)
  local lg = int(o.line_gap or 0)
  local lh = f.height + lg
  local lines
  if w and o.wrap then lines = wrap(f, text, w)
  else lines = {}
    for l in (text .. "\n"):gmatch("(.-)\n") do lines[#lines + 1] = l end
  end
  local overflow = o.overflow or "ellipsis"
  local maxl = o.max_lines
  if h and overflow ~= "visible" then
    local fit = max(1, (h + lg) // lh)
    maxl = maxl and min(maxl, fit) or fit
  end
  if maxl and #lines > maxl then
    local keep = {}
    for i = 1, maxl do keep[i] = lines[i] end
    if overflow == "ellipsis" and w then keep[maxl] = cut(f, keep[maxl] .. " …", w, "") end
    if overflow == "ellipsis" and w and sys.measure(f.idx, keep[maxl]) > w then keep[maxl] = cut(f, keep[maxl], w, "…") end
    lines = keep
  end
  if w and overflow == "ellipsis" then
    for i, l in ipairs(lines) do
      if sys.measure(f.idx, l) > w then lines[i] = cut(f, l, w, "…") end
    end
  end
  local total = #lines * lh - lg
  local ty = int(y)
  local va = o.valign or "top"
  if va == "middle" or va == "center" then ty = h and int(y + (h - total) / 2) or int(y - total / 2)
  elseif va == "bottom" then ty = h and int(y + h - total) or int(y - total) end
  local clip = w and h and overflow == "clip"
  if clip then sys.clip(int(x), int(y), int(w), int(h)) end
  local al = o.align or "left"
  for _, l in ipairs(lines) do
    if l ~= "" then
      local tx = int(x)
      if al ~= "left" then
        local lw = sys.measure(f.idx, l)
        if al == "center" then tx = w and int(x + (w - lw) / 2) or int(x - lw / 2)
        elseif al == "right" then tx = w and int(x + w - lw) or int(x - lw) end
      end
      sys.text(f.idx, tx, ty, l, c)
      if o.bold and not f.bold then sys.text(f.idx, tx + 1, ty, l, c) end
    end
    ty = ty + lh
  end
  if clip then sys.unclip() end
  return total, #lines
end

function G:text_box(x, y, w, h, text, o)
  o = o or {}
  local oo = {}
  for k, v in pairs(o) do oo[k] = v end
  if oo.wrap == nil then oo.wrap = true end
  return self:text(x, y, w, h, text, oo)
end

local Layer = {}
Layer.__index = Layer
function Layer:draw(fn)
  if not self.id then return nil, "invalid_handle" end
  if not sys.target(self.id) then return nil, "invalid_handle" end
  local ok, err = pcall(fn, g)
  sys.target(0)
  if not ok then return nil, tostring(err) end
  return true
end
function Layer:release()
  if self.id then sys.layer_free(self.id); self.id = nil end
  return true
end
Layer.free = Layer.release
function Layer:size() return self.w, self.h end

function G:image(src, x, y, o)
  o = o or {}
  if type(src) == "table" and getmetatable(src) == Layer then
    if not src.id then return nil, "invalid_handle" end
    local sx, sy, sw, sh = 0, 0, src.w, src.h
    local s = o.src
    if s then
      sx = s.x or s[1] or 0; sy = s.y or s[2] or 0
      sw = s.w or s[3] or src.w; sh = s.h or s[4] or src.h
    end
    sys.blit(src.id, int(x), int(y), int(sx), int(sy), int(sw), int(sh), o.invert and true or false)
    return true
  end
  return nil, "not_supported"
end
G._Layer = Layer

-- ---------------------------------------------------------------- ctx
local ctx = {}
local timers, tid = {}, 0
local tick_ms, tick_last = 0, 0
local dirty, dirty_full, quit = false, false, false
local toast_text, toast_until, toast_timer = nil, 0, nil
local net_cb = nil
local app_id = "app"

local screen = {}
ctx.screen = screen
local function update_screen()
  local w, h = sys.screen()
  screen.width, screen.height = w, h
  screen.orientation = w >= h and "landscape" or "portrait"
  screen.gray_levels = 2
  screen.occlusion = screen.occlusion or { top = 0, left = 0, right = 0, bottom = 0 }
end
update_screen()

function ctx:invalidate(mode)
  dirty = true
  if mode == "full" then dirty_full = true end
end
function ctx:defer_full_refresh() end
function ctx:set_tick(ms)
  ms = tonumber(ms) or 0
  if ms > 0 then ms = max(33, min(60000, ms)) end
  tick_ms = ms
  tick_last = sys.millis()
end
local Timer = {}
Timer.__index = Timer
function Timer:cancel() timers[self.id] = nil; return true end
function Timer:active() return timers[self.id] ~= nil end
function ctx:after(ms, fn)
  local n = 0
  for _ in pairs(timers) do n = n + 1 end
  if n >= 64 then return nil, "limit_exceeded" end
  tid = tid + 1
  timers[tid] = { due = sys.millis() + max(0, int(ms)), fn = fn }
  return setmetatable({ id = tid }, Timer)
end
function ctx:cancel(h)
  if type(h) == "table" then h = h.id end
  if h then timers[h] = nil end
end
function ctx:quit() quit = true end
function ctx:set_orientation(o)
  sys.orientation(tostring(o or "auto"))
  return true
end

ctx.fonts = fonts
ctx.json = json
local function logf(...)
  local t = {}
  for i = 1, select("#", ...) do t[#t + 1] = tostring((select(i, ...))) end
  sys.log(table.concat(t, " "))
end
ctx.log = setmetatable({
  info = function(_, ...) logf(...) end, warn = function(_, ...) logf(...) end,
  error = function(_, ...) logf(...) end, debug = function(_, ...) logf(...) end,
}, { __call = function(_, ...) logf(...) end })
print = logf

ctx.clock = {}
function ctx.clock:millis() return sys.millis() end
local function days_from_civil(y, m, d)
  y = (m <= 2) and (y - 1) or y
  local era = (y >= 0 and y or y - 399) // 400
  local yoe = y - era * 400
  local doy = (153 * (m + (m > 2 and -3 or 9)) + 2) // 5 + d - 1
  local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
  return era * 146097 + doe - 719468
end
function ctx.clock:now()
  local t = sys.now()
  t.local_sec = days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.min * 60 + t.sec
  t.ms = sys.millis()
  return t
end
function ctx.clock:local_sec() return self:now().local_sec end

ctx.random = {}
function ctx.random:bytes(n) return sys.random_bytes(max(0, min(256, int(n or 1)))) end
function ctx.random:int(a, b)
  local r = string.unpack("<I4", sys.random_bytes(4))
  if not b then a, b = 1, a end
  return a + r % (b - a + 1)
end

ctx.device = {
  model = "reterminal_sticky",
  name = "Inkotope",
  battery = function() return sys.battery() end,
  radios = function() return { wifi_on = true, wifi_connected = sys.wifi(), bluetooth_on = false } end,
  keep_awake = function() return true end,
}
ctx.budget = { extend = function(_, ms) sys.extend(int(ms or 2000)) return true end }
-- Bewegungssensor: ctx.motion:enable() schaltet ihn ein (bis die App endet); danach kommt beim
-- Schütteln ein Tastenereignis key = "shake". ctx.motion:read() liefert x, y, z in g.
ctx.motion = {
  enable = function(_, on) sys.motion_enable(on ~= false) return true end,
  read = function() return sys.motion_read() end,
}
-- Geräteeinstellungen lesen (z. B. "ble_hid" = BT-Tastatur verbunden, "lang")
ctx.prefs = { get = function(_, k) return sys.pref_get(tostring(k)) end }
-- Text an die Uhrseite heften: erste Zeile = Titel, weitere Zeilen = Inhalt; "" löst den Pin.
-- art: "note" oder "todo" (bei "todo" aktualisiert auch ein Web-Upload von /notizen/todos.txt den Pin)
ctx.clock_pin = {
  set = function(_, text, art)
    text = tostring(text or "")
    if #text > 500 then text = text:sub(1, 500):gsub("[\192-\255][\128-\191]*$", "") end
    if sys.pref_get("uhr_pin") ~= text then sys.pref_set("uhr_pin", text) end
    art = text ~= "" and tostring(art or "note") or ""
    if sys.pref_get("uhr_pin_art") ~= art then sys.pref_set("uhr_pin_art", art) end
    return true
  end,
  get = function() return sys.pref_get("uhr_pin") or "", sys.pref_get("uhr_pin_art") or "" end,
}
local function pkg_read(_, p)
  p = tostring(p or "")
  for _, pre in ipairs({ "", "data/", "assets/", "lang/" }) do
    local s = sys.source(pre .. p)
    if s then return s end
  end
  return nil, "not_found"
end
ctx.package = { image = function() return nil, "not_supported" end, read = pkg_read }
ctx.input = { text = function() return nil, "not_supported" end, edit = function() return nil, "not_supported" end,
              pointer = true, keys = { up = true, down = true, ok = true, back = true, left = false, right = false } }
ctx.capabilities = { pointer = true, up = true, down = true, ok = true, back = true, pattern = true,
                     dialog = true, layers = true, image_transform = false, ui = false, reader = false, nn = false,
                     frontlight = false, image_decode = false, lockscreen_timer = false }

local function load_locale()
  local l = sys.pref_get("lang")
  if l == "de" then return "de" end
  return "en"
end

ctx.i18n = {
  locale = load_locale(),
  set_locale = function(self, loc)
    loc = (loc == "de") and "de" or "en"
    self.locale = loc
    sys.pref_set("lang", loc)
    sys.pref_set("kb_lang", loc)
    return loc
  end,
  pick = function(self, en, de)
    return self.locale == "de" and (de or en) or en
  end,
  t = function(self, k, dict)
    if type(dict) == "table" then
      local entry = dict[k]
      if type(entry) == "table" then
        return entry[self.locale] or entry.en or k
      end
      return entry or k
    end
    return k
  end,
}

ctx.dialog = {
  toast = function(_, msg, ms)
    if toast_timer then ctx:cancel(toast_timer); toast_timer = nil end
    toast_text = tostring(msg); toast_until = sys.millis() + (ms or 2500)
    dirty = true
    toast_timer = ctx:after((ms or 2500) + 10, function() toast_text = nil; toast_timer = nil; dirty = true end)
  end,
  confirm = function() return nil, "not_supported" end,
  choose = function() return nil, "not_supported" end,
}
ctx.layers = {
  create = function(_, w, h)
    w, h = int(w), int(h)
    local id, err = sys.layer_new(w, h)
    if not id then return nil, err end
    return setmetatable({ id = id, w = w, h = h, width = w, height = h }, G._Layer)
  end,
}

ctx.storage = {}
function ctx.storage:read(k) return sys.store_get(tostring(k)) end
function ctx.storage:write(k, v) return sys.store_set(tostring(k), tostring(v)) end
function ctx.storage:remove(k) return sys.store_del(tostring(k)) end
function ctx.storage:exists(k) return sys.store_get(tostring(k)) ~= nil end
function ctx.storage:list() return {} end
ctx.files = ctx.storage

function ctx:save_state()
  local s = json.encode(ctx.state or {})
  if #s > 16384 then return nil, "limit_exceeded" end
  return sys.state_save(s)
end

ctx.net = {}
function ctx.net:request(o, fn)
  if type(o) == "string" then o = { url = o } end
  if net_cb then return nil, "busy" end
  local headers = {}
  for k, v in pairs(o.headers or {}) do headers[#headers + 1] = k .. ": " .. tostring(v) end
  local ok, err = sys.net(tostring(o.url), (o.method or "GET"):upper(), o.body and tostring(o.body) or "",
                          table.concat(headers, "\n"), int(o.timeout_ms or 15000))
  if not ok then return nil, err end
  net_cb = fn or function() end
  return true
end
function ctx.net:keep_wifi() return true end

local sd = {}
ctx.sd = sd
function sd:status(retry) return sys.sd_status(retry and true or false) end
function sd:available() return (sys.sd_status(false)) end
function sd:panel_busy() return sys.panel_busy() end
function sd:list(p) return sys.fs_list(tostring(p or "/")) end
function sd:stat(p) return sys.fs_stat(tostring(p)) end
function sd:exists(p) return sys.fs_stat(tostring(p)) ~= nil end
function sd:read(p, off, len) return sys.fs_read(tostring(p), off and int(off) or 0, len and int(len) or nil) end
function sd:write(p, data) return sys.fs_write(tostring(p), tostring(data), false) end
function sd:append(p, data) return sys.fs_write(tostring(p), tostring(data), true) end
function sd:remove(p) return sys.fs_remove(tostring(p)) end
function sd:mkdir(p) return sys.fs_mkdir(tostring(p)) end
function sd:rename(a, b) return sys.fs_rename(tostring(a), tostring(b)) end
function sd:copy(a, b) return sys.fs_copy(tostring(a), tostring(b)) end
local Zip = {}
Zip.__index = Zip
function sd:zip(p)
  local list, err = sys.zip_list(tostring(p))
  if not list then return nil, err end
  local z = setmetatable({ path = tostring(p), entries = list, by_name = {} }, Zip)
  for _, e in ipairs(list) do z.by_name[e.name] = e end
  return z
end
function Zip:list() return self.entries end
function Zip:find(name)
  local e = self.by_name[name]
  if e then return e end
  local low = tostring(name):lower()
  for n, x in pairs(self.by_name) do if n:lower() == low then return x end end
end
function Zip:image(name, maxw, maxh)
  local e = type(name) == "table" and name or self:find(name)
  if not e then return nil, "not_in_archive" end
  local id, w, h, ow, oh = sys.img_zip(self.path, e.off, e.method, e.csize, e.size, e.crc, int(maxw or 800), int(maxh or 480))
  if not id then return nil, w end
  return setmetatable({ id = id, w = w, h = h, width = w, height = h, source_w = ow, source_h = oh }, G._Layer)
end
function Zip:read(name)
  local e = type(name) == "table" and name or self:find(name)
  if not e then return nil, "not_in_archive" end
  return sys.zip_read(self.path, e.off, e.method, e.csize, e.size, e.crc)
end
-- o.fill = true: Fläche ganz füllen, mittig zuschneiden (sonst einpassen)
function sd:image(p, maxw, maxh, o)
  local fill = type(o) == "table" and o.fill and true or false
  local id, w, h, ow, oh = sys.img_load(tostring(p), int(maxw or 800), int(maxh or 480), fill)
  if not id then return nil, w end
  return setmetatable({ id = id, w = w, h = h, width = w, height = h, source_w = ow, source_h = oh }, G._Layer)
end
ctx.shelf = {
  put = function(_, path, title, pct, layer)
    sys.shelf_put(tostring(path), tostring(title or ""), pct and int(pct) or -1, layer and layer.id or nil)
  end,
  remove = function(_, path) sys.shelf_remove(tostring(path)) end,
  list = function() return sys.shelf_list() end,
}
function sd:save_layer(layer, p)
  if type(layer) ~= "table" or not layer.id then return nil, "invalid_handle" end
  return sys.layer_save(layer.id, tostring(p))
end
function ctx:launch(target) sys.launch(tostring(target)); return true end
function ctx.net:websocket() return nil, "not_supported" end

local loaded = {}
function require(name)
  if loaded[name] ~= nil then return loaded[name] end
  local base = name:gsub("%.", "/")
  local path = base .. ".lua"
  local src = sys.source(path)
  if not src then path = base .. "/init.lua"; src = sys.source(path) end
  if not src then error("Module '" .. name .. "' not found", 2) end
  local chunk, err = load(src, "@" .. path, "t")
  if not chunk then error(err, 2) end
  local r = chunk(name)
  if r == nil then r = true end
  loaded[name] = r
  return r
end

local function run_timers(now)
  local due = {}
  for id, t in pairs(timers) do
    if now - t.due >= 0 then due[#due + 1] = { id = id, t = t } end
  end
  table.sort(due, function(a, b) return a.t.due < b.t.due or (a.t.due == b.t.due and a.id < b.id) end)
  for _, e in ipairs(due) do
    if timers[e.id] == e.t then
      timers[e.id] = nil
      e.t.fn(ctx)
    end
  end
  if tick_ms > 0 and now - tick_last >= tick_ms then
    local dt = now - tick_last
    tick_last = now
    if on_tick then on_tick(ctx, dt) end
  end
end

local function next_deadline()
  local n
  for _, t in pairs(timers) do if not n or t.due < n then n = t.due end end
  if tick_ms > 0 then
    local d = tick_last + tick_ms
    if not n or d < n then n = d end
  end
  return n or -1
end

local function draw_toast()
  if not toast_text then return end
  local w, h = sys.screen()
  local f = fonts.medium
  local tw = min(w - 40, sys.measure(f.idx, toast_text) + 40)
  local th = f.height + 24
  local x, y = (w - tw) // 2, h - th - 24
  sys.rrect(x, y, tw, th, 12, 1, true, 0)
  sys.text(f.idx, x + 20, y + 12, cut(f, toast_text, tw - 40, ""), 0)
end

--@EINGABE@

ctx.wifi = {
  scan = function() return sys.wifi_scan() end,
  results = function() return sys.wifi_results() end,
  status = function() return sys.wifi_status() end,
  saved = function() return sys.wifi_saved() end,
  save = function(_, ssid, pw) return sys.wifi_save(tostring(ssid), pw and tostring(pw) or "") end,
  forget = function(_, ssid) return sys.wifi_forget(tostring(ssid)) end,
  enable = function(_, on) return sys.wifi_enable(on and true or false) end,
}

local ha_poll_timer = nil
ctx.ha = {
  config = function() return sys.ha_config() end,
  set = function(_, k, v) return sys.ha_set(tostring(k), tostring(v or "")) end,
  call = function(_, service, data)
    local body = type(data) == "string" and data or json.encode(data or {})
    return sys.ha_call(tostring(service), body)
  end,
  template = function(_, tpl, fn)
    local ok, err = sys.ha_query(tostring(tpl))
    if not ok then return nil, err end
    if ha_poll_timer then ctx:cancel(ha_poll_timer); ha_poll_timer = nil end
    local function poll()
      local done, rok, status, body, rerr = sys.ha_result()
      if done then
        ha_poll_timer = nil
        if fn then fn(ctx, { ok = rok, status = status, body = body, err = rerr }) end
      else
        ha_poll_timer = ctx:after(150, poll)
      end
    end
    ha_poll_timer = ctx:after(150, poll)
    return true
  end,
}

local handlers = {}
function handlers.start(entry, id, version, state)
  app_id = id
  ctx.app = { id = id, version = version }
  ctx.launch_arg = sys.launch_arg()
  ctx.i18n.locale = load_locale()
  local st = state and json.decode(state)
  ctx.state = type(st) == "table" and st or {}
  local src = sys.source(entry)
  if not src then error("Entry file " .. entry .. " missing") end
  local chunk, err = load(src, "@" .. entry, "t")
  if not chunk then error(err) end
  chunk()
  if on_load then on_load(ctx) end
  dirty = true
end
function handlers.draw()
  g:clear(0)
  if Eingabe.active() then Eingabe.draw()
  elseif on_draw then on_draw(ctx, g) end
  draw_toast()
end
function handlers.input(ev)
  if Eingabe.active() then return Eingabe.input(ev) end
  if on_input then return on_input(ctx, ev) and true or false end
  return false
end
function handlers.pump(now) run_timers(now) end
function handlers.leave()
  if on_leave then on_leave(ctx) end
  ctx:save_state()
end
function handlers.pause() if on_pause then on_pause(ctx) end end
function handlers.resume()
  ctx.i18n.locale = load_locale()
  if on_resume then on_resume(ctx) end
  dirty = true
end
function handlers.net(status, body, err)
  local cb = net_cb
  net_cb = nil
  if cb then
    cb(ctx, { ok = err == nil and status >= 200 and status < 300, status = status, body = body, err = err })
  end
end

function __call(name, ...)
  update_screen()
  local r = handlers[name](...)
  local d, f, q = dirty, dirty_full, quit
  dirty, dirty_full, quit = false, false, false
  return r and true or false, d, f, next_deadline(), q
end
