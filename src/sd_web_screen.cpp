// sd_web_screen.cpp - SD card over WiFi: a small web page to browse, edit,
// upload, download and delete files without taking the card out.
//
// Needs in /HttpRequests/config.txt:
//   wifi = MyHomeWiFi           (password comes from /Settings/wifi_passwords.txt)
//   ota  = <password>           (the page login: user "watch", this password)
//
// The server only lives while this screen is open. Files are received into
// "<name>.part" and swapped in when complete, so a broken transfer never leaves
// half a file. The first edit of config.txt / wifi_passwords.txt in a session
// keeps the version that just got us online as .bak; if the edited one cannot
// join WiFi any more, the .bak is tried next.
#include "sd_web_screen.h"
#include "sd_web_page.h"
#include "radio_link.h"
#include "usb_sd.h"
#include "theme.h"
#include <LilyGoLib.h>
#include <SD.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include "esp_bt.h"
#include <string.h>

// Defined elsewhere
void ui_keep_awake(bool on);

static const char    *WEB_USER = "watch";
static const char    *HOST     = "twatch-ultra";            // http://twatch-ultra.local
static const char    *CFG      = "/HttpRequests/config.txt";
static const char    *CFG_BAK  = "/HttpRequests/config.bak";
static const char    *PWF      = "/Settings/wifi_passwords.txt";
static const char    *PWF_BAK  = "/Settings/wifi_passwords.bak";
static const uint32_t IDLE_MS  = 5UL * 60 * 1000;           // no request for 5 min -> WiFi off
static const int      MAX_LIST = 500;                       // entries shown per folder

static const lv_color_t C_OK   = lv_color_hex(0x33CC66);
static const lv_color_t C_WARN = lv_color_hex(0xFFCC00);
static const lv_color_t C_ERR  = lv_color_hex(0xE02020);
static const lv_color_t C_DIM  = lv_color_hex(0x9A9A9A);

enum WebState { WS_OFF, WS_CONNECTING, WS_READY };
static WebState   s_state  = WS_OFF;
static WebServer *s_server = nullptr;
static uint32_t   s_t0     = 0;          // last request (idle timeout)
static char       s_login[33];           // page password (= ota)

// WiFi logins to try in order: the live files first, then their .bak copies.
struct Login { char ssid[33]; char pw[64]; bool cfg_bak; bool pw_bak; };
static Login s_try[4];
static int   s_tries = 0, s_cur = 0;
static bool  s_cfg_saved = false, s_pwf_saved = false;   // .bak already made this session

static lv_obj_t   *s_screen = nullptr, *s_status = nullptr, *s_ip = nullptr, *s_log = nullptr;
static lv_timer_t *s_timer = nullptr;

static void set_status(const char *txt, lv_color_t col)
{
    lv_label_set_text(s_status, txt);
    lv_obj_set_style_text_color(s_status, col, LV_PART_MAIN);
}

static bool sd_ok() { return instance.isCardReady() && !usb_sd_is_running(); }

// ---- "key = value" files ---------------------------------------------------------
// cfg = true : config.txt rules (spaces around key and value, any case, BOM allowed)
// cfg = false: wifi_passwords.txt rules (exact SSID before the first '=')
// Same rules as hq_config.cpp / wifi_pass_store.cpp, but for any path.
static bool kv_get(const char *path, const char *key, bool cfg, String &out)
{
    out = "";
    if (!SD.exists(path)) return false;
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    bool found = false, first = true;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        if (first && cfg && line.startsWith("\xEF\xBB\xBF")) line.remove(0, 3);
        first = false;
        line.trim();
        if (line.length() == 0 || line[0] == '#') continue;
        int eq = line.indexOf('=');
        if (eq <= 0) continue;
        String k = line.substring(0, eq);
        String v = line.substring(eq + 1);
        if (cfg) { k.trim(); v.trim(); }
        if (cfg ? k.equalsIgnoreCase(key) : k == key) { out = v; found = true; }   // last one wins
    }
    f.close();
    return found && out.length() > 0;
}

static void add_login(const char *cfg, const char *pwf, bool cfg_bak, bool pw_bak)
{
    String ssid, pw;
    if (!kv_get(cfg, "wifi", true, ssid)) return;
    if (pw_bak && !SD.exists(pwf)) return;
    kv_get(pwf, ssid.c_str(), false, pw);              // none = open network
    for (int i = 0; i < s_tries; i++)
        if (ssid == s_try[i].ssid && pw == s_try[i].pw) return;   // same login already listed
    Login &l = s_try[s_tries++];
    strlcpy(l.ssid, ssid.c_str(), sizeof l.ssid);
    strlcpy(l.pw, pw.c_str(), sizeof l.pw);
    l.cfg_bak = cfg_bak;
    l.pw_bak  = pw_bak;
}

