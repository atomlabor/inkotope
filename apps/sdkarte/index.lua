-- SD-Karte: Dateibrowser, EPUB- und Textleser, Apps von der Karte starten und installieren.
-- Ausgabe für die reTerminal Sticky · atomlabor.de

local C
local function T(en, de) return (C and C.i18n and C.i18n.locale == "de") and de or en end
local W, H = 800, 480
local view = "browse"     -- browse | read | toc | nocard
local overlay = nil       -- { title, text, buttons = { {label, fn, primary} } } oder Lesemenü
local zones = {}
local keymode, focus = false, 1

-- Browser
local cwd = "/"
local entries = {}
local bpage = 1
local list_err = nil
local select_mode = false   -- Mehrfachauswahl
local selected = {}         -- pfad -> true
local pick = nil            -- Zielordner wählen: { mode = "move"|"copy", items = {...}, cwd }
local pick_dirs = {}

-- Bücherregal
local COVER_W, COVER_H = 88, 128
local shelf_books = nil   -- { {path, size, title, author, pct} }
local shelf_page = 1
local covers = {}         -- pfad -> Ebene | false (kein Cover)
local cover_busy = false
local return_view = "browse"

-- Bildbetrachter
local pic = nil           -- { layer, path, name, w, h, ow, oh }
local pic_info = false
local pic_list, pic_idx = {}, 1
local pic_pending = nil
local pic_err = nil

-- Leser
local book = nil          -- { path, kind, title, author, chapters, toc, zip }
local chap = nil          -- { idx, paras, pages }
local cur_page = 1
local turns = 0
local toc_page = 1

local laid_w, laid_h = 0, 0
local watch
local last_overlay = nil
local page_img = nil      -- { key, layer, err } – Bild der aktuellen Buchseite
local saved_focus = 1
local SIZES = { 20, 23, 26, 30 }
local IMAGE = { jpg = true, jpeg = true, png = true, bmp = true }
local SUPPORTED_TEXT = { txt = true, md = true, text = true, log = true, csv = true, lua = true, json = true, ini = true, yaml = true, yml = true }

-- ------------------------------------------------------------------ Hilfen

local function F(px, bold) return C.fonts:size(px, { bold = bold }) end
local function LF(px, bold) return C.fonts:size(px, { bold = bold, family = "lexend" }) end

