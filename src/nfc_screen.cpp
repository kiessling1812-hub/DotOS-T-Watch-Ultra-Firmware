#include "nfc_screen.h"
#include "tools_screen.h"
#include "theme.h"
#include "nfc_write_screen.h"
#include "hexhound.h"      // an NFC read is a "treat" for the pet
#include <LilyGoLib.h>
#include <SD.h>
#include "usb_sd.h"
#include "hq_config.h"
#include "http_requests.h"
#include "haptic.h"
#include "sfx.h"
// Defined in main.cpp
void clock_screen_show();

static lv_obj_t *nfc_screen;
static lv_obj_t *toggle_sw;
static lv_obj_t *status_label;
static lv_obj_t *read_btn;
static lv_obj_t *read_btn_label;
static lv_obj_t *write_btn;
static lv_obj_t *write_btn_label;
static lv_obj_t *data_panel;
static lv_obj_t *data_label;

static bool nfc_powered = false;

// Persist the NFC on/off state so it survives a reboot. Mirrors the
// small-file pattern used by gps_screen.cpp.
#define NFC_PATH "/Settings/nfc.txt"

static void nfc_save_power(bool on)
{
    if (!instance.isCardReady() || usb_sd_is_running()) return; // host owns SD when mounted
    if (!SD.exists("/Settings")) SD.mkdir("/Settings");
    File f = SD.open(NFC_PATH, FILE_WRITE);   // FILE_WRITE = truncate
    if (!f) return;
    f.printf("%d\n", on ? 1 : 0);
    f.close();
}

enum NfcReadState { NFC_IDLE, NFC_DISCOVERING };
static NfcReadState s_read_state  = NFC_IDLE;
static bool         s_card_ready  = false;
static uint8_t      s_raw_buf[512];
static char         s_last_uid[24] = "";    // "0431EF01974A10" for HQ
static bool         s_from_clock  = false;  // opened by BOOT from the clock
static bool         s_bg_armed    = false;  // background wake-up mode is running
static uint32_t     s_bg_wakes    = 0;      // antenna wake-ups since boot
static uint32_t     s_bg_reads    = 0;      // tags actually read since boot

// Called by the RFAL state machine (from within rfalNfcWorker)
static void on_rfal_notify(rfalNfcState st)
{
    if (st == RFAL_NFC_STATE_ACTIVATED) {
        s_card_ready = true;
    } else if (st == RFAL_NFC_STATE_POLL_TECHDETECT && s_bg_armed) {
        // Only reached from wake-up mode: the antenna saw something
        s_bg_wakes++;
        Serial.printf("[nfc-bg] antenna wake #%lu\n", (unsigned long)s_bg_wakes);
    }
}

static void start_discovery()
{
    rfalNfcDiscoverParam p;
    memset(&p, 0, sizeof(p));
    p.devLimit        = 1;
    p.techs2Find      = RFAL_NFC_POLL_TECH_A;
    p.GBLen           = RFAL_NFCDEP_GB_MAX_LEN;
    p.notifyCb        = on_rfal_notify;
    p.totalDuration   = 1000U;
    p.wakeupEnabled   = false;
    ReturnCode r = NFCReader.rfalNfcDiscover(&p);
    Serial.printf("[nfc] discover -> %d\n", (int)r);
}