// ---- session ---------------------------------------------------------------------
static void stop_web(const char *why, bool err)
{
    if (s_server) {
        s_server->stop();
        delete s_server;
        s_server = nullptr;
        MDNS.end();
    }
    if (s_state != WS_OFF) radio_link_end();
    s_state = WS_OFF;
    ui_keep_awake(false);
    lv_timer_pause(s_timer);
    lv_label_set_text(s_ip, "");
    lv_label_set_text(s_log, "");
    char t[128];
    snprintf(t, sizeof t, "%s%stap here to start", why, why[0] ? "\n" : "");
    set_status(t, err ? C_ERR : C_DIM);
}

static void connect()
{
    if (s_state != WS_OFF) return;
    if (usb_sd_is_running())      { set_status("USB SD mode is on:\nturn it off first", C_ERR); return; }
    if (!instance.isCardReady())  { set_status("no SD card", C_ERR); return; }

    s_tries = s_cur = 0;
    s_cfg_saved = s_pwf_saved = false;
    add_login(CFG,     PWF,     false, false);
    add_login(CFG_BAK, PWF,     true,  false);
    add_login(CFG,     PWF_BAK, false, true);
    add_login(CFG_BAK, PWF_BAK, true,  true);
    String login;
    if (!kv_get(CFG, "ota", true, login)) kv_get(CFG_BAK, "ota", true, login);
    if (s_tries == 0 || login.length() == 0) {
        set_status("config.txt needs:\nwifi, ota", C_ERR);
        return;
    }
    strlcpy(s_login, login.c_str(), sizeof s_login);

    ui_keep_awake(true);
    set_status("> SILENCING BLUETOOTH...", C_OK);
    lv_refr_now(NULL);                 // show it before the blocking Bluetooth shutdown
    radio_link_begin(s_try[0].ssid, s_try[0].pw);
    s_state = WS_CONNECTING;
    lv_timer_resume(s_timer);
}

static void connect_later(lv_timer_t *)
{
    if (lv_screen_active() == s_screen) connect();     // may have been left already
}

// ---- web helpers -------------------------------------------------------------------
static void log_line(const char *what, const String &path, lv_color_t col)
{
    String t = String(what) + " " + path.substring(path.lastIndexOf('/') + 1);
    lv_label_set_text(s_log, t.c_str());
    lv_obj_set_style_text_color(s_log, col, LV_PART_MAIN);
}

static void reply(int code, const String &txt)
{
    s_server->sendHeader("Cache-Control", "no-store");
    s_server->send(code, "text/plain; charset=utf-8", txt);
}

static bool logged_in() { return s_server->authenticate(WEB_USER, s_login); }

// Every page/API call starts here. change = true for calls that modify the card:
// those must carry our own header, which other web sites cannot add, so a page
// open in another tab cannot use the browser's saved login to write files.
static bool allowed(bool change)
{
    s_t0 = millis();
    if (!logged_in()) { s_server->requestAuthentication(DIGEST_AUTH, "T-Watch SD"); return false; }
    if (change && s_server->header("X-Watch") != "1") { reply(403, "missing header"); return false; }
    if (!sd_ok()) { reply(503, "SD card is not available"); return false; }
    return true;
}

static bool path_ok(const String &p)
{
    if (p.length() == 0 || p.length() > 200 || p[0] != '/') return false;
    if (p.indexOf("..") >= 0 || p.indexOf("//") >= 0) return false;
    for (unsigned i = 0; i < p.length(); i++) {
        unsigned char c = p[i];
        if (c < 0x20 || strchr("\\:*?\"<>|", c)) return false;
    }
    return true;
}

static bool is_cfg(const String &p) { return p.equalsIgnoreCase(CFG); }
static bool is_pwf(const String &p) { return p.equalsIgnoreCase(PWF); }

static String json_str(const char *s)
{
    String o = "\"";
    for (; *s; s++) {
        unsigned char c = *s;
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20)         o += ' ';
        else                       o += (char)c;
    }
    return o + "\"";
}