local function zone(x, y, w, h, fn, id)
  zones[#zones + 1] = { x = x, y = y, w = w, h = h, fn = fn, id = id }
end

local function hit(x, y)
  for i = #zones, 1, -1 do
    local z = zones[i]
    if x >= z.x and x < z.x + z.w and y >= z.y and y < z.y + z.h then return z end
  end
end

local function join(dir, name)
  if dir == "/" then return "/" .. name end
  return dir .. "/" .. name
end

local function parent(p)
  local q = p:match("^(.*)/[^/]*$")
  if q == nil or q == "" then return "/" end
  return q
end

local function basename(p) return p:match("([^/]+)$") or p end

local function ext(name) return (name:match("%.([%w]+)$") or ""):lower() end

local function human(n)
  n = tonumber(n) or 0
  if n < 1024 then return n .. " B" end
  if n < 1024 * 1024 then return string.format("%.0f kB", n / 1024) end
  if n < 1024 * 1024 * 1024 then return (string.format("%.1f MB", n / 1048576):gsub("%.", ",")) end
  return (string.format("%.1f GB", n / 1073741824):gsub("%.", ","))
end

local function lower(s)
  return (s:lower():gsub("Ä", "ä"):gsub("Ö", "ö"):gsub("Ü", "ü"))
end

local function toast(msg) C.dialog:toast(msg, 2500) end

local function load_pos(path)
  local s = C.storage:read("pos:" .. path)
  if not s then return nil end
  local ok, t = pcall(C.json.decode, s)
  if ok and type(t) == "table" then return t end
end

local function save_pos(path, t)
  C.storage:write("pos:" .. path, C.json.encode(t))
end

-- ------------------------------------------------------------------ Text aus HTML

local SOFT = "\194\173"  -- weiches Trennzeichen (&shy;): bleibt als mögliche Trennstelle im Text
local function attr(tag, name)
  return tag:match("[%s:]" .. name .. '%s*=%s*"([^"]*)"') or tag:match("[%s:]" .. name .. "%s*=%s*'([^']*)'")
end

local ENT = {
  amp = "&", lt = "<", gt = ">", quot = '"', apos = "'", nbsp = " ", shy = SOFT, zwnj = "", zwj = "",
  mdash = "—", ndash = "–", hellip = "…", laquo = "«", raquo = "»", lsaquo = "‹", rsaquo = "›",
  bdquo = "„", ldquo = "“", rdquo = "”", lsquo = "‘", rsquo = "’", sbquo = "‚", prime = "′",
  euro = "€", pound = "£", copy = "©", reg = "®", trade = "™", deg = "°", middot = "·", bull = "•",
  times = "×", divide = "÷", sect = "§", para = "¶", dagger = "†", frac12 = "½", frac14 = "¼", frac34 = "¾",
  auml = "ä", ouml = "ö", uuml = "ü", Auml = "Ä", Ouml = "Ö", Uuml = "Ü", szlig = "ß",
  aacute = "á", agrave = "à", acirc = "â", eacute = "é", egrave = "è", ecirc = "ê", euml = "ë",
  iacute = "í", igrave = "ì", icirc = "î", iuml = "ï", oacute = "ó", ograve = "ò", ocirc = "ô",
  uacute = "ú", ugrave = "ù", ucirc = "û", ccedil = "ç", ntilde = "ñ", aring = "å", oslash = "ø",
  aelig = "æ", oelig = "œ", Eacute = "É", Ccedil = "Ç", iexcl = "¡", iquest = "¿", ordf = "ª", ordm = "º",
}

local function entities(s)
  return (s:gsub("&(#?[%w]+);", function(e)
    if e:sub(1, 1) == "#" then
      local n = e:sub(2, 2):lower() == "x" and tonumber(e:sub(3), 16) or tonumber(e:sub(2))
      if not n then return "" end
      if n == 160 then return " " end
      if n == 173 then return SOFT end
      if n == 8203 or n == 8204 or n == 8205 or n == 65279 then return "" end
      if n < 32 or n > 0x10FFFF then return "" end
      return utf8.char(n)
    end
    return ENT[e] or ENT[e:lower()] or ("&" .. e .. ";")
  end))
end

local BLOCK = {
  p = true, div = true, br = true, li = true, tr = true, blockquote = true, section = true, article = true,
  dt = true, dd = true, pre = true, hr = true, table = true, ul = true, ol = true, figure = true,
  figcaption = true, aside = true, header = true, footer = true, h1 = true, h2 = true, h3 = true,
  h4 = true, h5 = true, h6 = true, body = true, center = true, td = true, nav = true,
}
local SKIP = { head = true, style = true, script = true, title = true, svg = true }
local BOLD = { b = true, strong = true, th = true }
local ITAL = { i = true, em = true, cite = true, dfn = true, var = true }

-- HTML -> Absätze { runs = { {t, s} }, h = Stufe, q = Einzug, li = Aufzählung, c = zentriert,
--                    notes = { {href, label} }, img = Quelle }; ids: id -> Absatznummer
-- s: 1 fett, 2 kursiv, 4 hochgestellt
local function html_paras(s)
  local paras, ids = {}, {}
  local runs = {}
  local heading, quote, center = 0, 0, false
  local skip = 0
  local nb, ni, nsup = 0, 0, 0
  local lists = {}          -- { {ol = bool, n = Zähler} }
  local bullet = nil
  local pend_ids = {}
  local link = nil          -- offener Link { href, start = #runs+1, text = "" }
  local notes = {}
  local function style() return (nb > 0 and 1 or 0) + (ni > 0 and 2 or 0) + ((nsup > 0 or (link and link.noteref)) and 4 or 0) end
  local function flush()
    -- Text der Runs zusammenführen: Leerraum über Run-Grenzen hinweg zusammenfassen
    local out, last_space = {}, true
    for _, r in ipairs(runs) do
      local t = entities(r[1]):gsub("[ \t\r\n]+", " ")
      if last_space then t = t:gsub("^ ", "") end
      if t ~= "" then
        out[#out + 1] = { t = t, s = r[2] }
        last_space = t:sub(-1) == " "
      end
    end
    if #out > 0 then out[#out].t = out[#out].t:gsub(" $", "") end
    if #out > 0 and out[#out].t == "" then out[#out] = nil end
    if #out > 0 then
      local p = { runs = out, h = heading > 0 and heading or nil, q = quote > 0 and quote or nil, c = center or nil }
      if bullet then p.li = bullet; bullet = nil end
      if #notes > 0 then p.notes = notes end
      paras[#paras + 1] = p
      for _, id in ipairs(pend_ids) do ids[id] = #paras end
      pend_ids = {}
    end
    runs, notes = {}, {}
  end
  local pos, n = 1, #s
  local steps = 0
  while pos <= n do
    local a = s:find("<", pos, true)
    if not a then
      if skip == 0 then runs[#runs + 1] = { s:sub(pos), style() } end
      break
    end
    if a > pos and skip == 0 then
      local txt = s:sub(pos, a - 1)
      runs[#runs + 1] = { txt, style() }
      if link then link.text = link.text .. txt end
    end
    local b
    if s:sub(a, a + 3) == "<!--" then
      b = s:find("-->", a + 4, true)
      b = b and b + 2 or n
    else
      b = s:find(">", a + 1, true) or n
      local tag = s:sub(a + 1, b - 1)
      local close, name = tag:match("^%s*(/?)%s*([%w:]+)")
      if name then
        name = name:lower():gsub("^.*:", "")
        local selfclose = tag:sub(-1) == "/"
        local opening = close ~= "/"
        if opening and skip == 0 then
          local id = attr(tag, "id") or (name == "a" and attr(tag, "name"))
          if id then pend_ids[#pend_ids + 1] = id end
        end
        if (name == "img" or name == "image") and opening then
          local src = tag:match('[%s:]src%s*=%s*"([^"]+)"') or tag:match("[%s:]src%s*=%s*'([^']+)'")
                   or tag:match('[%s:]href%s*=%s*"([^"]+)"') or tag:match("[%s:]href%s*=%s*'([^']+)'")
          if src and not src:match("^data:") then
            local keep_skip = skip
            skip = 0
            flush()
            skip = keep_skip
            paras[#paras + 1] = { img = src }
            for _, id in ipairs(pend_ids) do ids[id] = #paras end
            pend_ids = {}
          end
        end
        if SKIP[name] then
          if not opening then skip = math.max(0, skip - 1)
          elseif not selfclose then skip = skip + 1 end
        elseif skip == 0 then
          if BOLD[name] then nb = math.max(0, nb + (opening and 1 or -1))
          elseif ITAL[name] then ni = math.max(0, ni + (opening and 1 or -1))
          elseif name == "sup" then nsup = math.max(0, nsup + (opening and 1 or -1))
          elseif name == "a" then
            if opening and not selfclose then
              local href = attr(tag, "href")
              local typ = attr(tag, "epub:type") or attr(tag, "type") or ""
              if href and href:find("#", 1, true) then link = { href = href, text = "", noteref = typ:find("noteref") ~= nil } end
            elseif not opening and link then
              local t = link.text:gsub("%s+", "")
              -- kurzer Linktext (Zahl, Stern, hochgestellt) = Fußnotenverweis
              if link.noteref or (#t > 0 and #t <= 6 and (nsup > 0 or t:match("^%[?%d+%]?$") or t:match("^%*+$"))) then
                notes[#notes + 1] = { href = link.href, label = t }
              end
              link = nil
            end
          end
          if BLOCK[name] or name == "br" then
            flush()
            if name == "blockquote" then quote = math.max(0, quote + (opening and 1 or -1)) end
            if name == "center" then center = opening end
            if name == "ul" or name == "ol" then
              if opening then lists[#lists + 1] = { ol = name == "ol", n = 0 }
              else lists[#lists] = nil end
            end
            if name == "li" and opening then
              local l = lists[#lists]
              if l and l.ol then l.n = l.n + 1; bullet = l.n .. "." else bullet = "•" end
            end
            local hl = name:match("^h([1-6])$")
            if hl then heading = opening and tonumber(hl) or 0 end
            if name == "hr" then paras[#paras + 1] = { hr = true } end
          end
        end
      end
    end
    pos = b + 1
    steps = steps + 1
    if steps % 4000 == 0 then C.budget:extend(4000) end
  end
  flush()
  return paras, ids
end

-- Klartext: Absätze an Leerzeilen, sonst jede Zeile ein Absatz
local function latin1_to_utf8(s)
  return (s:gsub("[\128-\255]", function(c) return utf8.char(c:byte()) end))
end

local function text_paras(s, markdown)
  if not utf8.len(s) then s = latin1_to_utf8(s) end
  s = s:gsub("\r\n?", "\n"):gsub("^\239\187\191", "")
  local paras = {}
  local _, lines = s:gsub("\n", "")
  local _, blanks = s:gsub("\n[ \t]*\n", "")
  local blocks = blanks > lines / 12
  local function add(t)
    t = t:gsub("%s+", " "):gsub("^ ", ""):gsub(" $", "")
    if t == "" then return end
    local h, li
    local runs = {}
    if markdown then
      local hh, rest = t:match("^(#+)%s*(.*)$")
      if hh then t, h = rest, math.min(4, #hh) end
      local b, rest2 = t:match("^([%-%*])%s+(.*)$")
      if b and not h then t, li = rest2, "•" end
      -- **fett**, *kursiv*, _kursiv_
      local p = 1
      while p <= #t do
        local a1, e1, inner = t:find("%*%*(.-)%*%*", p)
        local a2, e2, inner2 = t:find("[%*_]([^%*_]+)[%*_]", p)
        if a1 and (not a2 or a1 <= a2) then
          if a1 > p then runs[#runs + 1] = { t = t:sub(p, a1 - 1), s = 0 } end
          runs[#runs + 1] = { t = inner, s = 1 }
          p = e1 + 1
        elseif a2 then
          if a2 > p then runs[#runs + 1] = { t = t:sub(p, a2 - 1), s = 0 } end
          runs[#runs + 1] = { t = inner2, s = 2 }
          p = e2 + 1
        else
          runs[#runs + 1] = { t = t:sub(p), s = 0 }
          break
        end
      end
    else
      runs[1] = { t = t, s = 0 }
    end
    paras[#paras + 1] = { runs = runs, h = h, li = li }
  end
  if blocks then
    for block in (s .. "\n\n"):gmatch("(.-)\n[ \t]*\n") do add(block) end
  else
    for line in (s .. "\n"):gmatch("(.-)\n") do add(line) end
  end
  return paras, {}
end

-- ------------------------------------------------------------------ EPUB

local function urldecode(s)
  return (s:gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end))
end

local function resolve(base, href)
  href = urldecode(href:gsub("#.*$", ""))
  local parts = {}
  local full = (href:sub(1, 1) == "/") and href:sub(2) or (base ~= "" and (base .. "/" .. href) or href)
  for seg in full:gmatch("[^/]+") do
    if seg == ".." then parts[#parts] = nil elseif seg ~= "." then parts[#parts + 1] = seg end
  end
  return table.concat(parts, "/")
end

local function dirof(p) return p:match("^(.*)/[^/]*$") or "" end

local function strip_tags(s) return entities((s:gsub("<[^>]*>", ""))):gsub("%s+", " "):gsub("^ ", ""):gsub(" $", "") end

local function open_epub(path)
  local z, err = C.sd:zip(path)
  if not z then return nil, err end
  local cont = z:read("META-INF/container.xml")
  if not cont then return nil, T("not an EPUB (container.xml missing)", "kein EPUB (container.xml fehlt)") end
  local opf_path = cont:match('full%-path%s*=%s*"([^"]+)"') or cont:match("full%-path%s*=%s*'([^']+)'")
  if not opf_path then return nil, T("EPUB without content file", "EPUB ohne Inhaltsdatei") end
  local opf = z:read(opf_path)
  if not opf then return nil, T("OPF missing: ", "OPF fehlt: ") .. opf_path end
  local base = dirof(opf_path)
  local bk = { path = path, kind = "epub", zip = z, chapters = {}, toc = {} }
  bk.title = strip_tags(opf:match("<dc:title[^>]*>(.-)</dc:title>") or "")
  bk.author = strip_tags(opf:match("<dc:creator[^>]*>(.-)</dc:creator>") or "")
  if bk.title == "" then bk.title = basename(path):gsub("%.[^.]*$", "") end
  local items = {}
  local nav_href, ncx_id
  for tag in opf:gmatch("<[%w:]*item%s[^>]*>") do
    local id, href = attr(tag, "id"), attr(tag, "href")
    if id and href then
      items[id] = { href = resolve(base, href), mt = attr(tag, "media%-type") or "" }
      local props = attr(tag, "properties") or ""
      if props:find("nav") then nav_href = items[id].href end
      if props:find("cover%-image") then bk.cover = items[id].href end
      if items[id].mt == "application/x-dtbncx+xml" then ncx_id = ncx_id or id end
    end
  end
  if not bk.cover then
    local cid = opf:match('<meta[^>]-name%s*=%s*"cover"[^>]-content%s*=%s*"([^"]+)"')
             or opf:match('<meta[^>]-content%s*=%s*"([^"]+)"[^>]-name%s*=%s*"cover"')
    if cid and items[cid] and items[cid].mt:find("^image/") then bk.cover = items[cid].href end
  end
  if not bk.cover then
    for id, it in pairs(items) do
      if it.mt:find("^image/") and (id:lower():find("cover") or it.href:lower():find("cover")) then bk.cover = it.href; break end
    end
  end
  local spine = opf:match("<[%w:]*spine[^>]*>") or ""
  ncx_id = attr(spine, "toc") or ncx_id
  local index_of = {}
  for tag in opf:gmatch("<[%w:]*itemref[^>]*>") do
    local it = items[attr(tag, "idref") or ""]
    if it and (attr(tag, "linear") or "yes") ~= "no" then
      bk.chapters[#bk.chapters + 1] = { href = it.href }
      index_of[it.href] = #bk.chapters
    end
  end
  if #bk.chapters == 0 then return nil, T("EPUB without chapters", "EPUB ohne Kapitel") end
  -- Kapitelgrößen (entpackt) für den Fortschritt nach Textmenge
  bk.total = 0
  for _, ch in ipairs(bk.chapters) do
    local e = z:find(ch.href)
    ch.size = e and e.size or 1000
    ch.before = bk.total
    bk.total = bk.total + ch.size
  end
  -- Inhaltsverzeichnis: EPUB 3 (nav) oder EPUB 2 (NCX)
  local function add_toc(label, href, from)
    local target = resolve(dirof(from), href)
    local idx = index_of[target]
    label = strip_tags(label)
    if idx and label ~= "" then
      bk.toc[#bk.toc + 1] = { title = label, idx = idx }
      if not bk.chapters[idx].title then bk.chapters[idx].title = label end
    end
  end
  if nav_href then
    local nav = z:read(nav_href)
    if nav then
      local sect = nav:match("<nav[^>]-toc.->(.-)</nav>") or nav
      for a, label in sect:gmatch("<a(%s[^>]*)>(.-)</a>") do
        local href = attr(a, "href")
        if href then add_toc(label, href, nav_href) end
      end
    end
  end
  if #bk.toc == 0 and ncx_id and items[ncx_id] then
    local ncx = z:read(items[ncx_id].href)
    if ncx then
      for label, rest in ncx:gmatch("<navLabel>%s*<text>(.-)</text>%s*</navLabel>%s*(<content[^>]*>)") do
        local src = attr(rest, "src")
        if src then add_toc(label, src, items[ncx_id].href) end
      end
    end
  end
  return bk
end

local TXT_SEG = 48 * 1024

local function open_text(path, size)
  local bk = { path = path, kind = "text", chapters = {}, toc = {}, md = ext(path) == "md" }
  bk.title = basename(path)
  bk.author = human(size)
  local n = math.max(1, math.ceil((size or 0) / TXT_SEG))
  for i = 1, n do bk.chapters[i] = { seg = i - 1, size = TXT_SEG, before = (i - 1) * TXT_SEG } end
  bk.total = n * TXT_SEG
  return bk
end

local function msg_para(t) return { { runs = { { t = t, s = 0 } } } }, {} end

local function chapter_paras(bk, idx)
  local ch = bk.chapters[idx]
  if bk.kind == "epub" then
    local html, err = bk.zip:read(ch.href)
    if not html then return msg_para(T("Chapter not readable: ", "Kapitel nicht lesbar: ") .. tostring(err)) end
    C.budget:extend(6000)
    local paras, ids = html_paras(html)
    local base = dirof(ch.href)
    for _, p in ipairs(paras) do
      if p.img then p.img = resolve(base, p.img) end
    end
    return paras, ids
  end
  local start = ch.seg * TXT_SEG
  local data, err = C.sd:read(bk.path, start, TXT_SEG + 8192)
  if not data then return msg_para(T("File not readable: ", "Datei nicht lesbar: ") .. tostring(err)) end
  local a = 1
  if ch.seg > 0 then a = (data:find("\n", 1, true) or 0) + 1 end
  local b = #data
  if #data > TXT_SEG then b = data:find("\n", TXT_SEG + 1, true) or #data end
  return text_paras(data:sub(a, b), bk.md)
end

-- ------------------------------------------------------------------ Seiten setzen

local LH = { 1.22, 1.38, 1.6 }                 -- Zeilenabstand eng / normal / weit
local MARGIN = { { 28, 18 }, { 48, 28 }, { 80, 44 } }  -- Rand quer / hochkant: schmal, normal, breit
local FAMILIES = { "lexend", "literata" }
local FAMILY_NAME = { lexend = "Lexend", literata = "Literata" }

local function rs(k, d) local v = C.state[k]; if v == nil then return d end return v end

local function geometry()
  local m = MARGIN[rs("mg", 2)] or MARGIN[2]
  local mx = W > H and m[1] or m[2]
  return mx, 52, W - 2 * mx, H - 52 - 44
end

-- Schriften für Stil s (1 fett, 2 kursiv, 4 hoch) und Überschriftenstufe h
local fcache = {}
local font_for_raw
local function font_for(s, h)
  local k = rs("ff", "lexend") .. (rs("fs", 2)) .. ":" .. (s or 0) .. ":" .. tostring(h)
  local f = fcache[k]
  if not f then f = font_for_raw(s, h); fcache[k] = f end
  return f
end
function font_for_raw(s, h)
  local fam = rs("ff", "lexend")
  local size = SIZES[rs("fs", 2)] or 23
  if h then
    size = size + (h <= 2 and 8 or (h <= 4 and 4 or 0))
    return C.fonts:size(size, { bold = true, family = fam })
  end
  if s & 4 ~= 0 then return C.fonts:size(math.max(13, size - 8)) end   -- Fußnotenzeichen klein
  if s & 2 ~= 0 then return C.fonts:size(size, { family = fam .. "_i" }) end
  return C.fonts:size(size, { bold = s & 1 ~= 0, family = fam })
end
local function fonts_for() return font_for(0), font_for(0, 1) end

local wcache = {}
local function mw(f, w)
  local c = wcache[f.idx]
  if not c then c = {}; wcache[f.idx] = c end
  local v = c[w]
  if not v then v = f:measure(w); c[w] = v end
  return v
end

-- ---------- Silbentrennung (einfach, Deutsch/Englisch): Trennstellen in einem Wort
local VOW = { a = 1, e = 1, i = 1, o = 1, u = 1, y = 1, ["ä"] = 1, ["ö"] = 1, ["ü"] = 1, A = 1, E = 1, I = 1, O = 1, U = 1, ["Ä"] = 1, ["Ö"] = 1, ["Ü"] = 1 }
local KEEP = { ch = 1, ck = 1, ph = 1, th = 1, qu = 1, sch = 1, st = 0 }
local DIPH = { ei = 1, ie = 1, au = 1, eu = 1, ["äu"] = 1, ai = 1, ey = 1, oi = 1, ee = 1, oo = 1, aa = 1 }
local function chars(w)
  local t = {}
  for _, c in utf8.codes(w) do t[#t + 1] = utf8.char(c) end
  return t
end
-- liefert Liste von Zeichenpositionen k: Trennung zwischen Zeichen k und k+1
local function hyph_points(w)
  local c = chars(w)
  local n = #c
  local pts = {}
  if n < 6 then return pts end
  local function isv(i) return c[i] and VOW[c[i]] ~= nil end
  local function isl(i) return c[i] and (c[i]:match("^%a$") or VOW[c[i]] or c[i] == "ß") end
  for i = 1, n do if not isl(i) then return pts end end
  local i = 1
  while i < n do
    if isv(i) and not isv(i + 1) then
      -- Konsonantenfolge nach dem Vokal bis zum nächsten Vokal
      local j = i + 1
      while j <= n and not isv(j) do j = j + 1 end
      if j <= n then
        local cons = j - i - 1          -- Anzahl Konsonanten zwischen den Vokalen
        local k = j - 2                 -- VC-CV: letzter Konsonant zur nächsten Silbe (bei einem: V-CV)
        if cons >= 3 and (c[j - 3] .. c[j - 2] .. c[j - 1]):lower() == "sch" then k = j - 4
        elseif cons >= 2 and KEEP[(c[j - 2] .. c[j - 1]):lower()] == 1 then k = j - 3 end
        if k < i then k = i end
        if k and k >= 3 and n - k >= 3 then pts[#pts + 1] = k end
        i = j
      else break end
    elseif isv(i) and isv(i + 1) and not DIPH[(c[i] .. c[i + 1]):lower()] and i >= 3 and n - i >= 3 then
      pts[#pts + 1] = i                                -- Vokal-Vokal ohne Doppellaut (z. B. „be-arbeiten“)
      i = i + 1
    else
      i = i + 1
    end
  end
  return pts
end

-- ---------- Absatz in Wörter (aus Stücken mit Stil) zerlegen
-- Wort: { parts = { {t, s} }, start = Byte im Absatz, soft = { Zeichenpositionen } }
local function words_of(p)
  local words, cur = {}, nil
  local off = 1
  for _, r in ipairs(p.runs) do
    local t = r.t
    local i = 1
    while i <= #t do
      local a, b = t:find("[ ]+", i)
      local piece = a and t:sub(i, a - 1) or t:sub(i)
      if piece ~= "" then
        if not cur then cur = { parts = {}, start = off + i - 1 }; words[#words + 1] = cur end
        cur.parts[#cur.parts + 1] = { piece, r.s }
      end
      if a then cur = nil; i = b + 1 else break end
    end
    off = off + #t
  end
  return words
end

local function word_text(w)
  local t = {}
  for _, pt in ipairs(w.parts) do t[#t + 1] = pt[1] end
  return table.concat(t)
end

-- Breite eines Wortes (weiche Trennzeichen zählen nicht)
local function part_w(pt, h) return mw(font_for(pt[2], h), (pt[1]:gsub(SOFT, ""))) end
local function word_w(w, h)
  local s = 0
  for _, pt in ipairs(w.parts) do s = s + part_w(pt, h) end
  return s
end

-- Wort an Zeichenposition k teilen -> linkes Wort (mit „-“), rechtes Wort
local function split_word(w, k, mark)
  local left, right = { parts = {}, start = w.start }, { parts = {}, start = w.start }
  local seen = 0
  for _, pt in ipairs(w.parts) do
    local cs = chars(pt[1])
    if seen + #cs <= k then left.parts[#left.parts + 1] = pt
    elseif seen >= k then right.parts[#right.parts + 1] = pt
    else
      local cut = k - seen
      left.parts[#left.parts + 1] = { table.concat(cs, "", 1, cut), pt[2] }
      right.parts[#right.parts + 1] = { table.concat(cs, "", cut + 1), pt[2] }
    end
    seen = seen + #cs
  end
  if mark then
    local lp = left.parts[#left.parts]
    left.parts[#left.parts] = { lp[1]:gsub(SOFT .. "$", "") .. "-", lp[2] }
  end
  right.start = w.start + #word_text(left) - (mark and 1 or 0)
  return left, right
end

-- mögliche Trennstellen (Zeichenpositionen, aufsteigend) und ob ein „-“ angehängt wird
local function breaks_of(w)
  local t = word_text(w)
  local c = chars(t)
  local pts = {}
  local has_soft = false
  for i, ch in ipairs(c) do
    if ch == SOFT then pts[#pts + 1] = { i, true }; has_soft = true
    elseif ch == "-" and i >= 3 and #c - i >= 2 then pts[#pts + 1] = { i, false } end
  end
  if not has_soft and rs("hy", true) then
    local plain = t:gsub("[%p]+$", ""):gsub("^[%p]+", "")
    local lead = #chars(t:match("^[%p]*"))
    if not plain:find("-", 1, true) then
      for _, k in ipairs(hyph_points(plain)) do pts[#pts + 1] = { k + lead, true } end
    end
  end
  table.sort(pts, function(a, b) return a[1] < b[1] end)
  return pts
end

-- Absatz -> Zeilen { words = {...}, w = Breite der Wörter, last = letzte Zeile, start }
local function break_para(p, width, indent)
  local lines = {}
  local h = p.h
  local sp = mw(font_for(0, h), " ")
  local ws = words_of(p)
  local line, lw = {}, 0
  local avail = width - indent
  local i = 1
  while i <= #ws do
    local w = ws[i]
    local ww = word_w(w, h)
    local need = (#line > 0 and sp or 0) + ww
    if lw + need <= avail then
      line[#line + 1] = w
      lw = lw + need
      i = i + 1
    else
      -- passt nicht: trennen, wenn die Zeile sonst sehr locker würde
      local rest = avail - lw - (#line > 0 and sp or 0)
      local done = false
      if rest > avail * 0.12 or #line == 0 then
        local pts = breaks_of(w)
        for bi = #pts, 1, -1 do
          local left, right = split_word(w, pts[bi][1], pts[bi][2])
          local lww = word_w(left, h)
          if lww <= rest then
            line[#line + 1] = left
            lines[#lines + 1] = { words = line, w = lw + (#line > 1 and sp or 0) + lww, start = line[1].start }
            line, lw = {}, 0
            ws[i] = right
            avail = width
            done = true
            break
          end
        end
      end
      if not done then
        if #line == 0 then
          -- überlanges Wort ohne Trennstelle: Zeichen für Zeichen
          local c = chars(word_text(w))
          local k = 1
          while k < #c and word_w(split_word(w, k + 1, false), h) <= avail do k = k + 1 end
          local left, right = split_word(w, k, false)
          lines[#lines + 1] = { words = { left }, w = word_w(left, h), start = w.start }
          ws[i] = right
        else
          lines[#lines + 1] = { words = line, w = lw, start = line[1].start }
          line, lw = {}, 0
        end
        avail = width
      end
    end
  end
  if #line > 0 then lines[#lines + 1] = { words = line, w = lw, start = line[1].start } end
  if #lines > 0 then lines[#lines].last = true end
  return lines, sp
end

-- Zeile in Zeichenstücke umsetzen: { {text, font, x, dy} }, mit Blocksatz
local function place_line(ln, x0, width, sp, h, justify, center)
  local segs = {}
  local gaps = #ln.words - 1
  local extra = 0
  if justify and not ln.last and gaps > 0 then
    extra = (width - ln.w) / gaps
    if extra > sp * 2.5 then extra = 0 end        -- sehr lockere Zeile lieber linksbündig
  end
  local x = x0
  if center then x = x0 + math.max(0, (width - ln.w) // 2) end
  local function emit(t, s)
    local f = font_for(s, h)
    t = t:gsub(SOFT, "")
    if t == "" then return 0 end
    local last = segs[#segs]
    -- gleiche Schrift ohne Blocksatz: zusammenfassen (weniger Zeichenbefehle)
    local sup = s & 4 ~= 0
    if extra == 0 and not sup and last and last[2] == f and last[5] then
      last[1] = last[1] .. t
      return mw(f, t)
    end
    -- nach zusammengefasstem Text die echte Breite messen (Leerzeichen messen sich anders)
    if last and last[5] then x = last[3] + mw(last[2], last[1]) end
    segs[#segs + 1] = { t, f, math.floor(x), sup and -math.floor(f.height * 0.25) or 0, extra == 0 and not sup }
    return mw(f, t)
  end
  for wi, w in ipairs(ln.words) do
    if wi > 1 then
      if extra == 0 then x = x + sp; local last = segs[#segs]; if last and last[5] then last[1] = last[1] .. " " end
      else x = x + sp + extra end
    end
    for _, pt in ipairs(w.parts) do x = x + emit(pt[1], pt[2]) end
  end
  return segs
end

local function paginate(paras)
  local x0, top, width, height = geometry()
  local fb = font_for(0)
  local bottom = top + height
  local lhf = LH[rs("lh", 2)] or 1.38
  local justify = rs("js", true)
  laid_w, laid_h = W, H
  local pages = {}
  local cur = { lines = {}, pi = 1, off = 1 }
  local y = top
  local function newpage(pi, off)
    pages[#pages + 1] = cur
    cur = { lines = {}, pi = pi, off = off }
    y = top
  end
  for pi, p in ipairs(paras) do
    if pi % 40 == 0 then C.budget:extend(4000) end
    if p.img then
      if #cur.lines > 0 or cur.img then newpage(pi, 1) end
      cur.img, cur.pi, cur.off = p.img, pi, 1
      newpage(pi + 1, 1)
    elseif p.hr then
      if y > top then y = y + fb.height end
    else
      local f = font_for(0, p.h)
      local lh = math.floor(f.height * (p.h and 1.25 or lhf))
      if p.h and y > top then y = y + math.floor(lh * 0.6) end
      local indent = (p.q and 32 * math.min(2, p.q) or 0) + (p.li and math.floor(fb.height * 1.3) or 0)
      local lines, sp = break_para(p, width, indent)
      for li, ln in ipairs(lines) do
        if y + f.height > bottom and #cur.lines > 0 then newpage(pi, ln.start) end
        if #cur.lines == 0 then cur.pi, cur.off = pi, ln.start end
        local segs = place_line(ln, x0 + indent, width - indent, sp, p.h, justify and not p.h and not p.c, p.c or (p.h ~= nil and p.h <= 2))
        if li == 1 and p.li then
          table.insert(segs, 1, { p.li, fb, x0 + indent - math.floor(fb.height * 1.1), 0 })
        end
        if p.notes and li == 1 then
          cur.notes = cur.notes or {}
          for _, nn in ipairs(p.notes) do cur.notes[#cur.notes + 1] = nn end
        end
        cur.lines[#cur.lines + 1] = { segs = segs, y = y }
        y = y + lh
      end
      y = y + math.floor(p.h and lh * 0.35 or fb.height * (0.25 + (lhf - 1) * 0.8))
    end
    if pi % 120 == 0 then C.budget:extend(4000) end
  end
  if #cur.lines > 0 or cur.img or #pages == 0 then pages[#pages + 1] = cur end
  return pages
end

local function page_for(pages, pi, off)
  local best = 1
  for i, pg in ipairs(pages) do
    if pg.pi < pi or (pg.pi == pi and pg.off <= off) then best = i else break end
  end
  return best
end

-- Fortschritt im ganzen Buch (nach Textmenge der Kapitel), 0..100
local function book_pct(idx, page, pages)
  local ch = book.chapters[idx]
  if not ch or not book.total or book.total <= 0 then return 0 end
  local f = (page - 1) / math.max(1, pages)
  return math.max(0, math.min(100, math.floor((ch.before + ch.size * f) / book.total * 100 + 0.5)))
end

local function remember(force)
  if not book or not chap then return end
  if not force and turns % 4 ~= 0 then return end
  local pg = chap.pages[cur_page]
  local n = #book.chapters
  local pct = book_pct(chap.idx, cur_page, #chap.pages)
  if chap.idx == n and cur_page == #chap.pages then pct = 100 end
  save_pos(book.path, { c = chap.idx, pi = pg and pg.pi or 1, off = pg and pg.off or 1, pct = pct })
  C.shelf:put(book.path, nil, pct)
end

-- Kapitel laden; leere (nur Bilder) überspringen in Richtung dir
local function load_chapter(idx, where, dir)
  dir = dir or 1
  local n = #book.chapters
  for _ = 1, n do
    if idx < 1 or idx > n then return false end
    local paras, ids = chapter_paras(book, idx)
    if #paras > 0 then
      chap = { idx = idx, paras = paras, ids = ids or {}, pages = paginate(paras) }
      if where == "last" then cur_page = #chap.pages
      elseif type(where) == "table" then cur_page = page_for(chap.pages, where.pi or 1, where.off or 1)
      else cur_page = 1 end
      return true
    end
    idx = idx + dir
    if where == "last" or dir < 0 then where = "last" end
  end
  return false
end

local function relayout()
  if not chap then return end
  local pg = chap.pages[cur_page]
  wcache = {}; fcache = {}
  C.budget:extend(8000)
  chap.pages = paginate(chap.paras)
  cur_page = pg and page_for(chap.pages, pg.pi, pg.off) or 1
end

local function turn(d)
  if not chap then return end
  turns = turns + 1
  local full = turns % 12 == 0
  if d > 0 then
    if cur_page < #chap.pages then cur_page = cur_page + 1
    elseif chap.idx < #book.chapters then
      if not load_chapter(chap.idx + 1, 1, 1) then toast(T("End of book", "Ende des Buchs")) end
    else toast(T("End of book", "Ende des Buchs")) end
  else
    if cur_page > 1 then cur_page = cur_page - 1
    elseif chap.idx > 1 then
      if not load_chapter(chap.idx - 1, "last", -1) then toast(T("Start of book", "Anfang des Buchs")) end
    else toast(T("Start of book", "Anfang des Buchs")) end
  end
  remember()
  C:invalidate(full and "full" or nil)
end

-- ------------------------------------------------------------------ Navigation

local function refresh_list()
  entries, list_err = {}, nil
  local list, err = C.sd:list(cwd)
  if not list then
    list_err = err
    if cwd ~= "/" and (err == "nicht gefunden" or err == "not found") then cwd = "/"; return refresh_list() end
    return
  end
  for _, e in ipairs(list) do
    local nm = e.name
    if nm:sub(1, 1) ~= "." and nm ~= "System Volume Information" and nm ~= "$RECYCLE.BIN" then
      e.ext = e.dir and "" or ext(nm)
      e.path = join(cwd, nm)
      if e.dir then
        local idx = C.sd:stat(join(e.path, "index.lua")) or C.sd:stat(join(e.path, "manifest.json"))
        e.app = idx ~= nil and not idx.dir
      end
      entries[#entries + 1] = e
    end
  end
  local sort = C.state.sort or "name"
  table.sort(entries, function(a, b)
    if a.dir ~= b.dir then return a.dir end
    if sort == "date" and (a.mtime or 0) ~= (b.mtime or 0) then return (a.mtime or 0) > (b.mtime or 0) end
    if sort == "size" and not a.dir and a.size ~= b.size then return a.size > b.size end
    return lower(a.name) < lower(b.name)
  end)
  if C.state.cwd ~= cwd then C.state.cwd = cwd; C:save_state() end
end

local function check_card(retry)
  local ok, txt = C.sd:status(retry)
  if ok then
    if view == "nocard" then view = "browse" end
    refresh_list()
  else
    view = "nocard"
    list_err = txt
  end
  return ok
end

local function go(dir)
  cwd = dir
  bpage, focus = 1, 1
  refresh_list()
  C:invalidate()
end

local function open_book(path, size, kind)
  local bk, err
  if kind == "epub" then
    C.budget:extend(8000)
    bk, err = open_epub(path)
  else
    bk = open_text(path, size)
  end
  if not bk then
    overlay = { title = T("Cannot be opened", "Lässt sich nicht öffnen"), text = basename(path) .. "\n" .. tostring(err),
                buttons = { { "OK", function() overlay = nil end, true } } }
    C:invalidate()
    return
  end
  book = bk
  local pos = load_pos(path)
  local ok
  if pos and pos.c and pos.c <= #bk.chapters then ok = load_chapter(pos.c, pos, 1)
  else ok = load_chapter(1, 1, 1) end
  if not ok then
    book, chap = nil, nil
    overlay = { title = T("No readable text", "Kein lesbarer Text"), text = T("", "In ") .. basename(path) .. T(" contains no text that can be shown.", " steht kein Text, den ich anzeigen kann."),
                buttons = { { "OK", function() overlay = nil end, true } } }
    C:invalidate()
    return
  end
  view = "read"
  turns = 0
  C.state.book = path
  C:save_state()
  remember(true)
  local pos = load_pos(path)
  C.shelf:put(path, bk.title, pos and pos.pct or 0, covers[path] or nil)
  C:invalidate("full")
end

local function close_book()
  remember(true)
  if page_img and page_img.layer then page_img.layer:release() end
  page_img = nil
  book, chap = nil, nil
  view = return_view or "browse"
  return_view = "browse"
  C.state.book = nil
  C:save_state()
  overlay = nil
  if view == "shelf" and shelf_books then
    for _, b in ipairs(shelf_books) do local pos = load_pos(b.path); b.pct = pos and pos.pct or 0 end
  else
    view = "browse"
    refresh_list()
  end
  C:invalidate("full")
end

-- rekursiv löschen (mit Grenze)
local function remove_tree(path, depth)
  local st = C.sd:stat(path)
  if not st then return true end
  if st.dir then
    if depth > 8 then return nil, "zu tief verschachtelt" end
    local list = C.sd:list(path) or {}
    for _, e in ipairs(list) do
      local ok, err = remove_tree(join(path, e.name), depth + 1)
      if not ok then return nil, err end
    end
  end
  return C.sd:remove(path)
end

local function ask_delete(e)
  overlay = {
    title = e.dir and T("Delete folder?", "Ordner löschen?") or T("Delete file?", "Datei löschen?"),
    text = e.name .. (e.dir and T("\nThe folder is deleted with everything in it.", "\nDer Ordner wird mit seinem ganzen Inhalt gelöscht.") or "\n" .. human(e.size)),
    buttons = {
      { T("Cancel", "Abbrechen"), function() overlay = nil end },
      { T("Delete", "Löschen"), function()
          overlay = nil
          C.budget:extend(10000)
          local ok, err = remove_tree(e.path, 0)
          if ok then toast(T("Deleted", "Gelöscht")) else toast(T("Not deleted: ", "Nicht gelöscht: ") .. tostring(err)) end
          C.storage:remove("pos:" .. e.path)
          C.shelf:remove(e.path)
          refresh_list()
        end, true },
    },
  }
  C:invalidate()
end

-- ------------------------------------------------------------------ Dateiverwaltung

-- Datum aus Unix-Zeit (Ortszeit über die Uhr der Sticky)
local function tz_offset()
  local n = C.clock:now()
  if not n or not n.epoch then return 0 end
  local loc = n.hour * 3600 + n.min * 60 + n.sec
  local d = loc - n.epoch % 86400
  if d > 43200 then d = d - 86400 elseif d < -43200 then d = d + 86400 end
  return d
end
local function datum(t)
  if not t or t <= 0 then return "unbekannt" end
  t = t + tz_offset()
  local days = t // 86400
  local secs = t % 86400
  -- Tage seit 1970 -> Kalenderdatum (Howard Hinnant)
  local z = days + 719468
  local era = z // 146097
  local doe = z - era * 146097
  local yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
  local y = yoe + era * 400
  local doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
  local mp = (5 * doy + 2) // 153
  local d = doy - (153 * mp + 2) // 5 + 1
  local m = mp < 10 and mp + 3 or mp - 9
  if m <= 2 then y = y + 1 end
  return string.format("%02d.%02d.%04d, %02d:%02d", d, m, y, secs // 3600, secs % 3600 // 60)
end

local function sheet(title, items)
  overlay = { sheet = true, title = title, items = items }
  C:invalidate()
end

local function forget_book(path)
  C.storage:remove("pos:" .. path)
  C.storage:remove("meta:" .. path)
  C.shelf:remove(path)
end

local function new_folder(where, after)
  C.input:text({ title = T("New folder", "Neuer Ordner"), hint = T("Folder name", "Name des Ordners"), max_bytes = 120 }, function(ctx, name)
    if name and name:match("%S") then
      name = name:gsub("[/\\:*?\"<>|]", "_")
      local ok, err = C.sd:mkdir(join(where, name))
      toast(ok and (T("Folder “", "Ordner „") .. name .. T("” created", "“ angelegt")) or (T("Not created: ", "Nicht angelegt: ") .. tostring(err)))
    end
    if after then after() end
    refresh_list()
    ctx:invalidate()
  end)
end

local function rename_entry(e)
  C.input:text({ title = T("Rename", "Umbenennen"), text = e.name, max_bytes = 200, no_caps = true, ok_label = "OK" }, function(ctx, name)
    if name and name ~= "" and name ~= e.name then
      name = name:gsub("[/\\:*?\"<>|]", "_")
      local to = join(parent(e.path), name)
      local ok, err = C.sd:rename(e.path, to)
      if ok then
        local pos = load_pos(e.path)
        if pos then save_pos(to, pos) end
        forget_book(e.path)
        toast(T("Renamed", "Umbenannt"))
      else toast(T("Not renamed: ", "Nicht umbenannt: ") .. tostring(err)) end
      refresh_list()
    end
    ctx:invalidate()
  end)
end

local function show_info(e)
  local typ = e.dir and (e.app and T("App folder", "App-Ordner") or T("Folder", "Ordner")) or (e.ext ~= "" and (e.ext:upper() .. T(" file", "-Datei")) or T("File", "Datei"))
  local t = T("Type: ", "Typ: ") .. typ
  if not e.dir then t = t .. T("\nSize: ", "\nGröße: ") .. human(e.size) .. " (" .. e.size .. T(" bytes)", " Bytes)") end
  t = t .. T("\nModified: ", "\nGeändert: ") .. datum(e.mtime)
  t = t .. T("\nLocation: ", "\nOrt: ") .. parent(e.path)
  local pos = not e.dir and load_pos(e.path)
  if pos and pos.pct then t = t .. T("\nRead: ", "\nGelesen: ") .. pos.pct .. " %" end
  overlay = { title = e.name, text = t, buttons = { { "OK", function() overlay = nil end, true } } }
  C:invalidate()
end

local function delete_many(items)
  overlay = {
    title = #items == 1 and (items[1].dir and T("Delete folder?", "Ordner löschen?") or T("Delete file?", "Datei löschen?")) or (#items .. T(" entries – delete?", " Einträge löschen?")),
    text = #items == 1 and (items[1].name .. (items[1].dir and T("\nThe folder is deleted with everything in it.", "\nDer Ordner wird mit seinem ganzen Inhalt gelöscht.") or "\n" .. human(items[1].size)))
           or T("Folders are deleted with everything in them.", "Ordner werden mit ihrem ganzen Inhalt gelöscht."),
    buttons = {
      { T("Cancel", "Abbrechen"), function() overlay = nil end },
      { T("Delete", "Löschen"), function()
          overlay = nil
          C.budget:extend(20000)
          local bad = 0
          for _, e in ipairs(items) do
            local ok = remove_tree(e.path, 0)
            if ok then forget_book(e.path) else bad = bad + 1 end
          end
          toast(bad == 0 and T("Deleted", "Gelöscht") or (bad .. T(" not deleted", " nicht gelöscht")))
          select_mode, selected = false, {}
          refresh_list()
        end, true },
    },
  }
  C:invalidate()
end

local function refresh_pick()
  pick_dirs = {}
  for _, e in ipairs(C.sd:list(pick.cwd) or {}) do
    if e.dir and e.name:sub(1, 1) ~= "." and e.name ~= "System Volume Information" then
      local p = join(pick.cwd, e.name)
      local blocked = false
      for _, it in ipairs(pick.items) do
        if it.dir and (p == it.path or p:sub(1, #it.path + 1) == it.path .. "/") then blocked = true end
      end
      if not blocked then pick_dirs[#pick_dirs + 1] = { name = e.name, path = p } end
    end
  end
  table.sort(pick_dirs, function(a, b) return lower(a.name) < lower(b.name) end)
end

local function start_pick(mode, items)
  pick = { mode = mode, items = items, cwd = cwd, page = 1 }
  refresh_pick()
  view = "pick"
  C:invalidate()
end

local function do_pick()
  local bad, done = {}, 0
  C.budget:extend(30000)
  for _, e in ipairs(pick.items) do
    local to = join(pick.cwd, e.name)
    if to == e.path then
      bad[#bad + 1] = e.name .. T(": is already here", ": liegt schon hier")
    else
      local ok, err
      if pick.mode == "move" then ok, err = C.sd:rename(e.path, to) else ok, err = C.sd:copy(e.path, to) end
      if ok then
        done = done + 1
        if pick.mode == "move" then
          local pos = load_pos(e.path)
          if pos then save_pos(to, pos) end
          forget_book(e.path)
        end
      else bad[#bad + 1] = e.name .. ": " .. tostring(err) end
    end
  end
  local verb = pick.mode == "move" and T("moved", "verschoben") or T("copied", "kopiert")
  pick = nil
  select_mode, selected = false, {}
  view = "browse"
  refresh_list()
  if #bad > 0 then
    overlay = { title = done .. " " .. verb .. ", " .. #bad .. T(" failed", " nicht"), text = table.concat(bad, "\n"),
                buttons = { { "OK", function() overlay = nil end, true } } }
  else toast(done .. (done == 1 and T(" entry ", " Eintrag ") or T(" entries ", " Einträge ")) .. verb) end
  C:invalidate()
end

local function selected_items()
  local out = {}
  for _, e in ipairs(entries) do if selected[e.path] then out[#out + 1] = e end end
  return out
end

local function entry_menu(e)
  local items = {
    { "Info", function() show_info(e) end },
    { T("Rename", "Umbenennen"), function() overlay = nil; rename_entry(e) end },
    { T("Move …", "Verschieben …"), function() overlay = nil; start_pick("move", { e }) end },
    { T("Copy …", "Kopieren …"), function() overlay = nil; start_pick("copy", { e }) end },
    { T("Select (multiple)", "Auswählen (mehrere)"), function() overlay = nil; select_mode = true; selected = { [e.path] = true }; C:invalidate() end },
    { T("Delete", "Löschen"), function() delete_many({ e }) end },
  }
  sheet(e.name, items)
end

local function SORT_NAME(k)
  if k == "date" then return T("Date (newest first)", "Datum (neu zuerst)") end
  if k == "size" then return T("Size (largest first)", "Größe (groß zuerst)") end
  return "Name"
end
local function folder_menu()
  local sort = C.state.sort or "name"
  local nxt = sort == "name" and "date" or (sort == "date" and "size" or "name")
  sheet(cwd == "/" and T("SD card", "SD-Karte") or basename(cwd), {
    { T("New folder", "Neuer Ordner"), function() overlay = nil; new_folder(cwd) end },
    { T("Sort: ", "Sortieren: ") .. SORT_NAME(sort) .. " ›", function()
        C.state.sort = nxt; C:save_state(); refresh_list(); folder_menu()
      end },
    { T("Select multiple", "Mehrere auswählen"), function() overlay = nil; select_mode = true; selected = {}; C:invalidate() end },
    { T("Files over Wi-Fi", "Dateien per WLAN"), function()
        local ip = C.wifi and C.wifi.status() or {}
        overlay = { title = T("Files over Wi-Fi", "Dateien per WLAN"),
                    text = ip.ip and (T("Open in your browser:\nhttp://", "Im Browser öffnen:\nhttp://") .. ip.ip .. T("/dateien\n\nUpload, download, rename, move and delete there. The QR code is on the “Files” tile in the menu.", "/dateien\n\nDort hochladen, herunterladen, umbenennen, verschieben, löschen. Den QR-Code gibt es auf der Kachel „Dateien“ im Menü."))
                         or T("The Sticky is not connected to Wi-Fi.", "Die Sticky ist nicht im WLAN."),
                    buttons = { { "OK", function() overlay = nil end, true } } }
        C:invalidate()
      end },
  })
end

-- App-Paket (.zip/.xtapp) nach /apps/<name>/ entpacken
local function install_package(e)
  -- Xteink-Store-Pakete (.xtapp, Kennung „XTAP“) sind verschlüsselt und nur für Xteink-Geräte
  local head = C.sd:read(e.path, 0, 2048)
  if head and head:sub(1, 4) == "XTAP" then
    local mlen = head:byte(21) + head:byte(22) * 256
    local ok, m = pcall(C.json.decode, head:sub(129, 128 + mlen))
    local name = ok and type(m) == "table" and (m.display_name or m.app_id) or e.name
    local enc = ok and type(m) == "table" and m.dek_wrap_alg
    overlay = {
      title = T("Xteink package", "Xteink-Paket"),
      text = name .. (enc and T(" is encrypted for Xteink devices", " ist für Xteink-Geräte verschlüsselt") or T(" is an Xteink package", " ist ein Xteink-Paket")) ..
             T(" and cannot be unpacked here.\nInstead, put the app’s source folder (index.lua, manifest.json …) ", " und lässt sich hier nicht entpacken.\nLege stattdessen den Quellordner der App (index.lua, manifest.json …) ") ..
             T("into /apps as a folder or ZIP.", "als Ordner oder ZIP nach /apps."),
      buttons = { { "OK", function() overlay = nil end, true } },
    }
    C:invalidate()
    return
  end
  local z, err = C.sd:zip(e.path)
  if not z then toast(T("Not an archive: ", "Kein Archiv: ") .. tostring(err)); return end
  local prefix, app_id
  -- InkApp-Paket: manifest.json (entry, app_id) – sonst irgendwo eine index.lua
  for _, it in ipairs(z:list()) do
    local p = it.name:match("^(.-)manifest%.json$")
    if p and (p == "" or p:sub(-1) == "/") and (not prefix or #p < #prefix) then
      local mj = z:read(it)
      local ok, m = pcall(C.json.decode, mj or "")
      local entry = (ok and type(m) == "table" and m.entry) or "index.lua"
      if z:find(p .. entry) then
        prefix = p
        app_id = ok and type(m) == "table" and m.app_id or nil
      end
    end
  end
  if not prefix then
    for _, it in ipairs(z:list()) do
      local p = it.name:match("^(.-)index%.lua$")
      if p and (p == "" or p:sub(-1) == "/") and (not prefix or #p < #prefix) then prefix = p end
    end
  end
  if not prefix then
    overlay = { title = T("No app found", "Keine App gefunden"), text = e.name .. T("\nThe archive has no manifest.json with an entry file and no index.lua.", "\nIm Archiv fehlt manifest.json mit Startdatei oder eine index.lua."),
                buttons = { { "OK", function() overlay = nil end, true } } }
    C:invalidate()
    return
  end
  local name = (type(app_id) == "string" and app_id ~= "" and app_id or e.name:gsub("%.[^.]*$", "")):gsub("[^%w%-_ %.]", "_")
  local dest = "/apps/" .. name
  local files = 0
  C.budget:extend(20000)
  for _, it in ipairs(z:list()) do
    if it.name:sub(1, #prefix) == prefix and it.name:sub(-1) ~= "/" then
      local rel = it.name:sub(#prefix + 1)
      if not rel:find("%.%.") then
        local target = dest .. "/" .. rel
        C.sd:mkdir(parent(target))
        local data, rerr = z:read(it)
        if not data then toast(T("Error at ", "Fehler bei ") .. rel .. ": " .. tostring(rerr)); return end
        local ok, werr = C.sd:write(target, data)
        if not ok then toast(T("Write error: ", "Schreibfehler: ") .. tostring(werr)); return end
        files = files + 1
      end
    end
  end
  overlay = {
    title = T("App installed", "App installiert"),
    text = name .. T(" is now in /apps (", " liegt jetzt in /apps (") .. files .. T(" files) and is listed in the app list.", " Dateien) und steht auch in der App-Liste."),
    buttons = {
      { T("Later", "Später"), function() overlay = nil; refresh_list() end },
      { T("Start", "Starten"), function() overlay = nil; C:launch(dest) end, true },
    },
  }
  C:invalidate()
end

-- ------------------------------------------------------------------ Bilder

local function release_pic()
  if pic and pic.layer then pic.layer:release() end
  pic = nil
end

-- erst „Lade …“ zeigen, dann (nach dem Zeichnen) dekodieren
local function load_pic_now()
  local path = pic_pending
  pic_pending = nil
  if not path then return end
  release_pic()
  pic_err = nil
  C.budget:extend(25000)
  local layer, err = C.sd:image(path, W, H, { fill = C.state.pic_fill == true })
  if layer then
    pic = { layer = layer, path = path, name = basename(path), w = layer.w, h = layer.h,
            ow = layer.source_w, oh = layer.source_h, sw = W, sh = H }
  else
    pic = { path = path, name = basename(path), sw = W, sh = H }
    pic_err = tostring(err)
  end
  C:invalidate("full")
end

local function open_image(path)
  pic_list = {}
  for _, e in ipairs(entries) do
    if not e.dir and IMAGE[e.ext] then pic_list[#pic_list + 1] = e.path end
  end
  pic_idx = 1
  for i, p in ipairs(pic_list) do if p == path then pic_idx = i end end
  view = "image"
  overlay = nil
  pic_pending = path
  release_pic()
  pic = { path = path, name = basename(path), loading = true }
  C:invalidate()
  C:after(30, load_pic_now)
end

local function step_pic(d)
  if #pic_list < 2 then toast(#pic_list == 1 and T("Only this image in the folder", "Nur dieses Bild im Ordner") or T("No images", "Keine Bilder")); return end
  pic_idx = (pic_idx - 1 + d) % #pic_list + 1
  open_image(pic_list[pic_idx])
end

local function close_pic()
  release_pic()
  pic_pending = nil
  view = "browse"
  C:invalidate("full")
end

local function open_entry(e)
  if e.dir then
    if e.app then
      overlay = {
        title = e.name, text = T("Lua app on the SD card", "Lua-App auf der SD-Karte"),
        buttons = {
          { T("Open folder", "Ordner öffnen"), function() overlay = nil; go(e.path) end },
          { T("Start", "Starten"), function() overlay = nil; C:launch(e.path) end, true },
        },
      }
      C:invalidate()
    else
      go(e.path)
    end
    return
  end
  local x = e.ext
  if IMAGE[x] then open_image(e.path)
  elseif x == "epub" then open_book(e.path, e.size, "epub")
  elseif SUPPORTED_TEXT[x] then open_book(e.path, e.size, "text")
  elseif x == "zip" or x == "xtapp" or x == "inkapp" then
    overlay = {
      title = T("Install app?", "App installieren?"), text = e.name .. " (" .. human(e.size) .. T(")\nwill be unpacked to /apps.", ")\nwird nach /apps entpackt."),
      buttons = {
        { T("Cancel", "Abbrechen"), function() overlay = nil end },
        { T("Install", "Installieren"), function() overlay = nil; install_package(e) end, true },
      },
    }
    C:invalidate()
  else
    overlay = { title = e.name, text = human(e.size) .. T("\nThe Sticky cannot open this file type.", "\nDiesen Dateityp kann die Sticky nicht öffnen."),
                buttons = { { T("Delete", "Löschen"), function() ask_delete(e) end }, { "OK", function() overlay = nil end, true } } }
    C:invalidate()
  end
end

-- ------------------------------------------------------------------ Zeichnen

local function icon(g, kind, x, y, s)
  local k = 15
  if kind == "dir" then
    g:rect(x, y + s * 0.22, s, s * 0.7, { radius = 4, fill = k })
    g:rect(x, y + s * 0.12, s * 0.45, s * 0.2, { radius = 3, fill = k })
  elseif kind == "app" then
    g:rect(x, y + s * 0.08, s, s * 0.84, { radius = 10, fill = k })
    g:polygon({ x + s * 0.38, y + s * 0.3, x + s * 0.38, y + s * 0.7, x + s * 0.72, y + s * 0.5 }, { fill = 0 })
  elseif kind == "book" then
    g:rect(x + s * 0.1, y, s * 0.8, s, { radius = 3, fill = k })
    g:rect(x + s * 0.24, y + s * 0.18, s * 0.52, s * 0.08, { fill = 0 })
    g:rect(x + s * 0.24, y + s * 0.34, s * 0.4, s * 0.06, { fill = 0 })
    g:line(x + s * 0.18, y + 2, x + s * 0.18, y + s - 2, { color = 0, line_width = 2 })
  elseif kind == "image" then
    g:rect(x + s * 0.04, y + s * 0.12, s * 0.92, s * 0.76, { radius = 4, color = k, line_width = 3 })
    g:polygon({ x + s * 0.14, y + s * 0.78, x + s * 0.4, y + s * 0.42, x + s * 0.62, y + s * 0.78 }, { fill = k })
    g:polygon({ x + s * 0.48, y + s * 0.78, x + s * 0.66, y + s * 0.54, x + s * 0.86, y + s * 0.78 }, { fill = k })
    g:circle(x + s * 0.7, y + s * 0.32, s * 0.08, { fill = k })
  elseif kind == "zip" then
    g:rect(x + s * 0.12, y, s * 0.76, s, { radius = 3, color = k, line_width = 3 })
    for i = 0, 3 do g:rect(x + s * 0.44, y + s * (0.08 + i * 0.16), s * 0.12, s * 0.08, { fill = k }) end
    g:rect(x + s * 0.38, y + s * 0.68, s * 0.24, s * 0.18, { radius = 3, fill = k })
  else
    local d = s * 0.28
    g:polygon({ x + s * 0.12, y, x + s * 0.88 - d, y, x + s * 0.88, y + d, x + s * 0.88, y + s, x + s * 0.12, y + s },
              { fill = 0, color = k, line_width = 3 })
    g:polyline({ x + s * 0.88 - d, y, x + s * 0.88 - d, y + d, x + s * 0.88, y + d }, { color = k, line_width = 3 })
    if kind == "text" then
      for i = 0, 2 do g:rect(x + s * 0.26, y + s * (0.45 + i * 0.15), s * 0.48, 3, { fill = k }) end
    end
  end
end

local function kind_of(e)
  if e.dir then return e.app and "app" or "dir" end
  if e.ext == "epub" then return "book" end
  if IMAGE[e.ext] then return "image" end
  if SUPPORTED_TEXT[e.ext] then return "text" end
  if e.ext == "zip" or e.ext == "xtapp" or e.ext == "inkapp" then return "zip" end
  return "file"
end

local function button(g, x, y, w, h, label, fn, primary, id)
  -- Schrift verkleinern, bis die Beschriftung passt
  local bf = F(22, true)
  for _, sz in ipairs({ 19, 17, 15 }) do
    if bf:measure(label) <= w - 14 then break end
    bf = F(sz, true)
  end
  if primary then
    g:rect(x, y, w, h, { radius = 12, fill = 15 })
    g:text(x, y, w, h, label, { font = bf, align = "center", valign = "middle", color = 0 })
  else
    g:rect(x, y, w, h, { radius = 12, color = 15, line_width = 3 })
    g:text(x, y, w, h, label, { font = bf, align = "center", valign = "middle", color = 15 })
  end
  if keymode and focus == id then g:rect(x - 5, y - 5, w + 10, h + 10, { radius = 15, color = 15, line_width = 2 }) end
  zone(x, y, w, h, fn, id)
end

local function header(g, title, back_fn, right)
  g:rect(0, 0, W, 56, { fill = 15 })
  local tx = 16
  if back_fn then
    g:polygon({ 30, 16, 30, 40, 16, 28 }, { fill = 0 })
    zone(0, 0, 70, 56, back_fn)
    tx = 52
  end
  local rw = 0
  if right then
    rw = F(17):measure(right) + 24
    g:text(W - rw, 0, rw - 12, 56, right, { font = F(17), align = "right", valign = "middle", color = 0 })
  end
  g:text(tx, 0, W - tx - rw - 12, 56, title, { font = F(24, true), valign = "middle", color = 0 })
end

local function rows_per_page()
  local rh = H > W and 74 or 66
  return math.max(1, (H - 56 - 64) // rh), rh
end

local function draw_browse(g)
  local ok, status = C.sd:status(false)
  header(g, cwd == "/" and T("SD card", "SD-Karte") or basename(cwd), cwd ~= "/" and function() go(parent(cwd)) end or nil, nil)
  do
    local bw = 130
    g:rect(W - bw - 8, 8, bw, 40, { radius = 10, fill = 0 })
    g:text(W - bw - 8, 8, bw, 40, T("Shelf ›", "Regal ›"), { font = F(19, true), align = "center", valign = "middle", color = 15 })
    zone(W - bw - 12, 0, bw + 12, 56, function() view = "shelf"; shelf_books = nil; C:invalidate("full") end)
    -- „⋯“: Ordner-Menü (neuer Ordner, sortieren, auswählen)
    local mx = W - bw - 8 - 64
    g:rect(mx, 8, 56, 40, { radius = 10, fill = 0 })
    for i = -1, 1 do g:circle(mx + 28 + i * 12, 28, 4, { fill = 15 }) end
    zone(mx - 4, 0, 64, 56, folder_menu)
  end
  if list_err then
    g:text(24, 90, W - 48, 200, T("Folder not readable: ", "Ordner nicht lesbar: ") .. tostring(list_err), { font = F(22), wrap = true })
    return
  end
  local per, rh = rows_per_page()
  local pages = math.max(1, math.ceil(#entries / per))
  bpage = math.max(1, math.min(bpage, pages))
  if #entries == 0 then
    g:text(24, 90, W - 48, 120, T("This folder is empty.\nJust copy books (.epub, .txt) onto the card, apps into /apps.", "Dieser Ordner ist leer.\nBücher (.epub, .txt) einfach auf die Karte kopieren, Apps nach /apps."),
           { font = F(22), wrap = true })
  end
  local y = 60
  for i = (bpage - 1) * per + 1, math.min(#entries, bpage * per) do
    local e = entries[i]
    local k = kind_of(e)
    local s = rh - 30
    icon(g, k, 20, y + 15, s)
    local tx = 20 + s + 18
    local tw = W - tx - 16 - (select_mode and 50 or 0)
    local sub
    if k == "app" then sub = T("App · tap to start", "App · antippen zum Starten")
    elseif k == "dir" then sub = T("Folder", "Ordner") .. ((C.state.sort == "date" and e.mtime and e.mtime > 0) and (" · " .. datum(e.mtime)) or "")
    elseif k == "book" or k == "text" then
      local pos = load_pos(e.path)
      sub = human(e.size) .. (pos and pos.pct and (T(" · read ", " · gelesen ") .. pos.pct .. " %") or "")
    elseif k == "image" then sub = human(e.size) .. T(" · image", " · Bild")
    elseif k == "zip" then sub = human(e.size) .. T(" · app package?", " · App-Paket?")
    else sub = human(e.size) end
    if k ~= "dir" and k ~= "app" and C.state.sort == "date" and e.mtime and e.mtime > 0 then sub = sub .. " · " .. datum(e.mtime) end
    g:text(tx, y + 8, tw, 30, e.name, { font = F(22, k == "dir" or k == "app") })
    g:text(tx, y + 38, tw, 24, sub, { font = F(17) })
    if i < bpage * per and i < #entries then g:line(tx, y + rh - 1, W - 16, y + rh - 1, { color = 15 }) end
    if keymode and overlay == nil and focus == i then g:rect(6, y + 3, W - 12, rh - 6, { radius = 10, color = 15, line_width = 3 }) end
    local ent = e
    if select_mode then
      local on = selected[e.path]
      g:rect(W - 52, y + rh // 2 - 16, 32, 32, { radius = 6, color = 15, line_width = 3, fill = on and 15 or nil })
      if on then g:polyline({ W - 45, y + rh // 2, W - 38, y + rh // 2 + 8, W - 26, y + rh // 2 - 8 }, { color = 0, line_width = 4 }) end
    end
    zone(0, y, W, rh, function(long)
      if select_mode then
        selected[ent.path] = not selected[ent.path] or nil
        C:invalidate()
      elseif long then entry_menu(ent) else open_entry(ent) end
    end, i)
    y = y + rh
  end
  -- Fuß: Blättern bzw. Aktionen für die Auswahl
  local fy = H - 58
  g:line(0, fy - 4, W, fy - 4, { color = 15 })
  if select_mode then
    local sel = selected_items()
    local n = #sel
    local labels = { { T("Done", "Fertig"), function() select_mode, selected = false, {}; C:invalidate() end, false },
                     { T("Move", "Verschieben"), function() if n > 0 then start_pick("move", sel) end end, n > 0 },
                     { T("Copy", "Kopieren"), function() if n > 0 then start_pick("copy", sel) end end, false },
                     { T("Delete", "Löschen"), function() if n > 0 then delete_many(sel) end end, false } }
    local bw2 = (W - 24 - 3 * 8) // 4
    for i, b in ipairs(labels) do
      button(g, 12 + (i - 1) * (bw2 + 8), fy + 4, bw2, 46, b[1], b[2], b[3], "sel" .. i)
    end
    g:text(12, fy - 30, W - 24, 24, n .. T(" selected · tap entries", " ausgewählt · Einträge antippen"), { font = F(15, true), align = "right" })
    return
  end
  local bw = 150
  if bpage > 1 then button(g, 12, fy + 4, bw, 46, T("‹ back", "‹ zurück"), function() bpage = bpage - 1; focus = (bpage - 1) * per + 1; C:invalidate() end, false, "prev") end
  if bpage < pages then button(g, W - bw - 12, fy + 4, bw, 46, T("next ›", "weiter ›"), function() bpage = bpage + 1; focus = (bpage - 1) * per + 1; C:invalidate() end, false, "next") end
  local info = #entries == 1 and T("1 entry", "1 Eintrag") or (#entries .. T(" entries", " Einträge"))
  if pages > 1 then info = info .. T(" · page ", " · Seite ") .. bpage .. "/" .. pages end
  if ok and status then info = info .. " · " .. status end
  g:text(bw + 24, fy, W - 2 * bw - 48, 56, info, { font = F(17), align = "center", valign = "middle" })
end

local function draw_nocard(g)
  header(g, T("SD card", "SD-Karte"), nil, nil)
  local cy = H // 2 - 110
  icon(g, "file", W // 2 - 36, cy, 72)
  g:text(0, cy + 90, W, 40, T("No SD card ready", "Keine SD-Karte bereit"), { font = F(28, true), align = "center" })
  g:text(30, cy + 130, W - 60, 90, tostring(list_err or "") .. T("\nInsert a card (FAT32 formatted) and try again.", "\nKarte (FAT32-formatiert) einstecken und erneut versuchen."),
         { font = F(19), align = "center", wrap = true })
  button(g, W // 2 - 130, cy + 200, 260, 56, T("Try again", "Erneut versuchen"), function()
    if check_card(true) then toast(T("Card found", "Karte gefunden")) end
    C:invalidate()
  end, true, 1)
end

-- ---------- Lesezeichen
local function marks_load()
  local s2 = book and C.storage:read("bm:" .. book.path)
  local ok, t = pcall(C.json.decode, s2 or "[]")
  return (ok and type(t) == "table") and t or {}
end
local function marks_save(t) C.storage:write("bm:" .. book.path, C.json.encode(t)) end
function page_marked()
  if not chap then return false end
  local pg = chap.pages[cur_page]
  local nx = chap.pages[cur_page + 1]
  for _, m in ipairs(marks_load()) do
    if m.c == chap.idx and (m.pi > pg.pi or (m.pi == pg.pi and m.off >= pg.off))
       and (not nx or m.pi < nx.pi or (m.pi == nx.pi and m.off < nx.off)) then return true end
  end
  return false
end
local function page_snippet(pg)
  local t = {}
  for _, ln in ipairs(pg.lines) do
    for _, sg in ipairs(ln.segs) do t[#t + 1] = sg[1] end
    if #table.concat(t, " ") > 70 then break end
  end
  local s2 = table.concat(t, " "):gsub("%s+", " ")
  if #s2 > 70 then s2 = s2:sub(1, 70):gsub("[\128-\191]*$", ""):gsub("[\192-\255]$", "") .. " …" end
  return s2
end
local function toggle_mark()
  local pg = chap.pages[cur_page]
  local list = marks_load()
  local nx = chap.pages[cur_page + 1]
  for i = #list, 1, -1 do
    local m = list[i]
    if m.c == chap.idx and (m.pi > pg.pi or (m.pi == pg.pi and m.off >= pg.off))
       and (not nx or m.pi < nx.pi or (m.pi == nx.pi and m.off < nx.off)) then
      table.remove(list, i)
      marks_save(list)
      toast(T("Bookmark removed", "Lesezeichen entfernt"))
      return
    end
  end
  local pct = book_pct(chap.idx, cur_page, #chap.pages)
  list[#list + 1] = { c = chap.idx, pi = pg.pi, off = pg.off, pct = pct, t = page_snippet(pg),
                      k = book.chapters[chap.idx].title }
  table.sort(list, function(a, b) if a.c ~= b.c then return a.c < b.c end if a.pi ~= b.pi then return a.pi < b.pi end return a.off < b.off end)
  marks_save(list)
  toast(T("Bookmark set", "Lesezeichen gesetzt"))
end

-- ---------- Gehe zu Prozent
local function goto_pct(p)
  p = math.max(0, math.min(100, p))
  local target = book.total * p / 100
  local idx = #book.chapters
  for i, ch in ipairs(book.chapters) do
    if target < ch.before + ch.size then idx = i; break end
  end
  local ch = book.chapters[idx]
  if load_chapter(idx, 1, 1) then
    local f = ch.size > 0 and (target - ch.before) / ch.size or 0
    cur_page = math.max(1, math.min(#chap.pages, math.floor(f * #chap.pages) + 1))
    remember(true)
  end
end
local function ask_goto()
  overlay = nil
  C.input:text({ title = T("Go to percent (0–100)", "Gehe zu Prozent (0–100)"), mode = "sym", max_bytes = 3, ok_label = T("Go to", "Gehe zu"),
                 hint = T("now at ", "jetzt bei ") .. book_pct(chap.idx, cur_page, #chap.pages) .. " %" }, function(ctx, t)
    local p = tonumber(t or "")
    if p then goto_pct(p) end
    ctx:invalidate("full")
  end)
end

-- ---------- Fußnoten: Verweise der Seite auflösen und im Fenster zeigen
local function note_text(href)
  local file, id = href:match("^([^#]*)#(.+)$")
  if not id then return nil end
  local paras, ids
  if file == "" or not book.zip then
    paras, ids = chap.paras, chap.ids
  else
    local target = resolve(dirof(book.chapters[chap.idx].href), file)
    local html = book.zip:read(target)
    if not html then return nil end
    C.budget:extend(6000)
    paras, ids = html_paras(html)
  end
  local pi = ids[id]
  if not pi then return nil end
  local starts = {}
  for _, v in pairs(ids) do starts[v] = true end
  local out = {}
  for k = pi, math.min(#paras, pi + 3) do
    if k > pi and starts[k] then break end       -- nächste Fußnote beginnt
    local p = paras[k]
    if p.runs then
      local t = {}
      for _, r in ipairs(p.runs) do t[#t + 1] = r.t end
      out[#out + 1] = table.concat(t):gsub(SOFT, "")
      if #table.concat(out, " ") > 500 then break end
    end
  end
  local t = table.concat(out, "\n")
  if #t > 600 then t = t:sub(1, 600):gsub("[\128-\191]*$", ""):gsub("[\192-\255]$", "") .. " …" end
  return t
end
function show_notes()
  if not chap then return end
  local pg = chap.pages[cur_page]
  if not pg.notes or #pg.notes == 0 then
    overlay = "menu"; focus = 1; C:invalidate()
    return
  end
  local parts = {}
  for i, nt in ipairs(pg.notes) do
    if i > 4 then parts[#parts + 1] = "…"; break end
    local t = note_text(nt.href) or T("(footnote not found)", "(Fußnote nicht gefunden)")
    local lab = nt.label:gsub("[%[%]]", "")
    t = t:gsub("^%s*%[?" .. lab:gsub("%p", "%%%0") .. "%]?[%.%)]?%s+", "")
    parts[#parts + 1] = "[" .. lab .. "] " .. t
  end
  overlay = { title = #pg.notes == 1 and T("Footnote", "Fußnote") or T("Footnotes", "Fußnoten"), text = table.concat(parts, "\n\n"),
              buttons = { { "OK", function() overlay = nil end, true } } }
  C:invalidate()
end

local function draw_read(g)
  local x0, top, width, height = geometry()
  local fs = F(15)
  -- Kopfzeile
  local ct = (chap and book.chapters[chap.idx].title) or book.title
  g:text(x0, 14, width, 24, ct, { font = fs })
  g:line(x0, 42, x0 + width, 42, { color = 15 })
  if chap then
    local pg = chap.pages[cur_page]
    if pg.img then
      -- Bildseite (Cover, Grafik): einmal dekodieren, dann aus dem Zwischenspeicher
      local key = pg.img .. "@" .. width .. "x" .. height
      if not page_img or page_img.key ~= key then
        if page_img and page_img.layer then page_img.layer:release() end
        page_img = { key = key }
        if book.zip then
          C.budget:extend(20000)
          local layer, err = book.zip:image(pg.img, width, height)
          page_img.layer, page_img.err = layer, err
        end
      end
      if page_img.layer then
        g:image(page_img.layer, x0 + (width - page_img.layer.w) // 2, top + (height - page_img.layer.h) // 2)
      else
        g:text(x0, top + height // 2 - 30, width, 60, T("Image cannot be shown\n", "Bild lässt sich nicht anzeigen\n") .. basename(pg.img) .. " · " .. tostring(page_img.err),
               { font = F(17), align = "center", wrap = true })
      end
    end
    for _, ln in ipairs(pg.lines) do
      for _, sg in ipairs(ln.segs) do g:text(sg[3], ln.y + sg[4], sg[1], { font = sg[2] }) end
    end
    -- Lesezeichen auf dieser Seite: Eselsohr oben rechts
    if page_marked() then
      g:polygon({ W - 44, 0, W - 12, 0, W - 12, 40, W - 28, 28, W - 44, 40 }, { fill = 15 })
    end
    -- Fußzeile: Fortschritt im Buch, Seite im Kapitel, Rest im Kapitel
    local n = #book.chapters
    local pct = book_pct(chap.idx, cur_page, #chap.pages)
    if chap.idx == n and cur_page == #chap.pages then pct = 100 end
    local left = pct .. " %  ·  " .. (book.kind == "epub" and T("Ch. ", "Kap. ") or T("Part ", "Teil ")) .. chap.idx .. "/" .. n
    local rest = #chap.pages - cur_page
    local right = T("p. ", "S. ") .. cur_page .. "/" .. #chap.pages .. (rest > 0 and (C.i18n.locale == "de" and ("  ·  noch " .. rest) or ("  ·  " .. rest .. " left")) or T("  ·  end of chapter", "  ·  Kapitelende"))
    if pg.notes and #pg.notes > 0 then left = left .. T("  ·  footnotes: long press", "  ·  Fußnoten: lang drücken") end
    g:text(x0, H - 32, width, 24, left, { font = fs })
    g:text(x0, H - 32, width, 24, right, { font = fs, align = "right" })
    -- Fortschrittsbalken mit Kapitelmarken
    g:rect(x0, H - 6, width, 3, { color = 15, line_width = 1 })
    g:rect(x0, H - 6, math.floor(width * pct / 100), 3, { fill = 15 })
    if book.total and book.total > 0 and n <= 60 then
      for i = 2, n do
        local mx = x0 + math.floor(width * book.chapters[i].before / book.total)
        g:line(mx, H - 9, mx, H - 3, { color = 15 })
      end
    end
  end
  -- Tippzonen: links zurück, Mitte Menü, rechts weiter
  zone(0, 0, W // 3, H, function(long) if long then show_notes() else turn(-1) end end)
  zone(W - W // 3, 0, W // 3, H, function(long) if long then show_notes() else turn(1) end end)
  zone(W // 3, 0, W - 2 * (W // 3), H, function(long)
    if long then show_notes() else overlay = "menu"; focus = 1; C:invalidate() end
  end)
end

local function draw_image(g)
  if pic and pic.layer and (pic.sw ~= W or pic.sh ~= H) and not pic_pending then
    -- gedreht: neu einpassen
    pic_pending = pic.path
    C:after(30, load_pic_now)
  end
  if not pic or pic.loading or pic_pending then
    g:text(0, H // 2 - 40, W, 30, T("Loading image …", "Lade Bild …"), { font = F(24, true), align = "center" })
    g:text(20, H // 2, W - 40, 30, pic and pic.name or "", { font = F(17), align = "center" })
  elseif pic.layer then
    g:image(pic.layer, (W - pic.w) // 2, (H - pic.h) // 2)
  else
    g:text(30, H // 2 - 60, W - 60, 30, T("Image cannot be shown", "Bild lässt sich nicht anzeigen"), { font = F(24, true), align = "center" })
    g:text(30, H // 2 - 20, W - 60, 90, pic.name .. "\n" .. tostring(pic_err), { font = F(19), align = "center", wrap = true })
  end
  if pic_info and pic then
    g:rect(0, 0, W, 56, { fill = 15 })
    g:polygon({ 30, 16, 30, 40, 16, 28 }, { fill = 0 })
    local info = (#pic_list > 0 and (pic_idx .. "/" .. #pic_list) or "")
    if pic.ow then info = info .. " · " .. pic.ow .. "×" .. pic.oh end
    local iw = F(17):measure(info) + 24
    g:text(W - iw, 0, iw - 12, 56, info, { font = F(17), align = "right", valign = "middle", color = 0 })
    g:text(52, 0, W - 52 - iw - 12, 56, pic and pic.name or "", { font = F(22, true), valign = "middle", color = 0 })
    -- Umschalter Einpassen / Füllen unten
    local fl = C.state.pic_fill == true
    local bw = 220
    g:rect((W - bw) // 2, H - 64, bw, 48, { radius = 12, fill = 15 })
    g:text((W - bw) // 2, H - 64, bw, 48, fl and T("Whole image", "Ganzes Bild") or T("Fill display", "Display füllen"), { font = F(20, true), align = "center", valign = "middle", color = 0 })
  end
  zone(0, 0, W // 3, H, function() step_pic(-1) end)
  zone(W - W // 3, 0, W // 3, H, function() step_pic(1) end)
  zone(W // 3, 0, W - 2 * (W // 3), H, function(long)
    if long then   -- langer Druck: Einpassen <-> Füllen
      C.state.pic_fill = not (C.state.pic_fill == true); C:save_state()
      pic_pending = pic and pic.path; if pic_pending then C:after(30, load_pic_now) end
      C:invalidate()
    else pic_info = not pic_info; C:invalidate() end
  end)
  if pic_info then
    zone(0, 0, 70, 56, function() close_pic() end)
    zone((W - 220) // 2, H - 64, 220, 48, function()
      C.state.pic_fill = not (C.state.pic_fill == true); C:save_state()
      pic_info = false
      pic_pending = pic and pic.path; if pic_pending then C:after(30, load_pic_now) end
      C:invalidate()
    end)
  end
end

local function draw_toc(g)
  header(g, T("Contents", "Inhalt"), function() view = "read"; C:invalidate() end, nil)
  local list = book.toc
  if #list == 0 then
    list = {}
    for i, c in ipairs(book.chapters) do
      list[i] = { title = c.title or ((book.kind == "epub" and T("Chapter ", "Kapitel ") or T("Part ", "Teil ")) .. i), idx = i }
    end
  end
  local rh = 56
  local per = math.max(1, (H - 56 - 64) // rh)
  local pages = math.max(1, math.ceil(#list / per))
  toc_page = math.max(1, math.min(toc_page, pages))
  local y = 60
  for i = (toc_page - 1) * per + 1, math.min(#list, toc_page * per) do
    local t = list[i]
    local cur = chap and chap.idx == t.idx
    if cur then g:rect(8, y + 4, W - 16, rh - 8, { radius = 8, fill = 15 }) end
    g:text(24, y, W - 48, rh, t.title, { font = F(22, cur), valign = "middle", color = cur and 0 or 15 })
    if keymode and overlay == nil and focus == i then g:rect(6, y + 2, W - 12, rh - 4, { radius = 10, color = 15, line_width = 3 }) end
    zone(0, y, W, rh, function()
      view = "read"
      load_chapter(t.idx, 1, 1)
      remember(true)
      C:invalidate("full")
    end, i)
    y = y + rh
  end
  local fy = H - 58
  if toc_page > 1 then button(g, 12, fy + 4, 150, 46, T("‹ back", "‹ zurück"), function() toc_page = toc_page - 1; C:invalidate() end, false, "prev") end
  if toc_page < pages then button(g, W - 162, fy + 4, 150, 46, T("next ›", "weiter ›"), function() toc_page = toc_page + 1; C:invalidate() end, false, "next") end
  g:text(170, fy, W - 340, 56, T("Page ", "Seite ") .. toc_page .. "/" .. pages, { font = F(17), align = "center", valign = "middle" })
end

-- ------------------------------------------------------------------ Bücherregal

local function hash(str)
  local h = 5381
  for i = 1, #str do h = (h * 33 + str:byte(i)) % 4294967296 end
  return string.format("%08x", h)
end
local function cover_file(path) return "/.sticky/cover/" .. hash(path) .. ".bmp" end
local function nice_title(path)
  local t = basename(path):gsub("%.[^.]*$", ""):gsub("_", " ")
  return t
end
local function load_meta(path)
  local s = C.storage:read("meta:" .. path)
  if not s then return nil end
  local ok, t = pcall(C.json.decode, s)
  return ok and type(t) == "table" and t or nil
end

local function release_covers()
  for _, l in pairs(covers) do if l then l:release() end end
  covers = {}
end

local function scan_books()
  local list, seen = {}, {}
  local function scan(dir, depth)
    local l = C.sd:list(dir)
    if not l then return end
    for _, e in ipairs(l) do
      local nm = e.name
      if nm:sub(1, 1) ~= "." and nm ~= "System Volume Information" and #list < 300 then
        local p = join(dir, nm)
        if e.dir then
          if depth < 2 and nm ~= "apps" then scan(p, depth + 1) end
        elseif ext(nm) == "epub" and not seen[p] then
          seen[p] = true
          local m = load_meta(p) or {}
          local pos = load_pos(p)
          list[#list + 1] = { path = p, size = e.size, title = m.title or nice_title(p), author = m.author or "",
                              pct = pos and pos.pct or 0 }
        end
      end
    end
  end
  C.budget:extend(8000)
  scan("/", 0)
  local rank = {}
  for i, b in ipairs(C.shelf:list()) do rank[b.path] = i end
  table.sort(list, function(a, b)
    local ra, rb = rank[a.path] or 1e9, rank[b.path] or 1e9
    if ra ~= rb then return ra < rb end
    return lower(a.title) < lower(b.title)
  end)
  shelf_books = list
  -- Menü-Regal der Sticky: die ersten Bücher (zuletzt gelesene zuerst) mit Stand und Cover
  for i = math.min(#list, 8), 1, -1 do
    local b = list[i]
    C.shelf:put(b.path, b.title, b.pct, covers[b.path] or nil)
  end
end

-- Cover holen: aus dem Zwischenspeicher auf der Karte oder aus dem EPUB (dann merken)
local function load_cover(b)
  if covers[b.path] ~= nil then return end
  local f = cover_file(b.path)
  local layer = nil
  if C.sd:exists(f) then layer = C.sd:image(f, COVER_W, COVER_H) end
  local m = load_meta(b.path)
  if not layer and not (m and m.nocover) then
    local bk = open_epub(b.path)
    if bk then
      local href = bk.cover
      if not href then
        local paras = chapter_paras(bk, 1)
        for _, p in ipairs(paras) do if p.img then href = p.img; break end end
      end
      if href then layer = bk.zip:image(href, COVER_W, COVER_H) end
      if layer then C.sd:save_layer(layer, f) end
      b.title, b.author = bk.title, bk.author
      C.storage:write("meta:" .. b.path, C.json.encode({ title = bk.title, author = bk.author, nocover = layer == nil }))
    end
  end
  covers[b.path] = layer or false
  for _, r in ipairs(C.shelf:list()) do
    if r.path == b.path and layer and not r.cover then C.shelf:put(b.path, b.title, b.pct, layer) end
  end
end

local function shelf_grid()
  local cols = math.max(1, (W - 24) // (COVER_W + 22))
  local cell_w = (W - 24) // cols
  local cell_h = COVER_H + 48
  local rows = math.max(1, (H - 60 - 62) // cell_h)
  return cols, rows, cell_w, cell_h
end

-- fehlende Cover der sichtbaren Seite nach und nach laden (je Durchgang ~3 s, dann zeigen)
local function cover_step()
  cover_busy = false
  if view ~= "shelf" or not shelf_books then return end
  if C.sd:panel_busy() then
    -- erst wenn das Display fertig ist (geteilter Bus)
    cover_busy = true
    C:after(400, cover_step)
    return
  end
  local cols, rows = shelf_grid()
  local per = cols * rows
  local t0 = C.clock:millis()
  local loaded = false
  for i = (shelf_page - 1) * per + 1, math.min(#shelf_books, shelf_page * per) do
    local b = shelf_books[i]
    if covers[b.path] == nil then
      C.budget:extend(12000)
      load_cover(b)
      loaded = true
      if C.clock:millis() - t0 > 1500 then
        cover_busy = true
        C:after(50, cover_step)
        break
      end
    end
  end
  if loaded then C:invalidate() end
end

local function draw_shelf(g)
  if not shelf_books then scan_books() end
  header(g, T("Bookshelf", "Bücherregal"), nil, nil)
  local bw = 150
  g:rect(W - bw - 8, 8, bw, 40, { radius = 10, fill = 0 })
  g:text(W - bw - 8, 8, bw, 40, T("Files ›", "Dateien ›"), { font = F(19, true), align = "center", valign = "middle", color = 15 })
  zone(W - bw - 12, 0, bw + 12, 56, function() view = "browse"; refresh_list(); C:invalidate("full") end)
  local cols, rows, cell_w, cell_h = shelf_grid()
  local per = cols * rows
  local pages = math.max(1, math.ceil(#shelf_books / per))
  shelf_page = math.max(1, math.min(shelf_page, pages))
  if #shelf_books == 0 then
    g:text(30, 100, W - 60, 160, T("No books found yet.\nJust copy EPUB files onto the SD card – directly or into a folder like /books.", "Noch keine Bücher gefunden.\nEPUB-Dateien einfach auf die SD-Karte kopieren – direkt oder in einen Ordner wie /buecher."),
           { font = F(22), wrap = true, align = "center" })
  end
  local missing = false
  for i = (shelf_page - 1) * per + 1, math.min(#shelf_books, shelf_page * per) do
    local b = shelf_books[i]
    local k = i - (shelf_page - 1) * per - 1
    local cx = 12 + (k % cols) * cell_w + (cell_w - COVER_W) // 2
    local cy = 64 + (k // cols) * cell_h
    local layer = covers[b.path]
    if layer then
      g:image(layer, cx + (COVER_W - layer.w) // 2, cy + (COVER_H - layer.h) // 2)
      g:rect(cx - 1, cy - 1, COVER_W + 2, COVER_H + 2, { color = 15, line_width = 1 })
    else
      if layer == nil then missing = true end
      g:rect(cx, cy, COVER_W, COVER_H, { radius = 4, fill = 15 })
      g:rect(cx + 6, cy + 6, COVER_W - 12, COVER_H - 12, { radius = 2, color = 0, line_width = 1 })
      g:text(cx + 10, cy + 14, COVER_W - 20, COVER_H - 28, b.title, { font = F(15, true), wrap = true, align = "center", color = 0 })
    end
    if (b.pct or 0) > 0 then
      g:rect(cx, cy + COVER_H + 5, COVER_W, 6, { color = 15, line_width = 1 })
      g:rect(cx, cy + COVER_H + 5, math.floor(COVER_W * math.min(100, b.pct) / 100), 6, { fill = 15 })
    end
    g:text(cx - 10, cy + COVER_H + 14, COVER_W + 20, 32, b.title, { font = F(13), wrap = true, max_lines = 2, align = "center" })
    if keymode and overlay == nil and focus == i then g:rect(cx - 6, cy - 6, COVER_W + 12, COVER_H + 50, { radius = 8, color = 15, line_width = 3 }) end
    local bb = b
    zone(cx - 8, cy - 4, COVER_W + 16, cell_h, function(long)
      if long then
        ask_delete({ name = basename(bb.path), path = bb.path, size = bb.size, dir = false })
      else
        return_view = "shelf"
        open_book(bb.path, bb.size, "epub")
      end
    end, i)
  end
  local fy = H - 58
  g:line(0, fy - 4, W, fy - 4, { color = 15 })
  if shelf_page > 1 then button(g, 12, fy + 4, 150, 46, T("‹ back", "‹ zurück"), function() shelf_page = shelf_page - 1; release_covers(); C:invalidate() end, false, "prev") end
  if shelf_page < pages then button(g, W - 162, fy + 4, 150, 46, T("next ›", "weiter ›"), function() shelf_page = shelf_page + 1; release_covers(); C:invalidate() end, false, "next") end
  local info = #shelf_books == 1 and T("1 book", "1 Buch") or (#shelf_books .. T(" books", " Bücher"))
  if pages > 1 then info = info .. T(" · page ", " · Seite ") .. shelf_page .. "/" .. pages end
  g:text(170, fy, W - 340, 56, info, { font = F(17), align = "center", valign = "middle" })
  if missing and not cover_busy then
    cover_busy = true
    C:after(30, cover_step)
  end
end

local function panel(g, h)
  local pw = math.min(W - (W < H and 16 or 40), 620)
  local px, py = (W - pw) // 2, (H - h) // 2
  zones = {}
  zone(0, 0, W, H, function() end)  -- Klicks neben dem Fenster schlucken
  g:rect(px + 6, py + 7, pw, h, { radius = 18, fill = 15 })
  g:rect(px, py, pw, h, { radius = 18, fill = 0, color = 15, line_width = 4 })
  return px, py, pw
end

local function draw_dialog(g)
  local o = overlay
  local f = F(19)
  local pw0 = math.min(W - 40, 620)
  local lines = f:layout(o.text or "", pw0 - 48)
  local h = 70 + #lines * f.height + 100
  local px, py, pw = panel(g, h)
  g:text(px + 24, py + 20, pw - 48, 34, o.title, { font = F(24, true) })
  g:text(px + 24, py + 60, pw - 48, #lines * f.height + 4, o.text or "", { font = f, wrap = true })
  local nb = #o.buttons
  local bw = (pw - 48 - (nb - 1) * 14) // nb
  for i, b in ipairs(o.buttons) do
    button(g, px + 24 + (i - 1) * (bw + 14), py + h - 76, bw, 54, b[1], function() b[2](); C:invalidate() end, b[3], i)
  end
end

local function draw_sheet(g)
  local o = overlay
  local rh = H > W and 64 or 56
  local h = 70 + #o.items * (rh + 8) + 12
  local px, py, pw = panel(g, h)
  g:text(px + 24, py + 18, pw - 48, 34, o.title, { font = F(24, true) })
  local y = py + 66
  for i, it in ipairs(o.items) do
    local danger = it[1] == T("Delete", "Löschen")
    button(g, px + 24, y, pw - 48, rh, it[1], function() it[2]() end, danger, i)
    y = y + rh + 8
  end
  zones[1].fn = function() overlay = nil; C:invalidate() end  -- daneben tippen schließt
end

local function draw_pick(g)
  local verb = pick.mode == "move" and T("move", "verschieben") or T("copy", "kopieren")
  local was = #pick.items == 1 and ("„" .. pick.items[1].name .. "“") or (#pick.items .. T(" entries", " Einträge"))
  header(g, T("Target: ", "Ziel: ") .. (pick.cwd == "/" and T("SD card", "SD-Karte") or basename(pick.cwd)),
         pick.cwd ~= "/" and function() pick.cwd = parent(pick.cwd); pick.page = 1; refresh_pick(); C:invalidate() end or nil, nil)
  g:text(16, 62, W - 32, 26, (C.i18n.locale == "de") and (was .. " " .. verb .. " nach " .. pick.cwd) or (verb:sub(1, 1):upper() .. verb:sub(2) .. " " .. was .. " to " .. pick.cwd), { font = F(17, true) })
  local rh = 58
  local top = 92
  local per = math.max(1, (H - top - 70) // rh)
  local pages = math.max(1, math.ceil(#pick_dirs / per))
  pick.page = math.max(1, math.min(pick.page, pages))
  if #pick_dirs == 0 then g:text(24, top + 10, W - 48, 30, T("no subfolders", "keine Unterordner"), { font = F(19) }) end
  local y = top
  for i = (pick.page - 1) * per + 1, math.min(#pick_dirs, pick.page * per) do
    local d = pick_dirs[i]
    icon(g, "dir", 20, y + 12, rh - 24)
    g:text(20 + rh, y, W - 40 - rh, rh, d.name, { font = F(22, true), valign = "middle" })
    g:line(20 + rh, y + rh - 1, W - 16, y + rh - 1, { color = 15 })
    zone(0, y, W, rh, function() pick.cwd = d.path; pick.page = 1; refresh_pick(); C:invalidate() end, i)
    y = y + rh
  end
  local fy = H - 62
  local bw = (W - 24 - 2 * 8) // 3
  button(g, 12, fy, bw, 52, T("Cancel", "Abbrechen"), function() pick = nil; view = "browse"; C:invalidate() end, false, "p1")
  button(g, 12 + bw + 8, fy, bw, 52, T("+ Folder", "+ Ordner"), function() new_folder(pick.cwd, refresh_pick) end, false, "p2")
  button(g, 12 + 2 * (bw + 8), fy, bw, 52, pick.mode == "move" and T("Move here", "Hierher") or T("Copy here", "Hierher kopieren"), do_pick, true, "p3")
end

local function cycle(key, n, def)
  local v = rs(key, def)
  C.state[key] = v % n + 1
  relayout(); remember(true); C:save_state()
end

local function draw_menu(g)
  local rows = 5
  local bh = H > W and 60 or 48
  local h = 92 + rows * (bh + 10) + 6
  local px, py, pw = panel(g, h)
  g:text(px + 24, py + 16, pw - 48, 30, book.title, { font = F(24, true) })
  local sub = (book.author ~= "" and (book.author .. "  ·  ") or "") .. book_pct(chap.idx, cur_page, #chap.pages) .. T(" % read  ·  ", " % gelesen  ·  ") .. (SIZES[C.state.fs or 2] or 23) .. " px"
  g:text(px + 24, py + 48, pw - 48, 24, sub, { font = F(17) })
  local fid = 0
  local function row(r, items)
    local n = #items
    local bw = (pw - 48 - (n - 1) * 10) // n
    local y = py + 84 + (r - 1) * (bh + 10)
    for i, it in ipairs(items) do
      fid = fid + 1
      button(g, px + 24 + (i - 1) * (bw + 10), y, bw, bh, it[1], it[2], it[3], fid)
    end
  end
  local fam = C.state.ff or "lexend"
  local LHN = { "eng", "normal", "weit" }
  local MGN = { "schmal", "normal", "breit" }
  row(1, { { T("Contents", "Inhalt"), function() overlay = nil; view = "toc"; toc_page = 1; focus = 1 end },
           { T("Bookmarks", "Lesezeichen"), function() overlay = nil; view = "marks"; focus = 1 end },
           { T("Go to %", "Gehe zu %"), ask_goto } })
  row(2, { { "A −", function()
             local fs = C.state.fs or 2
             if fs > 1 then C.state.fs = fs - 1; relayout(); remember(true); C:save_state() end
           end },
           { "A +", function()
             local fs = C.state.fs or 2
             if fs < #SIZES then C.state.fs = fs + 1; relayout(); remember(true); C:save_state() end
           end },
           { FAMILY_NAME[fam] or fam, function()
             C.state.ff = fam == "lexend" and "literata" or "lexend"
             relayout(); remember(true); C:save_state()
           end } })
  row(3, { { (W < H and T("Line ", "Zeile ") or T("Spacing ", "Abstand ")) .. LHN[C.state.lh or 2], function() cycle("lh", 3, 2) end },
           { T("Margin ", "Rand ") .. MGN[C.state.mg or 2], function() cycle("mg", 3, 2) end },
           { rs("js", true) and T("Justified", "Blocksatz") or T("Ragged", "Flattersatz"), function() C.state.js = not rs("js", true); relayout(); remember(true); C:save_state() end } })
  row(4, { { rs("hy", true) and T("Hyphens on", "Trennung an") or T("Hyphens off", "Trennung aus"), function() C.state.hy = not rs("hy", true); relayout(); remember(true); C:save_state() end },
           { page_marked() and T("Remove mark", "Zeichen weg") or T("Mark +", "Zeichen +"), function() toggle_mark() end },
           { T("Close", "Schließen"), function() close_book() end } })
  row(5, { { T("Continue reading", "Weiterlesen"), function() overlay = nil end, true } })
end

-- Lesezeichen-Liste
local marks_page = 1
local function draw_marks(g)
  header(g, T("Bookmarks", "Lesezeichen"), function() view = "read"; C:invalidate() end, nil)
  local list = marks_load()
  local rh = 70
  local per = math.max(1, (H - 56 - 64) // rh)
  local pages = math.max(1, math.ceil(#list / per))
  marks_page = math.max(1, math.min(marks_page, pages))
  if #list == 0 then
    g:text(24, 90, W - 48, 120, T("No bookmarks yet.\nSet one in the reading menu (tap the middle) with “Mark +”.", "Noch keine Lesezeichen.\nIm Lesemenü (Mitte antippen) mit „Zeichen +“ setzen."), { font = F(22), wrap = true })
  end
  local y = 60
  for i = (marks_page - 1) * per + 1, math.min(#list, marks_page * per) do
    local m = list[i]
    g:text(24, y + 6, W - 48, 30, m.t or "", { font = F(20, true) })
    g:text(24, y + 38, W - 48, 24, (m.pct or 0) .. " %  ·  " .. (m.k or (T("Chapter ", "Kapitel ") .. m.c)) .. T("  ·  long press: delete", "  ·  lang drücken: löschen"), { font = F(15) })
    g:line(24, y + rh - 1, W - 24, y + rh - 1, { color = 15 })
    if keymode and overlay == nil and focus == i then g:rect(6, y + 2, W - 12, rh - 4, { radius = 10, color = 15, line_width = 3 }) end
    zone(0, y, W, rh, function(long)
      if long then
        table.remove(list, i); marks_save(list); toast(T("Bookmark deleted", "Lesezeichen gelöscht")); C:invalidate()
      else
        view = "read"
        load_chapter(m.c, { pi = m.pi, off = m.off }, 1)
        remember(true)
        C:invalidate("full")
      end
    end, i)
    y = y + rh
  end
  local fy = H - 58
  if marks_page > 1 then button(g, 12, fy + 4, 150, 46, T("‹ back", "‹ zurück"), function() marks_page = marks_page - 1; C:invalidate() end, false, "prev") end
  if marks_page < pages then button(g, W - 162, fy + 4, 150, 46, T("next ›", "weiter ›"), function() marks_page = marks_page + 1; C:invalidate() end, false, "next") end
end

function on_draw(ctx, g)
  W, H = ctx.screen.width, ctx.screen.height
  zones = {}
  if chap and (W ~= laid_w or H ~= laid_h) then relayout() end
  laid_w, laid_h = W, H
  if view == "read" and book and not chap then view = "browse" end
  if view == "nocard" then draw_nocard(g)
  elseif view == "image" then draw_image(g)
  elseif view == "shelf" then draw_shelf(g)
  elseif view == "read" then draw_read(g)
  elseif view == "toc" then draw_toc(g)
  elseif view == "marks" and book then draw_marks(g)
  elseif view == "pick" and pick then draw_pick(g)
  else draw_browse(g) end
  if overlay ~= last_overlay then
    -- neues Fenster: Fokus auf die Hauptaktion (rechts)
    if last_overlay == nil then saved_focus = focus end
    if type(overlay) == "table" then focus = overlay.sheet and 1 or #overlay.buttons
    elseif overlay == "menu" then focus = 13
    else focus = saved_focus or 1 end
    last_overlay = overlay
  end
  if overlay == "menu" then draw_menu(g)
  elseif type(overlay) == "table" and overlay.sheet then draw_sheet(g)
  elseif type(overlay) == "table" then draw_dialog(g) end
end

-- ------------------------------------------------------------------ Eingaben

local function focus_count()
  local n = 0
  for _, z in ipairs(zones) do if type(z.id) == "number" then n = math.max(n, z.id) end end
  return n
end

local function focus_zone()
  for _, z in ipairs(zones) do if z.id == focus then return z end end
end

local function key_move(d)
  if view == "read" and overlay == nil then turn(d); return end
  if view == "image" then step_pic(d); return end
  keymode = true
  if view == "browse" and overlay == nil then
    local per = rows_per_page()
    focus = math.max(1, math.min(#entries, focus + d))
    bpage = (focus - 1) // per + 1
  elseif view == "toc" and overlay == nil then
    local n = #book.toc > 0 and #book.toc or #book.chapters
    focus = math.max(1, math.min(n, focus + d))
    toc_page = (focus - 1) // math.max(1, (H - 56 - 64) // 56) + 1
  else
    local n = focus_count()
    if n > 0 then focus = ((focus - 1 + d) % n) + 1 end
  end
  C:invalidate()
end

local function back()
  if overlay ~= nil then overlay = nil; C:invalidate(); return true end
  if view == "image" then close_pic(); return true end
  if view == "toc" or view == "marks" then view = "read"; C:invalidate(); return true end
  if view == "pick" then
    if pick and pick.cwd ~= "/" then pick.cwd = parent(pick.cwd); refresh_pick() else pick = nil; view = "browse" end
    C:invalidate(); return true
  end
  if view == "browse" and select_mode then select_mode, selected = false, {}; C:invalidate(); return true end
  if view == "read" then close_book(); return true end
  if view == "browse" and cwd ~= "/" then go(parent(cwd)); return true end
  return false
end

function on_input(ctx, ev)
  if ev.type == "pointer" then
    if ev.phase ~= "up" then return false end
    local gst = ev.gesture
    if gst == "back" then return back() end
    if gst == "swipe_left" or gst == "swipe_up" then
      if view == "image" then step_pic(1)
      elseif view == "read" and overlay == nil then turn(1)
      elseif view == "browse" then bpage = bpage + 1; C:invalidate()
      elseif view == "shelf" then shelf_page = shelf_page + 1; release_covers(); C:invalidate()
      elseif view == "toc" then toc_page = toc_page + 1; C:invalidate()
      elseif view == "marks" then marks_page = marks_page + 1; C:invalidate()
      elseif view == "pick" and pick then pick.page = pick.page + 1; C:invalidate() end
      return true
    elseif gst == "swipe_right" or gst == "swipe_down" then
      if view == "image" then step_pic(-1)
      elseif view == "read" and overlay == nil then turn(-1)
      elseif view == "browse" then bpage = math.max(1, bpage - 1); C:invalidate()
      elseif view == "shelf" then shelf_page = math.max(1, shelf_page - 1); release_covers(); C:invalidate()
      elseif view == "toc" then toc_page = math.max(1, toc_page - 1); C:invalidate()
      elseif view == "marks" then marks_page = math.max(1, marks_page - 1); C:invalidate()
      elseif view == "pick" and pick then pick.page = math.max(1, pick.page - 1); C:invalidate() end
      return true
    end
    keymode = false
    local z = hit(ev.x, ev.y)
    if z then
      z.fn(gst == "long")
      C:invalidate()
    end
    return true
  end
  if ev.type == "key" and ev.phase == "up" then
    if ev.key == "back" then return back() end
    if ev.key == "up" or ev.key == "left" then key_move(-1); return true end
    if ev.key == "down" or ev.key == "right" then key_move(1); return true end
    if ev.key == "ok" then
      if view == "read" and overlay == nil then overlay = "menu"; focus = 13; keymode = true; C:invalidate(); return true end
      if view == "image" then pic_info = not pic_info; C:invalidate(); return true end
      if not keymode then keymode = true; C:invalidate(); return true end
      local z = focus_zone()
      if z then z.fn(false); C:invalidate() end
      return true
    end
  end
  return false
end

function on_load(ctx)
  C = ctx
  ctx:set_tick(8000)
  W, H = ctx.screen.width, ctx.screen.height
  if type(ctx.state.fs) ~= "number" then ctx.state.fs = 2 end
  local ok = check_card(false) or check_card(true)
  if ok and type(ctx.state.cwd) == "string" then
    cwd = ctx.state.cwd
    if not ctx.sd:exists(cwd) then cwd = "/" end
    refresh_list()
  end
  -- Menü-Regal nach einem Neustart mit Covern versorgen (aus dem Zwischenspeicher)
  if ok then
    for _, r in ipairs(ctx.shelf:list()) do
      if not r.cover and ctx.sd:exists(cover_file(r.path)) then
        local l = ctx.sd:image(cover_file(r.path), COVER_W, COVER_H)
        if l then ctx.shelf:put(r.path, nil, nil, l); l:release() end
      end
    end
  end
  if ok and not shelf_books then scan_books() end
  local arg = ctx.launch_arg
  if ok and arg == "shelf" then
    view = "shelf"
    watch()
    return
  end
  if ok and type(arg) == "string" and arg:sub(1, 5) == "open:" then
    local p = arg:sub(6)
    if ctx.sd:exists(p) then
      local st = ctx.sd:stat(p)
      return_view = "shelf"
      view = "shelf"
      open_book(p, st and st.size or 0, ext(p) == "epub" and "epub" or "text")
      watch()
      return
    end
  end
  -- zuletzt gelesenes Buch wieder öffnen
  if ok and type(ctx.state.book) == "string" and ctx.sd:exists(ctx.state.book) then
    local st = ctx.sd:stat(ctx.state.book)
    local x = ext(ctx.state.book)
    open_book(ctx.state.book, st and st.size or 0, x == "epub" and "epub" or "text")
  end
  watch()
end

-- Karte gezogen, wieder eingesteckt oder getauscht: alle 2 s nachsehen
local last_ok, last_gen = nil, nil
watch = function()
  -- nur in der Liste bzw. ohne Karte nachsehen; beim Lesen nicht (jede Abfrage bindet die Karte frisch ein)
  if view ~= "browse" and view ~= "nocard" and view ~= "shelf" then return end
  if cover_busy or C.sd:panel_busy() then return end
  local ok, txt, gen = C.sd:status(false)
  ok = ok and true or false
  if ok == last_ok and gen == last_gen then return end
  local first = last_ok == nil
  last_ok, last_gen = ok, gen
  if first then return end
  overlay = nil
  if ok then
    if view == "read" or view == "toc" then
      -- dieselbe Datei auf der (neuen) Karte? sonst zurück zur Liste
      if not (book and C.sd:exists(book.path)) then close_book() else
        local path, kind = book.path, book.kind
        local st = C.sd:stat(path)
        open_book(path, st and st.size or 0, kind == "epub" and "epub" or "text")
      end
    end
    shelf_books = nil
    release_covers()
    if view == "shelf" then C:invalidate("full"); return end
    if view ~= "read" then
      if view == "image" then release_pic() end
      view = "browse"
      if not C.sd:exists(cwd) then cwd = "/" end
      bpage, focus = 1, 1
      refresh_list()
      toast(T("SD card detected", "SD-Karte erkannt"))
    end
  else
    if view == "read" or view == "toc" then remember(true) end
    if view == "image" then release_pic() end
    book, chap = nil, nil
    view = "nocard"
    list_err = txt
  end
  C:invalidate("full")
end

function on_tick(ctx, dt) watch() end

function on_resume(ctx)
  if view == "read" and chap then relayout() end
end

function on_leave(ctx)
  remember(true)
end
