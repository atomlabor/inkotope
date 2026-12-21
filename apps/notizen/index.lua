-- Notizen & To-Do – kurze Notizen und Checklisten auf der reTerminal Sticky.
-- Liegen im Gerät; steckt eine SD-Karte, landet zusätzlich alles als Textdatei in /notizen.
-- atomlabor.de

local C
local zones = {}
local function T(en, de) return (C and C.i18n and C.i18n.locale == "de") and de or en end
local tab = "notes"        -- notes | todo
local view = "list"        -- list | note | edit
local page = 1
local todo_page = 1
local cur = nil            -- offene Notiz (Index in liste)
local liste = {}           -- { {id, t, d, f, text}, ... } neueste zuerst
local todos = {}           -- { {id, text, done}, ... }
local loeschen_frage = false
local edit_text = ""
local edit_idx = nil       -- nil = neuer Eintrag, Zahl = bestehender Eintrag
local edit_kind = "note"   -- note | todo
local pin = ""             -- "" | "todo" | id einer Notiz: an der Uhrseite angeheftet

local function zone(x, y, w, h, fn) zones[#zones + 1] = { x = x, y = y, w = w, h = h, fn = fn } end

local function hid_verbunden()
  if not C then return false end
  if type(C.pref_get) == "function" then
    local ok, v = pcall(function() return C:pref_get("ble_hid") end)
    if ok and v == "1" then return true end
  end
  if type(C.prefs) == "table" and type(C.prefs.get) == "function" then
    local ok, v = pcall(function() return C.prefs:get("ble_hid") end)
    if ok and v == "1" then return true end
  end
  if type(C.ble) == "table" and type(C.ble.connected) == "function" then
    local ok, res = pcall(function() return C.ble:connected() end)
    if ok and res then return true end
  end
  return false
end

-- ---------- An die Uhr heften
local function pin_aktualisieren()
  if not C.clock_pin then return end
  local txt, art = "", ""
  if pin == "todo" then
    local t, offen = { T("To-do", "To-Do") }, 0
    for _, item in ipairs(todos) do
      if not item.done then offen = offen + 1; t[#t + 1] = "• " .. tostring(item.text or "") end
    end
    if offen == 0 then t[#t + 1] = T("All done", "Alles erledigt") end
    txt, art = table.concat(t, "\n"), "todo"
  elseif pin ~= "" then
    for _, n in ipairs(liste) do
      if n.id == pin then txt, art = tostring(n.text or ""), "note"; break end
    end
    if txt == "" then pin = "" end   -- angeheftete Notiz gelöscht
  end
  C.clock_pin:set(txt, art)
  C.storage:write("pin", pin)
end

local function anheften(was)
  pin = (pin == was) and "" or was
  pin_aktualisieren()
end

-- To-Dos aus /notizen/todos.txt übernehmen, wenn die Datei woanders (z. B. im Browser) geändert wurde
local function todos_von_sd()
  if not C.sd or not C.sd:available() then return end
  local s = C.sd:read("/notizen/todos.txt")
  if type(s) ~= "string" then return end
  if s == (C.storage:read("todos_sd") or "") then return end
  local alt = {}
  for _, item in ipairs(todos) do alt[item.text] = item.id end
  local neu = {}
  for roh in (s .. "\n"):gmatch("([^\n]*)\n") do
    local zeile = roh:gsub("\r", "")
    local x, rest = zeile:match("^%s*%[([ xX])%]%s*(.*)$")
    local text = (rest or zeile):gsub("^%s+", ""):gsub("%s+$", "")
    if text ~= "" then
      neu[#neu + 1] = { id = alt[text] or string.format("%08x", math.random(0, 0x7fffffff)), text = text,
                        done = (x == "x" or x == "X") }
    end
  end
  todos = neu
  C.storage:write("todos", C.json.encode(todos))
  C.storage:write("todos_sd", s)
end

local function laden()
  local s = C.storage:read("liste")
  local ok, t = pcall(C.json.decode, s or "[]")
  liste = (ok and type(t) == "table") and t or {}

  local ts = C.storage:read("todos")
  local tok, tt = pcall(C.json.decode, ts or "[]")
  todos = (tok and type(tt) == "table") and tt or {}
  pin = C.storage:read("pin") or ""
  todos_von_sd()
  pin_aktualisieren()
end

local function sichern()
  C.storage:write("liste", C.json.encode(liste))
  pin_aktualisieren()
end

local function auf_sd_todos()
  if not C.sd or not C.sd:available() then return end
  C.sd:mkdir("/notizen")
  local out = {}
  for _, item in ipairs(todos) do
    out[#out + 1] = (item.done and "[x] " or "[ ] ") .. tostring(item.text or "")
  end
  local s = table.concat(out, "\n")
  C.sd:write("/notizen/todos.txt", s)
  C.storage:write("todos_sd", s)
end

local function sichern_todos()
  C.storage:write("todos", C.json.encode(todos))
  auf_sd_todos()
  pin_aktualisieren()
end

local function zeit_text(n) return n.d or "" end

local function auf_sd(n)
  if not C.sd or not C.sd:available() then return end
  C.sd:mkdir("/notizen")
  local name = string.format("/notizen/%s_%s.txt", n.f or "notiz", n.id)
  C.sd:write(name, n.text)
end

-- Zeitstempel setzen: t (Sekunden), d (Anzeige), f (für den Dateinamen)
local function stempeln(n)
  local d = C.clock:now()
  n.t = d.epoch
  n.d = (C.i18n.locale == "de") and string.format("%02d.%02d.%04d · %02d:%02d", d.day, d.month, d.year, d.hour, d.min)
    or string.format("%04d-%02d-%02d · %02d:%02d", d.year, d.month, d.day, d.hour, d.min)
  n.f = string.format("%04d-%02d-%02d_%02d%02d%02d", d.year, d.month, d.day, d.hour, d.min, d.sec)
end

local function speichern_editor()
  local text = edit_text or ""
  if edit_kind == "todo" then
    local clean = text:gsub("[\r\n]+", " "):gsub("^%s+", ""):gsub("%s+$", "")
    if clean ~= "" then
      table.insert(todos, 1, { id = string.format("%08x", math.random(0, 0x7fffffff)), text = clean, done = false })
      sichern_todos()
      todo_page = 1
    end
    tab = "todo"
    view = "list"
  elseif edit_idx and liste[edit_idx] then
    local n = liste[edit_idx]
    n.text = text
    stempeln(n)
    table.remove(liste, edit_idx)
    table.insert(liste, 1, n)
    cur = 1
    sichern()
    auf_sd(n)
    view = "note"
  else
    if text:match("%S") then
      local n = { id = string.format("%08x", math.random(0, 0x7fffffff)), text = text }
      stempeln(n)
      table.insert(liste, 1, n)
      sichern()
      auf_sd(n)
      page = 1
    end
    view = "list"
  end
  edit_text = ""
  edit_idx = nil
  edit_kind = "note"
end

local function neue_notiz(start)
  if hid_verbunden() then
    edit_kind = "note"
    edit_idx = nil
    edit_text = start or ""
    view = "edit"
    if C then C:invalidate() end
    return
  end
  C.input:text({ title = T("New note", "Neue Notiz"), text = start, multiline = true, max_bytes = 4000, ok_label = T("Save", "Sichern") },
    function(ctx, text)
      if text and text:match("%S") then
        local n = { id = string.format("%08x", math.random(0, 0x7fffffff)), text = text }
        stempeln(n)
        table.insert(liste, 1, n)
        sichern()
        auf_sd(n)
        page = 1
      end
      ctx:invalidate()
    end)
end

local function neues_todo(start)
  if hid_verbunden() then
    edit_kind = "todo"
    edit_idx = nil
    edit_text = start or ""
    view = "edit"
    if C then C:invalidate() end
    return
  end
  C.input:text({ title = T("New to-do item", "Neuer To-Do-Punkt"), text = start, multiline = false, max_bytes = 300, ok_label = T("Save", "Sichern") },
    function(ctx, text)
      if text and text:match("%S") then
        local clean = text:gsub("[\r\n]+", " "):gsub("^%s+", ""):gsub("%s+$", "")
        table.insert(todos, 1, { id = string.format("%08x", math.random(0, 0x7fffffff)), text = clean, done = false })
        sichern_todos()
        todo_page = 1
      end
      ctx:invalidate()
    end)
end

local function bearbeiten(i)
  local n = liste[i]
  if not n then return end
  if hid_verbunden() then
    edit_kind = "note"
    edit_idx = i
    edit_text = n.text or ""
    view = "edit"
    if C then C:invalidate() end
    return
  end
  C.input:text({ title = T("Edit note", "Notiz bearbeiten"), text = n.text, multiline = true, max_bytes = 4000, ok_label = T("Save", "Sichern") },
    function(ctx, text)
      if text then
        n.text = text
        stempeln(n)
        table.remove(liste, i)
        table.insert(liste, 1, n)
        cur = 1
        sichern()
        auf_sd(n)
      end
      ctx:invalidate()
    end)
end

local function knopf(g, x, y, w, h, text, fn, dunkel)
  g:rect(x, y, w, h, { radius = 12, line_width = 2, fill = dunkel and true or nil })
  g:text(x, y, w, h, text, { font = C.fonts:size(20, { bold = true }), align = "center", valign = "middle", color = dunkel and 0 or 15 })
  zone(x, y, w, h, fn)
end

local function erste_zeile(t)
  local z = t:match("^%s*([^\n]+)") or ""
  return z
end

local function draw_top_tabs(g, W, m)
  local bw_add = W > 500 and 164 or 136
  local tab_area = W - 2 * m - bw_add - 10
  local tw = (tab_area - 8) // 2
  knopf(g, m, m, tw, 48, T("Notes", "Notizen"), function() tab = "notes"; view = "list" end, tab == "notes")
  knopf(g, m + tw + 8, m, tw, 48, string.format(T("To-do (%d)", "To-Do (%d)"), #todos), function() tab = "todo"; view = "list" end, tab == "todo")
  if tab == "todo" then
    knopf(g, W - m - bw_add, m, bw_add, 48, T("+ Item", "+ Punkt"), function() neues_todo("") end, true)
  else
    knopf(g, W - m - bw_add, m, bw_add, 48, T("+ Note", "+ Notiz"), function() neue_notiz("") end, true)
  end
end

local function draw_list(g, W, H)
  local m = 12
  draw_top_tabs(g, W, m)
  local top = m + 62
  if #liste == 0 then
    local hinweis = hid_verbunden()
      and T("No notes yet. Just type on your Bluetooth keyboard, or tap “+ Note” at the top.", "Noch keine Notizen. Tippe auf der BT-Tastatur oder oben auf „+ Notiz“ (ohne On-Screen-Tastatur).")
      or  T("No notes yet. Tap “+ Note” at the top – the on-screen keyboard does English (QWERTY) and German (QWERTZ), switch with the EN/DE key.", "Noch keine Notizen. Tippe oben auf „+ Notiz“ – die Bildschirmtastatur kann Deutsch (QWERTZ) und Englisch (Taste DE/EN).")
    g:text(m, top + 24, W - 2 * m, 130, hinweis, { font = C.fonts:size(20), wrap = true })
    return
  end
  local rh = 90
  local fuss = 48
  local proseite = math.max(1, (H - top - fuss) // (rh + 8))
  local seiten = math.max(1, (#liste + proseite - 1) // proseite)
  if page > seiten then page = seiten end
  local tf = C.fonts:size(22, { bold = true })
  local sf = C.fonts:size(17)
  for k = 1, proseite do
    local i = (page - 1) * proseite + k
    local n = liste[i]
    if not n then break end
    local y = top + (k - 1) * (rh + 8)
    g:rect(m, y, W - 2 * m, rh, { radius = 12, line_width = 2 })
    g:text(m + 16, y + 10, W - 2 * m - 32, 30, erste_zeile(n.text), { font = tf })
    local rest = n.text:gsub("^%s*[^\n]*\n?", ""):gsub("\n", " ")
    if rest ~= "" then g:text(m + 16, y + 40, W - 2 * m - 32, 24, rest, { font = sf }) end
    g:text(m + 16, y + rh - 24, zeit_text(n) .. (pin == n.id and T("  ·  on the clock", "  ·  an der Uhr") or ""), { font = C.fonts:size(15, pin == n.id and { bold = true } or nil) })
    zone(m, y, W - 2 * m, rh, function() cur = i; view = "note"; loeschen_frage = false end)
  end
  if seiten > 1 then
    local y = H - fuss + 2
    g:text(m, y, W - 2 * m, 40, string.format(T("Page %d of %d · swipe to turn", "Seite %d von %d · wischen zum Blättern"), page, seiten),
      { font = C.fonts:size(17), align = "center", valign = "middle" })
  end
end

local function draw_todos(g, W, H)
  local m = 12
  draw_top_tabs(g, W, m)
  local top = m + 62
  local has_done = false
  for _, item in ipairs(todos) do
    if item.done then has_done = true; break end
  end

  if #todos == 0 then
    local hinweis = hid_verbunden()
      and T("No to-dos. Type on your Bluetooth keyboard or tap “+ Item” at the top.", "Keine To-Dos. Tippe auf der BT-Tastatur oder oben auf „+ Punkt“.")
      or  T("No to-dos. Tap “+ Item” at the top for your first entry.", "Keine To-Dos. Tippe oben auf „+ Punkt“ für deinen ersten Eintrag.")
    g:text(m, top + 24, W - 2 * m, 120, hinweis, { font = C.fonts:size(20), wrap = true })
    return
  end

  local fuss = 62
  local rh = 58
  local proseite = math.max(1, (H - top - fuss) // (rh + 8))
  local seiten = math.max(1, (#todos + proseite - 1) // proseite)
  if todo_page > seiten then todo_page = seiten end
  local tf = C.fonts:size(20, { bold = true })
  local tf_done = C.fonts:size(19)

  for k = 1, proseite do
    local i = (todo_page - 1) * proseite + k
    local item = todos[i]
    if not item then break end
    local y = top + (k - 1) * (rh + 8)
    g:rect(m, y, W - 2 * m, rh, { radius = 12, line_width = 2 })
    -- Checkbox links [ ] oder [X]
    local cbx, cby, cbs = m + 14, y + (rh - 30) // 2, 30
    if item.done then
      g:rect(cbx, cby, cbs, cbs, { radius = 6, fill = true })
      g:line(cbx + 7, cby + 15, cbx + 13, cby + 22, { color = 0, line_width = 3 })
      g:line(cbx + 13, cby + 22, cbx + 23, cby + 8, { color = 0, line_width = 3 })
    else
      g:rect(cbx, cby, cbs, cbs, { radius = 6, line_width = 2 })
    end
    local tx = cbx + cbs + 14
    local tw = W - m - tx - 14
    g:text(tx, y, tw, rh, tostring(item.text or ""), { font = item.done and tf_done or tf, valign = "middle" })
    if item.done then
      local mid_y = y + rh // 2
      g:line(tx, mid_y, tx + math.min(tw, tf_done:measure(tostring(item.text or ""))), mid_y, { line_width = 2 })
    end
    zone(m, y, W - 2 * m, rh, function()
      item.done = not item.done
      sichern_todos()
    end)
  end

  local hw = (W - 2 * m - 10) // 2
  knopf(g, m, H - 54, hw, 46, pin == "todo" and T("Unpin from clock", "Von Uhr lösen") or T("Pin to clock", "An Uhr heften"), function() anheften("todo") end, pin == "todo")
  if has_done then
    knopf(g, m + hw + 10, H - 54, W - 2 * m - hw - 10, 46, T("Remove done", "Erledigte entfernen"), function()
      local kept = {}
      for _, itm in ipairs(todos) do
        if not itm.done then kept[#kept + 1] = itm end
      end
      todos = kept
      sichern_todos()
    end, false)
  elseif seiten > 1 then
    g:text(m + hw + 10, H - 54, W - 2 * m - hw - 10, 46, string.format(T("Page %d/%d", "Seite %d/%d"), todo_page, seiten),
      { font = C.fonts:size(17), align = "center", valign = "middle" })
  end
end

local function draw_note(g, W, H)
  local n = liste[cur]
  if not n then view = "list"; return draw_list(g, W, H) end
  local m = 12
  knopf(g, m, m, 130, 48, T("‹ List", "‹ Liste"), function() view = "list" end)
  g:text(m + 146, m, W - 2 * m - 146, 48, zeit_text(n), { font = C.fonts:size(19), valign = "middle" })
  local fuss = 70
  g:text(m + 4, m + 64, W - 2 * m - 8, H - m - 64 - fuss, n.text, { font = C.fonts:size(26), wrap = true })
  local y = H - fuss + 10
  local bw = (W - 2 * m - 10) // 2
  if loeschen_frage then
    knopf(g, m, y, bw, 52, T("Really delete", "Wirklich löschen"), function()
      table.remove(liste, cur); sichern(); view = "list"; loeschen_frage = false
    end, true)
    knopf(g, m + bw + 10, y, bw, 52, T("Keep", "Behalten"), function() loeschen_frage = false end)
  else
    local b3 = (W - 2 * m - 20) // 3
    knopf(g, m, y, b3, 52, T("Edit", "Bearbeiten"), function() bearbeiten(cur) end, true)
    knopf(g, m + b3 + 10, y, b3, 52, pin == n.id and T("Unpin from clock", "Von Uhr lösen") or T("Pin to clock", "An Uhr heften"), function() anheften(n.id) end, pin == n.id)
    knopf(g, m + 2 * (b3 + 10), y, b3, 52, T("Delete", "Löschen"), function() loeschen_frage = true end)
  end
end

-- Direkter Editor ohne On-Screen-Tastatur bei aktiver BLE-HID-Tastatur (nur Speichern & Abbrechen aktiv)
local function draw_hid_edit(g, W, H)
  local m = 12
  local titel = (edit_kind == "todo") and T("New to-do item (BT keyboard)", "Neuer To-Do-Punkt (BT-Tastatur)")
    or (edit_idx and T("Edit note (BT keyboard)", "Notiz bearbeiten (BT-Tastatur)") or T("New note (BT keyboard)", "Neue Notiz (BT-Tastatur)"))
  g:text(m, m + 8, W - 2 * m, 36, titel, { font = C.fonts:size(22, { bold = true }) })
  local fuss = 70
  local box_y = m + 50
  local box_h = math.max(120, H - box_y - fuss - 8)
  g:rect(m, box_y, W - 2 * m, box_h, { radius = 12, line_width = 2 })
  local shown = edit_text .. "▌"
  g:text(m + 14, box_y + 12, W - 2 * m - 28, box_h - 24, shown, { font = C.fonts:size(24), wrap = true })

  local y = H - fuss + 10
  local bw = (W - 2 * m - 10) // 2
  knopf(g, m, y, bw, 52, T("Save", "Speichern"), speichern_editor, true)
  knopf(g, m + bw + 10, y, bw, 52, T("Cancel", "Abbrechen"), function()
    local was_edit = (edit_kind == "note" and edit_idx ~= nil)
    edit_text = ""
    edit_idx = nil
    edit_kind = "note"
    view = was_edit and "note" or "list"
  end, false)
end

function on_draw(ctx, g)
  zones = {}
  local W, H = ctx.screen.width, ctx.screen.height
  if view == "edit" then
    draw_hid_edit(g, W, H)
  elseif tab == "todo" then
    draw_todos(g, W, H)
  elseif view == "note" then
    draw_note(g, W, H)
  else
    draw_list(g, W, H)
  end
end

function on_input(ctx, ev)
  if ev.type == "key" then
    if view == "edit" then
      if ev.phase == "down" then
        if ev.key == "backspace" then
          if #edit_text > 0 then
            edit_text = edit_text:gsub("[\0-\127\194-\244][\128-\191]*$", "")
            ctx:invalidate()
          end
          return true
        elseif ev.key == "enter" then
          if edit_kind == "todo" then
            speichern_editor()
          else
            edit_text = edit_text .. "\n"
          end
          ctx:invalidate()
          return true
        elseif ev.key == "space" then
          edit_text = edit_text .. " "
          ctx:invalidate()
          return true
        elseif C.input and C.input.ist_zeichen and C.input:ist_zeichen(ev.key) then
          if #edit_text < 4000 then
            edit_text = edit_text .. ev.key
            ctx:invalidate()
          end
          return true
        end
      end
      if ev.phase == "up" and ev.key == "back" then
        speichern_editor()
        ctx:invalidate()
        return true
      end
      return false
    end

    if ev.phase == "up" and ev.key == "back" and view == "note" then view = "list"; ctx:invalidate(); return true end
    if ev.phase == "up" and (ev.key == "down" or ev.key == "up") and view == "list" then
      if tab == "todo" then
        todo_page = math.max(1, todo_page + (ev.key == "down" and 1 or -1))
      else
        page = math.max(1, page + (ev.key == "down" and 1 or -1))
      end
      ctx:invalidate(); return true
    end
    -- Bluetooth-Tastatur: in der Liste startet Tippen direkt einen neuen Eintrag (ohne On-Screen-Tastatur)
    if ev.phase == "down" and view == "list" and (ev.key == "space" or ev.key == "enter" or (C.input and C.input:ist_zeichen(ev.key))) then
      local ch = ev.key == "space" and " " or (ev.key == "enter" and "" or ev.key)
      if tab == "todo" then neues_todo(ch) else neue_notiz(ch) end
      return true
    end
    -- Pfeiltasten in der Notizansicht: zurück zur Liste mit links
    if ev.phase == "down" and view == "note" and ev.key == "left" then view = "list"; ctx:invalidate(); return true end
    return false
  end
  if ev.type ~= "pointer" or ev.phase ~= "up" then return false end
  if view == "list" and (ev.gesture == "swipe_left" or ev.gesture == "swipe_up") then
    if tab == "todo" then todo_page = todo_page + 1 else page = page + 1 end
    ctx:invalidate(); return true
  end
  if view == "list" and (ev.gesture == "swipe_right" or ev.gesture == "swipe_down") then
    if tab == "todo" then todo_page = math.max(1, todo_page - 1) else page = math.max(1, page - 1) end
    ctx:invalidate(); return true
  end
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
  laden()
  -- Antippen der Karte auf der Uhrseite öffnet das Angeheftete
  if ctx.launch_arg == "pin" then
    if pin == "todo" then tab = "todo"; view = "list"
    elseif pin ~= "" then
      for i, n in ipairs(liste) do if n.id == pin then cur = i; tab = "notes"; view = "note" end end
    end
  end
end

function on_resume(ctx)
  todos_von_sd()
  pin_aktualisieren()
  ctx:invalidate()
end