// ---- GET /  /api/ls  /api/get ---------------------------------------------------------
static void h_page()
{
    if (!allowed(false)) return;
    s_server->sendHeader("Cache-Control", "no-store");
    s_server->send_P(200, "text/html; charset=utf-8", SD_WEB_PAGE);
}

static void h_list()
{
    if (!allowed(false)) return;
    String path = s_server->arg("path");
    if (!path_ok(path)) { reply(400, "bad path"); return; }
    File dir = SD.open(path);
    if (!dir || !dir.isDirectory()) { reply(404, "no such folder"); return; }

    s_server->sendHeader("Cache-Control", "no-store");
    s_server->setContentLength(CONTENT_LENGTH_UNKNOWN);
    s_server->send(200, "application/json", "");
    String out = "{\"note\":";
    out += json_str(s_try[s_cur].cfg_bak || s_try[s_cur].pw_bak
                    ? "WiFi login from config.txt / wifi_passwords.txt failed: the watch used the .bak copy. Please fix the file."
                    : "");
    out += ",\"files\":[";
    int  n    = 0;
    bool more = false;
    while (true) {
        File f = dir.openNextFile();
        if (!f) break;
        if (n == MAX_LIST) { more = true; break; }
        if (n++) out += ',';
        out += "{\"n\":" + json_str(f.name());
        if (f.isDirectory()) out += ",\"d\":1}";
        else                 out += ",\"s\":" + String((unsigned long)f.size()) + "}";
        if (out.length() > 1000) { s_server->sendContent(out); out = ""; }
    }
    out += more ? "],\"more\":1}" : "]}";
    s_server->sendContent(out);
    s_server->sendContent("");                         // end of the chunked reply
}

static void h_get()
{
    if (!allowed(false)) return;
    String path = s_server->arg("path");
    if (!path_ok(path)) { reply(400, "bad path"); return; }
    File f = SD.open(path, FILE_READ);
    if (!f || f.isDirectory()) { reply(404, "no such file"); return; }
    log_line("sending", path, C_WARN);
    lv_refr_now(NULL);                                 // a big file blocks the UI for a while
    s_server->sendHeader("Cache-Control", "no-store");
    s_server->sendHeader("Content-Disposition", "attachment");
    s_server->streamFile(f, "application/octet-stream");
    f.close();
    log_line("sent", path, C_OK);
    s_t0 = millis();
}

// ---- POST /api/put (multipart body; used by both Save and Upload) ---------------------
static File   s_up;               // the open .part file
static String s_up_path;          // final name
static int    s_up_code = 0;      // 0 = fine so far, else the HTTP error to answer
static String s_up_msg;

static String part_of(const String &p) { return p + ".part"; }

static void up_fail(int code, const char *msg)
{
    if (s_up) s_up.close();
    if (s_up_path.length()) SD.remove(part_of(s_up_path));
    s_up_path = "";
    s_up_code = code;
    s_up_msg  = msg;
}

// Runs while the body arrives. It cannot answer yet: errors are kept for h_put().
static void h_put_body()
{
    HTTPUpload &u = s_server->upload();
    s_t0 = millis();

    if (u.status == UPLOAD_FILE_START) {
        if (s_up) s_up.close();
        s_up_path = "";
        s_up_code = 0;
        s_up_msg  = "";
        if (!logged_in() || s_server->header("X-Watch") != "1") { s_up_code = 403; return; }   // h_put() replies
        if (!sd_ok()) { up_fail(503, "SD card is not available"); return; }
        String path = s_server->arg("path");
        if (!path_ok(path) || path.endsWith("/")) { up_fail(400, "bad file name"); return; }
        File old = SD.open(path);
        bool is_dir = old && old.isDirectory();
        if (old) old.close();
        if (is_dir) { up_fail(409, "a folder has this name"); return; }
        s_up = SD.open(part_of(path), FILE_WRITE);     // truncates
        if (!s_up) { up_fail(500, "cannot create the file"); return; }
        s_up_path = path;
        log_line("receiving", path, C_WARN);
        lv_refr_now(NULL);
    } else if (u.status == UPLOAD_FILE_WRITE) {
        if (s_up_path.length() && s_up.write(u.buf, u.currentSize) != u.currentSize)
            up_fail(507, "write error (card full?)");
    } else if (u.status == UPLOAD_FILE_END) {
        if (!s_up_path.length()) return;
        s_up.close();
        File f = SD.open(part_of(s_up_path), FILE_READ);
        bool ok = f && f.size() == u.totalSize;
        if (f) f.close();
        if (!ok) up_fail(507, "write error (card full?)");
    } else {                                           // UPLOAD_FILE_ABORTED
        if (s_up_path.length()) log_line("broke off:", s_up_path, C_ERR);
        up_fail(400, "transfer broke off");
    }
}

