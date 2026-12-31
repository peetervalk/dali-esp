import gzip
import json
from pathlib import Path
import re
import shutil

import esphome.codegen as cg
import esphome.config_validation as cv
import esphome.final_validate as fv
import esphome.pins as pins
from esphome.components import text_sensor
from esphome.components.esp32 import (
    add_idf_sdkconfig_option,
    include_builtin_idf_component,
)
from esphome.const import (
    CONF_ID,
    CONF_INPUT,
    CONF_INVERTED,
    CONF_KEY,
    CONF_MODE,
    CONF_NUMBER,
    CONF_OUTPUT,
    CONF_PULLDOWN,
)
from esphome.core import CORE, EsphomeError

# The oldest ESPHome this builds on: the first with noise-c, and the checks a key
# must pass, as a component of its own. manifest.json says the same, but ESPHome
# does not read that file, so CONFIG_SCHEMA checks it. An import that an older
# release lacks belongs inside a function, or that release fails on the import
# before it can say why.
_MIN_ESPHOME = (2026, 9, 0)

CODEOWNERS = ["@peetervalk"]
DEPENDENCIES = ["esp32"]


def AUTO_LOAD(config):
    """noise only for a shell with a key, so no other build links it here."""
    # A falsy config is ESPHome's own tooling asking for the most there can be.
    shell = config.get("shell") if isinstance(config, dict) else None
    if not config or (isinstance(shell, dict) and CONF_ENCRYPTION in shell):
        return ["text_sensor", "noise"]
    return ["text_sensor"]


CONF_TX_PIN          = "tx_pin"
CONF_RX_PIN          = "rx_pin"
CONF_SCAN_STATUS     = "scan_status"
CONF_SCAN_RESULT     = "scan_result"
CONF_YAML_RESULT     = "yaml_result"
CONF_COUPLERS_RESULT = "couplers_result"
CONF_BUS_MONITOR       = "bus_monitor"
CONF_COMMAND_RESULT    = "command_result"
CONF_BUS_FAULT         = "bus_fault"
CONF_POLL_INTERVAL     = "poll_interval"
CONF_HEADLESS_DISPATCH = "headless_dispatch"
CONF_EVENT_INFORMATION = "event_information"
CONF_EVENT_CODE        = "event_code"
CONF_SHELL              = "shell"
CONF_SHELL_PORT         = "port"
CONF_SHELL_IDLE_TIMEOUT = "idle_timeout"
CONF_ALLOW_COMMISSIONING = "allow_commissioning"
CONF_SHELL_WEB          = "web"
CONF_WEB_PORT           = "port"
CONF_ALLOWED_HOSTS      = "allowed_hosts"
CONF_ENCRYPTION         = "encryption"

dali_ns = cg.esphome_ns.namespace("dali")
DaliComponent = dali_ns.class_("DaliComponent", cg.Component)
DaliShellServer = dali_ns.class_("DaliShellServer", cg.Component)

# ── Dispatch entry enum mappings ──────────────────────────────────────────────
# Values must match the C enums in dali_event.h, dali_frame.h, dali_dispatch.h.

_FRAME_KIND = {
    "legacy_16bit": 1,   # DALI_EVENT_FRAME_LEGACY_16BIT
    "input_24bit":  2,   # DALI_EVENT_FRAME_INPUT_24BIT
}

_ADDRESS_KIND = {
    "none":      0,   # DALI_EVENT_ADDRESS_INVALID (Instance source scheme)
    "invalid":   0,   # explicit alias for the C enum name
    "short":     1,   # DALI_EVENT_ADDRESS_SHORT
    "group":     2,   # DALI_EVENT_ADDRESS_GROUP; Part 103: either group space
    "device_group":   2,   # DALI_EVENT_ADDRESS_GROUP + DALI_DISPATCH_GROUP_DEVICE
    "instance_group": 2,   # DALI_EVENT_ADDRESS_GROUP + DALI_DISPATCH_GROUP_INSTANCE
    "broadcast": 3,   # DALI_EVENT_ADDRESS_BROADCAST
}

# DaliDispatchGroupKind. Part-103 device groups and instance groups are separate
# number spaces; `group` matches either, as it always has.
_GROUP_KIND = {
    "device_group":   1,   # DALI_DISPATCH_GROUP_DEVICE
    "instance_group": 2,   # DALI_DISPATCH_GROUP_INSTANCE
}
_GROUP_ADDRESS_KINDS = ("group", "device_group", "instance_group")