// Appends NDEF record content to buf[n..bufsize]. Updates n.
static void append_ndef(NdefClass &ndef, rfalNfcDevice *dev, char *buf, int &n, int bufsize)
{
    ReturnCode err = ndef.ndefPollerContextInitialization(dev);
    if (err != ST_ERR_NONE) {
        n += snprintf(buf + n, bufsize - n, "(No NDEF support)");
        return;
    }

    ndefInfo info;
    err = ndef.ndefPollerNdefDetect(&info);
    if (err != ST_ERR_NONE) {
        n += snprintf(buf + n, bufsize - n, "(No NDEF message)");
        return;
    }

    uint32_t actual = 0;
    memset(s_raw_buf, 0, sizeof(s_raw_buf));
    err = ndef.ndefPollerReadRawMessage(s_raw_buf, sizeof(s_raw_buf), &actual);
    if (err != ST_ERR_NONE) {
        n += snprintf(buf + n, bufsize - n, "(Read error %d)", (int)err);
        return;
    }

    ndefMessage    msg;
    ndefConstBuffer ndefBuf = { s_raw_buf, actual };
    err = ndef.ndefMessageDecode(&ndefBuf, &msg);
    if (err != ST_ERR_NONE) {
        n += snprintf(buf + n, bufsize - n, "(Decode error %d)", (int)err);
        return;
    }

    ndefRecord *rec = ndefMessageGetFirstRecord(&msg);
    while (rec && n < bufsize - 120) {
        ndefType type;
        if (ndef.ndefRecordToType(rec, &type) == ST_ERR_NONE) {
            switch (type.id) {
            case NDEF_TYPE_RTD_TEXT: {
                uint8_t enc;
                ndefConstBuffer8 lang;
                ndefConstBuffer  sentence;
                ndef.ndefGetRtdText(&type, &enc, &lang, &sentence);
                n += snprintf(buf + n, bufsize - n, "Text: %.*s\n",
                    (int)sentence.length, (const char *)sentence.buffer);
                break;
            }
            case NDEF_TYPE_RTD_URI: {
                ndefConstBuffer proto, url;
                ndef.ndefGetRtdUri(&type, &proto, &url);
                n += snprintf(buf + n, bufsize - n, "URL: %.*s%.*s\n",
                    (int)proto.length,  (const char *)proto.buffer,
                    (int)url.length,    (const char *)url.buffer);
                break;
            }
            case NDEF_TYPE_MEDIA_WIFI: {
                ndefTypeWifi wifi;
                ndef.ndefGetWifi(&type, &wifi);
                n += snprintf(buf + n, bufsize - n, "WiFi: %.*s\nKey: %.*s\n",
                    (int)wifi.bufNetworkSSID.length, (const char *)wifi.bufNetworkSSID.buffer,
                    (int)wifi.bufNetworkKey.length,  (const char *)wifi.bufNetworkKey.buffer);
                break;
            }
            case NDEF_TYPE_RTD_AAR: {
                ndefConstBuffer aar;
                ndef.ndefGetRtdAar(&type, &aar);
                n += snprintf(buf + n, bufsize - n, "App: %.*s\n",
                    (int)aar.length, (const char *)aar.buffer);
                break;
            }
            default:
                n += snprintf(buf + n, bufsize - n, "Record type %d\n", (int)type.id);
                break;
            }
        }
        rec = ndefMessageGetNextRecord(rec);
    }
}

static void nfc_process_card()
{
    rfalNfcDevice *dev;
    NFCReader.rfalNfcGetActiveDevice(&dev);

    hexhound_note_nfc();   // hand-fed treat: bond + a little XP

    char buf[600];
    int  n = 0;

    // Card UID
    n += snprintf(buf + n, sizeof(buf) - n, "UID:");
    for (int i = 0; i < dev->nfcidLen; i++)
        n += snprintf(buf + n, sizeof(buf) - n, " %02X", dev->nfcid[i]);
    n += snprintf(buf + n, sizeof(buf) - n, "\n");
    // Compact UID for HQ, no spaces
    int u = 0;
    for (int i = 0; i < dev->nfcidLen && u < (int)sizeof(s_last_uid) - 2; i++)
        u += snprintf(s_last_uid + u, sizeof(s_last_uid) - u, "%02X", dev->nfcid[i]);

    // NDEF records
    NdefClass ndef(&NFCReader);
    append_ndef(ndef, dev, buf, n, (int)sizeof(buf));

    if (n == 0) n += snprintf(buf + n, sizeof(buf) - n, "(Empty)");
    buf[n] = '\0';

    lv_label_set_text(data_label, buf);
    lv_obj_scroll_to_y(data_panel, 0, LV_ANIM_OFF);
}