// Would the watch still get online with this new file? "" = yes.
static String lockout_risk(const String &path, const char *part)
{
    if (is_cfg(path)) {
        String ssid, ota, pw;
        if (!kv_get(part, "wifi", true, ssid)) return "there is no \"wifi = ...\" line";
        if (!kv_get(part, "ota", true, ota))   return "there is no \"ota = ...\" line (login and firmware upload)";
        if (ssid.length() > 32) return "the wifi name is longer than 32 characters";
        if (ota.length() > 32)  return "the ota password is longer than 32 characters";
        if (!kv_get(PWF, ssid.c_str(), false, pw))
            return "wifi_passwords.txt has no password for \"" + ssid + "\" (typo in the name?)";
    } else if (is_pwf(path)) {
        String ssid, pw;
        if (!kv_get(CFG, "wifi", true, ssid)) return "";
        if (!kv_get(part, ssid.c_str(), false, pw)) return "there is no password for \"" + ssid + "\" any more";
        if (ssid == s_try[s_cur].ssid && pw != s_try[s_cur].pw)
            return "the password for \"" + ssid + "\" differs from the one that works right now";
    }
    return "";
}

static bool copy_file(const char *from, const char *to)
{
    File in = SD.open(from, FILE_READ);
    if (!in) return false;
    File out = SD.open(to, FILE_WRITE);
    if (!out) { in.close(); return false; }
    uint8_t buf[256];
    bool ok = true;
    while (ok && in.available()) {
        int n = in.read(buf, sizeof buf);
        if (n <= 0 || out.write(buf, n) != (size_t)n) ok = false;
    }
    in.close();
    out.close();
    return ok;
}

// Keep the version that got us online. Once per session and only if the live
// file (not its .bak) was the one used: two bad saves in a row must not
// overwrite the good copy.
static bool keep_backup(const String &path)
{
    const Login &l = s_try[s_cur];
    if (is_cfg(path) && !s_cfg_saved && !l.cfg_bak) return s_cfg_saved = copy_file(CFG, CFG_BAK);
    if (is_pwf(path) && !s_pwf_saved && !l.pw_bak && SD.exists(PWF))
        return s_pwf_saved = copy_file(PWF, PWF_BAK);
    return true;
}

// FAT cannot rename over an existing file: move the old one aside first.
static bool swap_in(const String &part, const String &path)
{
    String old = path + ".old";
    bool had = SD.exists(path);
    if (had) {
        SD.remove(old);
        if (!SD.rename(path, old)) return false;
    }
    if (!SD.rename(part, path)) {
        if (had) SD.rename(old, path);
        return false;
    }
    if (had) SD.remove(old);
    return true;
}

static void h_put()
{
    if (!allowed(true)) return;                        // nothing was written in this case
    if (s_up_code) { reply(s_up_code, s_up_msg); s_up_code = 0; return; }
    if (!s_up_path.length()) { reply(400, "no file in the request"); return; }

    String path = s_up_path, part = part_of(path);
    if (s_server->arg("force") != "1") {
        String risk = lockout_risk(path, part.c_str());
        if (risk.length()) {                           // page asks "save anyway?"
            up_fail(0, "");
            log_line("not saved:", path, C_WARN);
            reply(422, risk);
            return;
        }
    }
    if (!keep_backup(path))   { up_fail(0, ""); reply(500, "could not write the .bak copy, nothing changed"); return; }
    if (!swap_in(part, path)) { up_fail(0, ""); reply(500, "could not replace the file"); return; }
    s_up_path = "";
    log_line("saved", path, C_OK);
    reply(200, "saved");
}

// ---- POST /api/del -------------------------------------------------------------------
static void h_del()
{
    if (!allowed(true)) return;
    String path = s_server->arg("path");
    if (!path_ok(path))               { reply(400, "bad path"); return; }
    if (is_cfg(path) || is_pwf(path)) { reply(403, "the watch needs this file to get online"); return; }
    File f = SD.open(path);
    bool file = f && !f.isDirectory();
    if (f) f.close();
    if (!file)            { reply(404, "no such file"); return; }
    if (!SD.remove(path)) { reply(500, "could not delete"); return; }
    log_line("deleted", path, C_WARN);
    reply(200, "deleted");
}