_OUTPUT_TYPE = {
    "short":     0,   # DALI_ADDR_SHORT
    "group":     1,   # DALI_ADDR_GROUP
    "broadcast": 2,   # DALI_ADDR_BROADCAST
}

_DISPATCH_ACTION = {
    "observe":    0,   # DALI_DISPATCH_ACTION_OBSERVE
    "mirror":     1,   # DALI_DISPATCH_ACTION_MIRROR
    "recall_max": 2,   # DALI_DISPATCH_ACTION_RECALL_MAX
    "recall_min": 3,   # DALI_DISPATCH_ACTION_RECALL_MIN
    "off":        4,   # DALI_DISPATCH_ACTION_OFF
    "go_to_last": 5,   # DALI_DISPATCH_ACTION_GO_TO_LAST
    "dim_up":     6,   # DALI_DISPATCH_ACTION_DIM_UP
    "dim_down":   7,   # DALI_DISPATCH_ACTION_DIM_DOWN
    "scene":      8,   # DALI_DISPATCH_ACTION_SCENE
    "toggle":     9,   # DALI_DISPATCH_ACTION_TOGGLE
}

_EVENT_ANY = 0xFFFF  # DALI_DISPATCH_EVENT_ANY
_INSTANCE_ANY = 0xFF  # DALI_DISPATCH_INSTANCE_ANY
_INSTANCE_TYPE_ANY = 0xFF  # match_instance_type = false


def _any_or_event_information(value):
    """Accept 'any' or the full 10-bit Part-103 event information."""
    if isinstance(value, str) and value.lower() == "any":
        return _EVENT_ANY
    return cv.int_range(min=0, max=0x3FF)(value)


def _any_or_event_code(value):
    """Accept the legacy uint8 event-code range and its ANY sentinel."""
    if isinstance(value, str) and value.lower() == "any":
        return 0xFF
    return cv.int_range(min=0, max=0xFF)(value)


def _any_or_instance(value):
    """Accept 'any' or a Part-103 instance number."""
    if isinstance(value, str) and value.lower() == "any":
        return _INSTANCE_ANY
    value = cv.int_(value)
    if value == _INSTANCE_ANY:
        return value
    return cv.int_range(min=0, max=31)(value)


def _any_or_instance_type(value):
    """Accept 'any' or a Part-103 instance type (1 push button, 3 occupancy...)."""
    if isinstance(value, str) and value.lower() == "any":
        return _INSTANCE_TYPE_ANY
    return cv.int_range(min=0, max=31)(value)


def _normalize_dispatch_event_information(config):
    """Keep event_code as a compatibility alias for event_information."""
    has_information = CONF_EVENT_INFORMATION in config
    has_code = CONF_EVENT_CODE in config
    if has_information and has_code:
        raise cv.Invalid(
            f"Specify only one of {CONF_EVENT_INFORMATION} or {CONF_EVENT_CODE}"
        )
    if has_code:
        legacy_code = config.pop(CONF_EVENT_CODE)
        # The old uint8 field used 0xFF as its ANY sentinel. Preserve that
        # meaning; use event_information when an exact value 255 is required.
        config[CONF_EVENT_INFORMATION] = (
            _EVENT_ANY if legacy_code == 0xFF else legacy_code
        )
    elif not has_information:
        config[CONF_EVENT_INFORMATION] = _EVENT_ANY
    return config