static void set_read_btn_scanning(bool scanning)
{
    if (scanning) {
        lv_obj_set_style_bg_color(read_btn, lv_color_make(0xCC, 0x22, 0x22), LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(read_btn_label, lv_color_white(), LV_PART_MAIN);
        lv_label_set_text(read_btn_label, "Stop");
    } else {
        lv_color_t bg  = nfc_powered ? ARGUS_ACCENT : lv_color_make(0x33, 0x33, 0x33);
        lv_color_t txt = nfc_powered ? lv_color_white()                 : lv_color_make(0x77, 0x77, 0x77);
        lv_obj_set_style_bg_color(read_btn, bg, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(read_btn_label, txt, LV_PART_MAIN);
        lv_label_set_text(read_btn_label, "Read");
    }
}

static void update_ui()
{
    lv_label_set_text(status_label, nfc_powered ? "NFC: ON" : "NFC: OFF");

    lv_color_t bg  = nfc_powered ? ARGUS_ACCENT : lv_color_make(0x33, 0x33, 0x33);
    lv_color_t txt = nfc_powered ? lv_color_white()                 : lv_color_make(0x77, 0x77, 0x77);

    lv_obj_set_style_bg_color(write_btn, bg,  LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_text_color(write_btn_label, txt, LV_PART_MAIN);

    // Read button always reflects the live scan state so it stays correct
    // when re-entering the screen mid-scan
    set_read_btn_scanning(s_read_state == NFC_DISCOVERING);
}

static void on_toggle(lv_event_t *e)
{
    nfc_powered = lv_obj_has_state(toggle_sw, LV_STATE_CHECKED);
    instance.powerControl(POWER_NFC, nfc_powered);
    if (nfc_powered) {
        instance.initNFC();
    } else {
        if (s_read_state == NFC_DISCOVERING) {
            NFCReader.rfalNfcDeactivate(false);
        }
        s_read_state = NFC_IDLE;
        set_read_btn_scanning(false);
        lv_label_set_text(data_label, "");
    }
    update_ui();
    nfc_save_power(nfc_powered); // survive reboot
}

static void on_read_btn(lv_event_t *e)
{
    if (!nfc_powered) return;

    if (s_read_state == NFC_DISCOVERING) {
        // Stop scanning
        s_read_state = NFC_IDLE;
        NFCReader.rfalNfcDeactivate(false);
        set_read_btn_scanning(false);
        lv_label_set_text(data_label, "");
    } else {
        // Start scanning
        s_card_ready = false;
        s_read_state = NFC_DISCOVERING;
        set_read_btn_scanning(true);
        lv_label_set_text(data_label, "Scanning...\nHold card near watch");
        start_discovery();
    }
}

static void on_write_btn(lv_event_t *e)
{
    if (!nfc_powered) return;
    // Stop any in-progress read scan before handing the reader to the writer
    if (s_read_state == NFC_DISCOVERING) {
        NFCReader.rfalNfcDeactivate(false);
        s_read_state = NFC_IDLE;
    }
    nfc_write_screen_show();
}

static lv_obj_t *make_btn(lv_obj_t *parent, const char *text, int x_ofs, int y_ofs,
                           lv_obj_t **out_label)
{
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_set_size(btn, 160, 60);
    lv_obj_set_style_radius(btn, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_make(0x33, 0x33, 0x33), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(btn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, x_ofs, y_ofs);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, ARGUS_TEXT_DIM, LV_PART_MAIN);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);

    *out_label = lbl;
    return btn;
}

void nfc_screen_create()
{
    nfc_screen = lv_obj_create(NULL);
    tools_attach_jump_gesture(nfc_screen);   // swipe-down -> Tools grid
    lv_obj_set_style_bg_color(nfc_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_border_width(nfc_screen, 0, LV_PART_MAIN);

    // Title
    lv_obj_t *title = lv_label_create(nfc_screen);
    lv_obj_set_style_text_color(title, argus_base_accent(), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, theme_title_font(), LV_PART_MAIN);
    lv_label_set_text(title, "NFC");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 5);

    // Power toggle
    toggle_sw = lv_switch_create(nfc_screen);
    lv_obj_set_ext_click_area(toggle_sw, 22);  // easier to hit
    lv_obj_set_size(toggle_sw, 100, 50);
    lv_obj_set_style_bg_color(toggle_sw, lv_color_make(0x44, 0x44, 0x44), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(toggle_sw, ARGUS_ACCENT, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(toggle_sw, on_toggle, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_align(toggle_sw, LV_ALIGN_TOP_MID, -90, 72);

    // Status label (right of toggle)
    status_label = lv_label_create(nfc_screen);
    lv_obj_set_style_text_color(status_label, ARGUS_TEXT, LV_PART_MAIN);
    lv_obj_set_style_text_font(status_label, theme_text_font(20), LV_PART_MAIN);
    lv_obj_align(status_label, LV_ALIGN_TOP_MID, 60, 87);

    // Read / Write buttons — gray until NFC is on
    read_btn  = make_btn(nfc_screen, "Read",  -90, 160, &read_btn_label);
    write_btn = make_btn(nfc_screen, "Write", +90, 160, &write_btn_label);
    lv_obj_add_event_cb(read_btn,  on_read_btn,  LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(write_btn, on_write_btn, LV_EVENT_CLICKED, NULL);

    // Scrollable data result panel
    data_panel = lv_obj_create(nfc_screen);
    lv_obj_set_size(data_panel, 390, 210);
    lv_obj_align(data_panel, LV_ALIGN_TOP_MID, 0, 232);
    lv_obj_set_style_bg_color(data_panel, lv_color_make(0x0A, 0x0A, 0x0A), LV_PART_MAIN);
    lv_obj_set_style_border_color(data_panel, lv_color_make(0x33, 0x33, 0x33), LV_PART_MAIN);
    lv_obj_set_style_border_width(data_panel, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(data_panel, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(data_panel, 8, LV_PART_MAIN);
    lv_obj_set_scroll_dir(data_panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(data_panel, LV_SCROLLBAR_MODE_AUTO);

    data_label = lv_label_create(data_panel);
    lv_obj_set_width(data_label, lv_pct(100));
    lv_obj_set_style_text_color(data_label, ARGUS_TEXT, LV_PART_MAIN);
    lv_obj_set_style_text_font(data_label, theme_text_font(14), LV_PART_MAIN);
    lv_label_set_long_mode(data_label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(data_label, "");

    // Navigation hint
    lv_obj_t *hint = lv_label_create(nfc_screen);
    lv_obj_set_style_text_color(hint, ARGUS_TEXT_DIM, LV_PART_MAIN);
    lv_obj_set_style_text_font(hint, theme_text_font(14), LV_PART_MAIN);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_text(hint, "Boot button to return");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);

    update_ui();
}

void nfc_screen_show()
{   
    nfc_bg_disarm();               // the NFC screen / quick scan owns the reader now
    s_from_clock = false;          // ← добавить: normal entry from Apps/radio chain
    bool hw_on = instance.pmu.isEnableDLDO1();
    nfc_powered = hw_on;
    if (hw_on)
        lv_obj_add_state(toggle_sw, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(toggle_sw, LV_STATE_CHECKED);
    update_ui();
    lv_scr_load(nfc_screen);
}

bool nfc_screen_is_active()
{
    return lv_screen_active() == nfc_screen;
}

// Boot-time power-on: bring NFC up the same way on_toggle does and reflect it on
// the switch. Called from setup() ONLY when the user opted NFC into "Enable at
// boot" (boot_prefs), so the enable decision lives in the caller and there is no
// per-radio file check here. Must run after the SD card is mounted
// (instance.begin) and after nfc_screen_create().
void nfc_screen_restore_power()
{
    // Power NFC on the same way on_toggle does.
    instance.powerControl(POWER_NFC, true);
    instance.initNFC();
    nfc_powered = true;
    update_ui();

    // Reflect on the toggle switch if the screen was already created.
    if (toggle_sw)
        lv_obj_add_state(toggle_sw, LV_STATE_CHECKED);
}


// ---- Quick scan: BOOT on the clock -> power NFC, scan, ALWAYS power off -----
static bool     s_quick          = false;   // quick scan session in progress
static uint32_t s_quick_start_ms = 0;
static const uint32_t QUICK_TIMEOUT_MS = 10000;

// "Tag read": strong double buzz + its own sound. Neither blocks the loop.
static void tag_feedback()
{
    haptic_tag_read();
    sfx_play(Sfx::Tag);
}

// End of every quick scan: stop discovery and cut NFC power, whatever the
// state was before BOOT was pressed.
static void quick_power_off()
{
    if (s_read_state == NFC_DISCOVERING) NFCReader.rfalNfcDeactivate(false);
    s_read_state = NFC_IDLE;
    instance.powerControl(POWER_NFC, false);
    nfc_powered = false;
    lv_obj_clear_state(toggle_sw, LV_STATE_CHECKED);
    update_ui();
    s_quick = false;
    Serial.println("[nfc-quick] NFC off");
}

// The SD card shares its SPI bus with the NFC chip that was just powered off:
// give it a moment, and retry before giving up.
static bool load_hq_config(HqConfig *c)
{
    for (int i = 1; i <= 3; i++) {
        delay(150);
        if (hq_config_load(c)) return true;
        Serial.printf("[nfc] config.txt read failed, try %d, heap %u\n",
                      i, (unsigned)ESP.getFreeHeap());
    }
    return false;
}

// Hand the UID to the HTTP Requests runner: same WiFi + animation + verdict.
static void quick_send_to_hq()
{
    HqConfig c;
    char path[40], url[160], name[32];
    snprintf(path, sizeof path, "/nfc/%s", s_last_uid);
    bool loaded = load_hq_config(&c);
    if (!loaded || !hq_config_url(&c, path, url, sizeof url)) {
        nfc_screen_show();                 // from the clock face the text was invisible
        s_from_clock = true;
        lv_label_set_text(data_label, loaded
            ? "Not sent: no 'hq = ...' in\n/HttpRequests/config.txt"
            : "Not sent: can't read\n/HttpRequests/config.txt");
        sfx_play(Sfx::Denied);
        return;                            // stay here, BOOT goes back
    }
    snprintf(name, sizeof name, "NFC %s", s_last_uid);
    Serial.printf("[nfc-quick] -> HQ %s\n", path);
    http_requests_run(name, "POST", url, true);
}

void nfc_screen_quick_scan()
{
    nfc_screen_show();                 // syncs nfc_powered with hardware, loads screen
    s_from_clock = true;
    if (!nfc_powered) {
        instance.powerControl(POWER_NFC, true);
        delay(20);                 // let the chip come up before init
        nfc_powered = true;
        lv_obj_add_state(toggle_sw, LV_STATE_CHECKED);
    }
    instance.initNFC();            // always: fresh RFAL state, no leftovers
    s_last_uid[0] = '\0';
    s_quick          = true;
    s_quick_start_ms = millis();
    s_card_ready     = false;
    s_read_state     = NFC_DISCOVERING;
    update_ui();
    lv_label_set_text(data_label, "Scanning...\nHold tag to screen");
    start_discovery();
    Serial.println("[nfc-quick] start");
}


bool nfc_screen_opened_from_clock() { return s_from_clock; }

// A real tag: RFAL is in ACTIVATED state and the device has a UID.
// Guards against activations without a tag (seen right after power-on).
static bool active_tag_ok()
{
    rfalNfcDevice *dev = nullptr;
    if (NFCReader.rfalNfcGetActiveDevice(&dev) != ST_ERR_NONE || !dev) return false;
    return dev->nfcidLen >= 4;
}

void nfc_screen_worker()
{
    // Quick scan left by BOOT/swipe before a tag was read: power down
    if (s_quick && !nfc_screen_is_active()) {
        Serial.println("[nfc-quick] left screen");
        quick_power_off();
        return;
    }

    if (s_read_state == NFC_IDLE) return;

    // Pause while the user is on another screen, but keep the read state
    // so returning to the NFC screen resumes the scan with the "Stop" button
    if (!nfc_screen_is_active()) return;

    NFCReader.rfalNfcWorker();

    if (s_card_ready) {
        s_card_ready = false;

        if (!active_tag_ok()) {                    // no real tag: keep scanning
            Serial.println("[nfc] false activation, rescanning");
            NFCReader.rfalNfcDeactivate(false);
            start_discovery();
            return;
        }

        nfc_process_card();

        if (s_quick) {
            NFCReader.rfalNfcDeactivate(false);   // back to IDLE, no new discovery
            s_read_state = NFC_IDLE;
            Serial.printf("[nfc-quick] tag read %s after %lu ms\n",
                          s_last_uid, (unsigned long)(millis() - s_quick_start_ms));
            tag_feedback();
            quick_power_off();
            if (s_last_uid[0]) quick_send_to_hq();
            else Serial.println("[nfc-quick] empty UID, not sent");
            return;
        }

        tag_feedback();
        NFCReader.rfalNfcDeactivate(true);
        NFCReader.rfalNfcaPollerSleep();
        s_read_state = NFC_IDLE;
        set_read_btn_scanning(false);
    } else if (s_quick && millis() - s_quick_start_ms > QUICK_TIMEOUT_MS) {
        Serial.println("[nfc-quick] timeout");
        quick_power_off();
        lv_label_set_text(data_label, "");
        clock_screen_show();          // don't leave the NFC screen hanging
    }
}

// ---- Background tag watch: ST25R3916 low-power wake-up mode -----------------
// Armed by main.cpp. The chip checks the antenna on its own timer with the RF
// field OFF and raises NFC_INT (GPIO5) only when the antenna amplitude changes.
// RFAL then polls ~0.5 s: a tag -> ACTIVATED, nothing -> back to wake-up mode.
static bool     s_bg_owns_power   = false;  // we powered NFC, so we power it off
static uint32_t s_bg_last_read_ms = 0;
static const uint32_t BG_REARM_COOLDOWN_MS = 3000;  // don't re-read the same tap

static void bg_start_discovery()
{
    rfalNfcDiscoverParam p;
    memset(&p, 0, sizeof(p));
    p.devLimit      = 1;
    p.techs2Find    = RFAL_NFC_POLL_TECH_A;
    p.GBLen         = RFAL_NFCDEP_GB_MAX_LEN;
    p.notifyCb      = on_rfal_notify;
    p.totalDuration = 500U;                   // poll after a wake, then back to WU
    p.wakeupEnabled       = true;
    p.wakeupConfigDefault = false;
    rfalWakeUpConfig &w   = p.wakeupConfig;
    w.period      = RFAL_WUM_PERIOD_200MS;    // default 500 ms is too slow for a tap
    w.irqTout     = false;
    w.swTagDetect = false;                    // HW compare: IRQ only on a real change
    w.indAmp.enabled    = true;
    w.indAmp.delta      = 2U;                 // sensitivity: bigger = fewer false wakes
    w.indAmp.reference  = RFAL_WUM_REFERENCE_AUTO;
    w.indAmp.autoAvg    = true;               // follow slow drift (wrist, temperature)
    w.indAmp.aaInclMeas = true;
    w.indAmp.aaWeight   = RFAL_WUM_AA_WEIGHT_16;
    ReturnCode r = NFCReader.rfalNfcDiscover(&p);
    Serial.printf("[nfc-bg] wake-up mode -> %d\n", (int)r);
}

void nfc_bg_arm()
{
    if (s_bg_armed) return;
    // NFC already in use (toggle on, quick scan, read/write): leave it alone
    if (instance.pmu.isEnableDLDO1() || s_quick || s_read_state != NFC_IDLE) return;
    if (s_bg_last_read_ms && millis() - s_bg_last_read_ms < BG_REARM_COOLDOWN_MS) return;

    instance.powerControl(POWER_NFC, true);
    delay(20);                                // let the chip come up before init
    if (!instance.initNFC()) {
        instance.powerControl(POWER_NFC, false);
        Serial.println("[nfc-bg] init failed");
        return;
    }
    s_bg_owns_power = true;
    s_card_ready    = false;
    s_bg_armed      = true;
    bg_start_discovery();
}

void nfc_bg_disarm()
{
    if (!s_bg_armed) return;
    s_bg_armed = false;
    NFCReader.rfalNfcDeactivate(false);       // also stops wake-up mode
    if (s_bg_owns_power) instance.powerControl(POWER_NFC, false);
    s_bg_owns_power = false;
    Serial.println("[nfc-bg] off");
}

bool nfc_bg_is_armed() { return s_bg_armed; }

bool nfc_bg_is_waiting()
{
    return s_bg_armed && NFCReader.rfalNfcGetState() == RFAL_NFC_STATE_WAKEUP_MODE;
}

uint32_t nfc_bg_wakes() { return s_bg_wakes; }
uint32_t nfc_bg_reads() { return s_bg_reads; }

bool nfc_bg_worker()
{
    if (!s_bg_armed) return false;
    NFCReader.rfalNfcWorker();
    if (!s_card_ready) return false;
    s_card_ready = false;

    if (!active_tag_ok()) {                   // activation without a real tag
        Serial.println("[nfc-bg] false activation");
        NFCReader.rfalNfcDeactivate(false);
        bg_start_discovery();
        return false;
    }

    // UID only: fast, works even if the tag is already gone again
    rfalNfcDevice *dev = nullptr;
    NFCReader.rfalNfcGetActiveDevice(&dev);
    int u = 0;
    s_last_uid[0] = '\0';
    for (int i = 0; i < dev->nfcidLen && u < (int)sizeof(s_last_uid) - 2; i++)
        u += snprintf(s_last_uid + u, sizeof(s_last_uid) - u, "%02X", dev->nfcid[i]);
    hexhound_note_nfc();

    Serial.printf("[nfc-bg] tag %s (wakes so far %lu)\n",
        s_last_uid, (unsigned long)s_bg_wakes);
        s_bg_reads++;
        s_bg_last_read_ms = millis();
    nfc_bg_disarm();                          // power off before Wi-Fi comes up
    tag_feedback();
    return s_last_uid[0] != '\0';
}

void nfc_bg_send() { quick_send_to_hq(); }