// ---- start / tick -----------------------------------------------------------------------
static void start_web()
{
    // Modem sleep slows transfers down, but it must stay on while Bluetooth is up.
    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) WiFi.setSleep(false);

    static const char *HDRS[] = { "X-Watch" };
    s_server = new WebServer(80);
    s_server->collectHeaders(HDRS, 1);
    s_server->on("/",        HTTP_GET,  h_page);
    s_server->on("/api/ls",  HTTP_GET,  h_list);
    s_server->on("/api/get", HTTP_GET,  h_get);
    s_server->on("/api/put", HTTP_POST, h_put, h_put_body);
    s_server->on("/api/del", HTTP_POST, h_del);
    s_server->onNotFound([]() { s_server->send(404, "text/plain", "not found"); });
    s_server->begin();
    MDNS.begin(HOST);

    s_state = WS_READY;
    s_t0    = millis();
    lv_label_set_text(s_ip, WiFi.localIP().toString().c_str());
    bool bak = s_try[s_cur].cfg_bak || s_try[s_cur].pw_bak;
    set_status(bak ? "ONLINE WITH .BAK COPY\nfix config.txt / wifi_passwords.txt"
                   : "SD CARD ONLINE\nopen this address in a browser\nuser: watch   password: ota",
               bak ? C_WARN : C_OK);
}

static void on_tick(lv_timer_t *)
{
    if (s_state == WS_CONNECTING) {
        RadioLink st = radio_link_poll();
        if (st == RadioLink::Failed) {
            char t[64];
            snprintf(t, sizeof t, "WIFI FAILED: %s", radio_link_error());
            if (s_cur + 1 < s_tries) {                 // next login (.bak copy)
                s_cur++;
                radio_link_end();
                radio_link_begin(s_try[s_cur].ssid, s_try[s_cur].pw);
                return;
            }
            stop_web(t, true);
            return;
        }
        if (st == RadioLink::Ready) { start_web(); return; }
        char t[64];
        snprintf(t, sizeof t, "%s%.*s%s",
                 st == RadioLink::Starting ? "> SILENCING BLUETOOTH" : "> BREACHING WIFI",
                 (int)((millis() / 300) % 4), "...",
                 s_cur ? "\n(trying the .bak copy)" : "");
        set_status(t, C_OK);
        return;
    }
    if (s_state == WS_READY) {
        if (radio_link_poll() == RadioLink::Failed) { stop_web("WiFi lost", true); return; }
        s_server->handleClient();                      // one request; a transfer runs to its end in here
        if (millis() - s_t0 > IDLE_MS) stop_web("radio off (idle)", false);
    }
}

// ---- UI ----------------------------------------------------------------------------------
static void on_status_click(lv_event_t *) { if (s_state == WS_OFF) connect(); }

static void on_unloaded(lv_event_t *)
{
    // Screen replaced (swipe, BOOT, auto-home): never leave WiFi on.
    if (s_state != WS_OFF) stop_web("", false);
}

static lv_obj_t *make_label(int font, lv_color_t col, int y)
{
    lv_obj_t *l = lv_label_create(s_screen);
    lv_obj_set_width(l, 340);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(l, theme_text_font(font), LV_PART_MAIN);
    lv_obj_set_style_text_color(l, col, LV_PART_MAIN);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_text(l, "");
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

void sd_web_screen_create()
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_screen, on_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

    lv_label_set_text(make_label(20, C_DIM, 22), "SD OVER WIFI");
    s_ip     = make_label(28, lv_color_white(), 110);
    s_status = make_label(16, C_OK, 180);
    s_log    = make_label(16, C_DIM, 300);
    lv_obj_add_flag(s_status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_status, on_status_click, LV_EVENT_CLICKED, NULL);

    s_timer = lv_timer_create(on_tick, 20, NULL);
    lv_timer_pause(s_timer);                           // runs only during a session
}

void sd_web_screen_show()
{
    if (!s_screen) sd_web_screen_create();
    lv_scr_load(s_screen);
    if (s_state != WS_OFF) return;
    lv_label_set_text(s_ip, "");
    lv_label_set_text(s_log, "");
    set_status("> STANDBY...", C_OK);
    lv_timer_t *t = lv_timer_create(connect_later, 120, NULL);
    lv_timer_set_repeat_count(t, 1);                   // one shot, LVGL deletes it afterwards
}