def _validate_dispatch_entry(config):
    """Reject dispatch keys/outputs that cannot match a valid wire frame."""
    frame_kind = config["frame_kind"]
    address_kind = config["address_kind"]
    address = config["address"]
    event_information = config[CONF_EVENT_INFORMATION]
    instance = config["instance"]
    instance_type = config["instance_type"]

    if frame_kind == "legacy_16bit":
        if address_kind in ("none", "invalid"):
            raise cv.Invalid("legacy_16bit requires short, group, or broadcast")
        if address_kind in _GROUP_KIND:
            raise cv.Invalid(
                f"{address_kind} is a Part-103 source; a legacy_16bit frame "
                "addresses a control-gear group, so use group"
            )
        if address_kind == "group" and address > 15:
            raise cv.Invalid("legacy_16bit group address must be 0..15")
        if address_kind == "broadcast" and address != 0:
            raise cv.Invalid("broadcast dispatch address must be 0")
        if event_information != _EVENT_ANY and event_information > 0xFF:
            raise cv.Invalid("legacy_16bit event_information must be 0..255 or any")
        if instance != _INSTANCE_ANY:
            raise cv.Invalid("legacy_16bit does not carry an instance; use any")
        if instance_type != _INSTANCE_TYPE_ANY:
            raise cv.Invalid("legacy_16bit does not carry an instance type; use any")
    else:
        if address_kind == "broadcast":
            raise cv.Invalid("input_24bit events do not use a broadcast source")
        if address_kind in _GROUP_ADDRESS_KINDS and address > 31:
            raise cv.Invalid("Part-103 source group must be 0..31")
        if address_kind in ("none", "invalid") and address != 0:
            raise cv.Invalid("an Instance source has no address; use address: 0")
        if address_kind in _GROUP_ADDRESS_KINDS and instance != _INSTANCE_ANY:
            raise cv.Invalid("Part-103 group sources do not carry an instance number")
        if (address_kind == "short" and instance != _INSTANCE_ANY and
                instance_type != _INSTANCE_TYPE_ANY):
            # Device/Instance carries the address and instance but no type,
            # and Device carries the address and type but no instance.
            raise cv.Invalid(
                "no Part-103 event carries a short address, an instance and an "
                "instance type together; drop instance or instance_type"
            )
        if config["action"] in ("observe", "mirror"):
            raise cv.Invalid("observe and mirror are only valid for legacy_16bit")

    if config["output_type"] == "group" and config["output_address"] > 15:
        raise cv.Invalid("DALI output group address must be 0..15")
    if config["output_type"] == "broadcast" and config["output_address"] != 0:
        raise cv.Invalid("broadcast output_address must be 0")
    return config


_DISPATCH_ENTRY_SCHEMA = cv.All(
    cv.Schema({
        cv.Required("frame_kind"):    cv.one_of(*_FRAME_KIND,   lower=True),
        cv.Required("address_kind"):  cv.one_of(*_ADDRESS_KIND, lower=True),
        cv.Optional("address", default=0):     cv.int_range(min=0, max=63),
        cv.Optional(CONF_EVENT_INFORMATION): _any_or_event_information,
        cv.Optional(CONF_EVENT_CODE): _any_or_event_code,
        cv.Optional("instance", default="any"): _any_or_instance,
        # Matches only events that carry a type: schemes 0, 1, 3 and 4, never a
        # Device/Instance (scheme 2) event.
        cv.Optional("instance_type", default="any"): _any_or_instance_type,
        cv.Required("output_type"):   cv.one_of(*_OUTPUT_TYPE,  lower=True),
        cv.Optional("output_address", default=0): cv.int_range(min=0, max=63),
        cv.Required("action"):        cv.one_of(*_DISPATCH_ACTION, lower=True),
        cv.Optional("scene", default=0): cv.int_range(min=0, max=15),
    }),
    _normalize_dispatch_event_information,
    _validate_dispatch_entry,
)


# ── Protocol stack vendoring ──────────────────────────────────────────────────
#
# The DALI stack is plain C99 in the repo-root components/dali/ IDF component,
# shared with the native app in main/ and the host tests in test/. ESPHome
# copies only THIS directory into its build tree, so those sources would never
# reach the compiler on their own. _copy_protocol_stack() vendors them into
# <build>/src/components/dali/ at codegen time, and the proto_dali_*.c shims
# here pull each one into a translation unit the build does compile.
#
# Each .c is vendored as .c.inc deliberately: ESPHome generates a src
# CMakeLists doing FILE(GLOB_RECURSE app_sources src/*.*), which sweeps the
# vendored directory too. Under a .c name every module would compile twice —
# once via the glob, once via its shim — and every non-static symbol would
# collide at link. CMake skips the unknown .inc extension, leaving the shims
# as the only entry point; one shim per module keeps one translation unit per
# module, so static helpers keep file scope.

def _protocol_source_dir():
    src_dir = Path(__file__).resolve().parents[3] / "components" / "dali"
    if (src_dir / "dali_phy.h").is_file() and (src_dir / "dali_phy.c").is_file():
        return src_dir
    raise cv.Invalid(
        "DALI protocol sources not found. Expected repo-root components/dali "
        "next to esphome/components/dali."
    )


def _copy_protocol_stack():
    src_dir = _protocol_source_dir()
    dst_dir = CORE.relative_src_path("components", "dali")
    dst_dir.mkdir(parents=True, exist_ok=True)

    for stale in list(dst_dir.glob("dali_*.h")) + list(dst_dir.glob("dali_*.c.inc")):
        stale.unlink()

    for header in src_dir.glob("dali_*.h"):
        shutil.copyfile(header, dst_dir / header.name)
    for source in src_dir.glob("dali_*.c"):
        # .inc so ESPHome's src/*.* glob cannot compile these behind the shims.
        shutil.copyfile(source, dst_dir / f"{source.name}.inc")

