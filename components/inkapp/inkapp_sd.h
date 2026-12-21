#pragma once
// SD-Karte für die InkApp-Laufzeit: FAT über SPI (geteilter Bus mit dem Display),
// Dateizugriff und ZIP/EPUB-Lesen (eigener Inflate) für Lua-Apps.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "inkapp.h"

namespace esphome {
namespace inkapp {

struct SdEntry {
  std::string name;
  bool dir;
  uint32_t size;
  uint32_t mtime{0};  // Unix-Zeit der letzten Änderung (0 = unbekannt)
};

// Karte einhängen (bei Bedarf, mit Sperrzeit nach Fehlschlag). true = bereit.
bool sd_ready(bool force = false);
// Kurztext für Menü und Apps: "bereit · 12,1 GB frei", "keine Karte", …
const std::string &sd_status_text();
// relativer Kartenpfad ("/apps/x/index.lua") -> echter Pfad; false bei ungültigem Pfad
bool sd_path(const std::string &rel, std::string &abs);
bool sd_list(const std::string &rel, std::vector<SdEntry> &out, std::string &err);
// liest höchstens max Bytes ab off (an out angehängt)
bool sd_read(const std::string &rel, PsString &out, size_t off, size_t max, std::string &err);
bool sd_exists(const std::string &rel, bool *is_dir = nullptr);
// Lua-Grundfunktionen (fs_*, zip_*, sd_status, img_load) in die Tabelle oben auf dem Stapel eintragen
void sd_register(lua_State *L);
int l_img_load(lua_State *L);
int l_img_zip(lua_State *L);
void sd_release();
Canvas *sd_load_cover(const std::string &rel);
bool sd_write_file(const std::string &rel, const char *data, size_t n, std::string &err);
bool sd_zip_read(const std::string &rel, uint32_t off, uint16_t method, uint32_t csize, uint32_t size, uint32_t crc,
                 PsString &out, std::string &err);
InkApp *inkapp_current();
bool ink_de();
std::string ink_tr(const std::string &msg);

// Aufträge der Datei-Weboberfläche (http://<gerät>/dateien): kommen aus dem Webserver-Task,
// werden im Hauptprogramm abgearbeitet (die Karte teilt sich den Bus mit dem Display)
struct SdJob {
  int kind{0};  // 1 Liste, 2 Datei schreiben, 3 löschen, 4 Ordner anlegen, 5 umbenennen/verschieben,
                // 6 kopieren, 7 Stück lesen (Download)
  std::string path, to;
  size_t off{0}, total{0};
  PsString data;
  bool ok{false};
  std::string msg;  // Meldung bzw. JSON
  volatile bool done{false};
  size_t pos{0};
  void *fp{nullptr};
};
bool sd_job_submit(SdJob *j);  // false = schon ein Auftrag in Arbeit
void sd_job_step();            // aus InkApp::loop
const std::string &sd_web_last();  // letzte Aktion („x.epub hochgeladen“)

}  // namespace inkapp
}  // namespace esphome
