"""InkApp-Laufzeit: Lua-Apps im Stil der Xteink-InkApps auf ESPHome-Displays."""

from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import display, font
from esphome.const import CONF_ID
from esphome.core import CORE
from esphome.helpers import cpp_string_escape

AUTO_LOAD = ["json"]
CODEOWNERS = ["@atomlabor"]

inkapp_ns = cg.esphome_ns.namespace("inkapp")
InkApp = inkapp_ns.class_("InkApp", cg.Component)

CONF_DISPLAY = "display"
CONF_FONTS = "fonts"
CONF_FONT = "font"
CONF_SIZE = "size"
CONF_BOLD = "bold"
CONF_BASE_URL = "base_url"
CONF_APPS = "apps"
CONF_NAME = "name"
CONF_VERSION = "version"
CONF_DESCRIPTION = "description"
CONF_FILE = "file"
CONF_MEMORY_LIMIT = "memory_limit"

DELIM = "INKLUA"

FONT_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_FONT): cv.use_id(font.Font),
        cv.Required(CONF_SIZE): cv.int_range(min=6, max=200),
        cv.Optional(CONF_BOLD, default=False): cv.boolean,
        cv.Optional("family", default=""): cv.string,
    }
)

APP_SCHEMA = cv.Schema(
    {
        cv.Required("id"): cv.All(cv.string, cv.Length(min=1, max=63)),
        cv.Required(CONF_NAME): cv.string,
        cv.Optional(CONF_VERSION, default="1.0.0"): cv.string,
        cv.Optional(CONF_DESCRIPTION, default=""): cv.string,
        cv.Optional(CONF_FILE): cv.file_,
        cv.Optional("directory"): cv.directory,
        cv.Optional("orientation", default="any"): cv.one_of("any", "portrait", "landscape", lower=True),
    }
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(InkApp),
        cv.Required(CONF_DISPLAY): cv.use_id(display.Display),
        cv.Required(CONF_FONTS): cv.All(cv.ensure_list(FONT_SCHEMA), cv.Length(min=1)),
        cv.Optional(CONF_BASE_URL, default=""): cv.string,
        cv.Optional(CONF_APPS, default=[]): cv.ensure_list(APP_SCHEMA),
        cv.Optional(CONF_MEMORY_LIMIT, default="2MB"): cv.All(cv.string, lambda v: v),
    }
).extend(cv.COMPONENT_SCHEMA)


def _bytes(v: str) -> int:
    v = v.strip().upper()
    mult = 1
    for suffix, m in (("MB", 1024 * 1024), ("KB", 1024), ("B", 1)):
        if v.endswith(suffix):
            v, mult = v[: -len(suffix)], m
            break
    return int(float(v) * mult)


def _raw(text: str) -> cg.RawExpression:
    # Einzeilig mit Escapes: ESPHome rückt mehrzeilige Ausdrücke ein, das würde Rohtexte verändern
    return cg.RawExpression(cpp_string_escape(text))


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    disp = await cg.get_variable(config[CONF_DISPLAY])
    cg.add(var.set_display(disp))
    for f in config[CONF_FONTS]:
        fv = await cg.get_variable(f[CONF_FONT])
        cg.add(var.add_font(fv, f[CONF_SIZE], f[CONF_BOLD], f["family"]))
    url = config[CONF_BASE_URL]
    if url and not url.endswith("/"):
        url += "/"
    cg.add(var.set_base_url(url))
    cg.add(var.set_memory_limit(_bytes(config[CONF_MEMORY_LIMIT])))
    prelude = (Path(__file__).parent / "prelude.lua").read_text(encoding="utf-8")
    eingabe = (Path(__file__).parent / "eingabe.lua").read_text(encoding="utf-8")
    prelude = prelude.replace("--@EINGABE@", eingabe)
    cg.add(var.set_prelude(_raw(prelude)))
    for app in config[CONF_APPS]:
        if "directory" in app:
            base = Path(CORE.relative_config_path(app["directory"]))
            entry = base / "index.lua"
            cg.add(var.add_builtin(app["id"], app[CONF_NAME], app[CONF_VERSION], app[CONF_DESCRIPTION],
                                   _raw(entry.read_text(encoding="utf-8"))))
            for f in sorted(base.rglob("*")):
                if f.is_file() and f.suffix in (".lua", ".tsv", ".txt", ".json") and f != entry:
                    rel = f.relative_to(base).as_posix()
                    cg.add(var.add_builtin_file(app["id"], rel, _raw(f.read_text(encoding="utf-8"))))
            if app["orientation"] != "any":
                cg.add(var.set_builtin_orientation(app["id"], 1 if app["orientation"] == "portrait" else 2))
            continue
        path = Path(CORE.relative_config_path(app[CONF_FILE]))
        src = path.read_text(encoding="utf-8")
        cg.add(
            var.add_builtin(
                app["id"], app[CONF_NAME], app[CONF_VERSION], app[CONF_DESCRIPTION], _raw(src)
            )
        )
        if app["orientation"] != "any":
            cg.add(var.set_builtin_orientation(app["id"], 1 if app["orientation"] == "portrait" else 2))
    cg.add_define("USE_INKAPP")
    # WLAN-App: Suchergebnisse der WLAN-Komponente behalten (Rückfall, wenn sie gerade selbst sucht)
    if "wifi" in CORE.loaded_integrations:
        from esphome.components import wifi

        wifi.request_wifi_scan_results()
    # Bilder von der SD-Karte: dieselben Decoder wie online_image (JPEGDEC, pngle)
    from esphome.components.runtime_image import IMAGE_FORMATS

    IMAGE_FORMATS["JPEG"].actions()
    IMAGE_FORMATS["PNG"].actions()
    if CORE.is_esp32:
        # SD-Karte über SPI: FAT, SD-Protokoll und SDSPI-Treiber sind in ESPHome sonst abgeschaltet
        from esphome.components import esp32

        for comp in ("fatfs", "sdmmc", "esp_driver_sdmmc", "esp_driver_sdspi", "wear_levelling"):
            esp32.include_builtin_idf_component(comp)
        esp32.require_fatfs()
        esp32.require_vfs_dir()
        esp32.add_idf_sdkconfig_option("CONFIG_FATFS_API_ENCODING_UTF_8", True)
        esp32.add_idf_sdkconfig_option("CONFIG_FATFS_CODEPAGE_850", True)
        # FAT-Puffer ins interne RAM: der SD-Treiber liest per DMA, PSRAM liefert dann veraltete Daten
        esp32.add_idf_sdkconfig_option("CONFIG_FATFS_ALLOC_PREFER_EXTRAM", False)