# ── Pin validation ────────────────────────────────────────────────────────────
#
# The DALI-2 Click needs a pin it can actually drive for TX and one that can
# raise an edge interrupt for RX. A plain int_range(0, 39) accepts neither
# constraint: GPIO34-39 on the classic ESP32 are input-only, so a config naming
# one as TX passes validation and then silently never transmits. ESPHome's
# per-variant pin tables know each chip's real capabilities, so the modes
# declared below are what gets enforced — no pin numbers are hardcoded here.
#
# The modes must match what dali_phy_init() actually asks the driver for, or
# validation passes on a pin the driver then fails to configure. TX is an
# output holding an internal pulldown: TX polarity is inverted, so a low pin is
# the idle bus, and the pulldown keeps the line idle while the ESP32 is in
# reset and the pin is not yet driven. RX is a plain input — both pulls are
# disabled there, so pins without pull resistors (34-39 on the classic ESP32)
# are legitimate receive pins.
#
# Module-level wiring hazards are not schema errors. GPIO16/17 carry PSRAM on
# WROVER modules but are ordinary pins on WROOM, and on the S3 the PSRAM pins
# are different again; ESPHome reserves none of them for any board. Banning
# them here would reject valid configs on every non-WROVER target, so that
# caveat lives in the hardware notes in README.md instead.
_TX_PIN_MODE = {CONF_OUTPUT: True, CONF_PULLDOWN: True}
_RX_PIN_MODE = {CONF_INPUT: True}


def _dali_gpio(mode):
    """Validate a bare pin number against the target's capabilities for `mode`."""

    def validate(value):
        if isinstance(value, dict):
            if CONF_MODE in value or CONF_INVERTED in value:
                raise cv.Invalid(
                    "This variable only supports pin numbers, not full pin "
                    "schemas (with inverted and mode)."
                )
            value_d = {**value, CONF_MODE: mode}
        else:
            value_d = {CONF_NUMBER: value, CONF_MODE: mode}
        # target_platform restricts this to on-chip pins; a DALI line cannot be
        # driven through an I/O expander at DALI bit rates.
        return pins.PIN_SCHEMA_REGISTRY.validate(value_d, CORE.target_platform)[
            CONF_NUMBER
        ]

    return validate


def _validate_distinct_pins(config):
    """A single pin cannot be both the transmit and the receive line."""
    if config[CONF_TX_PIN] == config[CONF_RX_PIN]:
        raise cv.Invalid(
            f"{CONF_TX_PIN} and {CONF_RX_PIN} must be different pins "
            f"(both are GPIO{config[CONF_TX_PIN]}). The DALI-2 Click drives TX "
            f"and reads RX independently."
        )
    return config


# ── Diagnostic shell ──────────────────────────────────────────────────────────
#
# Exposes the full native CLI — including discover, commission, capture, and
# export — on a TCP port, for a terminal in Home Assistant. The console `text:`
# entity stays what it is: a one-shot line whose answer is one text state.
#
# Without a key the port is unauthenticated, the same posture as OTA and the web
# server. That is a lower bar than physical access to the UART, so the
# commissioning verbs are refused unless this block opts in: `commission` and the
# nine primitives dali_cli_special_is_commissioning() marks can readdress an
# entire bus from one typed line, and RANDOMISE cannot be undone.
#
# `encryption: key:` locks the browser binding with a key and turns the TCP port
# off, which has no way to ask for one. See dali_shell_tcp.h, *Access*.

# Must match DaliShellServer::WEB_SLOTS and WEB_ALLOWED_HOSTS_MAX in
# dali_shell_tcp.h.
_WEB_SLOTS = 2
_WEB_ALLOWED_HOSTS_MAX = 8

# The page the web binding serves, gzipped into flash at codegen time. It sits
# beside the binding that serves it; `type: git` clones the whole repository,
# so it is there for a pinned build too.
_WEB_PAGE = Path(__file__).resolve().parent / "web" / "shell.html"

# The page's Help reference: the verb reference at the repository root, put
# into the page as a JS string where it holds this marker. Built in rather than
# fetched, so the help a device serves is the help for the firmware it runs.
_WEB_REFERENCE = Path(__file__).resolve().parents[3] / "dali_commands.md"
_WEB_REFERENCE_SLOT = "/*@dali-reference@*/null"

