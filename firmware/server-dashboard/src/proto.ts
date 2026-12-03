// Zrcadlo firmware/common/cloud_proto.hpp, měnit jen spolu s ní (stejný PR).
// Názvy jsou stejné, jen bez prefixu CLOUD_.

export const FORMAT_VERSION = 1;
/** Verze "v", které server přijímá (při změně formátu chvíli i tu starou). */
export const SUPPORTED_VERSIONS: readonly number[] = [1];

// HTTP
export const PATH_INGEST = "/v1/ingest";
export const PATH_EXPORT = "/v1/export";
export const AUTH_HEADER = "Authorization";
export const AUTH_PREFIX = "Bearer ";
export const CONTENT_TYPE = "application/json";

export const HTTP_OK = 200;
export const HTTP_BAD_REQUEST = 400;
export const HTTP_UNAUTHORIZED = 401;
export const HTTP_FORBIDDEN = 403;
export const HTTP_TOO_LARGE = 413;
export const HTTP_TOO_MANY = 429;

// Limity
export const MAX_NODES = 3;
export const HIST_MAX = 144; // LET_HIST_SLOTS
export const SLOT_S = 600;
export const BOOT_ID_HEX_LEN = 8;
export const STR_MAX_LEN = 32;
export const MAX_BODY_BYTES = 8192;

// Klíče JSON: požadavek
export const K_V = "v";
export const K_TEAM = "team";
export const K_PANEL = "panel";
export const K_FW = "fw";
export const K_CYCLE = "cycle";
export const K_BATTERY_MV = "battery_mv";
export const K_BATTERY_PCT = "battery_pct";
export const K_EXCH_OK = "exch_ok";
export const K_EXCH_FAIL = "exch_fail";
export const K_RESET_REASON = "reset_reason";
export const K_NODES = "nodes";
export const K_NODE_ID = "node_id";
export const K_ONLINE = "online";
export const K_BOOT_ID = "boot_id";
export const K_RSSI = "rssi";
export const K_ERR = "err";
export const K_LAST = "last";
export const K_CO2 = "co2";
export const K_T_X100 = "t_x100";
export const K_RH_X100 = "rh_x100";
export const K_D15 = "d15";
export const K_AGE_S = "age_s";
export const K_HIST = "hist";
export const K_FIRST_SEQ = "first_seq";
export const K_PREV = "prev";
export const K_UPTIME_S = "uptime_s"; // u uzlu: RESP.uptime_s, nepovinné
// K_RESET_REASON se používá i u uzlu (RESP.reset_reason), nepovinné

// Klíče JSON: odpověď
export const K_OK = "ok";
export const K_SERVER_UNIX = "server_unix";
export const K_ACK = "ack";
export const K_LAST_SEQ = "last_seq";
export const K_INSERTED = "inserted";
export const K_DUPLICATES = "duplicates";
export const K_LANG = "lang"; // jazyk panelu, jen když je nastavený
export const K_ERROR = "error";

// Hodnoty K_LANG
export const LANG_CS = "cs";
export const LANG_EN = "en";
export const LANGS: readonly string[] = [LANG_CS, LANG_EN];
export type Lang = "cs" | "en";
export const isLang = (x: unknown): x is Lang => typeof x === "string" && LANGS.includes(x);

// Hodnoty K_RESET_REASON (CLOUD_RST_*), stejné pro panel i uzly. Server
// přijme i jiné (jen povolené znaky), dashboard je pak ukáže tak, jak jsou.
export const RST_POWERON = "poweron";
export const RST_EXTERNAL = "external";
export const RST_SOFTWARE = "software";
export const RST_PANIC = "panic";
export const RST_INT_WDT = "int_wdt";
export const RST_TASK_WDT = "task_wdt";
export const RST_WDT = "wdt";
export const RST_DEEPSLEEP = "deepsleep";
export const RST_BROWNOUT = "brownout";
export const RST_SDIO = "sdio";
export const RST_USB = "usb";
export const RST_JTAG = "jtag";
export const RST_EFUSE = "efuse";
export const RST_PWR_GLITCH = "pwr_glitch";
export const RST_CPU_LOCKUP = "cpu_lockup";
export const RST_OTHER = "other";

// Hodnoty K_ERROR
export const ERR_BAD_JSON = "bad_json";
export const ERR_BAD_SCHEMA = "bad_schema";
export const ERR_BAD_VERSION = "bad_version";
export const ERR_UNAUTHORIZED = "unauthorized";
export const ERR_FORBIDDEN = "forbidden";
export const ERR_TOO_LARGE = "too_large";
export const ERR_RATE_LIMITED = "rate_limited";
export const ERR_INTERNAL = "internal";

// Bity err_flags z firmware/common/let_proto.hpp (pro dashboard a diagnostiku)
export const LET_E_SENSOR_NO_RESP = 1 << 0;
export const LET_E_CRC = 1 << 1;
export const LET_E_NOT_READY = 1 << 2;
export const LET_E_OUT_OF_RANGE = 1 << 3;
export const LET_E_STALE = 1 << 4;
export const LET_I_HIST_PARTIAL = 1 << 5;
