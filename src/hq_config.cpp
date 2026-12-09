// hq_config.cpp - see hq_config.h
#include "hq_config.h"
#include "usb_sd.h"
#include <LilyGoLib.h>
#include <SD.h>
#include <string.h>

static const char *HQ_CFG = "/HttpRequests/config.txt";

static void copy_val(char *dst, size_t n, String v)
{
    v.trim();
    strlcpy(dst, v.c_str(), n);
}

bool hq_config_load(HqConfig *c)
{
    memset(c, 0, sizeof *c);
    if (!instance.isCardReady() || usb_sd_is_running()) return false;
    File f = SD.open(HQ_CFG, FILE_READ);
    if (!f) return false;

    bool first = true;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        if (first) {                        // Notepad may add a UTF-8 BOM
            first = false;
            if (line.startsWith("\xEF\xBB\xBF")) line.remove(0, 3);
        }
        line.trim();
        if (line.length() == 0 || line[0] == '#') continue;
        int eq = line.indexOf('=');
        if (eq < 0) continue;
        String key = line.substring(0, eq);
        key.trim();
        String val = line.substring(eq + 1);
        if      (key.equalsIgnoreCase("wifi"))  copy_val(c->wifi,  sizeof c->wifi,  val);
        else if (key.equalsIgnoreCase("hq"))    copy_val(c->hq,    sizeof c->hq,    val);
        else if (key.equalsIgnoreCase("token")) copy_val(c->token, sizeof c->token, val);
        else if (key.equalsIgnoreCase("ota"))   copy_val(c->ota,   sizeof c->ota,   val);
    }
    f.close();

    size_t n = strlen(c->hq);
    while (n > 0 && c->hq[n - 1] == '/') c->hq[--n] = '\0';
    return true;
}

bool hq_config_url(const HqConfig *c, const char *path, char *out, size_t n)
{
    if (!c->hq[0]) return false;
    int len = c->token[0]
        ? snprintf(out, n, "%s%s?token=%s", c->hq, path, c->token)
        : snprintf(out, n, "%s%s", c->hq, path);
    return len > 0 && (size_t)len < n;
}