# The page's end of a locked session, put in only when the shell has a key: the
# exchange in lock.js, over the primitives in noble.min.js. A browser gives a
# page served over plain HTTP no cryptography of its own. web/README.md has
# where the second comes from and how to rebuild it.
_WEB_LOCK = Path(__file__).resolve().parent / "web" / "lock.js"
_WEB_NOBLE = Path(__file__).resolve().parent / "web" / "noble.min.js"
_WEB_LOCK_SLOT = "/*@dali-lock@*/null"


def _web_lock_script():
    """A JS expression: the object lock.js's createLock() returns."""
    noble = _WEB_NOBLE.read_text(encoding="utf-8")
    lock = _WEB_LOCK.read_text(encoding="utf-8")
    script = f"(function () {{\n{noble}\n{lock}\nreturn createLock(noble);\n}})()"
    if "</" in script:
        # Would close the <script> element this is put into.
        raise EsphomeError(f"{_WEB_LOCK} and {_WEB_NOBLE} must not contain '</'")
    return script


def _build_web_page(locked):
    """The page, with the reference and any lock in their slots, gzipped."""
    html = _WEB_PAGE.read_text(encoding="utf-8")
    for slot in (_WEB_REFERENCE_SLOT, _WEB_LOCK_SLOT):
        if html.count(slot) != 1:
            raise EsphomeError(f"{_WEB_PAGE} must hold {slot} exactly once")
    if locked:
        html = html.replace(_WEB_LOCK_SLOT, _web_lock_script())
    reference = _WEB_REFERENCE.read_text(encoding="utf-8")
    # A JSON string is a JS string. ensure_ascii escapes everything outside
    # ASCII, U+2028 and U+2029 included, and escaping '<' means no sequence in
    # the reference can close the <script> element it sits in.
    literal = json.dumps(reference, ensure_ascii=True).replace("<", "\\u003c")
    html = html.replace(_WEB_REFERENCE_SLOT, literal)
    # mtime=0 keeps the bytes, and so the build, reproducible.
    return gzip.compress(html.encode("utf-8"), compresslevel=9, mtime=0)

# A Host name without a port, as dali_web_host_allowed() compares it: letters,
# digits and hyphens in dot-separated labels, which an IPv4 literal also is. No
# trailing dot, because a browser sends the name exactly as it was typed and
# "dali.lan." is not "dali.lan". At most 89 characters, so that a ":65535"
# still fits DALI_WEB_HOST_MAX (95).
_WEB_HOST_RE = re.compile(
    r"^(?=.{1,89}$)[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)*$"
)


def _web_host(value):
    value = cv.string_strict(value).strip().lower()
    if not _WEB_HOST_RE.match(value):
        raise cv.Invalid(
            f"'{value}' is not a host name or IPv4 address. Give the name a "
            "browser shows in its address bar, without a port or a trailing dot."
        )
    return value


def _consume_shell_sockets(config):
    """Count the shell's sockets in lwIP's pool.

    ESPHome sizes CONFIG_LWIP_MAX_SOCKETS to the sum of what components
    register, and the shell opens its own: one listener, and one client at a
    time, because a session is served to completion before the next accept.
    The web binding adds its listener and the connections it holds while they
    are answered. Unregistered, those are borrowed from components that counted
    on them, and the pool runs out exactly when everything is busy at once.
    A shell with a key has no TCP listener.
    """
    from esphome.components import socket

    socket.consume_sockets(1, "dali.shell")(config)
    if CONF_SHELL_PORT in config:
        socket.consume_sockets(1, "dali.shell", socket.SocketType.TCP_LISTEN)(config)
    if CONF_SHELL_WEB in config:
        socket.consume_sockets(_WEB_SLOTS, "dali.shell.web")(config)
        socket.consume_sockets(
            1, "dali.shell.web", socket.SocketType.TCP_LISTEN
        )(config)
    return config


def _shell_encryption(value):
    """`encryption: key:`, 32 random bytes in base64, as `api:` takes one."""
    from esphome.components import noise

    return cv.Schema(
        {cv.Required(CONF_KEY): cv.sensitive(noise.validate_encryption_key)}
    )(value)


def _resolve_bindings(config):
    """Which of the two bindings this shell has.

    Without a key: the TCP port, 2323 unless it is given, and the page if `web:`
    is there. With one: the page alone. The TCP port is the same shell with no
    way to ask for a key, so leaving it open would leave the lock with nothing
    to protect.
    """
    if CONF_ENCRYPTION not in config:
        config.setdefault(CONF_SHELL_PORT, 2323)
        return config
    if CONF_SHELL_PORT in config:
        raise cv.Invalid(
            "the TCP port is not encrypted, so a shell with an encryption key "
            "does not open it; remove port:, or remove encryption:",
            path=[CONF_SHELL_PORT],
        )
    if CONF_SHELL_WEB not in config:
        raise cv.Invalid(
            "encryption locks the shell's web page and closes its TCP port, so "
            "without web: nothing could reach the shell; add web:",
            path=[CONF_ENCRYPTION],
        )
    return config


