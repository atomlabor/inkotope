-- ---------------------------------------------------------------- Texteingabe
-- ctx.input:text({title, text, max_bytes, secret, multiline, hint}, fn(ctx, text))
-- Bildschirmtastatur (Deutsch QWERTZ mit ä ö ü ß, Englisch QWERTY, Ziffern und Zeichen).
-- Liegt über der App, solange sie offen ist; fn bekommt den Text, bei Abbruch nil.
-- Tastenraster nach Sticky OS (MIT, github.com/Sticky-OS/sticky-os).
local Eingabe
do
  local E = {}
  local kb = nil
  local function T(en, de) return ctx.i18n.locale == "de" and de or en end

  -- ---------- Text (UTF-8)
  local function weg(t)
    if t == "" then return t end
    local o = uoff(t, -1)
    return o and t:sub(1, o - 1) or t:sub(1, -2)
  end
  local GROSS = { ["ä"] = "Ä", ["ö"] = "Ö", ["ü"] = "Ü" }
  local function gross(c)
    if GROSS[c] then return GROSS[c] end
    return c:upper()
  end
  local function satzanfang(t)
    if t == "" or t:sub(-1) == "\n" then return true end
    return t:match("[%.!?]%s+$") ~= nil
  end
  local function gross_jetzt() return kb.shift > 0 or (kb.caps_auto and satzanfang(kb.text)) end

  local function lang()
    local l = sys.pref_get("kb_lang")
    if l ~= "en" and l ~= "de" then l = ctx.i18n.locale end   -- nie gewählt: wie die Oberfläche
    return l
  end

  local function neu_zeichnen(sofort)
    if kb.timer then ctx:cancel(kb.timer); kb.timer = nil end
    if sofort then dirty = true; return end
    kb.timer = ctx:after(220, function()
      if kb then kb.timer = nil end
      dirty = true
    end)
  end

  local function anfuegen(c)
    if kb.max and #kb.text + #c > kb.max then kb.note = T("Text is full", "Text ist voll"); return end
    kb.text = kb.text .. c
    kb.note = nil
  end

  local function tippe(c)
    if c:match("^%a$") or GROSS[c] then
      if gross_jetzt() then c = gross(c) end
      if kb.shift == 1 then kb.shift = 0 end
    end
    anfuegen(c)
  end

  local function schliessen(ok)
    local k = kb
    kb = nil
    if k.timer then ctx:cancel(k.timer) end
    dirty = true
    if k.fn then k.fn(ctx, ok and k.text or nil) end
  end

  -- ---------- Tastenreihen
  local REIHEN = {
    de = { "qwertzuiopü", "asdfghjklöä", "yxcvbnmß" },
    en = { "qwertyuiop", "asdfghjkl", "zxcvbnm" },
    sym = { "1234567890", "@#&-+()/:\"", "?!';%*=" },
    sym2 = { "[]{}<>^~|\\", "€$_`@#&+§", "°-/:;%" },
  }
  local function zeichen(s)
    local t = {}
    for _, c in utf8.codes(s) do t[#t + 1] = utf8.char(c) end
    return t
  end

  -- BT-Tastatur verbunden? Dann nur Textfeld + Leiste mit Speichern (Bildschirmtastatur auf Wunsch)
  local function nur_leiste()
    return kb.osk ~= true and sys.pref_get("ble_hid") == "1"
  end

  local function layout(w, h)
    local L = { keys = {} }
    if nur_leiste() then
      local bh = w >= h and 60 or 70
      L.rh = bh
      L.fy = 56
      L.ktop = h - 6 - bh
      L.fh = L.ktop - 8 - L.fy
      if not kb.multiline then L.fh = min(L.fh, 96) end
      local yb = h - 6 - bh
      local bw = (w - 8 - 2 * 6) // 3
      L.keys[1] = { x = 4, y = yb, w = bw, h = bh - 6, code = "osk", label = T("On-screen keys", "Bildschirmtastatur") }
      L.keys[2] = { x = 4 + bw + 6, y = yb, w = bw, h = bh - 6, code = "info", label = T("BT keyboard active", "BT-Tastatur aktiv") }
      L.keys[3] = { x = 4 + 2 * (bw + 6), y = yb, w = w - 8 - 2 * (bw + 6), h = bh - 6, code = "ok", label = kb.ok_label }
      L.kompakt = true
      return L
    end
    local rh = min(w >= h and 88 or 108, (h - 8 - 56 - 70 - 8) // 4)
    L.rh = rh
    L.ktop = h - 6 - 4 * rh
    L.fy = 56
    L.fh = L.ktop - 8 - L.fy
    if not kb.multiline then L.fh = min(L.fh, 96) end
    local function key(x, y, kw, kh, code, label)
      L.keys[#L.keys + 1] = { x = x, y = y, w = kw, h = kh, code = code, label = label }
    end
    local M, GAP = 4, 6
    local kh = rh - GAP
    -- untere Reihe (Zwanzigstel der Breite)
    local unten = { { kb.mode == "abc" and "sym" or "abc", 3, kb.mode == "abc" and "?123" or "ABC" }, { ",", 2, "," } }
    unten[#unten + 1] = { " ", kb.multiline and 5 or 7, "" }
    if kb.multiline then unten[#unten + 1] = { "\n", 2, T("Enter", "Neu") } end
    unten[#unten + 1] = { "lang", 2, kb.lang == "de" and "DE" or "EN" }
    unten[#unten + 1] = { ".", 2, "." }
    unten[#unten + 1] = { "ok", 4, kb.ok_label }
    local px = function(i, n) return M + i * (w - 2 * M) // n end
    local acc = 0
    local yb = h - 6 - rh
    for _, u in ipairs(unten) do
      key(px(acc, 20) + GAP // 2, yb, px(acc + u[2], 20) - px(acc, 20) - GAP, kh, u[1], u[3])
      acc = acc + u[2]
    end
    local src = kb.mode == "abc" and REIHEN[kb.lang] or REIHEN[kb.mode]
    local rows = { zeichen(src[1]), zeichen(src[2]), zeichen(src[3]) }
    local cols = max(10, #rows[1], #rows[2], #rows[3] + 2)
    local H2 = 2 * cols
    for r = 1, 2 do
      local n = #rows[r]
      for i, c in ipairs(rows[r]) do
        local a = cols - n + 2 * (i - 1)
        key(px(a, H2) + GAP // 2, L.ktop + (r - 1) * rh, px(a + 2, H2) - px(a, H2) - GAP, kh, c)
      end
    end
    local n3 = #rows[3]
    local side = min(3, cols - n3)
    local y3 = L.ktop + 2 * rh
    key(px(0, H2) + GAP // 2, y3, px(side, H2) - px(0, H2) - GAP, kh, kb.mode == "abc" and "shift" or (kb.mode == "sym" and "sym2" or "sym"),
        kb.mode == "sym" and "#+=" or (kb.mode == "sym2" and "123" or nil))
    for i, c in ipairs(rows[3]) do
      local a = cols - n3 + 2 * (i - 1)
      key(px(a, H2) + GAP // 2, y3, px(a + 2, H2) - px(a, H2) - GAP, kh, c)
    end
    key(px(H2 - side, H2) + GAP // 2, y3, px(H2, H2) - px(H2 - side, H2) - GAP, kh, "\b")
    return L
  end

  -- ---------- Zeichnen
  local function pfeil_hoch(x, y, s, c, voll)
    local pts = { x, y - s, x + s, y, x + s // 2, y, x + s // 2, y + s, x - s // 2, y + s, x - s // 2, y, x - s, y }
    if voll then g:polygon(pts, { fill = true, color = c })
    else
      pts[#pts + 1] = pts[1]; pts[#pts + 1] = pts[2]
      g:polyline(pts, { color = c, line_width = 2 })
    end
  end
  local function rueck(x, y, s, c)
    local pts = { x - s, y, x - s // 2, y - s * 2 // 3, x + s, y - s * 2 // 3, x + s, y + s * 2 // 3, x - s // 2, y + s * 2 // 3 }
    pts[#pts + 1] = pts[1]; pts[#pts + 1] = pts[2]
    g:polyline(pts, { color = c, line_width = 2 })
    g:line(x - 2, y - s // 3, x + s // 2 + 2, y + s // 3, { color = c, line_width = 2 })
    g:line(x - 2, y + s // 3, x + s // 2 + 2, y - s // 3, { color = c, line_width = 2 })
  end

  function E.draw()
    local w, h = sys.screen()
    g:clear(0)
    local L = layout(w, h)
    kb.L = L
    -- Kopf: Titel, rechts Abbrechen (und Zeigen bei Passwörtern)
    local tf = pick_font(22, true)
    local bf = pick_font(19, true)
    local abw = 140
    g:rect(w - abw - 8, 8, abw, 40, { radius = 10, line_width = 2 })
    g:text(w - abw - 8, 8, abw, 40, T("Cancel", "Abbrechen"), { font = bf, align = "center", valign = "middle" })
    local rx = w - abw - 16
    if kb.secret then
      g:rect(rx - 120, 8, 120, 40, { radius = 10, line_width = 2, fill = kb.reveal and true or nil })
      g:text(rx - 120, 8, 120, 40, kb.reveal and T("Hide", "Verbergen") or T("Show", "Zeigen"), { font = bf, align = "center", valign = "middle", color = kb.reveal and 0 or 15 })
      rx = rx - 128
    end
    local titel = kb.title or T("Input", "Eingabe")
    if sys.measure(tf.idx, titel) > rx - 20 then tf = pick_font(17, true) end
    g:text(12, 8, rx - 20, 40, titel, { font = tf, valign = "middle", wrap = true })
    -- Textfeld
    g:rect(6, L.fy, w - 12, L.fh, { radius = 12, line_width = 2 })
    local ff = pick_font(L.fh >= 90 and 28 or 24, false)
    local shown = kb.text
    if kb.secret and not kb.reveal then shown = string.rep("•", ulen(kb.text) or #kb.text) end
    if shown == "" and kb.hint then
      local hf = pick_font(19, false)
      g:text(40, L.fy + 10, w - 60, L.fh - 16, kb.hint, { font = hf, wrap = true })
    end
    local lines = wrap(ff, shown .. "|", w - 44)
    local lh = ff.height + 2
    local fit = max(1, (L.fh - 12) // lh)
    local from = max(1, #lines - fit + 1)
    local y = L.fy + 6
    for i = from, #lines do
      sys.text(ff.idx, 22, y, lines[i], 1)
      y = y + lh
    end
    if kb.note then
      local nf = pick_font(15, true)
      local nw = sys.measure(nf.idx, kb.note) + 20
      g:rect(w - 14 - nw, L.fy + L.fh - 30, nw, 24, { radius = 8, fill = true })
      g:text(w - 14 - nw, L.fy + L.fh - 30, nw, 24, kb.note, { font = nf, align = "center", valign = "middle", color = 0 })
    end
    -- Tasten
    local kf = pick_font(L.rh >= 70 and 28 or 24, false)
    local kfs = pick_font(19, true)
    for _, k in ipairs(L.keys) do
      local inv = (k.code == "shift" and kb.shift > 0) or k.code == "ok"
      if k.code ~= "info" then
        g:rect(k.x, k.y, k.w, k.h, { radius = 10, line_width = 2, fill = inv and true or nil })
      end
      local c = inv and 0 or 15
      local cx, cy = k.x + k.w // 2, k.y + k.h // 2
      if k.code == "shift" then
        pfeil_hoch(cx, cy - 2, 12, c, kb.shift == 2)
        if kb.shift == 2 then g:line(cx - 12, cy + 16, cx + 12, cy + 16, { color = c, line_width = 3 }) end
      elseif k.code == "\b" then
        rueck(cx, cy, 14, c)
      else
        local lab = k.label
        if not lab then
          lab = k.code
          if kb.mode == "abc" and gross_jetzt() then lab = gross(lab) end
        end
        local f = kf
        if (ulen(lab) or #lab) > 1 then
          f = kfs
          for _, px in ipairs({ 19, 17, 15, 13 }) do
            f = pick_font(px, true)
            if sys.measure(f.idx, lab) <= k.w - 8 then break end
          end
        end
        g:text(k.x, k.y, k.w, k.h, lab, { font = f, align = "center", valign = "middle", color = c })
      end
    end
  end

  -- ---------- Eingaben
  local function in_box(k, x, y) return x >= k.x and x < k.x + k.w and y >= k.y and y < k.y + k.h end

  local function taste(code, lang_druck)
    if code == "ok" then schliessen(true); return end
    if code == "info" then return end
    if code == "osk" then kb.osk = true; neu_zeichnen(true); return end
    if code == "shift" then
      local jetzt = sys.millis()
      if kb.shift == 1 and jetzt - (kb.shift_t or 0) < 600 then kb.shift = 2
      elseif kb.shift > 0 then kb.shift = 0
      else kb.shift = 1 end
      kb.shift_t = jetzt
      neu_zeichnen(true)
      return
    end
    if code == "\b" then
      if lang_druck then kb.text = "" else kb.text = weg(kb.text) end
      kb.note = nil
      neu_zeichnen()
      return
    end
    if code == "sym" or code == "sym2" or code == "abc" then
      kb.mode = code
      neu_zeichnen(true)
      return
    end
    if code == "lang" and lang_druck and sys.pref_get("ble_hid") == "1" then
      kb.osk = false; neu_zeichnen(true); return
    end
    if code == "lang" then
      kb.lang = kb.lang == "de" and "en" or "de"
      sys.pref_set("kb_lang", kb.lang)
      neu_zeichnen(true)
      return
    end
    tippe(code)
    if kb.mode ~= "abc" and code == " " then kb.mode = "abc" end
    neu_zeichnen()
  end

  function E.input(ev)
    if ev.type == "key" then
      local k = ev.key or ""
      -- Bluetooth-Tastatur: die Firmware liefert fertige Zeichen (UTF-8) oder Tastennamen
      if k == "space" or k == "enter" or k == "backspace" or k == "delete" or k == "tab" or E.ist_zeichen(k) then
        if ev.phase ~= "down" then return true end
        if k == "space" then anfuegen(" ")
        elseif k == "tab" then anfuegen("  ")
        elseif k == "backspace" or k == "delete" then kb.text = weg(kb.text)
        elseif k == "enter" then
          if kb.multiline then anfuegen("\n") else schliessen(true); return true end
        else anfuegen(k) end
        if kb.shift == 1 then kb.shift = 0 end
        neu_zeichnen()
        return true
      end
      if k == "left" or k == "right" or k == "esc" then return true end
      if ev.phase ~= "up" then return true end
      if k == "back" then schliessen(false)
      elseif k == "ok" then schliessen(true) end
      return true
    end
    if ev.type ~= "pointer" or ev.phase ~= "up" then return true end
    local L = kb.L
    if not L then return true end
    local w = sys.screen()
    local sx, sy = ev.x, ev.y
    if ev.points then sx, sy = ev.points[1], ev.points[2] end
    -- Kopfknöpfe
    if sy < L.fy then
      local abw = 140
      if sx >= w - abw - 8 then schliessen(false); return true end
      if kb.secret and sx >= w - abw - 16 - 120 then
        kb.reveal = not kb.reveal; neu_zeichnen(true)
      end
      return true
    end
    for _, k in ipairs(L.keys) do
      if in_box(k, sx, sy) then
        taste(k.code, ev.gesture == "long")
        return true
      end
    end
    return true
  end

  -- Genau ein Zeichen (auch mehrbytig wie ä oder €), kein Tastenname wie "up" oder "ok"
  function E.ist_zeichen(k)
    return type(k) == "string" and k:match("^[\0-\127\194-\244][\128-\191]*$") ~= nil
  end
  -- Layout setzt seit v2 die Firmware um; bleibt für ältere Apps erhalten
  function E.hid_zeichen(c) return c end

  function E.open(o, fn)
    o = type(o) == "table" and o or {}
    kb = {
      title = o.title and tostring(o.title) or T("Input", "Eingabe"),
      text = o.text and tostring(o.text) or "",
      hint = o.hint or o.placeholder,
      max = tonumber(o.max_bytes),
      secret = o.secret and true or false,
      multiline = o.multiline and true or false,
      ok_label = o.ok_label or "OK",
      fn = fn,
      mode = o.mode == "sym" and "sym" or "abc",
      shift = 0, lang = lang(),
    }
    kb.caps_auto = not kb.secret and not o.no_caps
    if o.numeric then kb.mode = "sym" end
    dirty = true
    return true
  end
  function E.active() return kb ~= nil end
  Eingabe = E
end

ctx.input.text = function(_, o, fn) return Eingabe.open(o, fn) end
ctx.input.hid_zeichen = function(_, c) return Eingabe.hid_zeichen(c) end
ctx.input.ist_zeichen = function(_, k) return Eingabe.ist_zeichen(k) end
ctx.input.edit = ctx.input.text