def _validate_web_port(config):
    """The web port cannot be the shell's own, nor 80.

    80 is the captive portal's whenever the AP is up, and `web_server:`'s for
    good, and the AP is where this page matters most: a phone commissioning a
    site that has no network yet.
    """
    web = config.get(CONF_SHELL_WEB)
    if web is None:
        return config
    port = web[CONF_WEB_PORT]
    if port == config.get(CONF_SHELL_PORT):
        raise cv.Invalid(
            f"web port {port} is the shell's own TCP port; give it another",
            path=[CONF_SHELL_WEB, CONF_WEB_PORT],
        )
    if port == 80:
        raise cv.Invalid(
            "port 80 belongs to captive_portal and web_server; use another, "
            "such as 8080",
            path=[CONF_SHELL_WEB, CONF_WEB_PORT],
        )
    return config


_WEB_SCHEMA = cv.Schema(
    {
        cv.Optional(CONF_WEB_PORT, default=8080): cv.port,
        # Names a browser may use for the device besides its IP address,
        # <name> and <name>.local, which are always allowed. A name the
        # router's DNS gives it, for example.
        cv.Optional(CONF_ALLOWED_HOSTS, default=[]): cv.All(
            cv.ensure_list(_web_host),
            cv.Length(max=_WEB_ALLOWED_HOSTS_MAX),
        ),
    }
)


_SHELL_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(DaliShellServer),
            # The TCP binding. 2323 when absent; see _resolve_bindings().
            cv.Optional(CONF_SHELL_PORT): cv.port,
            # Reclaims the single session from a terminal left open and unused;
            # 0 disables it. A peer that vanished is found sooner, by TCP
            # keepalive, so 0 no longer costs the shell to a dropped connection.
            cv.Optional(CONF_SHELL_IDLE_TIMEOUT, default="10min"): cv.All(
                cv.positive_time_period_seconds,
                cv.Range(max=cv.TimePeriod(seconds=86400)),
            ),
            # One policy for both bindings.
            cv.Optional(CONF_ALLOW_COMMISSIONING, default=False): cv.boolean,
            # A browser front end: a page on this port, and a WebSocket from it
            # that carries the same session. Absent = no web listener.
            cv.Optional(CONF_SHELL_WEB): _WEB_SCHEMA,
            # Encrypts the web session and lets in only a browser that holds the
            # key. Absent = open to whoever can reach the port.
            cv.Optional(CONF_ENCRYPTION): _shell_encryption,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _resolve_bindings,
    _validate_web_port,
    _consume_shell_sockets,
)


def _validate_own_key(shell, full):
    """The shell's key must not be the one that guards the API or OTA.

    The page arrives over plain HTTP, so someone able to alter it on its way can
    take the key typed into it. That should cost the shell, and not also Home
    Assistant's control of the device and the right to flash it.
    """
    key = shell[CONF_ENCRYPTION][CONF_KEY]
    ota = full.get("ota")
    blocks = [("api", full.get("api"))]
    blocks += [("ota", entry) for entry in (ota if isinstance(ota, list) else [])]
    for name, block in blocks:
        other = block.get(CONF_ENCRYPTION) if isinstance(block, dict) else None
        if isinstance(other, dict) and other.get(CONF_KEY) == key:
            raise cv.Invalid(
                f"this is also the {name}: encryption key. Give the shell a key "
                "of its own: openssl rand -base64 32",
                path=[CONF_SHELL, CONF_ENCRYPTION, CONF_KEY],
            )


def _final_validate(config):
    """Refuse a web port another component in this config listens on, and a key
    another component already uses."""
    shell = config.get(CONF_SHELL)
    if shell is None or CONF_SHELL_WEB not in shell:
        return config
    port = shell[CONF_SHELL_WEB][CONF_WEB_PORT]
    full = fv.full_config.get()
    if CONF_ENCRYPTION in shell:
        _validate_own_key(shell, full)

    holders = []
    api = full.get("api")
    if isinstance(api, dict) and api.get("port") == port:
        holders.append("api")
    ota = full.get("ota")
    for entry in ota if isinstance(ota, list) else []:
        if isinstance(entry, dict) and entry.get("port") == port:
            holders.append(f"ota ({entry.get('platform')})")
    web_server = full.get("web_server")
    if isinstance(web_server, dict) and web_server.get("port") == port:
        holders.append("web_server")
    if holders:
        raise cv.Invalid(
            f"web port {port} is already used by {', '.join(holders)}",
            path=[CONF_SHELL, CONF_SHELL_WEB, CONF_WEB_PORT],
        )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


CONFIG_SCHEMA = cv.All(
    cv.require_esphome_version(*_MIN_ESPHOME),
    cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(DaliComponent),
        cv.Required(CONF_TX_PIN): _dali_gpio(_TX_PIN_MODE),
        cv.Required(CONF_RX_PIN): _dali_gpio(_RX_PIN_MODE),
        # Scan-status: "Idle" / "Scanning..." / "Found N devices"
        cv.Optional(CONF_SCAN_STATUS): text_sensor.text_sensor_schema(),
        # Scan-result: compact last-scan summary persisted in HA
        cv.Optional(CONF_SCAN_RESULT): text_sensor.text_sensor_schema(),
        # Yaml-result: full ESPHome light: YAML snippet from last scan
        cv.Optional(CONF_YAML_RESULT): text_sensor.text_sensor_schema(),
        # Couplers-result: unique frames seen during find_couplers window
        cv.Optional(CONF_COUPLERS_RESULT): text_sensor.text_sensor_schema(),
        # Bus-monitor: last unsolicited frame (live)
        cv.Optional(CONF_BUS_MONITOR): text_sensor.text_sensor_schema(),
        # Command-result: output of the last text command entity execution
        cv.Optional(CONF_COMMAND_RESULT): text_sensor.text_sensor_schema(),
        # Bus-fault: "OK" at boot; "Bus stuck: N" when bus idle timeout fires
        cv.Optional(CONF_BUS_FAULT): text_sensor.text_sensor_schema(),
        # Optional periodic QUERY_ACTUAL_LEVEL poll in seconds (0 = disabled)
        cv.Optional(CONF_POLL_INTERVAL, default=0): cv.int_range(min=0, max=3600),
        # Autonomous bus event dispatch — list of entries, each defining one
        # frame-match → action rule. Absent or empty = no dispatch.
        cv.Optional(CONF_HEADLESS_DISPATCH, default=[]): cv.ensure_list(
            _DISPATCH_ENTRY_SCHEMA
        ),
        # Network front end for the diagnostic shell. Absent = not compiled in.
        cv.Optional(CONF_SHELL): _SHELL_SCHEMA,
    }
    ).extend(cv.COMPONENT_SCHEMA),
    _validate_distinct_pins,
)


async def to_code(config):
    _copy_protocol_stack()

    # dali_phy.c.inc drives the bus timing from a gptimer, and takes RX edges
    # from an MCPWM capture channel on a chip that has one. ESPHome leaves out
    # the IDF drivers nothing asks for.
    include_builtin_idf_component("esp_driver_gptimer")
    include_builtin_idf_component("esp_driver_mcpwm")

    # The TX bit clock is a GPTIMER alarm every 104 us. An ISR that is not
    # cache-safe is masked whenever the flash cache is off, which ESPHome does
    # for every NVS commit (light restore state, the group map, the address
    # backup): a frame in flight then holds the bus at whatever half-bit it was
    # on, and is still counted as sent. The native build sets the same options
    # in sdkconfig.defaults. The TX ISR calls gpio_set_level(), which has to be
    # in IRAM once the ISR can run with the cache off.
    #
    # The RX edge interrupt has the same need: a command from a wall switch that
    # arrives during a commit is not sent again. The shared GPIO ISR service
    # cannot give it, because ESPHome installs that non-IRAM and every handler
    # on it would have to be IRAM-safe. The MCPWM capture interrupt is ours
    # alone. A chip without MCPWM ignores the option and uses the GPIO service.
    add_idf_sdkconfig_option("CONFIG_GPTIMER_ISR_CACHE_SAFE", True)
    add_idf_sdkconfig_option("CONFIG_GPIO_CTRL_FUNC_IN_IRAM", True)
    add_idf_sdkconfig_option("CONFIG_MCPWM_ISR_CACHE_SAFE", True)

    # Diagnostic only; not for dev or main. See dali_diag_heap.cpp.
    cg.add_build_flag("-Wl,--wrap=heap_caps_free")
    cg.add_build_flag("-Wl,--wrap=heap_caps_malloc_default")
    cg.add_build_flag("-Wl,--wrap=tcp_shutdown")
    cg.add_build_flag("-Wl,--wrap=tcp_close_ext")
    cg.add_build_flag("-Wl,--wrap=tcp_arg")
    cg.add_build_flag("-Wl,--wrap=tcp_err")

    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_pins(config[CONF_TX_PIN], config[CONF_RX_PIN]))

    if CONF_SCAN_STATUS in config:
        sens = await text_sensor.new_text_sensor(config[CONF_SCAN_STATUS])
        cg.add(var.set_scan_status_sensor(sens))

    if CONF_SCAN_RESULT in config:
        sens = await text_sensor.new_text_sensor(config[CONF_SCAN_RESULT])
        cg.add(var.set_scan_result_sensor(sens))

    if CONF_YAML_RESULT in config:
        sens = await text_sensor.new_text_sensor(config[CONF_YAML_RESULT])
        cg.add(var.set_yaml_result_sensor(sens))

    if CONF_COUPLERS_RESULT in config:
        sens = await text_sensor.new_text_sensor(config[CONF_COUPLERS_RESULT])
        cg.add(var.set_couplers_result_sensor(sens))

    if CONF_BUS_MONITOR in config:
        sens = await text_sensor.new_text_sensor(config[CONF_BUS_MONITOR])
        cg.add(var.set_bus_monitor_sensor(sens))

    if CONF_COMMAND_RESULT in config:
        sens = await text_sensor.new_text_sensor(config[CONF_COMMAND_RESULT])
        cg.add(var.set_command_result_sensor(sens))

    if CONF_BUS_FAULT in config:
        sens = await text_sensor.new_text_sensor(config[CONF_BUS_FAULT])
        cg.add(var.set_bus_fault_sensor(sens))

    if config[CONF_POLL_INTERVAL] > 0:
        cg.add(var.set_poll_interval(config[CONF_POLL_INTERVAL]))

    for entry in config[CONF_HEADLESS_DISPATCH]:
        cg.add(var.add_dispatch_entry(
            _FRAME_KIND[entry["frame_kind"]],
            _ADDRESS_KIND[entry["address_kind"]],
            entry["address"],
            entry[CONF_EVENT_INFORMATION],
            entry["instance"],
            _OUTPUT_TYPE[entry["output_type"]],
            entry["output_address"],
            _DISPATCH_ACTION[entry["action"]],
            entry["scene"],
            _GROUP_KIND.get(entry["address_kind"], 0),
            entry["instance_type"],
        ))

    if CONF_SHELL in config:
        shell_conf = config[CONF_SHELL]
        shell = cg.new_Pvariable(shell_conf[CONF_ID])
        await cg.register_component(shell, shell_conf)
        cg.add(shell.set_dali_component(var))
        # 0 = no TCP binding, which is what a key means.
        cg.add(shell.set_port(shell_conf.get(CONF_SHELL_PORT, 0)))
        cg.add(shell.set_idle_timeout(
            int(shell_conf[CONF_SHELL_IDLE_TIMEOUT].total_seconds)
        ))
        cg.add(shell.set_allow_commissioning(
            shell_conf[CONF_ALLOW_COMMISSIONING]
        ))

        web_conf = shell_conf.get(CONF_SHELL_WEB)
        if web_conf is not None:
            cg.add(shell.set_web_port(web_conf[CONF_WEB_PORT]))
            for host in web_conf[CONF_ALLOWED_HOSTS]:
                cg.add(shell.add_web_allowed_host(host))
            page = _build_web_page(locked=CONF_ENCRYPTION in shell_conf)
            page_name = "dali_shell_web_page_gz"
            page_bytes = ", ".join(str(b) for b in page)
            cg.add_global(cg.RawStatement(
                f"static const uint8_t {page_name}[{len(page)}] = {{{page_bytes}}};"
            ))
            cg.add(shell.set_web_page(cg.RawExpression(page_name), len(page)))

        if CONF_ENCRYPTION in shell_conf:
            from esphome.components import noise

            cg.add_define("USE_DALI_SHELL_ENCRYPTION")
            key = noise.decode_encryption_key(shell_conf[CONF_ENCRYPTION][CONF_KEY])
            key_name = "dali_shell_web_key"
            key_bytes = ", ".join(str(b) for b in key)
            cg.add_global(cg.RawStatement(
                f"static const uint8_t {key_name}[{len(key)}] = {{{key_bytes}}};"
            ))
            cg.add(shell.set_web_key(cg.RawExpression(key_name)))
