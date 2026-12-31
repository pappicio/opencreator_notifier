/*
 * OpenCreator Notifier - native core (Creator 5).
 *
 * C port of app/telegram_notify.py (+ macro_manager, macro_scanner,
 * moonraker_config, sbc_sync): web UI/API on port 8888, SSH-account login,
 * Moonraker monitor, macro scanner/manager, SBC macro sync.
 *
 * Python is only started on demand and exits immediately:
 *   app/oc_sender.py     delivers a notification through Apprise (not used with an external Apprise server)
 *   app/oc_providers.py  provider definitions / validation
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>

#include "happypage.h"
#include "json.h"
#include <malloc.h>
#include "macros.h"
#include "util.h"
#include "oc_peer.h"

#define VERSION "0.12.0"
#define SESSION_TTL (30 * 60)
#define COOKIE_NAME "oc_opencreator_notifier"
#define MAX_SESSIONS 64
#define PHOTO_MAX (4 * 1024 * 1024)

static const char *EVENT_KEYS[] = {"printer_started", "started", "paused", "resumed", "complete", "error", "cancelled", NULL};
static const char *RELAY_EVENTS[] = {"started", "paused", "resumed", "complete", "error", "cancelled", NULL};

/* ---------------- paths / settings ---------------- */

static char ROOT[512], DATA[600], LOG_FILE[600], CONFIG_FILE[700], CONFIG_DIR[600], MONITOR_STATE_FILE[700],
    MODE_MARKER[600], LANG_DIR[600], USER_LANG_DIR[700], API_CONFIG[600], SECRETS_FILE[700], GEN_CONF[700], PY_SENDER[300], PY_BASE[300],
    HELPER_SENDER[700], HELPER_PROVIDERS[700], MOONRAKER[300];
static int WEB_PORT = 8888;
static volatile int sbc_notifier; /* tunneled: the SBC runs its own notifier (oc-tunneled-notifier), this one keeps quiet */

static pthread_mutex_t config_mu = PTHREAD_MUTEX_INITIALIZER;
static Json *config;
static pthread_mutex_t state_mu = PTHREAD_MUTEX_INITIALIZER;
static char st_connection[32] = "Starting", st_state[32] = "unknown", st_filename[512], st_message[512],
            st_last_event[64] = "None";
static int st_progress;
static pthread_mutex_t mr_mu = PTHREAD_MUTEX_INITIALIZER;
static double mr_checked;

static const char *envd(const char *name, const char *def)
{
    const char *v = getenv(name);
    return (v && *v) ? v : def;
}

static double mono_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* ---------------- helpers ---------------- */

static int in_list(const char *const *list, const char *s)
{
    for (; *list; list++)
        if (strcmp(*list, s) == 0)
            return 1;
    return 0;
}

static int tunneled(void)
{
    struct stat st;
    return stat(MODE_MARKER, &st) == 0 && (st.st_mode & 0111);
}

/* "soc" | "tunneled" | "unknown" | "disabled" | "sbc" (the notifier of the SBC does the work) */
static const char *runtime_state(const Json *cfg)
{
    struct stat st;
    Json *en = jget(cfg, "enable_service");
    if (en && !jtruthy(en))
        return "disabled";
    if (stat(MODE_MARKER, &st) != 0)
        return "unknown";
    if (!(st.st_mode & 0111))
        return "soc";
    return sbc_notifier ? "sbc" : "tunneled";
}

static Json *cfg_snapshot(void)
{
    Json *c;
    pthread_mutex_lock(&config_mu);
    c = json_dup(config);
    pthread_mutex_unlock(&config_mu);
    return c;
}

static int cfg_int(const Json *cfg, const char *key, int def)
{
    long long v;
    Json *j = jget(cfg, key);
    if (j && jto_int(j, &v) == 0)
        return (int)v;
    return def;
}

static int cfg_bool(const Json *cfg, const char *key, int def)
{
    Json *j = jget(cfg, key);
    return j ? jtruthy(j) : def;
}

static const char *cfg_str(const Json *cfg, const char *key, const char *def)
{
    Json *j = jget(cfg, key);
    return (j && j->t == J_STR) ? j->s : def;
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static int valid_lang_code(const char *c) /* [a-z]{2}(?:-[A-Z]{2})? */
{
    size_t n = strlen(c);
    if (n != 2 && n != 5)
        return 0;
    if (!islower((unsigned char)c[0]) || !islower((unsigned char)c[1]))
        return 0;
    if (n == 5 && (c[2] != '-' || !isupper((unsigned char)c[3]) || !isupper((unsigned char)c[4])))
        return 0;
    return 1;
}

static int valid_id(const char *s) /* [a-zA-Z0-9_-]{1,64} */
{
    size_t n = strlen(s), k;
    if (n < 1 || n > 64)
        return 0;
    for (k = 0; k < n; k++)
        if (!(isalnum((unsigned char)s[k]) && (unsigned char)s[k] < 128) && s[k] != '_' && s[k] != '-')
            return 0;
    return 1;
}

/* ---------------- config ---------------- */

static Json *default_events(int v)
{
    Json *o = jobj();
    const char *const *k;
    for (k = EVENT_KEYS; *k; k++)
        jset(o, *k, jbool(v));
    return o;
}

static Json *default_config(void)
{
    Json *c = jobj(), *es = jobj();
    const char *const *k;

    jset(c, "services", jarr());
    jset(c, "name", jstr("Creator 5"));
    jset(c, "snapshot_url", jstr("http://127.0.0.1:8080/?action=snapshot"));
    jset(c, "apprise_server", jstr(""));
    for (k = EVENT_KEYS; *k; k++)
        jset(es, *k, jbool(strcmp(*k, "printer_started") != 0));
    jset(c, "event_screenshots", es);
    jset(c, "enable_service", jbool(1));
    jset(c, "moonraker_relay_active", jbool(0));
    jset(c, "events", default_events(1));
    jset(c, "progress_percent", jint(0));
    jset(c, "progress_screenshot", jbool(0));
    jset(c, "poll_interval", jint(3));
    jset(c, "macro_preferences", jobj());
    jset(c, "enable_plugins", jbool(1));
    jset(c, "plugin_sources", jobj());
    jset(c, "web_refresh_interval", jint(3));
    jset(c, "language", jstr("en"));
    return c;
}

static const char *safe_line(const char *v, int limit, char *out, size_t outsz)
{
    size_t n = 0, k;
    for (k = 0; v[k] && n < (size_t)limit && n + 1 < outsz; k++)
        out[n++] = (v[k] == '\r' || v[k] == '\n') ? ' ' : v[k];
    out[n] = '\0';
    str_trim(out);
    return out;
}

/* moonraker.secrets + moonraker-generated.conf (caller holds config_mu) */
static void write_generated_files(void)
{
    char token[80] = "", *old, *text, *dump;
    Json *sec = jobj(), *inner = jobj(), *old_json, *services, *events;
    SB conf, evs;
    size_t k;
    char name[200], relay_url[160];
    int any_service = 0;

    mkdir_p(DATA, 0755);

    old = read_file(SECRETS_FILE, NULL, 1 << 20);
    if (old) {
        old_json = json_parse(old, strlen(old), NULL, 0);
        if (old_json) {
            Json *oc = jget(old_json, "opencreator_notifier"), *t = oc ? jget(oc, "_relay_token") : NULL;
            if (t && t->t == J_STR && t->s[0] && strlen(t->s) < sizeof(token))
                snprintf(token, sizeof(token), "%s", t->s);
            json_free(old_json);
        }
        free(old);
    }
    if (!token[0])
        rand_hex(token, 32);

    snprintf(relay_url, sizeof(relay_url), "json://%s@127.0.0.1:8888/api/moonraker-event", token);
    jset(inner, "_relay_token", jstr(token));
    jset(inner, "relay_url", jstr(relay_url));

    services = jget(config, "services");
    for (k = 0; services && services->t == J_ARR && k < services->len; k++) {
        Json *s = services->items[k];
        const char *id, *url;
        if (s->t != J_OBJ)
            continue;
        if (!jtruthy(jget(s, "enabled")) && jget(s, "enabled"))
            continue;
        id = jstr_or(s, "id", "");
        url = jstr_or(s, "url", "");
        if (!valid_id(id))
            continue;
        {
            const char *p = url;
            if (!isalpha((unsigned char)*p))
                continue;
            while (isalnum((unsigned char)*p) || *p == '+' || *p == '.' || *p == '-')
                p++;
            if (strncmp(p, "://", 3) != 0)
                continue;
        }
        jset(inner, id, jstr(url));
    }
    jset(sec, "opencreator_notifier", inner);
    dump = json_dump(sec, 2, 0, NULL);
    {
        SB out;
        sb_init(&out);
        sb_add(&out, dump);
        sb_add(&out, "\n");
        write_file_atomic(SECRETS_FILE, out.p, out.n, 0600);
        sb_free(&out);
    }
    free(dump);
    json_free(sec);

    /* moonraker config */
    sb_init(&conf);
    sb_init(&evs);
    events = jget(config, "events");
    for (k = 0; RELAY_EVENTS[k]; k++) {
        Json *e = events ? jget(events, RELAY_EVENTS[k]) : NULL;
        if (!e || jtruthy(e)) {
            if (evs.n)
                sb_add(&evs, ", ");
            sb_add(&evs, RELAY_EVENTS[k]);
        }
    }
    for (k = 0; services && services->t == J_ARR && k < services->len; k++) {
        Json *s = services->items[k], *en = s->t == J_OBJ ? jget(s, "enabled") : NULL;
        if (s->t == J_OBJ && (!en || jtruthy(en)))
            any_service = 1;
    }
    if (cfg_bool(config, "enable_service", 1) && evs.n && any_service) {
        const char *nm = cfg_str(config, "name", "Creator 5");
        safe_line(nm, 80, name, sizeof(name));
        if (!name[0])
            snprintf(name, sizeof(name), "Creator 5");
        sb_add(&conf, "# OpenCreator Notifier - generated file\n# Managed by the OpenCreator Notifier plugin.\n\n"
                      "[notifier oc_relay]\nurl: { secrets['opencreator_notifier']['relay_url'] }\n");
        sb_addf(&conf, "events: %s\ntitle: %s\n", evs.p, name);
        sb_add(&conf, "body: { event_name }|{ event_args[1].filename if event_args|length > 1 else event_message }\n");
    }
    text = sb_take(&conf);
    write_file_atomic(GEN_CONF, text, strlen(text), 0600);
    free(text);
    sb_free(&evs);
}

static void save_config_data_only(void)
{
    char *dump = json_dump(config, 2, 1, NULL);
    mkdir_p(DATA, 0755);
    if (write_file_atomic(CONFIG_FILE, dump, strlen(dump), 0600) != 0)
        LOGE("Could not save configuration: %s", strerror(errno));
    free(dump);
}

static void save_config(void)
{
    save_config_data_only();
    write_generated_files();
}

static void load_config(void)
{
    char *text = read_file(CONFIG_FILE, NULL, 4 * 1024 * 1024);
    Json *saved, *shots, *events, *old_shots;
    char err[160];
    size_t k;
    int legacy;
    Json *ev_old;

    pthread_mutex_lock(&config_mu);
    if (!text) {
        if (errno == ENOENT)
            save_config();
        else
            LOGE("Could not load configuration: %s", strerror(errno));
        pthread_mutex_unlock(&config_mu);
        return;
    }
    saved = json_parse(text, strlen(text), err, sizeof(err));
    free(text);
    if (!saved || saved->t != J_OBJ) {
        LOGE("Could not load configuration: %s", saved ? "not an object" : err);
        json_free(saved);
        pthread_mutex_unlock(&config_mu);
        return;
    }

    legacy = jget(saved, "send_photos") ? jtruthy(jget(saved, "send_photos")) : 1;
    old_shots = jget(saved, "event_screenshots");
    shots = jobj();
    for (k = 0; EVENT_KEYS[k]; k++) {
        int def = strcmp(EVENT_KEYS[k], "printer_started") == 0 ? 0 : legacy;
        Json *v = old_shots && old_shots->t == J_OBJ ? jget(old_shots, EVENT_KEYS[k]) : NULL;
        jset(shots, EVENT_KEYS[k], jbool(v ? jtruthy(v) : def));
    }
    jdel(saved, "send_photos");
    jset(saved, "event_screenshots", shots);

    for (k = 0; k < saved->len; k++)
        jset(config, saved->keys[k], json_dup(saved->items[k]));
    json_free(saved);

    ev_old = jget(config, "events");
    events = jobj();
    for (k = 0; EVENT_KEYS[k]; k++) {
        Json *v = ev_old && ev_old->t == J_OBJ ? jget(ev_old, EVENT_KEYS[k]) : NULL;
        jset(events, EVENT_KEYS[k], jbool(v ? jtruthy(v) : 1));
    }
    jset(config, "events", events);
    {
        Json *es = jget(config, "event_screenshots");
        for (k = 0; EVENT_KEYS[k]; k++)
            if (!jtruthy(jget(events, EVENT_KEYS[k])))
                jset(es, EVENT_KEYS[k], jbool(0));
    }
    save_config_data_only();
    pthread_mutex_unlock(&config_mu);
}

/* macro preferences: one shared entry per upper-case command name */
static Json *normalize_macro_preferences(const Json *raw)
{
    Json *result = jobj();
    size_t k;
    int pass;

    if (!raw || raw->t != J_OBJ)
        return result;
    for (pass = 0; pass < 2; pass++) { /* keys with '@' first, stable */
        for (k = 0; k < raw->len; k++) {
            char *name = xstrdup(raw->keys[k]), *at;
            const Json *v = raw->items[k];
            int has_at = strchr(raw->keys[k], '@') != NULL;
            if ((pass == 0) != has_at) {
                free(name);
                continue;
            }
            at = strchr(name, '@');
            if (at)
                *at = '\0';
            str_trim(name);
            str_upper(name);
            if (!match_name(name, 1, 1, 64) || strpbrk(name, "abcdefghijklmnopqrstuvwxyz") || v->t != J_OBJ) {
                free(name);
                continue;
            }
            {
                Json *e = jobj();
                Json *en = jget(v, "enabled"), *no = jget(v, "notify"), *sc = jget(v, "screenshot");
                jset(e, "enabled", jbool(en ? jtruthy(en) : 1));
                jset(e, "notify", jbool(no ? jtruthy(no) : 1));
                jset(e, "screenshot", jbool(sc ? jtruthy(sc) : 0));
                jset(result, name, e);
            }
            free(name);
        }
    }
    return result;
}

/* ---------------- language packs / texts ---------------- */

/* an uploaded language comes before the one of the plugin; name: with .json */
static void language_file(char *out, size_t sz, const char *name)
{
    snprintf(out, sz, "%s/%s", USER_LANG_DIR, name);
    if (access(out, R_OK) != 0)
        snprintf(out, sz, "%s/%s", LANG_DIR, name);
}

static Json *load_language_pack(const char *code_in)
{
    char code[16], name[32], path[1000], *text;
    Json *pack;

    snprintf(code, sizeof(code), "%s", code_in && valid_lang_code(code_in) ? code_in : "en");
    snprintf(name, sizeof(name), "%s.json", code);
    language_file(path, sizeof(path), name);
    text = read_file(path, NULL, 4 * 1024 * 1024);
    if (!text) {
        if (strcmp(code, "en") != 0)
            return load_language_pack("en");
        return NULL;
    }
    pack = json_parse(text, strlen(text), NULL, 0);
    free(text);
    if (!pack || pack->t != J_OBJ) {
        json_free(pack);
        if (strcmp(code, "en") != 0)
            return load_language_pack("en");
        return NULL;
    }
    return pack;
}

/* str.format with {name} placeholders. Returns NULL on unknown placeholder / bad syntax. */
static char *format_template(const char *t, const char *const *kv)
{
    SB out;
    const char *p;

    sb_init(&out);
    for (p = t; *p; p++) {
        if (*p == '{' && p[1] == '{') { sb_add(&out, "{"); p++; }
        else if (*p == '}' && p[1] == '}') { sb_add(&out, "}"); p++; }
        else if (*p == '{') {
            const char *e = strchr(p, '}'), *const *q;
            char key[64];
            size_t n;
            int found = 0;
            if (!e || (size_t)(e - p - 1) >= sizeof(key)) { sb_free(&out); return NULL; }
            n = (size_t)(e - p - 1);
            memcpy(key, p + 1, n);
            key[n] = '\0';
            for (q = kv; q && q[0]; q += 2)
                if (strcmp(q[0], key) == 0) {
                    sb_add(&out, q[1]);
                    found = 1;
                    break;
                }
            if (!found) { sb_free(&out); return NULL; }
            p = e;
        } else if (*p == '}') {
            sb_free(&out);
            return NULL;
        } else {
            sb_addn(&out, p, 1);
        }
    }
    return sb_take(&out);
}

static char *notification_text(const char *key, const char *const *kv)
{
    Json *cfg = cfg_snapshot(), *pack, *notes, *tpl;
    char *res = NULL;

    pack = load_language_pack(cfg_str(cfg, "language", "en"));
    json_free(cfg);
    notes = pack ? jget(pack, "notifications") : NULL;
    tpl = notes ? jget(notes, key) : NULL;
    if (tpl && tpl->t == J_STR)
        res = format_template(tpl->s, kv);
    json_free(pack);
    if (res)
        return res;

    pack = load_language_pack("en");
    notes = pack ? jget(pack, "notifications") : NULL;
    tpl = notes ? jget(notes, key) : NULL;
    if (tpl && tpl->t == J_STR)
        res = format_template(tpl->s, kv);
    json_free(pack);
    return res ? res : xstrdup(key);
}

/* ---------------- Moonraker / SBC ---------------- */

static int remote_host_ip(char *ip, size_t sz, int *v6)
{
    char *text = read_file(API_CONFIG, NULL, 1 << 20);
    Json *j;
    char host[256];
    int rc;

    if (oc_peer_linked(ip, sz) == 0) {
        free(text);
        *v6 = 0;
        return 0;
    }
    if (!text)
        return -1;
    j = json_parse(text, strlen(text), NULL, 0);
    free(text);
    if (!j)
        return -1;
    snprintf(host, sizeof(host), "%s", jstr_or(j, "remote_host", ""));
    json_free(j);
    str_trim(host);
    if (!host[0])
        return -1;
    rc = resolve_host_ip(host, ip, sz, v6);
    return rc;
}

/* "http://host:7125" of the SBC or -1 */
static int sbc_url(char *out, size_t sz)
{
    char ip[64];
    int v6 = 0;

    if (remote_host_ip(ip, sz < sizeof(ip) ? sz : sizeof(ip), &v6) != 0)
        return -1;
    if (starts_with(ip, "127.") || strcmp(ip, "::1") == 0)
        return -1;
    snprintf(out, sz, v6 ? "http://[%s]:7125" : "http://%s:7125", ip);
    return 0;
}

static void moonraker_url(char *out, size_t sz)
{
    char url[300];
    double now = mono_s();

    pthread_mutex_lock(&mr_mu);
    if (!strstr(MOONRAKER, "//127.0.0.1:") && now - mr_checked >= 60) {
        mr_checked = now;
        if (sbc_url(url, sizeof(url)) == 0 && strcmp(url, MOONRAKER) != 0) {
            LOGI("Moonraker address changed: %s -> %s", MOONRAKER, url);
            snprintf(MOONRAKER, sizeof(MOONRAKER), "%s", url);
        }
    }
    snprintf(out, sz, "%s", MOONRAKER);
    pthread_mutex_unlock(&mr_mu);
}

/* GET a Moonraker endpoint, parse JSON. Returns tree or NULL (err filled). */
static Json *moonraker_get(const char *path, char *err, size_t errsz)
{
    char base[300], url[700];
    HttpResp r;
    Json *j;

    moonraker_url(base, sizeof(base));
    snprintf(url, sizeof(url), "%s%s", base, path);
    if (http_request("GET", url, NULL, NULL, 0, 5, 4 * 1024 * 1024, &r) != 0) {
        snprintf(err, errsz, "%s", r.err);
        return NULL;
    }
    if (r.status < 200 || r.status >= 300) {
        snprintf(err, errsz, "HTTP Error %d", r.status);
        http_resp_free(&r);
        return NULL;
    }
    j = json_parse(r.body, r.len, err, errsz);
    http_resp_free(&r);
    return j;
}

static int upload_to_sbc(const char *base, const char *folder, const char *name, const char *data, size_t len)
{
    char boundary[40], url[400], hdr[160];
    SB body;
    HttpResp r;
    int rc;

    rand_hex(boundary, 16);
    sb_init(&body);
    sb_addf(&body, "--%s\r\nContent-Disposition: form-data; name=\"root\"\r\n\r\nconfig\r\n", boundary);
    sb_addf(&body, "--%s\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n%s\r\n", boundary, folder);
    sb_addf(&body, "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
                   "Content-Type: application/octet-stream\r\n\r\n", boundary, name);
    sb_addn(&body, data, len);
    sb_addf(&body, "\r\n--%s--\r\n", boundary);
    snprintf(url, sizeof(url), "%s/server/files/upload", base);
    snprintf(hdr, sizeof(hdr), "Content-Type: multipart/form-data; boundary=%s\r\n", boundary);
    rc = http_request("POST", url, hdr, body.p, body.n, 4, 1 << 20, &r);
    sb_free(&body);
    if (rc == 0 && (r.status < 200 || r.status >= 300))
        rc = -1;
    if (rc == 0)
        http_resp_free(&r);
    return rc;
}

static volatile double sbc_watch_at;   /* last time the Mode Monitor's Klipper module asked which macros to report */
static pthread_mutex_t copy_mu = PTHREAD_MUTEX_INITIALIZER;

/* The SBC reports its macros: with the module of the Mode Monitor (it asks every 30 s, while Klipper runs there, so in
 * tunneled mode only), or with the one that older versions put there over SSH. */
static int sbc_reports_macros(const char *base)
{
    char url[400];
    HttpResp r;
    int ok;

    if (!tunneled() || (sbc_watch_at > 0 && mono_s() - sbc_watch_at < 120))
        return 1;
    snprintf(url, sizeof(url), "%s/server/files/config/my-printer.cfg", base);
    if (http_request("GET", url, NULL, NULL, 0, 4, 1 << 20, &r) != 0)
        return 0;
    ok = r.status == 200 && strstr(r.body, "[oc_notifier]") != NULL;
    http_resp_free(&r);
    return ok;
}

/* The SBC runs oc-tunneled-notifier */
static int sbc_has_notifier(const char *base)
{
    char url[400], *port;
    HttpResp r;
    int found = 0;

    snprintf(url, sizeof(url) - 20, "%s", base);
    port = strrchr(url, ':');
    if (!port)
        return 0;
    snprintf(port, sizeof(url) - (size_t)(port - url), ":%d/api/host", WEB_PORT);
    if (http_request("GET", url, NULL, NULL, 0, 3, 4096, &r) == 0) {
        found = r.status == 200 && strstr(r.body, "\"opencreator_notifier\"") && strstr(r.body, "\"sbc\"");
        http_resp_free(&r);
    }
    return found;
}

/* First copy to this SBC: the custom macros that only the SBC has are taken here, not lost. */
static void adopt_macros(const char *theirs, size_t len)
{
    char root[700], dir[720], path[740], err[300], names[400] = "";
    Json *mine = NULL, *other = NULL;
    size_t k, i, added = 0;

    snprintf(root, sizeof(root), "%s/sbc-copy", DATA);
    snprintf(dir, sizeof(dir), "%s/notifier", root);
    snprintf(path, sizeof(path), "%s/notifier.cfg", dir);
    if (mkdir_p(dir, 0700) != 0 || write_file_atomic(path, theirs, len, 0600) != 0)
        return;
    mine = macros_read_custom(CONFIG_DIR, err, sizeof(err));
    other = mine ? macros_read_custom(root, err, sizeof(err)) : NULL;
    for (k = 0; other && k < other->len; k++) {
        const char *name = jstr_or(other->items[k], "name", "");
        for (i = 0; i < mine->len; i++)
            if (strcasecmp(jstr_or(mine->items[i], "name", ""), name) == 0)
                break;
        if (i < mine->len)
            continue;
        jpush(mine, json_dup(other->items[k]));
        snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s", added++ ? ", " : "", name);
    }
    if (added) {
        Json *res = macros_save_custom(CONFIG_DIR, mine, err, sizeof(err));
        if (res)
            LOGI("Custom macros taken from the SBC: %s", names);
        json_free(res);
    }
    json_free(mine);
    json_free(other);
    unlink(path);
    rmdir(dir);
    rmdir(root);
}

/* {"status": synced|no_file|not_configured|no_integration|failed}. In both modes: the Moonraker of the SBC is always on. */
static Json *push_custom_macros(void)
{
    static int logged;
    char src[700], marker[700], base[300], url[500], *data = NULL;
    size_t dlen = 0;
    HttpResp r;
    Json *res = jobj();
    struct stat st;
    int changed;

    pthread_mutex_lock(&copy_mu);
    if (sbc_url(base, sizeof(base)) != 0 || sbc_has_notifier(base)) {      /* its own notifier has its own macros */
        jset(res, "status", jstr("not_configured"));
        goto done;
    }
    snprintf(src, sizeof(src), "%s/notifier/notifier.cfg", CONFIG_DIR);
    snprintf(marker, sizeof(marker), "%s/sbc-macros", DATA);       /* there after the first copy */
    snprintf(url, sizeof(url), "%s/server/files/config/notifier/notifier.cfg", base);
    if (http_request("GET", url, NULL, NULL, 0, 4, 4 << 20, &r) != 0)
        goto failed;
    if (r.status != 200 && r.status != 404) {
        snprintf(r.err, sizeof(r.err), "HTTP Error %d", r.status);
        http_resp_free(&r);
        goto failed;
    }
    if (r.status == 200 && stat(marker, &st) != 0)
        adopt_macros(r.body, r.len);
    data = read_file(src, &dlen, 4 << 20);
    if (!data) {
        http_resp_free(&r);
        jset(res, "status", jstr("no_file"));
        goto done;
    }
    changed = r.status == 404 || r.len != dlen || memcmp(r.body, data, dlen) != 0;
    http_resp_free(&r);
    if (changed && upload_to_sbc(base, "notifier", "notifier.cfg", data, dlen) != 0) {
        snprintf(r.err, sizeof(r.err), "upload failed");
        goto failed;
    }
    write_file_atomic(marker, "", 0, 0600);
    if (changed)
        LOGI("Custom macros copied to SBC: %s", base);
    logged = 0;
    jset(res, "status", jstr(sbc_reports_macros(base) ? "synced" : "no_integration"));
    jset(res, "changed", jbool(changed));
    goto done;

failed:
    if (!logged)        /* once, not at every try while the SBC is off */
        LOGW("Custom macro copy to SBC failed: %s", r.err);
    logged = 1;
    jset(res, "status", jstr("failed"));
    {
        char msg[201];
        snprintf(msg, sizeof(msg), "%s", r.err);
        jset(res, "message", jstr(msg));
    }
done:
    pthread_mutex_unlock(&copy_mu);
    free(data);
    return res;
}

/* ---------------- notifications ---------------- */

static void set_status(const char *connection, const char *state, const char *filename, int progress,
                       const char *message, const char *last_event)
{
    pthread_mutex_lock(&state_mu);
    if (connection) snprintf(st_connection, sizeof(st_connection), "%s", connection);
    if (state) snprintf(st_state, sizeof(st_state), "%s", state);
    if (filename) snprintf(st_filename, sizeof(st_filename), "%s", filename);
    if (progress >= 0) st_progress = progress;
    if (message) snprintf(st_message, sizeof(st_message), "%s", message);
    if (last_event) snprintf(st_last_event, sizeof(st_last_event), "%s", last_event);
    pthread_mutex_unlock(&state_mu);
}

/* Capture a webcam snapshot into /tmp. Returns malloc'd path or NULL. */
static char *capture_snapshot(const Json *cfg)
{
    const char *url = cfg_str(cfg, "snapshot_url", "");
    HttpResp r;
    char path[160], hex[40];
    int fd;
    ssize_t w;

    if (!*url)
        return NULL;
    if (http_request("GET", url, NULL, NULL, 0, 8, 2 * 1024 * 1024, &r) != 0) {
        LOGE("Could not retrieve webcam snapshot: %s", r.err);
        return NULL;
    }
    if (r.status != 200 || strncmp(r.ctype, "image/", 6) != 0 || r.len > 2 * 1024 * 1024) {
        LOGW("Snapshot ignored: invalid type or size");
        http_resp_free(&r);
        return NULL;
    }
    rand_hex(hex, 16);
    snprintf(path, sizeof(path), "/tmp/opencreator-notifier-snapshot-%s.jpg", hex);
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        LOGE("Could not retrieve webcam snapshot: %s", strerror(errno));
        http_resp_free(&r);
        return NULL;
    }
    w = write(fd, r.body, r.len);
    (void)w;
    close(fd);
    http_resp_free(&r);
    return xstrdup(path);
}

/* "192.168.1.5" -> "http://192.168.1.5:8000". Empty stays empty (Apprise on this machine). 0 or -1 + err */
static int normalize_server(const char *in, char *out, size_t outsz, char *err, size_t errsz)
{
    char tmp[300], *host, *slash, *port, *p;
    size_t n;

    snprintf(tmp, sizeof(tmp), "%s", in);
    str_trim(tmp);
    out[0] = '\0';
    if (!tmp[0])
        return 0;
    if (strncasecmp(tmp, "https://", 8) == 0) {
        snprintf(err, errsz, "Apprise server: only http:// addresses, on your own network");
        return -1;
    }
    host = strncasecmp(tmp, "http://", 7) == 0 ? tmp + 7 : tmp;
    n = strlen(host);
    while (n && host[n - 1] == '/')
        host[--n] = '\0';
    if (n >= 7 && strcmp(host + n - 7, "/notify") == 0)
        host[n - 7] = '\0';
    for (p = host; *p; p++)
        if (!(isalnum((unsigned char)*p) || strchr(".-_:/", *p)))
            break;
    slash = strchr(host, '/');
    if (slash)
        *slash++ = '\0';
    port = strchr(host, ':');
    if (port)
        *port++ = '\0';
    if (*p || !host[0] || host[0] == '-' ||
        (port && (!port[0] || strlen(port) > 5 || strspn(port, "0123456789") != strlen(port) || atoi(port) < 1 ||
                  atoi(port) > 65535))) {
        snprintf(err, errsz, "Invalid Apprise server address (example: http://192.168.1.50:8000)");
        return -1;
    }
    snprintf(out, outsz, "http://%s:%s%s%s", host, port ? port : "8000", slash ? "/" : "", slash ? slash : "");
    return 0;
}

static void form_field(SB *b, const char *boundary, const char *name, const char *value)
{
    sb_addf(b, "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n", boundary, name);
    sb_add(b, value);
    sb_add(b, "\r\n");
}

/* Apprise on another machine: POST /notify/, one call per service. Works with server/ of this plugin and with
 * the official caronc/apprise server. No Python here. */
/* Who got the message, for the test on the touchscreen: only that thread asks for it. */
typedef struct {
    char sent[160], failed[120], why[160];
} Outcome;
static __thread Outcome *outcome;

static void note_result(const char *name, const char *why)      /* why NULL: sent */
{
    char *to;
    size_t sz, l;
    if (!outcome) return;
    to = why ? outcome->failed : outcome->sent;
    sz = why ? sizeof(outcome->failed) : sizeof(outcome->sent);
    l = strlen(to);
    snprintf(to + l, sz - l, "%s%s", l ? ", " : "", name);
    if (why && !outcome->why[0]) snprintf(outcome->why, sizeof(outcome->why), "%s", why);
}

static void send_to_server(const char *server, const Json *services, const char *title, const char *message,
                           const char *attachment, const char *log_prefix)
{
    char boundary[40], url[400], hdr[200], detail[200];
    char *image = NULL;
    size_t k, image_len = 0;

    if (attachment && !(image = read_file(attachment, &image_len, PHOTO_MAX)))
        LOGW("Attachment not readable: %s", attachment);
    snprintf(url, sizeof(url), "%s/notify/", server);
    for (k = 0; k < services->len; k++) {
        const Json *s = services->items[k];
        const char *name = jstr_or(s, "name", "");
        SB body;
        HttpResp r;

        rand_hex(boundary, 16);
        sb_init(&body);
        form_field(&body, boundary, "urls", jstr_or(s, "url", ""));
        form_field(&body, boundary, "title", title);
        form_field(&body, boundary, "body", message);
        if (image) {
            int png = image_len > 4 && memcmp(image, "\x89PNG", 4) == 0;
            sb_addf(&body, "--%s\r\nContent-Disposition: form-data; name=\"attach\"; filename=\"snapshot.%s\"\r\n"
                           "Content-Type: image/%s\r\n\r\n", boundary, png ? "png" : "jpg", png ? "png" : "jpeg");
            sb_addn(&body, image, image_len);
            sb_add(&body, "\r\n");
        }
        sb_addf(&body, "--%s--\r\n", boundary);
        snprintf(hdr, sizeof(hdr), "Content-Type: multipart/form-data; boundary=%s\r\nAccept: application/json\r\n",
                 boundary);
        if (http_request("POST", url, hdr, body.p, body.n, 120, 64 * 1024, &r) != 0) {
            LOGW("%sotification failed for %s: Apprise server %s: %s", log_prefix, name, server, r.err);
            note_result(name, "the Apprise server does not answer");
        } else if (r.status >= 200 && r.status < 300 && r.status != 204) {
            LOGI("%sotification sent: %s (Apprise server)", log_prefix, name);
            note_result(name, NULL);
            http_resp_free(&r);
        } else {
            Json *j = json_parse(r.body, r.len, NULL, 0);
            snprintf(detail, sizeof(detail), "%s", j && j->t == J_OBJ ? jstr_or(j, "error", "") : "");
            LOGW("%sotification failed for %s: Apprise server %s: HTTP %d %s", log_prefix, name, server, r.status, detail);
            note_result(name, detail[0] ? detail : "refused");
            json_free(j);
            http_resp_free(&r);
        }
        sb_free(&body);
    }
    free(image);
}

/* Deliver through the external Apprise server, or the on-demand Apprise helper. Logs each result. */
static void send_to_all(const Json *services, const char *title, const char *message, const char *attachment,
                        const char *log_prefix)
{
    Json *job = jobj(), *list = jarr(), *results;
    char *dump, *out = NULL, err[512];
    size_t k, outlen;
    char *argv[] = {PY_SENDER, HELPER_SENDER, NULL};
    int rc;

    for (k = 0; k < services->len; k++) {
        Json *s = services->items[k];
        if (s->t == J_OBJ && (!jget(s, "enabled") || jtruthy(jget(s, "enabled"))))
            jpush(list, json_dup(s));
    }
    if (list->len == 0) {
        json_free(list);
        json_free(job);
        return;
    }
    {
        Json *cfg = cfg_snapshot();
        char server[300];
        snprintf(server, sizeof(server), "%s", cfg_str(cfg, "apprise_server", ""));
        json_free(cfg);
        if (server[0]) {
            send_to_server(server, list, title, message, attachment, log_prefix);
            json_free(list);
            json_free(job);
            return;
        }
    }
    jset(job, "services", list);
    jset(job, "title", jstr(title));
    jset(job, "message", jstr(message));
    jset(job, "attachment", attachment ? jstr(attachment) : jnull());
    dump = json_dump(job, -1, 1, NULL);
    json_free(job);

    rc = run_child(argv, dump, strlen(dump), &out, &outlen, err, sizeof(err), 180);
    free(dump);
    if (rc != 0 || !out) {
        char *nl = strrchr(err, '\n');
        if (nl && !nl[1]) {
            *nl = '\0';
            nl = strrchr(err, '\n');
        }
        LOGW("Notification helper failed (exit %d): %s", rc, nl ? nl + 1 : err);
        note_result("anybody", "Apprise did not start, see the log");
        free(out);
        return;
    }
    results = json_parse(out, outlen, NULL, 0);
    free(out);
    if (!results || results->t != J_ARR) {
        LOGW("Notification helper returned invalid data");
        note_result("anybody", "Apprise did not start, see the log");
        json_free(results);
        return;
    }
    for (k = 0; k < results->len; k++) {
        Json *r = results->items[k];
        int ok = jtruthy(jget(r, "success"));
        if (ok)
            LOGI("%sotification sent: %s", log_prefix, jstr_or(r, "name", ""));
        else
            LOGW("%sotification failed for %s: %s", log_prefix, jstr_or(r, "name", ""), jstr_or(r, "message", ""));
        note_result(jstr_or(r, "name", ""), ok ? NULL : jstr_or(r, "message", ""));
    }
    json_free(results);
}

/* service_id: NULL = all. subtitle: appended to the printer name in the title (or NULL).
 * attachment: temporary file to send, always removed here (or NULL). photo: grab the webcam. */
/* 1 if a picture went with the message */
static int deliver(const char *message_in, const char *subtitle, char *attachment, int photo, const char *service_id)
{
    Json *cfg = cfg_snapshot(), *services, *selected;
    const char *state = runtime_state(cfg);
    char *message, *snapshot = attachment, title[600];
    int pictured = 0;
    size_t k;

    if (strcmp(state, "soc") != 0 && strcmp(state, "tunneled") != 0) {
        LOGI("Notification suppressed; service state: %s", state);
        if (attachment)
            unlink(attachment);
        free(attachment);
        json_free(cfg);
        return 0;
    }
    {
        SB m;
        sb_init(&m);
        sb_addf(&m, "%s %s", strcmp(state, "tunneled") == 0 ? "[Tunneled]" : "[SOC]", message_in);
        message = sb_take(&m);
    }
    services = jget(cfg, "services");
    selected = jarr();
    for (k = 0; services && services->t == J_ARR && k < services->len; k++)
        if (!service_id || strcmp(jstr_or(services->items[k], "id", ""), service_id) == 0)
            jpush(selected, json_dup(services->items[k]));
    if (selected->len == 0) {
        LOGW("Notification skipped: no services configured");
        goto done;
    }
    if (photo && !snapshot)
        snapshot = capture_snapshot(cfg);
    snprintf(title, sizeof(title), "%s", cfg_str(cfg, "name", "Creator 5"));
    str_trim(title);
    if (!title[0])
        snprintf(title, sizeof(title), "Creator 5");
    if (subtitle && *subtitle) {
        size_t l = strlen(title);
        snprintf(title + l, sizeof(title) - l, " - %s", subtitle);
    }

    pictured = snapshot != NULL;
    send_to_all(selected, title, message, snapshot, "N");
done:
    if (snapshot) {
        if (unlink(snapshot) != 0)
            LOGW("Could not remove temporary snapshot: %s", snapshot);
        free(snapshot);
    }
    json_free(selected);
    json_free(cfg);
    free(message);
    return pictured;
}

static void send_notification(const char *message, int photo, const char *service_id)
{
    deliver(message, NULL, NULL, photo, service_id);
}

static int send_event_notification(const char *event_key, const char *message)
{
    Json *cfg = cfg_snapshot(), *events, *shots;
    int photo = 0;
    size_t k;

    if (cfg_bool(cfg, "moonraker_relay_active", 0) && in_list(RELAY_EVENTS, event_key)) {
        LOGI("Monitor notification skipped; handled by Moonraker relay: %s", event_key);
        json_free(cfg);
        return 0;
    }
    events = jget(cfg, "events");
    if (!events || events->t != J_OBJ || (jget(events, event_key) && !jtruthy(jget(events, event_key)))) {
        LOGI("Notification event disabled: %s", event_key);
        json_free(cfg);
        return 0;
    }
    shots = jget(cfg, "event_screenshots");
    if (shots && shots->t == J_OBJ && jtruthy(jget(shots, event_key)))
        photo = 1;
    (void)k;
    json_free(cfg);
    send_notification(message, photo, NULL);
    return 1;
}

/* ---------------- monitor ---------------- */

static char *current_boot_id(void)
{
    char *t = read_file("/proc/sys/kernel/random/boot_id", NULL, 256);
    if (!t) {
        LOGE("Could not read system boot ID");
        return xstrdup("");
    }
    str_trim(t);
    return t;
}

static char *load_monitor_boot_id(void)
{
    char *t = read_file(MONITOR_STATE_FILE, NULL, 65536);
    Json *j;
    char *res;

    if (!t)
        return xstrdup("");
    j = json_parse(t, strlen(t), NULL, 0);
    free(t);
    res = xstrdup(j ? jstr_or(j, "boot_id", "") : "");
    json_free(j);
    return res;
}

static void save_monitor_boot_id(const char *id)
{
    Json *j;
    char *d;

    if (!id || !*id)
        return;
    j = jobj();
    jset(j, "boot_id", jstr(id));
    d = json_dump(j, -1, 1, NULL);
    if (write_file_atomic(MONITOR_STATE_FILE, d, strlen(d), 0600) != 0)
        LOGE("Could not save monitor state");
    free(d);
    json_free(j);
}

static void local_ip_text(char *out, size_t sz)
{
    if (first_local_ipv4(out, sz) != 0)
        snprintf(out, sz, "Unavailable");
}

static void notification_ip(char *out, size_t sz)
{
    char ip[64];
    int v6;

    if (!tunneled()) {
        local_ip_text(out, sz);
        return;
    }
    if (remote_host_ip(ip, sizeof(ip), &v6) == 0)
        snprintf(out, sz, "%s", ip);
    else
        snprintf(out, sz, "Unavailable");
}

static void notify_text_event(const char *event_key, const char *tpl, const char *filename, const char *error,
                              const char *last_event)
{
    const char *kv[] = {"filename", filename, "error", error ? error : "", NULL};
    char *text = notification_text(tpl, kv);
    send_event_notification(event_key, text);
    free(text);
    set_status(NULL, NULL, NULL, -1, NULL, last_event);
}

/* Printer in tunneled mode: asks the SBC, once a minute, if it runs its own notifier. Two would send everything twice. */
static void check_sbc_notifier(void)
{
    static double checked;
    static int missed;
    char url[300];
    int found;
    double now = mono_s();

    if (!tunneled()) {
        sbc_notifier = 0;
        checked = 0;
        return;
    }
    if (checked && now - checked < 60)
        return;
    checked = now;
    found = sbc_url(url, sizeof(url)) == 0 && sbc_has_notifier(url);
    missed = found ? 0 : missed + 1;
    if (found && !sbc_notifier)
        LOGI("The SBC runs its own notifier: this one keeps quiet in tunneled mode");
    if (found || missed >= 2) {      /* one lost answer changes nothing */
        if (!found && sbc_notifier)
            LOGI("The notifier of the SBC does not answer any more: notifications are sent from here");
        sbc_notifier = found;
    }
}

static void *monitor_thread(void *arg)
{
    char *previous_state = NULL, previous_filename[512] = "", err[200];
    int last_progress = 0, prev_mr_connected = -1, dormant = 0, mode_check_failed = 0, boot_changed;
    char prev_klippy[64] = "";
    int have_prev_klippy = 0;
    char *boot_id = current_boot_id(), *stored = load_monitor_boot_id();

    (void)arg;
    boot_changed = stored[0] && boot_id[0] && strcmp(stored, boot_id) != 0;
    if (!stored[0] && boot_id[0])
        save_monitor_boot_id(boot_id);
    free(stored);

    for (;;) {
        Json *cfg = cfg_snapshot(), *info, *status;
        int interval = clamp(cfg_int(cfg, "poll_interval", 3), 2, 30);
        const char *state;

        check_sbc_notifier();
        state = runtime_state(cfg);

        if (strcmp(state, "unknown") == 0) {
            if (!mode_check_failed)
                LOGW("Could not detect printer mode; monitoring kept dormant");
            mode_check_failed = 1;
        } else {
            mode_check_failed = 0;
        }

        if (strcmp(state, "disabled") == 0 || strcmp(state, "unknown") == 0 || strcmp(state, "sbc") == 0) {
            if (!dormant)
                LOGI("Monitoring suspended; service state: %s", state);
            dormant = 1;
            free(previous_state);
            previous_state = NULL;
            previous_filename[0] = '\0';
            last_progress = 0;
            prev_mr_connected = -1;
            have_prev_klippy = 0;
            set_status(strcmp(state, "disabled") == 0 ? "Disabled" : strcmp(state, "sbc") == 0 ? "On the SBC" : "Dormant",
                       "unknown", "", 0, "", NULL);
            json_free(cfg);
            sleep((unsigned)interval);
            continue;
        }
        if (dormant) {
            LOGI("Printer monitoring resumed; mode: %s", state);
            dormant = 0;
        }

        info = moonraker_get("/server/info", err, sizeof(err));
        if (info) {
            Json *result = jget(info, "result");
            char klippy[64];
            int connected, ready;

            if (!result) {
                json_free(info);
                info = NULL;
                snprintf(err, sizeof(err), "'result'");
            } else {
                snprintf(klippy, sizeof(klippy), "%s", jstr_or(result, "klippy_state", "unknown"));
                str_lower(klippy);
                connected = jtruthy(jget(result, "klippy_connected"));
                ready = connected && strcmp(klippy, "ready") == 0;

                if (ready) {
                    int startup = boot_changed || prev_mr_connected == 0 || (have_prev_klippy && strcmp(prev_klippy, "ready") != 0);
                    if (startup) {
                        char ip[64], *text;
                        const char *kv[] = {"ip", ip, NULL};
                        notification_ip(ip, sizeof(ip));
                        text = notification_text("printer_started", kv);
                        send_event_notification("printer_started", text);
                        free(text);
                        set_status(NULL, NULL, NULL, -1, NULL, "Printer started");
                        LOGI("Printer ready notification triggered; IP: %s", ip);
                        if (boot_changed) {
                            save_monitor_boot_id(boot_id);
                            boot_changed = 0;
                        }
                    }

                    status = moonraker_get("/printer/objects/query?print_stats&display_status&virtual_sdcard&extruder&heater_bed",
                                           err, sizeof(err));
                    {
                        Json *r2 = status ? jget(status, "result") : NULL, *st = r2 ? jget(r2, "status") : NULL;
                        if (!st) {
                            json_free(status);
                            status = NULL;
                            if (!err[0] || strcmp(err, "") == 0)
                                snprintf(err, sizeof(err), "'result'");
                        }
                    }
                    if (status) {
                        Json *st = jget(jget(status, "result"), "status");
                        Json *stats = jget(st, "print_stats"), *display = jget(st, "display_status"),
                             *sdcard = jget(st, "virtual_sdcard");
                        char current[64], filename[512], message[512];
                        double p1 = 0, p2 = 0;
                        int progress, threshold;

                        snprintf(current, sizeof(current), "%s", jstr_or(stats, "state", "unknown"));
                        str_lower(current);
                        snprintf(filename, sizeof(filename), "%s", jstr_or(stats, "filename", ""));
                        snprintf(message, sizeof(message), "%s", jstr_or(stats, "message", ""));
                        jto_double(jget(display, "progress"), &p1);
                        jto_double(jget(sdcard, "progress"), &p2);
                        progress = (int)((p1 > p2 ? p1 : p2) * 100);

                        set_status("Connected", current, filename, progress, message, NULL);

                        if (!previous_state) {
                            previous_state = xstrdup(current);
                            snprintf(previous_filename, sizeof(previous_filename), "%s", filename);
                            last_progress = progress;
                        } else if (strcmp(current, "printing") == 0 &&
                                   (strcmp(previous_state, "printing") != 0 || strcmp(filename, previous_filename) != 0)) {
                            if (strcmp(previous_state, "paused") == 0)
                                notify_text_event("resumed", "print_resumed", filename, NULL, "Resumed");
                            else
                                notify_text_event("started", "print_started", filename, NULL, "Print started");
                            last_progress = progress;
                        } else if (strcmp(current, "paused") == 0 && strcmp(previous_state, "paused") != 0) {
                            notify_text_event("paused", "print_paused", filename, NULL, "Paused");
                        } else if (strcmp(current, "complete") == 0 && strcmp(previous_state, "complete") != 0) {
                            notify_text_event("complete", "print_completed", filename, NULL, "Completed");
                        } else if (strcmp(current, "error") == 0 && strcmp(previous_state, "error") != 0) {
                            notify_text_event("error", "print_error", filename, message, "Error");
                        } else if (strcmp(current, "cancelled") == 0 && strcmp(previous_state, "cancelled") != 0) {
                            notify_text_event("cancelled", "print_cancelled", filename, NULL, "Cancelled");
                        }

                        threshold = cfg_int(cfg, "progress_percent", 0);
                        if (strcmp(current, "printing") == 0 && threshold > 0 && progress > 0 &&
                            progress >= last_progress + threshold) {
                            char pbuf[16], *text;
                            const char *kv[] = {"progress", pbuf, "filename", filename, NULL};
                            snprintf(pbuf, sizeof(pbuf), "%d", progress);
                            text = notification_text("print_progress", kv);
                            send_notification(text, cfg_bool(cfg, "progress_screenshot", 0), NULL);
                            free(text);
                            last_progress = (progress / threshold) * threshold;
                        }
                        free(previous_state);
                        previous_state = xstrdup(current);
                        snprintf(previous_filename, sizeof(previous_filename), "%s", filename);
                        json_free(status);
                    } else {
                        set_status("Disconnected", NULL, NULL, -1, NULL, NULL);
                        prev_mr_connected = 0;
                        LOGW("Moonraker polling failed: %s", err);
                        json_free(info);
                        json_free(cfg);
                        sleep((unsigned)interval);
                        continue;
                    }
                } else {
                    set_status("Connected", "unknown", NULL, -1, NULL, NULL);
                }
                prev_mr_connected = 1;
                snprintf(prev_klippy, sizeof(prev_klippy), "%s", klippy);
                have_prev_klippy = 1;
                json_free(info);
            }
        }
        if (!info && prev_mr_connected != -2) {
            /* info failed (or lacked "result") */
            if (err[0]) {
                set_status("Disconnected", NULL, NULL, -1, NULL, NULL);
                prev_mr_connected = 0;
                LOGW("Moonraker polling failed: %s", err);
            }
        }
        json_free(cfg);
#ifdef __GLIBC__
        malloc_trim(0);   /* give the freed Moonraker JSON back to the system */
#endif
        sleep((unsigned)interval);
    }
    return NULL;
}

/* ======================================================================
 * Web server
 * ====================================================================== */

#include <dirent.h>

/* ---- Python-like value helpers ---- */

/* str(value) approximation: strings as is, missing -> def, others JSON text */
static void py_str(const Json *j, const char *def, char *out, size_t sz)
{
    if (!j) {
        snprintf(out, sz, "%s", def);
    } else if (j->t == J_STR) {
        snprintf(out, sz, "%s", j->s);
    } else if (j->t == J_NULL) {
        snprintf(out, sz, "None");
    } else if (j->t == J_BOOL) {
        snprintf(out, sz, "%s", j->b ? "True" : "False");
    } else {
        char *d = json_dump(j, -1, 0, NULL);
        snprintf(out, sz, "%s", d);
        free(d);
    }
}

/* truncate to n code points, then strip (Python [:n].strip()) */
static void trunc_chars(char *s, size_t n)
{
    size_t chars = 0, i = 0;
    while (s[i]) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) {
            if (chars == n) {
                s[i] = '\0';
                break;
            }
            chars++;
        }
        i++;
    }
}

static int py_int(const Json *j, int def, int *out)
{
    long long v;
    if (!j) {
        *out = def;
        return 0;
    }
    if (j->t == J_STR) {
        char buf[64], *e;
        snprintf(buf, sizeof(buf), "%s", j->s);
        str_trim(buf);
        errno = 0;
        v = strtoll(buf, &e, 10);
        if (!buf[0] || *e || errno)
            return -1;
        *out = (int)v;
        return 0;
    }
    if (j->t == J_DBL) {
        *out = (int)j->d;
        return 0;
    }
    if (jto_int(j, &v) != 0)
        return -1;
    *out = (int)v;
    return 0;
}

static int jbool_get(const Json *obj, const char *key, int def)
{
    Json *j = obj ? jget(obj, key) : NULL;
    return j ? jtruthy(j) : def;
}

/* ---- sessions ---- */

typedef struct {
    char token[65];
    char user[65];
    double last;
} Session;
static Session sessions[MAX_SESSIONS];
static pthread_mutex_t sess_mu = PTHREAD_MUTEX_INITIALIZER;

static double wall_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static int cookie_token(const char *cookie, char *out, size_t sz)
{
    const char *p = cookie;
    size_t klen = strlen(COOKIE_NAME);

    out[0] = '\0';
    while (p && *p) {
        while (*p == ' ' || *p == '\t' || *p == ';')
            p++;
        if (strncmp(p, COOKIE_NAME, klen) == 0 && p[klen] == '=') {
            size_t n = strcspn(p + klen + 1, ";");
            if (n >= sz)
                n = sz - 1;
            memcpy(out, p + klen + 1, n);
            out[n] = '\0';
            str_trim(out);
            return 1;
        }
        p = strchr(p, ';');
    }
    return 0;
}

static int session_user(const char *cookie, char *user, size_t usz)
{
    char token[100];
    double now = wall_s();
    int k, ok = 0;

    if (!cookie || !cookie_token(cookie, token, sizeof(token)) || !token[0])
        return 0;
    pthread_mutex_lock(&sess_mu);
    for (k = 0; k < MAX_SESSIONS; k++) {
        if (!sessions[k].token[0] || strcmp(sessions[k].token, token) != 0)
            continue;
        if (now - sessions[k].last > SESSION_TTL) {
            sessions[k].token[0] = '\0';
        } else {
            sessions[k].last = now;
            snprintf(user, usz, "%s", sessions[k].user);
            ok = 1;
        }
        break;
    }
    pthread_mutex_unlock(&sess_mu);
    return ok;
}

static void session_add(const char *token, const char *user)
{
    int k, slot = 0;
    double oldest = 1e300, now = wall_s();

    pthread_mutex_lock(&sess_mu);
    for (k = 0; k < MAX_SESSIONS; k++) {
        if (!sessions[k].token[0] || now - sessions[k].last > SESSION_TTL) {
            slot = k;
            oldest = -1;
            break;
        }
        if (sessions[k].last < oldest) {
            oldest = sessions[k].last;
            slot = k;
        }
    }
    snprintf(sessions[slot].token, sizeof(sessions[slot].token), "%s", token);
    snprintf(sessions[slot].user, sizeof(sessions[slot].user), "%s", user);
    sessions[slot].last = now;
    pthread_mutex_unlock(&sess_mu);
}

static void session_remove(const char *token)
{
    int k;
    pthread_mutex_lock(&sess_mu);
    for (k = 0; k < MAX_SESSIONS; k++)
        if (token[0] && strcmp(sessions[k].token, token) == 0)
            sessions[k].token[0] = '\0';
    pthread_mutex_unlock(&sess_mu);
}

/* ---- credentials (SSH account via /etc/shadow + crypt) ---- */

/* /etc/passwd lookup without NSS (static binaries cannot rely on getpwnam) */
static int passwd_lookup(const char *user, char *pw, size_t pwsz, char *shell, size_t shsz)
{
    char *text = read_file(envd("OC_PASSWD_FILE", "/etc/passwd"), NULL, 1 << 20), *line, *save = NULL;
    int found = 0;

    if (!text)
        return 0;
    for (line = strtok_r(text, "\n", &save); line && !found; line = strtok_r(NULL, "\n", &save)) {
        char *f[7], *p = line;
        int n = 0;
        while (n < 7) {
            f[n++] = p;
            p = strchr(p, ':');
            if (!p)
                break;
            *p++ = '\0';
        }
        if (n < 7 || strcmp(f[0], user) != 0)
            continue;
        snprintf(pw, pwsz, "%s", f[1]);
        snprintf(shell, shsz, "%s", f[6]);
        found = 1;
    }
    free(text);
    return found;
}

static int verify_credentials(const char *user, const char *pass)
{
    char pwfield[512], shell[256], hash[512] = "";
    char *text, *line, *save = NULL;
    struct crypt_data *cd;
    char *r;
    int ok = 0;
    const char *shadow = envd("OC_SHADOW_FILE", "/etc/shadow");

    if (!user[0] || strlen(user) > 64 || !pass[0] || strlen(pass) > 1024)
        return 0;
    if (strchr(user, ':') || strchr(user, '\n'))
        return 0;
    if (!passwd_lookup(user, pwfield, sizeof(pwfield), shell, sizeof(shell)))
        return 0;
    if (!strcmp(shell, "/sbin/nologin") || !strcmp(shell, "/usr/sbin/nologin") || !strcmp(shell, "/bin/false"))
        return 0;

    text = read_file(shadow, NULL, 1 << 20);
    if (text) {
        for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *c = strchr(line, ':'), *c2;
            if (!c)
                continue;
            *c = '\0';
            if (strcmp(line, user) != 0)
                continue;
            c2 = strchr(c + 1, ':');
            if (c2)
                *c2 = '\0';
            snprintf(hash, sizeof(hash), "%s", c + 1);
            break;
        }
        free(text);
    }
    if (!hash[0])
        snprintf(hash, sizeof(hash), "%s", pwfield);
    if (!hash[0] || hash[0] == '!' || hash[0] == '*' || hash[0] == 'x')
        return 0;

    cd = calloc(1, sizeof(*cd));
    if (!cd)
        return 0;
    r = crypt_r(pass, hash, cd);
    if (r && r[0] != '*' && const_time_eq(r, hash))
        ok = 1;
    memset(cd, 0, sizeof(*cd));
    free(cd);
    return ok;
}

/* ---- provider helper ---- */

static pthread_mutex_t defs_mu = PTHREAD_MUTEX_INITIALIZER;
static Json *defs_cache;

static Json *provider_definitions(void)
{
    Json *d;
    pthread_mutex_lock(&defs_mu);
    if (!defs_cache) {
        char *argv[] = {PY_BASE, HELPER_PROVIDERS, "definitions", NULL};
        char *out = NULL, err[256];
        size_t outlen;
        if (run_child(argv, NULL, 0, &out, &outlen, err, sizeof(err), 30) == 0 && out) {
            defs_cache = json_parse(out, outlen, NULL, 0);
            if (defs_cache && defs_cache->t != J_ARR) {
                json_free(defs_cache);
                defs_cache = NULL;
            }
        } else {
            LOGE("Provider helper failed: %s", err);
        }
        free(out);
    }
    d = defs_cache ? json_dup(defs_cache) : jarr();
    pthread_mutex_unlock(&defs_mu);
    return d;
}

/* jobs: array of {"provider","settings"}. Returns array of results or NULL. */
static Json *validate_batch(const Json *jobs)
{
    char *argv[] = {PY_BASE, HELPER_PROVIDERS, "validate-batch", NULL};
    char *in = json_dump(jobs, -1, 1, NULL), *out = NULL, err[256];
    size_t outlen;
    Json *res = NULL;

    if (run_child(argv, in, strlen(in), &out, &outlen, err, sizeof(err), 60) == 0 && out) {
        res = json_parse(out, outlen, NULL, 0);
        if (res && res->t != J_ARR) {
            json_free(res);
            res = NULL;
        }
    } else {
        LOGE("Provider helper failed: %s", err);
    }
    free(out);
    free(in);
    return res;
}

/* ---- HTTP plumbing ---- */

typedef struct {
    int fd;
    char peer[64];
    uint32_t peer_ip;
    char method[16], path[2048], *query;
    char cookie[1024], origin[256], host[256], auth[2048];
    long clen;
    char *body;
    size_t blen;
    int too_big;
} Req;

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static const char *status_text(int s)
{
    switch (s) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    }
    return "OK";
}

static void send_raw(Req *rq, int status, const char *ctype, const char *extra, const char *body, size_t len)
{
    char head[1024];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n%s\r\n", status,
                     status_text(status), ctype, len, extra ? extra : "");
    if (write_all(rq->fd, head, (size_t)n) == 0 && len)
        write_all(rq->fd, body, len);
}

static void send_error_page(Req *rq, int status)
{
    char body[256];
    int n = snprintf(body, sizeof(body), "<html><body><h1>%d %s</h1></body></html>\n", status, status_text(status));
    send_raw(rq, status, "text/html;charset=utf-8", "Connection: close\r\n", body, (size_t)n);
}

static void send_json_h(Req *rq, int status, Json *j, const char *extra_header)
{
    char *body = json_dump(j, -1, 1, NULL);
    SB h;
    sb_init(&h);
    sb_add(&h, "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n");
    if (extra_header)
        sb_add(&h, extra_header);
    send_raw(rq, status, "application/json; charset=utf-8", h.p, body, strlen(body));
    sb_free(&h);
    free(body);
    json_free(j);
}

static void send_json(Req *rq, int status, Json *j) { send_json_h(rq, status, j, NULL); }

static void send_err(Req *rq, int status, const char *msg)
{
    Json *j = jobj();
    jset(j, "error", jstr(msg));
    send_json(rq, status, j);
}

static void send_fail(Req *rq, const char *msg) /* the generic POST exception handler */
{
    Json *j = jobj();
    jset(j, "ok", jbool(0));
    jset(j, "error", jstr(msg));
    send_json(rq, 400, j);
}

static void send_file(Req *rq, const char *path, const char *ctype, int secure_headers, const char *extra)
{
    size_t len;
    char *data = read_file(path, &len, 16 << 20);
    SB h;
    if (!data) {
        send_error_page(rq, 404);
        return;
    }
    sb_init(&h);
    if (secure_headers)
        sb_add(&h, "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n");
    if (extra)
        sb_add(&h, extra);
    send_raw(rq, 200, ctype, h.p, data, len);
    sb_free(&h);
    free(data);
}

static int url_decode(const char *in, size_t n, char *out, size_t sz)
{
    size_t o = 0, k;
    for (k = 0; k < n && o + 1 < sz; k++) {
        if (in[k] == '%' && k + 2 < n + 0 + 1 && isxdigit((unsigned char)in[k + 1]) && isxdigit((unsigned char)in[k + 2])) {
            char hx[3] = {in[k + 1], in[k + 2], 0};
            out[o++] = (char)strtol(hx, NULL, 16);
            k += 2;
        } else if (in[k] == '+') {
            out[o++] = ' ';
        } else {
            out[o++] = in[k];
        }
    }
    out[o] = '\0';
    return (int)o;
}

static void query_get(const char *query, const char *key, char *out, size_t sz)
{
    const char *p = query;
    size_t kl = strlen(key);
    out[0] = '\0';
    while (p && *p) {
        size_t n = strcspn(p, "&");
        if (n > kl && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            url_decode(p + kl + 1, n - kl - 1, out, sz);
            return;
        }
        p += n;
        if (*p == '&')
            p++;
    }
}

static int lan_allowed(uint32_t ip)
{
    uint32_t addrs[16], masks[16];
    int n, k;

    if ((ip >> 24) == 127)
        return 1;
    n = local_ipv4_nets(addrs, masks, 16);
    for (k = 0; k < n; k++)
        if ((ip & masks[k]) == (addrs[k] & masks[k]))
            return 1;
    return 0;
}

static int header_is(const char *line, const char *name, char *out, size_t sz)
{
    size_t n = strlen(name);
    if (strncasecmp(line, name, n) != 0 || line[n] != ':')
        return 0;
    snprintf(out, sz, "%s", line + n + 1);
    str_trim(out);
    return 1;
}

static int read_request(Req *rq)
{
    char *buf = malloc(16385);
    size_t have = 0;
    char *end = NULL, *line, *save = NULL, *sp1, *sp2, *q;
    int first = 1;
    long limit;
    struct timeval tv = {10, 0};

    setsockopt(rq->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(rq->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (!buf)
        return -1;
    while (have < 16384) {
        ssize_t r = recv(rq->fd, buf + have, 16384 - have, 0);
        if (r <= 0) {
            free(buf);
            return -1;
        }
        have += (size_t)r;
        buf[have] = '\0';
        end = strstr(buf, "\r\n\r\n");
        if (end)
            break;
    }
    if (!end) {
        free(buf);
        return -1;
    }
    *end = '\0';
    {
        size_t hdr_len = (size_t)(end - buf) + 4;
        size_t extra = have - hdr_len;
        char *extra_p = buf + hdr_len;
        rq->clen = 0;
        for (line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
            char tmp[2100];
            if (first) {
                first = 0;
                sp1 = strchr(line, ' ');
                if (!sp1) { free(buf); return -1; }
                *sp1++ = '\0';
                sp2 = strchr(sp1, ' ');
                if (!sp2) { free(buf); return -1; }
                *sp2 = '\0';
                snprintf(rq->method, sizeof(rq->method), "%s", line);
                snprintf(rq->path, sizeof(rq->path), "%s", sp1);
                q = strchr(rq->path, '?');
                if (q) {
                    *q = '\0';
                    rq->query = q + 1;
                } else {
                    rq->query = rq->path + strlen(rq->path);
                }
                continue;
            }
            if (header_is(line, "Cookie", rq->cookie, sizeof(rq->cookie))) continue;
            if (header_is(line, "Origin", rq->origin, sizeof(rq->origin))) continue;
            if (header_is(line, "Host", rq->host, sizeof(rq->host))) continue;
            if (header_is(line, "Authorization", rq->auth, sizeof(rq->auth))) continue;
            if (header_is(line, "Content-Length", tmp, sizeof(tmp))) {
                rq->clen = atol(tmp);
                continue;
            }
        }
        /* body */
        limit = !strcmp(rq->path, "/api/moonraker-event") || !strcmp(rq->path, "/api/plugin-event") ? 3 * 1024 * 1024
                : !strcmp(rq->path, "/api/languages") ? 256 * 1024 : 16384;
        if (rq->clen > limit) {
            rq->too_big = 1;
        } else if (rq->clen > 0) {
            size_t need = (size_t)rq->clen;
            rq->body = malloc(need + 1);
            if (!rq->body) { free(buf); return -1; }
            if (extra > need)
                extra = need;
            memcpy(rq->body, extra_p, extra);
            rq->blen = extra;
            while (rq->blen < need) {
                ssize_t r = recv(rq->fd, rq->body + rq->blen, need - rq->blen, 0);
                if (r <= 0)
                    break;
                rq->blen += (size_t)r;
            }
            rq->body[rq->blen] = '\0';
        }
    }
    free(buf);
    return 0;
}

static int check_origin(const Req *rq)
{
    const char *p;
    char netloc[300];
    size_t n;

    if (!rq->origin[0])
        return 1;
    p = strstr(rq->origin, "://");
    if (!p)
        return 0;
    p += 3;
    n = strcspn(p, "/?#");
    if (n >= sizeof(netloc))
        return 0;
    memcpy(netloc, p, n);
    netloc[n] = '\0';
    return strcasecmp(netloc, rq->host) == 0;
}

static int require_auth(Req *rq, char *user, size_t usz)
{
    char tmp[80];
    if (!user) {
        user = tmp;
        usz = sizeof(tmp);
    }
    if (!session_user(rq->cookie, user, usz)) {
        send_err(rq, 401, "SSH login required");
        return 0;
    }
    return 1;
}

/* body as JSON object; NULL on failure */
static Json *read_json_body(Req *rq, char *err, size_t errsz)
{
    Json *j;
    if (rq->too_big) {
        snprintf(err, errsz, "Request too large");
        return NULL;
    }
    if (!rq->body || !rq->blen) {
        snprintf(err, errsz, "Expecting value: line 1 column 1 (char 0)");
        return NULL;
    }
    j = json_parse(rq->body, rq->blen, err, errsz);
    return j;
}

/* ---- relay authentication ---- */

static int from_sbc(const Req *rq)
{
    char ip[64];
    int v6;
    struct in_addr a;

    return remote_host_ip(ip, sizeof(ip), &v6) == 0 && !v6 && inet_pton(AF_INET, ip, &a) == 1 &&
           ntohl(a.s_addr) == rq->peer_ip;
}

/* klippy/oc_notifier.py here, with the token; the SBC by its address */
static int authenticate_relay(Req *rq)
{
    char *text, *dec;
    const char *p;
    unsigned char raw[1024];
    size_t rawlen;
    char *colon, stored[256] = "";
    Json *j, *oc;

    if ((rq->peer_ip >> 24) != 127)
        return from_sbc(rq);
    if (strncasecmp(rq->auth, "basic ", 6) != 0)
        return 0;
    p = rq->auth + 6;
    if (b64_decode(p, raw, sizeof(raw) - 1, &rawlen) != 0)
        return 0;
    raw[rawlen] = '\0';
    dec = (char *)raw;
    colon = strchr(dec, ':');
    if (!colon)
        return 0;
    *colon = '\0';
    text = read_file(SECRETS_FILE, NULL, 1 << 20);
    if (!text)
        return 0;
    j = json_parse(text, strlen(text), NULL, 0);
    free(text);
    oc = j ? jget(j, "opencreator_notifier") : NULL;
    if (oc && oc->t == J_OBJ)
        snprintf(stored, sizeof(stored), "%s", jstr_or(oc, "_relay_token", ""));
    json_free(j);
    return stored[0] && const_time_eq(dec, stored);
}

/* ---- async senders ---- */

typedef struct {
    char *message;
    int photo;
    char *service_id;
} SendJob;

static void *send_thread(void *arg)
{
    SendJob *job = arg;
    send_notification(job->message, job->photo, job->service_id);
    free(job->message);
    free(job->service_id);
    free(job);
    return NULL;
}

static void send_async(const char *message, int photo, const char *service_id)
{
    pthread_t t;
    pthread_attr_t at;
    SendJob *job = calloc(1, sizeof(*job));

    job->message = xstrdup(message);
    job->photo = photo;
    job->service_id = service_id ? xstrdup(service_id) : NULL;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 192 * 1024);
    if (pthread_create(&t, &at, send_thread, job) != 0) {
        free(job->message);
        free(job->service_id);
        free(job);
    }
    pthread_attr_destroy(&at);
}

/* ---- relay events ---- */

/* returns 1 accepted, 0 ignored, -1 ValueError (err) */
static int process_moonraker_event(const Json *payload, char *err, size_t errsz)
{
    char raw[600], event_key[32], filename[300] = "", *bar, *text, title[200];
    const char *tpl = NULL;
    Json *cfg, *events, *services, *enabled, *shots;
    const char *state;
    size_t k;
    char *snapshot = NULL;
    static const char *const map[][2] = {{"started", "print_started"}, {"paused", "print_paused"},
                                         {"resumed", "print_resumed"}, {"complete", "print_completed"},
                                         {"error", "print_error"}, {"cancelled", "print_cancelled"}};

    if (payload->t != J_OBJ) {
        snprintf(err, errsz, "Invalid event payload");
        return -1;
    }
    py_str(jget(payload, "message"), "", raw, sizeof(raw));
    bar = strchr(raw, '|');
    if (bar) {
        *bar = '\0';
        snprintf(filename, sizeof(filename), "%s", bar + 1);
        str_trim(filename);
        trunc_chars(filename, 256);
    }
    snprintf(event_key, sizeof(event_key), "%s", raw);
    str_trim(event_key);
    str_lower(event_key);
    for (k = 0; k < sizeof(map) / sizeof(map[0]); k++)
        if (strcmp(map[k][0], event_key) == 0)
            tpl = map[k][1];
    if (!tpl) {
        snprintf(err, errsz, "Unsupported Moonraker event");
        return -1;
    }
    {
        const char *kv[] = {"filename", filename, "error", "Moonraker print error", NULL};
        text = notification_text(tpl, kv);
    }

    cfg = cfg_snapshot();
    events = jget(cfg, "events");
    if (!events || events->t != J_OBJ || (jget(events, event_key) && !jtruthy(jget(events, event_key)))) {
        LOGI("Moonraker event disabled: %s", event_key);
        json_free(cfg);
        free(text);
        return 0;
    }
    state = runtime_state(cfg);
    if (strcmp(state, "soc") != 0 && strcmp(state, "tunneled") != 0) {
        LOGI("Moonraker notification suppressed; service state: %s", state);
        json_free(cfg);
        free(text);
        return 0;
    }
    services = jarr();
    {
        Json *all = jget(cfg, "services");
        for (k = 0; all && all->t == J_ARR && k < all->len; k++) {
            enabled = jget(all->items[k], "enabled");
            if (all->items[k]->t == J_OBJ && (!enabled || jtruthy(enabled)))
                jpush(services, json_dup(all->items[k]));
        }
    }
    if (services->len == 0) {
        LOGW("Moonraker notification skipped: no enabled services");
        json_free(services);
        json_free(cfg);
        free(text);
        return 0;
    }
    shots = jget(cfg, "event_screenshots");
    if (shots && shots->t == J_OBJ && jtruthy(jget(shots, event_key)))
        snapshot = capture_snapshot(cfg);
    {
        Json *t = jget(payload, "title");
        if (t && jtruthy(t))
            py_str(t, "", title, sizeof(title));
        else
            snprintf(title, sizeof(title), "%s", cfg_str(cfg, "name", "Creator 5"));
    }
    send_to_all(services, title, text, snapshot, "Moonraker n");
    if (snapshot) {
        if (unlink(snapshot) != 0)
            LOGW("Could not remove relay attachment: %s", snapshot);
        free(snapshot);
    }
    json_free(services);
    json_free(cfg);
    free(text);
    return 1;
}

/* ---- language packs ---- */

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int pack_valid(const Json *pack)
{
    Json *v = jget(pack, "version");
    return pack->t == J_OBJ && v && v->t == J_INT && v->i == 2 && jget(pack, "interface") &&
           jget(pack, "interface")->t == J_OBJ && jget(pack, "notifications") &&
           jget(pack, "notifications")->t == J_OBJ && jstr_or(pack, "code", NULL) &&
           jstr_or(pack, "name", NULL) && jstr_or(pack, "native_name", NULL);
}

static int cmp_name(const void *a, const void *b) { return strcmp(a, b); }

/* sorted list of {name} placeholders of a template */
static int placeholders(const char *s, char out[][64], int max)
{
    int n = 0;
    const char *p;
    for (p = s; *p; p++) {
        if (*p == '{') {
            const char *q = p + 1;
            size_t len;
            if (!(isalpha((unsigned char)*q) || *q == '_'))
                continue;
            while (isalnum((unsigned char)*q) || *q == '_')
                q++;
            if (*q != '}')
                continue;
            len = (size_t)(q - p - 1);
            if (len >= 64 || n >= max)
                continue;
            memcpy(out[n], p + 1, len);
            out[n][len] = '\0';
            n++;
            p = q;
        }
    }
    qsort(out, (size_t)n, 64, cmp_name);
    return n;
}

static int keys_in_common(const Json *a, const Json *b)
{
    size_t k;
    for (k = 0; k < a->len; k++)
        if (jget(b, a->keys[k]))
            return 1;
    return 0;
}

static int handle_language_upload(Req *rq, char *err, size_t errsz)
{
    Json *pack = read_json_body(rq, err, errsz), *ref = NULL, *interface, *notes, *r_if, *r_no;
    char path[1000], *text, code[64];
    size_t k;
    int rc = -1;

    if (!pack)
        return -1;
    if (pack->t != J_OBJ) {
        snprintf(err, errsz, "Invalid language pack");
        goto out;
    }
    {
        Json *c = jget(pack, "code");
        if (!c || c->t != J_STR || !valid_lang_code(c->s)) {
            snprintf(err, errsz, "Invalid language code");
            goto out;
        }
        snprintf(code, sizeof(code), "%s", c->s);
    }
    {
        char tmpn[400];
        const char *nm = jstr_or(pack, "name", NULL), *nn = jstr_or(pack, "native_name", NULL);
        if (!nm || !*(snprintf(tmpn, sizeof(tmpn), "%s", nm), str_trim(tmpn))) {
            snprintf(err, errsz, "Language name is required");
            goto out;
        }
        if (!nn || !*(snprintf(tmpn, sizeof(tmpn), "%s", nn), str_trim(tmpn))) {
            snprintf(err, errsz, "Native language name is required");
            goto out;
        }
    }
    {
        Json *v = jget(pack, "version");
        if (!v || !((v->t == J_INT && v->i == 2) || (v->t == J_DBL && v->d == 2.0))) {
            snprintf(err, errsz, "Language pack version must be 2");
            goto out;
        }
    }
    interface = jget(pack, "interface");
    notes = jget(pack, "notifications");
    if (!interface || !notes || interface->t != J_OBJ || notes->t != J_OBJ) {
        snprintf(err, errsz, "Interface and notifications objects are required");
        goto out;
    }
    for (k = 0; k < interface->len; k++)
        if (interface->items[k]->t != J_STR) {
            snprintf(err, errsz, "Translation keys and values must be strings");
            goto out;
        }
    for (k = 0; k < notes->len; k++)
        if (notes->items[k]->t != J_STR) {
            snprintf(err, errsz, "Translation keys and values must be strings");
            goto out;
        }
    snprintf(path, sizeof(path), "%s/en.json", LANG_DIR);
    text = read_file(path, NULL, 4 << 20);
    if (!text) {
        snprintf(err, errsz, "[Errno 2] No such file or directory: '%s'", path);
        goto out;
    }
    ref = json_parse(text, strlen(text), NULL, 0);
    free(text);
    r_if = ref ? jget(ref, "interface") : NULL;
    r_no = ref ? jget(ref, "notifications") : NULL;
    if (!r_if || !r_no) {
        snprintf(err, errsz, "'interface'");
        goto out;
    }
    /* texts may be missing (they are shown in English) or be of another version */
    if (!keys_in_common(interface, r_if)) {
        snprintf(err, errsz, "This is not a language of the notifier");
        goto out;
    }
    for (k = 0; k < r_no->len; k++) {
        char pa[32][64], pb[32][64];
        const Json *mine = jget(notes, r_no->keys[k]);
        int na, nb, i, same;
        if (!mine)
            continue;
        na = placeholders(r_no->items[k]->s, pa, 32);
        nb = placeholders(mine->s, pb, 32);
        same = na == nb;
        for (i = 0; same && i < na; i++)
            if (strcmp(pa[i], pb[i]) != 0)
                same = 0;
        if (!same) {
            snprintf(err, errsz, "Invalid notification placeholders: %s", r_no->keys[k]);
            goto out;
        }
    }
    mkdir_p(USER_LANG_DIR, 0755);
    snprintf(path, sizeof(path), "%s/%s.json", USER_LANG_DIR, code);
    text = json_dump(pack, 2, 0, NULL);
    if (write_file_atomic(path, text, strlen(text), 0644) != 0)
        snprintf(err, errsz, "%s", strerror(errno));
    else
        rc = 0;
    free(text);
    if (rc == 0) {
        Json *j = jobj();
        jset(j, "ok", jbool(1));
        jset(j, "code", jstr(code));
        send_json(rq, 200, j);
    }
out:
    json_free(pack);
    json_free(ref);
    return rc;
}

static void handle_languages_list(Req *rq)
{
    DIR *d;
    struct dirent *e;
    char **names = NULL;
    size_t n = 0, cap = 0, k;
    int from;
    Json *items = jarr(), *res = jobj();

    for (from = 0; from < 2; from++) {
        d = opendir(from ? USER_LANG_DIR : LANG_DIR);
        while (d && (e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l < 6 || strcmp(e->d_name + l - 5, ".json") != 0)
                continue;
            for (k = 0; k < n && strcmp(names[k], e->d_name) != 0; k++)
                ;
            if (k < n)
                continue; /* in both */
            if (n == cap) {
                cap = cap ? cap * 2 : 16;
                names = realloc(names, cap * sizeof(*names));
            }
            names[n++] = xstrdup(e->d_name);
        }
        if (d)
            closedir(d);
    }
    if (n)
        qsort(names, n, sizeof(*names), cmp_str);
    for (k = 0; k < n; k++) {
        char path[1000], *text;
        Json *pack;
        language_file(path, sizeof(path), names[k]);
        text = read_file(path, NULL, 4 << 20);
        pack = text ? json_parse(text, strlen(text), NULL, 0) : NULL;
        free(text);
        if (pack && pack_valid(pack)) {
            Json *it = jobj();
            jset(it, "code", jstr(jget(pack, "code")->s));
            jset(it, "name", jstr(jget(pack, "name")->s));
            jset(it, "native_name", jstr(jget(pack, "native_name")->s));
            jpush(items, it);
        } else {
            LOGW("Ignoring invalid language pack: %s", names[k]);
        }
        json_free(pack);
        free(names[k]);
    }
    free(names);
    jset(res, "languages", items);
    send_json(rq, 200, res);
}

/* ---- config view ---- */

static void handle_get_config(Req *rq)
{
    Json *cfg = cfg_snapshot(), *res = jobj(), *svcs = jarr(), *src = jget(cfg, "services"), *ev = jobj(), *es = jobj(),
         *events = jget(cfg, "events"), *shots = jget(cfg, "event_screenshots");
    size_t k;
    int v;

    for (k = 0; src && src->t == J_ARR && k < src->len; k++) {
        Json *s = src->items[k], *o = jobj(), *x;
        x = jget(s, "id");
        jset(o, "id", x ? json_dup(x) : jnull());
        x = jget(s, "name");
        jset(o, "name", x ? json_dup(x) : jnull());
        x = jget(s, "provider");
        jset(o, "provider", x ? json_dup(x) : jnull());
        x = jget(s, "settings");
        jset(o, "settings", x ? json_dup(x) : jobj());
        jset(o, "enabled", jbool(jbool_get(s, "enabled", 1)));
        jpush(svcs, o);
    }
    jset(res, "services", svcs);
    jset(res, "name", json_dup(jget(cfg, "name")));
    jset(res, "snapshot_url", json_dup(jget(cfg, "snapshot_url")));
    jset(res, "apprise_server", jstr(cfg_str(cfg, "apprise_server", "")));
    jset(res, "apprise_local", jbool(access(PY_SENDER, X_OK) == 0));
    jset(res, "enable_service", jbool(cfg_bool(cfg, "enable_service", 1)));
    for (k = 0; EVENT_KEYS[k]; k++)
        jset(es, EVENT_KEYS[k], jbool(jbool_get(shots, EVENT_KEYS[k], 0)));
    jset(res, "event_screenshots", es);
    for (k = 0; EVENT_KEYS[k]; k++)
        jset(ev, EVENT_KEYS[k], jbool(jbool_get(events, EVENT_KEYS[k], 1)));
    jset(res, "events", ev);
    py_int(jget(cfg, "progress_percent"), 0, &v);
    jset(res, "progress_percent", jint(v));
    jset(res, "progress_screenshot", jbool(cfg_bool(cfg, "progress_screenshot", 0)));
    py_int(jget(cfg, "poll_interval"), 3, &v);
    jset(res, "poll_interval", jint(v));
    py_int(jget(cfg, "web_refresh_interval"), 3, &v);
    jset(res, "web_refresh_interval", jint(clamp(v, 2, 30)));
    jset(res, "language", json_dup(jget(cfg, "language")));
    json_free(cfg);
    send_json(rq, 200, res);
}

/* validate a list of services through the helper; fills clean services */
static int post_config(Req *rq, const Json *values, char *err, size_t errsz)
{
    Json *cfg = cfg_snapshot(), *services = jget(values, "services"), *clean = jarr(), *jobs = jarr(), *results = NULL;
    Json *seen = jobj();
    char server[300] = "";
    size_t k;
    int rc = -1, v;

    if (jget(values, "apprise_server")) {
        char raw[300];
        py_str(jget(values, "apprise_server"), "", raw, sizeof(raw));
        if (normalize_server(raw, server, sizeof(server), err, errsz) != 0)
            goto out;
        if (!server[0] && cfg_str(cfg, "apprise_server", "")[0] && access(PY_SENDER, X_OK) != 0) {
            snprintf(err, errsz, "Apprise is not installed on this machine: run scripts/apprise_setup.sh first");
            goto out;
        }
    }
    if (!services)
        services = jget(cfg, "services");
    if (!services || services->t != J_ARR || services->len > 20) {
        snprintf(err, errsz, "Services must be a list containing at most 20 entries");
        goto out;
    }
    for (k = 0; k < services->len; k++) {
        Json *item = services->items[k], *job, *settings;
        char id[200], name[400], provider[200];
        if (item->t != J_OBJ) {
            snprintf(err, errsz, "Invalid service entry");
            goto out;
        }
        py_str(jget(item, "id"), "", id, sizeof(id));
        str_trim(id);
        py_str(jget(item, "name"), "", name, sizeof(name));
        str_trim(name);
        trunc_chars(name, 80);
        py_str(jget(item, "provider"), "", provider, sizeof(provider));
        str_trim(provider);
        str_lower(provider);
        trunc_chars(provider, 40);
        settings = jget(item, "settings");
        if (settings && settings->t != J_OBJ) {
            snprintf(err, errsz, "Invalid provider settings");
            goto out;
        }
        if (!valid_id(id)) {
            snprintf(err, errsz, "Invalid service ID");
            goto out;
        }
        if (jget(seen, id)) {
            snprintf(err, errsz, "Duplicate service ID");
            goto out;
        }
        if (!provider[0] || !name[0]) {
            snprintf(err, errsz, "Service name and provider are required");
            goto out;
        }
        jset(seen, id, jbool(1));
        job = jobj();
        jset(job, "provider", jstr(provider));
        jset(job, "settings", settings ? json_dup(settings) : jobj());
        jpush(jobs, job);
    }
    if (jobs->len) {
        results = validate_batch(jobs);
        if (!results || results->len != jobs->len) {
            snprintf(err, errsz, "Provider validation unavailable");
            goto out;
        }
    }
    for (k = 0; k < services->len; k++) {
        Json *item = services->items[k], *r = results->items[k], *o = jobj();
        char id[200], name[400], provider[200];
        if (jget(r, "error")) {
            snprintf(err, errsz, "%s", jstr_or(r, "error", ""));
            json_free(o);
            goto out;
        }
        py_str(jget(item, "id"), "", id, sizeof(id));
        str_trim(id);
        py_str(jget(item, "name"), "", name, sizeof(name));
        str_trim(name);
        trunc_chars(name, 80);
        py_str(jget(item, "provider"), "", provider, sizeof(provider));
        str_trim(provider);
        str_lower(provider);
        trunc_chars(provider, 40);
        jset(o, "id", jstr(id));
        jset(o, "name", jstr(name));
        jset(o, "provider", jstr(provider));
        jset(o, "settings", json_dup(jget(r, "settings")));
        jset(o, "url", json_dup(jget(r, "url")));
        jset(o, "enabled", jbool(jbool_get(item, "enabled", 1)));
        jpush(clean, o);
    }

    pthread_mutex_lock(&config_mu);
    {
        char tmp[800];
        Json *ev_new = jobj(), *es_new = jobj(), *ev_src, *es_src;
        const char *lang;
        char file[32];
        char path[800];
        struct stat st;

        jset(config, "services", clean);
        clean = NULL;
        py_str(jget(values, "name"), cfg_str(config, "name", "Creator 5"), tmp, sizeof(tmp));
        trunc_chars(tmp, 80);
        jset(config, "name", jstr(tmp));
        py_str(jget(values, "snapshot_url"), cfg_str(config, "snapshot_url", ""), tmp, sizeof(tmp));
        trunc_chars(tmp, 500);
        jset(config, "snapshot_url", jstr(tmp));
        if (jget(values, "apprise_server"))
            jset(config, "apprise_server", jstr(server));
        jset(config, "enable_service",
             jbool(jget(values, "enable_service") ? jtruthy(jget(values, "enable_service"))
                                                  : cfg_bool(config, "enable_service", 1)));
        ev_src = jget(values, "events");
        if (!ev_src)
            ev_src = jget(config, "events");
        if (!ev_src || ev_src->t != J_OBJ) {
            snprintf(err, errsz, "Invalid notification events");
            json_free(ev_new);
            json_free(es_new);
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        for (k = 0; EVENT_KEYS[k]; k++)
            jset(ev_new, EVENT_KEYS[k], jbool(jbool_get(ev_src, EVENT_KEYS[k], 1)));
        jset(config, "events", ev_new);
        es_src = jget(values, "event_screenshots");
        if (!es_src)
            es_src = jget(config, "event_screenshots");
        if (!es_src || es_src->t != J_OBJ) {
            snprintf(err, errsz, "Invalid event screenshot settings");
            json_free(es_new);
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        for (k = 0; EVENT_KEYS[k]; k++)
            jset(es_new, EVENT_KEYS[k],
                 jbool(jbool_get(es_src, EVENT_KEYS[k], 0) && jbool_get(ev_new, EVENT_KEYS[k], 1)));
        jset(config, "event_screenshots", es_new);

        if (py_int(jget(values, "progress_percent"), cfg_int(config, "progress_percent", 0), &v) != 0) {
            snprintf(err, errsz, "invalid literal for int()");
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        jset(config, "progress_percent", jint(clamp(v, 0, 100)));
        jset(config, "progress_screenshot",
             jbool(jget(values, "progress_screenshot") ? jtruthy(jget(values, "progress_screenshot"))
                                                       : cfg_bool(config, "progress_screenshot", 0)));
        if (py_int(jget(values, "poll_interval"), cfg_int(config, "poll_interval", 3), &v) != 0) {
            snprintf(err, errsz, "invalid literal for int()");
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        jset(config, "poll_interval", jint(clamp(v, 2, 30)));
        if (py_int(jget(values, "web_refresh_interval"), cfg_int(config, "web_refresh_interval", 3), &v) != 0) {
            snprintf(err, errsz, "invalid literal for int()");
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        jset(config, "web_refresh_interval", jint(clamp(v, 2, 30)));
        py_str(jget(values, "language"), cfg_str(config, "language", "en"), tmp, sizeof(tmp));
        lang = tmp;
        if (!valid_lang_code(lang)) {
            snprintf(err, errsz, "Invalid language code");
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        snprintf(file, sizeof(file), "%s.json", lang);
        language_file(path, sizeof(path), file);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            snprintf(err, errsz, "Language pack not found");
            pthread_mutex_unlock(&config_mu);
            goto out;
        }
        jset(config, "language", jstr(lang));
        save_config();
    }
    pthread_mutex_unlock(&config_mu);
    rc = 0;
out:
    json_free(cfg);
    json_free(clean);
    json_free(jobs);
    json_free(results);
    json_free(seen);
    return rc;
}

/* ---- plugin events: POST /api/plugin-event (docs/PLUGIN_API.md) ---- */

#define PLUGIN_MAX 50                       /* known plugins */
#define PLUGIN_RATE 6                       /* notifications per plugin ... */
#define PLUGIN_RATE_S 60.0                  /* ... in this many seconds */
#define PLUGIN_QUEUE 8                      /* waiting deliveries, all plugins */
#define PLUGIN_IMAGE_MAX (2 * 1024 * 1024)

typedef struct {
    char id[65];
    double sent[PLUGIN_RATE]; /* monotonic, ring */
    int pos, n;
    long count;
    double last; /* wall clock */
    /* the last notification, for the web page */
    unsigned seq;
    char *title, *message, *macro, *macro_err, *photo_err;
    const char *photo, *macro_state; /* literals; NULL = none */
} PluginStat;
static PluginStat plugin_stats[PLUGIN_MAX];
static int plugin_queued;
static unsigned plugin_seq;
static pthread_mutex_t plugin_mu = PTHREAD_MUTEX_INITIALIZER;      /* the three above */
static pthread_mutex_t plugin_send_mu = PTHREAD_MUTEX_INITIALIZER; /* one Apprise helper at a time for plugins */

typedef struct {
    char *message, *title, *attachment;
    int photo;
    unsigned seq;
} PluginJob;

typedef struct {
    char *name;
    unsigned seq; /* 0 = not shown */
} PluginMacro;

/* Results come later, from the threads: they are noted only while that notification is
 * still the last one of its plugin. */
static void plugin_note(unsigned seq, const char *photo, const char *macro_state, const char *macro_err)
{
    int k;
    pthread_mutex_lock(&plugin_mu);
    for (k = 0; seq && k < PLUGIN_MAX; k++) {
        PluginStat *ps = &plugin_stats[k];
        if (ps->seq != seq)
            continue;
        if (photo)
            ps->photo = photo;
        if (macro_state) {
            ps->macro_state = macro_state;
            free(ps->macro_err);
            ps->macro_err = macro_err ? xstrdup(macro_err) : NULL;
        }
    }
    pthread_mutex_unlock(&plugin_mu);
}

/* caller holds plugin_mu */
static void plugin_forget_last(PluginStat *ps)
{
    free(ps->title);
    free(ps->message);
    free(ps->macro);
    free(ps->macro_err);
    free(ps->photo_err);
    ps->title = ps->message = ps->macro = ps->macro_err = ps->photo_err = NULL;
    ps->photo = ps->macro_state = NULL;
    ps->seq = 0;
}

static void plugin_job_free(PluginJob *job)
{
    free(job->message);
    free(job->title);
    free(job);
}

static void *plugin_send_thread(void *arg)
{
    PluginJob *job = arg;
    int asked = job->attachment || job->photo, pictured;
    pthread_mutex_lock(&plugin_send_mu);
    pictured = deliver(job->message, job->title, job->attachment, job->photo, NULL); /* owns the attachment */
    pthread_mutex_unlock(&plugin_send_mu);
    if (asked)
        plugin_note(job->seq, pictured ? "sent" : "failed", NULL, NULL);
    pthread_mutex_lock(&plugin_mu);
    plugin_queued--;
    pthread_mutex_unlock(&plugin_mu);
    plugin_job_free(job);
    return NULL;
}

/* slot of a plugin, created if missing; NULL when full. Caller holds plugin_mu. */
static PluginStat *plugin_stat(const char *id, int create)
{
    int k;
    for (k = 0; k < PLUGIN_MAX; k++)
        if (!strcmp(plugin_stats[k].id, id))
            return &plugin_stats[k];
    for (k = 0; create && k < PLUGIN_MAX; k++)
        if (!plugin_stats[k].id[0]) {
            memset(&plugin_stats[k], 0, sizeof(plugin_stats[k]));
            snprintf(plugin_stats[k].id, sizeof(plugin_stats[k].id), "%s", id);
            return &plugin_stats[k];
        }
    return NULL;
}

/* ---- who may call: whoever Moonraker trusts ([authorization] trusted_clients) ---- */

#define TRUST_TTL 60.0
static Json *trust_list;      /* strings: IP, network or host name */
static double trust_at;
static pthread_mutex_t trust_mu = PTHREAD_MUTEX_INITIALIZER;

/* asks the Moonraker in use (SoC or SBC). New array, or NULL if it does not answer */
static Json *trust_fetch(void)
{
    char err[200] = "";
    Json *j = moonraker_get("/server/config", err, sizeof(err)), *auth, *tc, *out;
    size_t k;

    if (!j) {
        LOGW("Trusted clients not available from Moonraker: %s", err);
        return NULL;
    }
    out = jarr();
    auth = jget(jget(jget(j, "result"), "config"), "authorization");
    tc = auth ? jget(auth, "trusted_clients") : NULL;
    if (auth && jbool_get(auth, "force_logins", 0)) {
        tc = NULL; /* Moonraker itself does not rely on the list */
    }
    if (tc && tc->t == J_ARR) {
        for (k = 0; k < tc->len; k++)
            if (tc->items[k]->t == J_STR)
                jpush(out, jstr(tc->items[k]->s));
    } else if (tc && tc->t == J_STR) {
        char *copy = xstrdup(tc->s), *save = NULL, *t;
        for (t = strtok_r(copy, ", \t\r\n", &save); t; t = strtok_r(NULL, ", \t\r\n", &save))
            jpush(out, jstr(t));
        free(copy);
    }
    json_free(j);
    return out;
}

/* ip (host order) against "a.b.c.d", "a.b.c.d/nn" or a host name */
static int trust_match(const char *entry, uint32_t ip)
{
    char host[256], *slash, *end, res[64];
    struct in_addr a;
    long bits = 32;
    int v6;
    uint32_t mask;

    snprintf(host, sizeof(host), "%s", entry);
    str_trim(host);
    slash = strchr(host, '/');
    if (slash) {
        *slash = '\0';
        bits = strtol(slash + 1, &end, 10);
        if (end == slash + 1 || *end || bits < 0 || bits > 32)
            return 0;
    }
    if (inet_pton(AF_INET, host, &a) != 1) {
        if (slash || !host[0] || strchr(host, ':') || resolve_host_ip(host, res, sizeof(res), &v6) != 0 || v6 ||
            inet_pton(AF_INET, res, &a) != 1)
            return 0;
    }
    mask = bits ? 0xFFFFFFFFu << (32 - bits) : 0;
    return (ntohl(a.s_addr) & mask) == (ip & mask);
}

/* the printer itself and the SBC always; then Moonraker's list (cached) */
static int plugin_trusted(const Req *rq)
{
    int ok = 0;
    size_t k;
    double now;

    if ((rq->peer_ip >> 24) == 127 || from_sbc(rq))
        return 1;
    pthread_mutex_lock(&trust_mu);
    now = mono_s();
    if (!trust_at || now - trust_at > TRUST_TTL) {
        json_free(trust_list);
        trust_list = trust_fetch();
        trust_at = now;
    }
    for (k = 0; trust_list && k < trust_list->len && !ok; k++)
        ok = trust_match(trust_list->items[k]->s, rq->peer_ip);
    pthread_mutex_unlock(&trust_mu);
    return ok;
}

/* remembers a plugin the first time it calls. 1 enabled, 0 disabled, -1 list full */
static int plugin_register(const char *id)
{
    Json *all, *e;
    int rc = 1;

    pthread_mutex_lock(&config_mu);
    all = jget(config, "plugin_sources");
    if (!all || all->t != J_OBJ) {
        jset(config, "plugin_sources", jobj());
        all = jget(config, "plugin_sources");
    }
    e = jget(all, id);
    if (e) {
        rc = jbool_get(e, "enabled", 1) && cfg_bool(config, "enable_plugins", 1);
    } else if (all->len >= PLUGIN_MAX) {
        rc = -1;
    } else {
        e = jobj();
        jset(e, "enabled", jbool(1));
        jset(all, id, e);
        save_config_data_only();
        rc = cfg_bool(config, "enable_plugins", 1);
        LOGI("New plugin registered: %s", id);
    }
    pthread_mutex_unlock(&config_mu);
    return rc;
}

/* JPEG/PNG bytes -> private temporary file. malloc'd path or NULL */
static char *plugin_image_store(const unsigned char *p, size_t n, char *err, size_t errsz)
{
    char path[160], hex[40];
    const char *ext;
    size_t off = 0;
    int fd;

    if (n > PLUGIN_IMAGE_MAX) {
        snprintf(err, errsz, "Image larger than 2 MB");
        return NULL;
    }
    if (n > 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF)
        ext = "jpg";
    else if (n > 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8))
        ext = "png";
    else {
        snprintf(err, errsz, "Image is not JPEG or PNG");
        return NULL;
    }
    rand_hex(hex, 16);
    snprintf(path, sizeof(path), "/tmp/opencreator-notifier-plugin-%s.%s", hex, ext);
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    while (fd >= 0 && off < n) {
        ssize_t w = write(fd, p + off, n - off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        off += (size_t)w;
    }
    if (fd < 0 || off < n) {
        snprintf(err, errsz, "Could not store image: %s", strerror(errno));
        if (fd >= 0) {
            close(fd);
            unlink(path);
        }
        return NULL;
    }
    close(fd);
    return xstrdup(path);
}

/* copies the image now, so the plugin may delete its file right after the call */
static char *plugin_image_file(const char *path, char *err, size_t errsz)
{
    static const char *const dirs[] = {"/usr/data/opencreator", "/tmp", NULL};
    char *rp = realpath(path, NULL), *data, *out = NULL;
    struct stat st;
    size_t n, k;
    int ok = 0;

    for (k = 0; rp && dirs[k] && !ok; k++) {
        char *d = realpath(dirs[k], NULL);
        size_t l = d ? strlen(d) : 0;
        ok = l && !strncmp(rp, d, l) && rp[l] == '/';
        free(d);
    }
    if (!rp) {
        snprintf(err, errsz, "Image not found");
    } else if (!ok) {
        snprintf(err, errsz, "Image must be in /usr/data/opencreator or /tmp");
    } else if (stat(rp, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, errsz, "Image is not a regular file");
    } else if (st.st_size > PLUGIN_IMAGE_MAX) {
        snprintf(err, errsz, "Image larger than 2 MB");
    } else if (!(data = read_file(rp, &n, PLUGIN_IMAGE_MAX))) {
        snprintf(err, errsz, "Image not readable");
    } else {
        out = plugin_image_store((unsigned char *)data, n, err, errsz);
        free(data);
    }
    free(rp);
    return out;
}

static char *plugin_image_b64(const char *in, char *err, size_t errsz)
{
    size_t n = strlen(in), o = 0, k, len = 0;
    char *clean = malloc(n + 1), *out = NULL;
    unsigned char *raw = malloc(n / 4 * 3 + 4);

    if (clean && raw) {
        for (k = 0; k < n; k++)
            if (!isspace((unsigned char)in[k]))
                clean[o++] = in[k];
        clean[o] = '\0';
        if (o < 4 || b64_decode(clean, raw, n / 4 * 3 + 4, &len) != 0)
            snprintf(err, errsz, "Invalid base64 image");
        else
            out = plugin_image_store(raw, len, err, errsz);
    } else {
        snprintf(err, errsz, "Out of memory");
    }
    free(clean);
    free(raw);
    return out;
}

/* passes the macro as it is to the Moonraker in use */
static void *plugin_macro_thread(void *arg)
{
    PluginMacro *pm = arg;
    char *name = pm->name, base[300], url[400], *body, http[40];
    Json *b;
    HttpResp r;
    size_t n;

    b = jobj();
    jset(b, "script", jstr(name));
    body = json_dump(b, -1, 0, &n);
    json_free(b);
    moonraker_url(base, sizeof(base));
    snprintf(url, sizeof(url), "%s/printer/gcode/script", base);
    LOGI("Plugin macro: %s", name);
    if (http_request("POST", url, "Content-Type: application/json\r\n", body, n, 120, 64 * 1024, &r) != 0) {
        LOGW("Plugin macro %s: %s", name, r.err);
        plugin_note(pm->seq, NULL, "failed", r.err);
    } else if (r.status != 200) {
        LOGW("Plugin macro %s: HTTP Error %d", name, r.status);
        snprintf(http, sizeof(http), "HTTP Error %d", r.status);
        plugin_note(pm->seq, NULL, "failed", http);
    } else {
        plugin_note(pm->seq, NULL, "accepted", NULL);
    }
    http_resp_free(&r);
    free(body);
    free(name);
    free(pm);
    return NULL;
}

static void plugin_macro(const char *name, unsigned seq)
{
    pthread_t t;
    pthread_attr_t at;
    PluginMacro *arg = calloc(1, sizeof(*arg));
    if (!arg)
        return;
    arg->name = xstrdup(name);
    arg->seq = seq;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 160 * 1024);
    if (pthread_create(&t, &at, plugin_macro_thread, arg) != 0) {
        LOGE("Plugin macro %s: %s", name, strerror(errno));
        plugin_note(seq, NULL, "failed", "Could not be started");
        free(arg->name);
        free(arg);
    }
    pthread_attr_destroy(&at);
}

static void plugin_reply(Req *rq, int accepted, const char *reason, int image, const char *image_err)
{
    Json *j = jobj();
    jset(j, "ok", jbool(1));
    jset(j, "accepted", jbool(accepted));
    if (reason)
        jset(j, "reason", jstr(reason));
    if (accepted)
        jset(j, "image", jbool(image));
    if (image_err && *image_err)
        jset(j, "image_error", jstr(image_err));
    send_json(rq, 200, j);
}

/* caller has checked plugin_trusted() */
static void handle_plugin_event(Req *rq, const Json *v)
{
    const char *source, *message, *title, *image, *b64, *macro, *off = NULL;
    char img_err[160] = "", *p;
    PluginJob *job;
    PluginStat *ps;
    pthread_t t;
    pthread_attr_t at;
    int rc, limited = 0;
    unsigned seq = 0;
    double now = mono_s();

    if (v->t != J_OBJ) {
        send_err(rq, 400, "Invalid plugin event");
        return;
    }
    source = jstr_or(v, "source", "");
    message = jstr_or(v, "message", "");
    title = jstr_or(v, "title", "");
    image = jstr_or(v, "image", "");
    b64 = jstr_or(v, "image_base64", "");
    macro = jstr_or(v, "macro", "");
    if (!valid_id(source)) {
        send_err(rq, 400, "Invalid source: use the plugin id (letters, digits, _ and -, max 64)");
        return;
    }
    if (!message[strspn(message, " \t\r\n")]) {
        send_err(rq, 400, "Message is required");
        return;
    }
    rc = plugin_register(source);
    if (rc < 0) {
        send_err(rq, 400, "Too many plugins registered");
        return;
    }
    if (rc == 0) {
        plugin_reply(rq, 0, "disabled", 0, NULL);
        return;
    }
    {
        Json *cfg = cfg_snapshot(), *all = jget(cfg, "services");
        const char *state = runtime_state(cfg);
        size_t k;
        int any = 0, up = !strcmp(state, "soc") || !strcmp(state, "tunneled");
        for (k = 0; all && all->t == J_ARR && k < all->len; k++)
            if (all->items[k]->t == J_OBJ && jbool_get(all->items[k], "enabled", 1))
                any = 1;
        json_free(cfg);
        if (!up || !any)
            off = up ? "no_services" : "service_off";
    }
    pthread_mutex_lock(&plugin_mu);
    ps = plugin_stat(source, 1);
    if (!ps || (!off && plugin_queued >= PLUGIN_QUEUE) ||
        (ps->n == PLUGIN_RATE && now - ps->sent[ps->pos] < PLUGIN_RATE_S)) {
        limited = 1;
    } else {
        ps->sent[ps->pos] = now;
        ps->pos = (ps->pos + 1) % PLUGIN_RATE;
        if (ps->n < PLUGIN_RATE)
            ps->n++;
        if (!off) {
            ps->count++;
            ps->last = wall_s();
            plugin_queued++;
            if (!++plugin_seq)
                plugin_seq = 1;
            plugin_forget_last(ps);
            seq = ps->seq = plugin_seq;
            if (*macro) {
                ps->macro = xstrdup(macro);
                str_trim(ps->macro);
                trunc_chars(ps->macro, 200);
                ps->macro_state = "running";
            }
        }
    }
    pthread_mutex_unlock(&plugin_mu);
    if (limited) {
        LOGW("Plugin notification dropped (rate limit): %s", source);
        send_err(rq, 429, "Too many notifications, retry later");
        return;
    }

    /* the macro first, and also when nobody receives the message */
    if (*macro)
        plugin_macro(macro, seq);
    if (off) {
        plugin_reply(rq, 0, off, 0, NULL);
        return;
    }

    job = calloc(1, sizeof(*job));
    job->message = xstrdup(message);
    str_trim(job->message);
    trunc_chars(job->message, 1000);
    job->title = xstrdup(title[strspn(title, " \t\r\n")] ? title : source);
    str_trim(job->title);
    trunc_chars(job->title, 80);
    for (p = job->title; *p; p++)
        if (*p == '\r' || *p == '\n')
            *p = ' ';
    /* a bad image never blocks the message */
    if (*b64)
        job->attachment = plugin_image_b64(b64, img_err, sizeof(img_err));
    else if (!strcmp(image, "camera") || (!*image && jbool_get(v, "photo", 0)))
        job->photo = 1;
    else if (*image && (rq->peer_ip >> 24) != 127)
        snprintf(img_err, sizeof(img_err), "Image paths are local only: use image_base64");
    else if (*image)
        job->attachment = plugin_image_file(image, img_err, sizeof(img_err));
    if (img_err[0])
        LOGW("Plugin %s: %s", source, img_err);

    rc = job->attachment || job->photo;
    job->seq = seq;
    pthread_mutex_lock(&plugin_mu);
    ps = plugin_stat(source, 0);
    if (ps && ps->seq == seq) {
        ps->title = xstrdup(job->title);
        ps->message = xstrdup(job->message);
        ps->photo = rc ? "sending" : img_err[0] ? "failed" : NULL;
        ps->photo_err = img_err[0] ? xstrdup(img_err) : NULL;
    }
    pthread_mutex_unlock(&plugin_mu);
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 192 * 1024);
    if (pthread_create(&t, &at, plugin_send_thread, job) != 0) {
        pthread_mutex_lock(&plugin_mu);
        plugin_queued--;
        pthread_mutex_unlock(&plugin_mu);
        if (rc)
            plugin_note(seq, "failed", NULL, NULL);
        if (job->attachment)
            unlink(job->attachment);
        free(job->attachment);
        plugin_job_free(job);
        send_err(rq, 503, "Notification could not be queued");
    } else {
        LOGI("Plugin notification queued: %s", source);
        plugin_reply(rq, 1, NULL, rc, img_err);
    }
    pthread_attr_destroy(&at);
}

/* [{id, enabled, count, last}] for the web page (count/last since the service started) */
static Json *plugin_list(void)
{
    Json *cfg = cfg_snapshot(), *all = jget(cfg, "plugin_sources"), *out = jarr();
    size_t k;

    for (k = 0; all && all->t == J_OBJ && k < all->len; k++) {
        Json *o = jobj();
        PluginStat *ps;
        jset(o, "id", jstr(all->keys[k]));
        jset(o, "enabled", jbool(jbool_get(all->items[k], "enabled", 1)));
        pthread_mutex_lock(&plugin_mu);
        ps = plugin_stat(all->keys[k], 0);
        jset(o, "count", jint(ps ? ps->count : 0));
        jset(o, "last", jint(ps ? (long long)ps->last : 0));
        if (ps && ps->message) {
            jset(o, "title", jstr(ps->title));
            jset(o, "message", jstr(ps->message));
            jset(o, "photo", jstr(ps->photo ? ps->photo : "none"));
            if (ps->photo_err)
                jset(o, "photo_error", jstr(ps->photo_err));
            if (ps->macro) {
                jset(o, "macro", jstr(ps->macro));
                jset(o, "macro_state", jstr(ps->macro_state));
                if (ps->macro_err)
                    jset(o, "macro_error", jstr(ps->macro_err));
            }
        }
        pthread_mutex_unlock(&plugin_mu);
        jpush(out, o);
    }
    json_free(cfg);
    return out;
}

/* on: 1/0 = enable/disable, -1 = forget. 0 ok, -1 unknown plugin */
static int plugin_set(const char *id, int on)
{
    Json *all, *e;
    int rc = -1;

    pthread_mutex_lock(&config_mu);
    all = jget(config, "plugin_sources");
    e = all && all->t == J_OBJ ? jget(all, id) : NULL;
    if (e) {
        if (on < 0) {
            jdel(all, id);
        } else {
            e = jobj();
            jset(e, "enabled", jbool(on));
            jset(all, id, e);
        }
        save_config_data_only();
        rc = 0;
    }
    pthread_mutex_unlock(&config_mu);
    if (rc == 0 && on < 0) {
        PluginStat *ps;
        pthread_mutex_lock(&plugin_mu);
        ps = plugin_stat(id, 0);
        if (ps) {
            plugin_forget_last(ps);
            memset(ps, 0, sizeof(*ps));
        }
        pthread_mutex_unlock(&plugin_mu);
    }
    return rc;
}

static void send_plugins(Req *rq)
{
    Json *j = jobj();
    jset(j, "ok", jbool(1));
    pthread_mutex_lock(&config_mu);
    jset(j, "enabled", jbool(cfg_bool(config, "enable_plugins", 1)));
    pthread_mutex_unlock(&config_mu);
    jset(j, "plugins", plugin_list());
    send_json(rq, 200, j);
}

/* ---- the page on the touchscreen: names of services only, never an address or a token ---- */

static const char *const EVENT_NAMES[] = {"Printer started", "Print started", "Print paused", "Print resumed", "Print completed",
                                          "Print error", "Print cancelled"};     /* as EVENT_KEYS */

static Json *screen_parts(void)
{
    Json *a = jarr(), *cfg = cfg_snapshot(), *all = jget(cfg, "services");
    char id[90], text[120];
    size_t k;
    jpush(a, hp_part("service", "switch", "Notifications", NULL, NULL));
    jpush(a, hp_part("test", "button", "Send a test", NULL, NULL));
    jpush(a, hp_part("photo", "button", "Send a picture of now", NULL, NULL));
    jpush(a, hp_part("plugins", "switch", "From the other plugins", NULL, NULL));
    for (k = 0; all && all->t == J_ARR && k < all->len; k++) {
        snprintf(id, sizeof(id), "to:%.64s", jstr_or(all->items[k], "id", ""));
        snprintf(text, sizeof(text), "To %s", jstr_or(all->items[k], "name", ""));
        jpush(a, hp_part(id, "switch", text, NULL, NULL));
    }
    for (k = 0; EVENT_KEYS[k]; k++) {
        snprintf(id, sizeof(id), "event:%s", EVENT_KEYS[k]);
        jpush(a, hp_part(id, "switch", EVENT_NAMES[k], NULL, NULL));
    }
    json_free(cfg);
    return a;
}

static Json *screen_first(void)
{
    Json *a = jarr();
    jpush(a, jstr("service"));
    jpush(a, jstr("test"));
    jpush(a, jstr("photo"));
    return a;
}

static Json *screen_values(void)
{
    Json *j = jobj(), *cfg = cfg_snapshot(), *all = jget(cfg, "services"), *events = jget(cfg, "events");
    char id[90];
    size_t k;
    jset(j, "service", jbool(cfg_bool(cfg, "enable_service", 1)));
    jset(j, "plugins", jbool(cfg_bool(cfg, "enable_plugins", 1)));
    for (k = 0; all && all->t == J_ARR && k < all->len; k++) {
        snprintf(id, sizeof(id), "to:%.64s", jstr_or(all->items[k], "id", ""));
        jset(j, id, jbool(cfg_bool(all->items[k], "enabled", 1)));
    }
    for (k = 0; EVENT_KEYS[k]; k++) {
        snprintf(id, sizeof(id), "event:%s", EVENT_KEYS[k]);
        jset(j, id, jbool(events && events->t == J_OBJ ? cfg_bool(events, EVENT_KEYS[k], 1) : 1));
    }
    json_free(cfg);
    return j;
}

static Json *screen_hidden(void)
{
    Json *a = jarr(), *cfg = cfg_snapshot();
    if (!cfg_bool(cfg, "enable_service", 1)) {
        jpush(a, jstr("test"));
        jpush(a, jstr("photo"));
    }
    json_free(cfg);
    return a;
}

static void screen_line(char *t, size_t sz, const char **colour)
{
    Json *cfg = cfg_snapshot(), *all = jget(cfg, "services");
    size_t k, n = all && all->t == J_ARR ? all->len : 0;
    int on = 0;
    for (k = 0; k < n; k++) on += cfg_bool(all->items[k], "enabled", 1);
    *colour = "warning";
    if (!cfg_bool(cfg, "enable_service", 1)) snprintf(t, sz, "Notifications are off");
    else if (!strcmp(runtime_state(cfg), "sbc")) snprintf(t, sz, "Quiet: the notifier of the SBC is in charge");
    else if (!n) snprintf(t, sz, "No service yet: add one in the page of Notifier, in a browser");
    else if (!on) snprintf(t, sz, "All the services are off");
    else {
        char last[64];
        pthread_mutex_lock(&state_mu);
        snprintf(last, sizeof(last), "%s", st_last_event);
        pthread_mutex_unlock(&state_mu);
        if (!strcmp(last, "None")) snprintf(t, sz, "On");
        else snprintf(t, sz, "On. Last: %s", last);
        *colour = "success";
    }
    json_free(cfg);
}

static void screen_work(const char *what, char *t, size_t sz, const char **colour)
{
    const char *kv[] = {NULL};
    char *text = notification_text("test_message", kv);
    Outcome o;
    memset(&o, 0, sizeof(o));
    outcome = &o;
    deliver(text, NULL, NULL, !strcmp(what, "photo"), NULL);
    outcome = NULL;
    free(text);
    *colour = "danger";
    if (o.failed[0]) snprintf(t, sz, "Not sent to %s: %s", o.failed, o.why);
    else if (!o.sent[0]) snprintf(t, sz, "Not sent: no service is on");
    else {
        snprintf(t, sz, "Sent to %s", o.sent);
        *colour = "success";
    }
}

static int screen_tap(const char *id, int on, char *err, size_t esz)
{
    (void)err;
    (void)esz;
    if (!strcmp(id, "test") || !strcmp(id, "photo")) {
        hp_later("Sending...", screen_work, id, 256 * 1024);
        return 0;
    }
    pthread_mutex_lock(&config_mu);
    if (!strcmp(id, "service")) jset(config, "enable_service", jbool(on));
    else if (!strcmp(id, "plugins")) jset(config, "enable_plugins", jbool(on));
    else if (starts_with(id, "event:")) {
        Json *events = jget(config, "events");
        if (events && events->t == J_OBJ) jset(events, id + 6, jbool(on));
    } else {
        Json *all = jget(config, "services");
        size_t k;
        for (k = 0; all && all->t == J_ARR && k < all->len; k++)
            if (!strncmp(jstr_or(all->items[k], "id", ""), id + 3, 64)) jset(all->items[k], "enabled", jbool(on));
    }
    save_config();
    pthread_mutex_unlock(&config_mu);
    return 0;
}

static int screen_moonraker(char *url, size_t sz)
{
    moonraker_url(url, sz);
    return 0;
}

static void screen_log(const char *text) { LOGI("%s", text); }

static void screen_start(void)
{
    static const HpConf page = {screen_parts, screen_first, screen_values, screen_hidden, screen_line, screen_tap};
    static HsConf hs;
    hs.page = "opencreator_notifier";
    hs.key = "oc-notifier-screen";
    hs.agent = "oc_notifier";
    hs.version = VERSION;
    hs.data = DATA;
    hs.root = envd("OC_DIR", "/usr/data/opencreator");
    hs.moonraker = screen_moonraker;
    hs.log = screen_log;
    hp_start(&hs, &page);
}

/* ---- request dispatch ---- */

static const char *template_for_event(const char *key)
{
    if (!strcmp(key, "printer_started")) return "printer_started";
    if (!strcmp(key, "started")) return "print_started";
    if (!strcmp(key, "paused")) return "print_paused";
    if (!strcmp(key, "resumed")) return "print_resumed";
    if (!strcmp(key, "complete")) return "print_completed";
    if (!strcmp(key, "error")) return "print_error";
    if (!strcmp(key, "cancelled")) return "print_cancelled";
    return NULL;
}

/* Tunneled: the macros of the Klipper of the SBC, in the shape of macros_scan_existing(). The custom ones are left out. */
static Json *sbc_existing_macros(void)
{
    char err[300] = "";
    Json *list = moonraker_get("/printer/objects/list", err, sizeof(err)), *mine, *out = jobj(), *macros = jarr(),
         *warnings = jarr(), *files = jarr(), *objects;
    size_t k, i;

    objects = list ? jget(jget(list, "result"), "objects") : NULL;
    mine = macros_read_custom(CONFIG_DIR, err, sizeof(err));
    if (!objects || objects->t != J_ARR) {
        Json *w = jobj();
        jset(w, "file", jstr("SBC"));
        jset(w, "error", jstr("Klipper of the SBC not ready"));
        jpush(warnings, w);
    }
    for (k = 0; objects && objects->t == J_ARR && k < objects->len; k++) {
        const char *o = objects->items[k]->t == J_STR ? objects->items[k]->s : "";
        Json *m;
        if (strncasecmp(o, "gcode_macro ", 12) != 0)
            continue;
        for (i = 0; mine && i < mine->len; i++)
            if (strcasecmp(jstr_or(mine->items[i], "name", ""), o + 12) == 0)
                break;
        if (mine && i < mine->len)
            continue;
        m = jobj();
        jset(m, "name", jstr(o + 12));
        jset(m, "file", jstr("SBC"));
        jset(m, "line", jint(0));
        jset(m, "duplicated", jbool(0));
        jset(m, "definition_index", jint(1));
        jset(m, "definition_count", jint(1));
        jpush(macros, m);
    }
    json_free(list);
    json_free(mine);
    jpush(files, jstr("SBC"));
    jset(out, "entry_file", jstr("printer.cfg"));
    jset(out, "files", files);
    jset(out, "macro_definition_count", jint((long long)macros->len));
    jset(out, "macros", macros);
    jset(out, "warnings", warnings);
    jset(out, "file_count", jstr(""));
    jset(out, "duplicate_names", jarr());
    return out;
}

static void with_sbc(Json *res)
{
    jset(res, "sbc", push_custom_macros());
}

static void handle_get(Req *rq)
{
    const char *r = rq->path;
    char user[80];

    if (!strcmp(r, "/api/session")) {
        if (!session_user(rq->cookie, user, sizeof(user))) {
            send_err(rq, 401, "SSH login required");
        } else {
            Json *j = jobj();
            jset(j, "ok", jbool(1));
            jset(j, "username", jstr(user));
            send_json(rq, 200, j);
        }
        return;
    }
    if (!strcmp(r, "/api/host")) { /* no login: only which machine this notifier runs on */
        Json *j = jobj();
        jset(j, "app", jstr("opencreator_notifier"));
        jset(j, "host", jstr("printer"));
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/macro-watch")) { /* the Klipper module of the Mode Monitor, on the SBC: which macros to report */
        Json *j, *list, *cfg, *prefs;
        size_t k;
        if ((rq->peer_ip >> 24) != 127 && !from_sbc(rq)) {
            send_err(rq, 403, "Only for the SBC");
            return;
        }
        sbc_watch_at = mono_s();
        j = jobj();
        list = jarr();
        cfg = cfg_snapshot();
        prefs = normalize_macro_preferences(jget(cfg, "macro_preferences"));
        for (k = 0; k < prefs->len; k++)
            if (jbool_get(prefs->items[k], "enabled", 0) && jbool_get(prefs->items[k], "notify", 0))
                jpush(list, jstr(prefs->keys[k]));
        json_free(prefs);
        json_free(cfg);
        jset(j, "host", jstr("printer"));
        jset(j, "macros", list);
        send_json(rq, 200, j);
        return;
    }
    if (strcmp(r, "/") && strcmp(r, "/opencreator-logo.png") && !require_auth(rq, NULL, 0))
        return;

    if (!strcmp(r, "/")) {
        char p[800];
        snprintf(p, sizeof(p), "%s/web/index.html", ROOT);
        send_file(rq, p, "text/html; charset=utf-8", 0, NULL);
        return;
    }
    if (!strcmp(r, "/opencreator-logo.png")) {
        char p[800];
        snprintf(p, sizeof(p), "%s/web/opencreator-logo.png", ROOT);
        send_file(rq, p, "image/png", 1, NULL);
        return;
    }
    if (starts_with(r, "/api/provider/") && strlen(r) > 7 && !strcmp(r + strlen(r) - 7, "/config")) {
        char id[100], sid[100];
        const char *a = r + 14;
        size_t n = strlen(a) - 7;
        Json *defs, *def = NULL, *res, *svc = NULL, *cfg;
        size_t k;
        if (n == 0 || n >= sizeof(id) || memchr(a, '/', n)) {
            send_error_page(rq, 404);
            return;
        }
        memcpy(id, a, n);
        id[n] = '\0';
        defs = provider_definitions();
        for (k = 0; k < defs->len; k++)
            if (!strcmp(jstr_or(defs->items[k], "id", ""), id))
                def = defs->items[k];
        if (!def) {
            json_free(defs);
            send_error_page(rq, 404);
            return;
        }
        query_get(rq->query, "service_id", sid, sizeof(sid));
        cfg = cfg_snapshot();
        if (sid[0]) {
            Json *all = jget(cfg, "services");
            for (k = 0; all && k < all->len; k++)
                if (!strcmp(jstr_or(all->items[k], "id", ""), sid) &&
                    !strcmp(jstr_or(all->items[k], "provider", ""), id))
                    svc = all->items[k];
            if (!svc) {
                json_free(cfg);
                json_free(defs);
                send_error_page(rq, 404);
                return;
            }
        }
        res = jobj();
        jset(res, "provider", json_dup(def));
        if (svc) {
            Json *o = jobj(), *x;
            x = jget(svc, "id");
            jset(o, "id", x ? json_dup(x) : jnull());
            x = jget(svc, "name");
            jset(o, "name", x ? json_dup(x) : jnull());
            x = jget(svc, "settings");
            jset(o, "settings", x ? json_dup(x) : jobj());
            jset(o, "enabled", jbool(jbool_get(svc, "enabled", 1)));
            jset(res, "service", o);
        } else {
            jset(res, "service", jnull());
        }
        json_free(cfg);
        json_free(defs);
        send_json(rq, 200, res);
        return;
    }
    if (starts_with(r, "/providers/")) {
        char id[100], file[100], p[900];
        const char *a = r + 11, *s1 = strchr(a, '/');
        const char *ct;
        size_t k, n;
        if (!s1 || strncmp(s1, "/web/", 5) != 0) {
            send_error_page(rq, 404);
            return;
        }
        n = (size_t)(s1 - a);
        snprintf(file, sizeof(file), "%s", s1 + 5);
        if (n < 1 || n > 40 || strchr(file, '/')) {
            send_error_page(rq, 404);
            return;
        }
        memcpy(id, a, n);
        id[n] = '\0';
        for (k = 0; k < n; k++)
            if (!(islower((unsigned char)id[k]) || isdigit((unsigned char)id[k]) || id[k] == '_' || id[k] == '-')) {
                send_error_page(rq, 404);
                return;
            }
        if (!strcmp(file, "config.html")) ct = "text/html; charset=utf-8";
        else if (!strcmp(file, "config.css")) ct = "text/css; charset=utf-8";
        else if (!strcmp(file, "config.js")) ct = "application/javascript; charset=utf-8";
        else {
            send_error_page(rq, 404);
            return;
        }
        snprintf(p, sizeof(p), "%s/app/providers/%s/web/%s", ROOT, id, file);
        send_file(rq, p, ct, 1, NULL);
        return;
    }
    if (!strcmp(r, "/api/token")) {
        Json *cfg = cfg_snapshot(), *j = jobj();
        jset(j, "token", jstr(cfg_str(cfg, "bot_token", "")));
        json_free(cfg);
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/status")) {
        Json *j = jobj();
        struct stat st;
        pthread_mutex_lock(&state_mu);
        jset(j, "connection", jstr(st_connection));
        jset(j, "state", jstr(st_state));
        jset(j, "filename", jstr(st_filename));
        jset(j, "progress", jint(st_progress));
        jset(j, "message", jstr(st_message));
        jset(j, "last_event", jstr(st_last_event));
        pthread_mutex_unlock(&state_mu);
        jset(j, "host", jstr("printer"));
        jset(j, "mode", jstr(stat(MODE_MARKER, &st) != 0 ? "UNKNOWN" : ((st.st_mode & 0111) ? "TUNNELED" : "SOC")));
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/providers")) {
        Json *j = jobj();
        jset(j, "providers", provider_definitions());
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/screen")) {
        send_json(rq, 200, hp_shown());
        return;
    }
    if (!strcmp(r, "/api/plugins")) {
        send_plugins(rq);
        return;
    }
    if (!strcmp(r, "/api/config")) {
        handle_get_config(rq);
        return;
    }
    if (!strcmp(r, "/api/macros/existing")) {
        char err[300];
        Json *m = tunneled() ? sbc_existing_macros() : macros_scan_existing(CONFIG_DIR, err, sizeof(err)), *j = jobj();
        if (!m) {
            json_free(j);
            LOGE("Web request failed: %s", err);
            send_error_page(rq, 500);
            return;
        }
        jset(j, "macros", m);
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/macros/custom")) {
        char err[300];
        Json *m = macros_read_custom(CONFIG_DIR, err, sizeof(err)), *j = jobj();
        if (!m) {
            json_free(j);
            LOGE("Web request failed: %s", err);
            send_error_page(rq, 500);
            return;
        }
        jset(j, "macros", m);
        jset(j, "editable", jbool(1));
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/macros/preferences")) {
        Json *cfg = cfg_snapshot(), *j = jobj();
        jset(j, "preferences", normalize_macro_preferences(jget(cfg, "macro_preferences")));
        json_free(cfg);
        send_json(rq, 200, j);
        return;
    }
    if (!strcmp(r, "/api/languages")) {
        handle_languages_list(rq);
        return;
    }
    if (starts_with(r, "/api/languages/") && strlen(r) > 20 && !strcmp(r + strlen(r) - 5, ".json")) {
        char code[64], p[1000], extra[160];
        size_t n = strlen(r) - 15 - 5;
        if (n >= sizeof(code)) {
            send_error_page(rq, 400);
            return;
        }
        memcpy(code, r + 15, n);
        code[n] = '\0';
        if (!valid_lang_code(code)) {
            send_error_page(rq, 400);
            return;
        }
        snprintf(extra, sizeof(extra), "%s.json", code);
        language_file(p, sizeof(p), extra);
        snprintf(extra, sizeof(extra), "Content-Disposition: attachment; filename=\"%s.json\"\r\n", code);
        send_file(rq, p, "application/json; charset=utf-8", 0, extra);
        return;
    }
    send_error_page(rq, 404);
}

static void handle_post(Req *rq)
{
    const char *r = rq->path;
    char err[512] = "", user[80];
    Json *values = NULL;

    if (!check_origin(rq)) {
        send_err(rq, 403, "Invalid request origin");
        return;
    }
    if (!strcmp(r, "/api/login")) {
        Json *d = read_json_body(rq, err, sizeof(err));
        char u[256], p[2048], token[80], hex1[40], hex2[40], cookie[256];
        if (!d || d->t != J_OBJ) {
            json_free(d);
            send_err(rq, 400, "Invalid request");
            return;
        }
        py_str(jget(d, "username"), "", u, sizeof(u));
        py_str(jget(d, "password"), "", p, sizeof(p));
        json_free(d);
        if (!verify_credentials(u, p)) {
            usleep(500000);
            u[64] = '\0';
            LOGW("Failed login from %s for user %s", rq->peer, u);
            send_err(rq, 401, "Invalid SSH username or password");
            return;
        }
        rand_hex(hex1, 16);
        rand_hex(hex2, 16);
        snprintf(token, sizeof(token), "%s%s", hex1, hex2);
        session_add(token, u);
        LOGI("Login accepted from %s as %s", rq->peer, u);
        snprintf(cookie, sizeof(cookie), "Set-Cookie: %s=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%d\r\n",
                 COOKIE_NAME, token, SESSION_TTL);
        {
            Json *j = jobj();
            jset(j, "ok", jbool(1));
            jset(j, "username", jstr(u));
            send_json_h(rq, 200, j, cookie);
        }
        return;
    }
    if (!strcmp(r, "/api/logout")) {
        char token[100], cookie[200];
        Json *j = jobj();
        cookie_token(rq->cookie, token, sizeof(token));
        session_remove(token);
        snprintf(cookie, sizeof(cookie), "Set-Cookie: %s=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0\r\n", COOKIE_NAME);
        jset(j, "ok", jbool(1));
        send_json_h(rq, 200, j, cookie);
        return;
    }
    if (!strcmp(r, "/api/macro-event")) {
        Json *cfg, *prefs, *pref;
        char name[200], key[200];
        if (!authenticate_relay(rq)) {
            send_err(rq, 401, "Relay authentication failed");
            return;
        }
        if (rq->too_big || rq->clen <= 0 || !rq->body) {
            send_err(rq, 400, "Invalid macro event size");
            return;
        }
        values = json_parse(rq->body, rq->blen, err, sizeof(err));
        if (!values) {
            send_err(rq, 400, err);
            return;
        }
        if (values->t != J_OBJ) {
            send_err(rq, 400, "Invalid macro event");
            goto done;
        }
        py_str(jget(values, "name"), "", name, sizeof(name));
        str_trim(name);
        if (!match_name(name, 1, 1, 64)) {
            send_err(rq, 400, "Invalid macro name");
            goto done;
        }
        cfg = cfg_snapshot();
        prefs = normalize_macro_preferences(jget(cfg, "macro_preferences"));
        snprintf(key, sizeof(key), "%s", name);
        str_upper(key);
        pref = jget(prefs, key);
        if (pref && jbool_get(pref, "enabled", 0) && jbool_get(pref, "notify", 0)) {
            char msg[300];
            snprintf(msg, sizeof(msg), "Macro executed: %s", name);
            send_notification(msg, jbool_get(pref, "screenshot", 0), NULL);
        }
        json_free(prefs);
        json_free(cfg);
        {
            Json *j = jobj();
            jset(j, "ok", jbool(1));
            send_json(rq, 200, j);
        }
        goto done;
    }
    if (!strcmp(r, "/api/plugin-event")) {
        if (!plugin_trusted(rq)) {
            LOGW("Plugin notification refused, client not trusted by Moonraker: %s", rq->peer);
            send_err(rq, 403, "Client not in Moonraker trusted_clients");
            return;
        }
        if (rq->too_big || rq->clen <= 0 || !rq->body) {
            send_err(rq, 400, "Invalid plugin event size");
            return;
        }
        values = json_parse(rq->body, rq->blen, err, sizeof(err));
        if (!values) {
            send_err(rq, 400, err);
            return;
        }
        free(rq->body); /* an image may be inside: keep one copy only */
        rq->body = NULL;
        handle_plugin_event(rq, values);
        goto done;
    }
    if (!strcmp(r, "/api/moonraker-event")) {
        int acc;
        if (!authenticate_relay(rq)) {
            send_err(rq, 401, "Relay authentication failed");
            return;
        }
        if (rq->too_big || rq->clen <= 0 || !rq->body) {
            send_err(rq, 400, "Invalid relay request size");
            return;
        }
        values = json_parse(rq->body, rq->blen, err, sizeof(err));
        if (!values) {
            send_err(rq, 400, err);
            return;
        }
        acc = process_moonraker_event(values, err, sizeof(err));
        if (acc < 0) {
            send_err(rq, 400, err);
        } else {
            Json *j = jobj();
            jset(j, "ok", jbool(1));
            jset(j, "accepted", jbool(acc));
            send_json(rq, 200, j);
        }
        goto done;
    }

    if (!require_auth(rq, user, sizeof(user)))
        return;

    if (!strcmp(r, "/api/languages")) {
        if (handle_language_upload(rq, err, sizeof(err)) != 0)
            send_fail(rq, err);
        return;
    }
    if (starts_with(r, "/api/provider/") && strlen(r) > 21 && !strcmp(r + strlen(r) - 7, "/config")) {
        char id[100], name[400], sid[200];
        const char *a = r + 14;
        size_t n = strlen(a) - 7;
        Json *settings, *jobs, *res, *job, *clean_s, *item;
        int enabled_in, idx = -1;
        size_t k;
        if (n == 0 || n >= sizeof(id) || memchr(a, '/', n)) {
            send_error_page(rq, 404);
            return;
        }
        memcpy(id, a, n);
        id[n] = '\0';
        values = read_json_body(rq, err, sizeof(err));
        if (!values || values->t != J_OBJ) {
            send_fail(rq, values ? "'list' object has no attribute 'get'" : err);
            goto done;
        }
        py_str(jget(values, "name"), "", name, sizeof(name));
        str_trim(name);
        trunc_chars(name, 80);
        str_trim(name);
        settings = jget(values, "settings");
        py_str(jget(values, "service_id"), "", sid, sizeof(sid));
        str_trim(sid);
        if (!name[0]) {
            send_fail(rq, "Service name is required");
            goto done;
        }
        if (settings && settings->t != J_OBJ) {
            send_fail(rq, "Invalid provider settings");
            goto done;
        }
        jobs = jarr();
        job = jobj();
        jset(job, "provider", jstr(id));
        jset(job, "settings", settings ? json_dup(settings) : jobj());
        jpush(jobs, job);
        res = validate_batch(jobs);
        json_free(jobs);
        if (!res || res->len != 1) {
            json_free(res);
            send_fail(rq, "Provider validation unavailable");
            goto done;
        }
        if (jget(res->items[0], "error")) {
            snprintf(err, sizeof(err), "%s", jstr_or(res->items[0], "error", ""));
            json_free(res);
            send_fail(rq, err);
            goto done;
        }
        clean_s = json_dup(jget(res->items[0], "settings"));
        {
            char url[2100];
            snprintf(url, sizeof(url), "%s", jstr_or(res->items[0], "url", ""));
            json_free(res);
            pthread_mutex_lock(&config_mu);
            {
                Json *svcs = jget(config, "services");
                if (!svcs || svcs->t != J_ARR) {
                    svcs = jarr();
                    jset(config, "services", svcs);
                }
                if (sid[0]) {
                    if (!valid_id(sid)) {
                        snprintf(err, sizeof(err), "Invalid service ID");
                        goto unlock_fail;
                    }
                    for (k = 0; k < svcs->len; k++)
                        if (!strcmp(jstr_or(svcs->items[k], "id", ""), sid) &&
                            !strcmp(jstr_or(svcs->items[k], "provider", ""), id))
                            idx = (int)k;
                    if (idx < 0) {
                        snprintf(err, sizeof(err), "Service not found");
                        goto unlock_fail;
                    }
                    enabled_in = jget(values, "enabled") ? jtruthy(jget(values, "enabled"))
                                                         : jbool_get(svcs->items[idx], "enabled", 1);
                } else {
                    char hex1[40], hex2[40];
                    if (svcs->len >= 20) {
                        snprintf(err, sizeof(err), "A maximum of 20 notification services is supported");
                        goto unlock_fail;
                    }
                    rand_hex(hex1, 16);
                    snprintf(sid, sizeof(sid), "%s", hex1);
                    (void)hex2;
                    enabled_in = jget(values, "enabled") ? jtruthy(jget(values, "enabled")) : 1;
                }
                item = jobj();
                jset(item, "id", jstr(sid));
                jset(item, "name", jstr(name));
                jset(item, "provider", jstr(id));
                jset(item, "settings", clean_s);
                jset(item, "url", jstr(url));
                jset(item, "enabled", jbool(enabled_in));
                if (idx >= 0) {
                    json_free(svcs->items[idx]);
                    svcs->items[idx] = item;
                } else {
                    jpush(svcs, item);
                }
                save_config();
            }
            pthread_mutex_unlock(&config_mu);
            hs_edited();
            {
                Json *j = jobj();
                jset(j, "ok", jbool(1));
                jset(j, "service_id", jstr(sid));
                send_json(rq, 200, j);
            }
            goto done;
        unlock_fail:
            pthread_mutex_unlock(&config_mu);
            json_free(clean_s);
            send_fail(rq, err);
            goto done;
        }
    }
    if (!strcmp(r, "/api/screen")) {
        Json *j;
        values = read_json_body(rq, err, sizeof(err));
        j = values && values->t == J_OBJ ? hp_set(values, err, sizeof(err)) : NULL;
        if (j) send_json(rq, 200, j);
        else send_fail(rq, err);
        goto done;
    }
    if (!strcmp(r, "/api/plugins")) {
        Json *id, *on;
        values = read_json_body(rq, err, sizeof(err));
        id = values && values->t == J_OBJ ? jget(values, "id") : NULL;
        on = values && values->t == J_OBJ ? jget(values, "enabled") : NULL;
        if (!id && on) { /* the master switch */
            pthread_mutex_lock(&config_mu);
            jset(config, "enable_plugins", jbool(jtruthy(on)));
            save_config_data_only();
            pthread_mutex_unlock(&config_mu);
            send_plugins(rq);
        } else if (!id || id->t != J_STR || !on || plugin_set(id->s, jtruthy(on)) != 0)
            send_fail(rq, "Unknown plugin");
        else
            send_plugins(rq);
        goto done;
    }
    if (!strcmp(r, "/api/macros/preferences")) {
        char name[200], key[200];
        Json *supplied, *clean, *prefs, *resp;
        values = read_json_body(rq, err, sizeof(err));
        if (!values || values->t != J_OBJ) {
            send_fail(rq, values ? "'list' object has no attribute 'get'" : err);
            goto done;
        }
        py_str(jget(values, "name"), "", name, sizeof(name));
        str_trim(name);
        if (!match_name(name, 1, 1, 64)) {
            send_fail(rq, "Invalid macro name");
            goto done;
        }
        supplied = jget(values, "preferences");
        if (!supplied || supplied->t != J_OBJ) {
            send_fail(rq, "Invalid macro preferences");
            goto done;
        }
        snprintf(key, sizeof(key), "%s", name);
        str_upper(key);
        clean = jobj();
        jset(clean, "enabled", jbool(jbool_get(supplied, "enabled", 1)));
        jset(clean, "notify", jbool(jbool_get(supplied, "notify", 1)));
        jset(clean, "screenshot", jbool(jbool_get(supplied, "screenshot", 0)));
        pthread_mutex_lock(&config_mu);
        prefs = normalize_macro_preferences(jget(config, "macro_preferences"));
        jset(prefs, key, clean);
        jset(config, "macro_preferences", prefs);
        save_config_data_only();
        resp = jobj();
        jset(resp, "ok", jbool(1));
        jset(resp, "preferences", json_dup(jget(config, "macro_preferences")));
        pthread_mutex_unlock(&config_mu);
        send_json(rq, 200, resp);
        goto done;
    }
    if (!strcmp(r, "/api/macros/sync")) {
        Json *j = jobj();
        with_sbc(j);
        send_json(rq, 200, j);
        goto done;
    }
    if (!strcmp(r, "/api/macros/custom")) {
        Json *macros, *keep, *scan, *res, *cfgprefs, *kept, *existing, *before;
        size_t k;
        values = read_json_body(rq, err, sizeof(err));
        if (!values || values->t != J_OBJ) {
            send_fail(rq, values ? "'list' object has no attribute 'get'" : err);
            goto done;
        }
        macros = jget(values, "macros");
        if (!macros || macros->t != J_ARR) {
            send_fail(rq, "Macros must be a list");
            goto done;
        }
        before = macros_read_custom(CONFIG_DIR, err, sizeof(err));
        res = macros_save_custom(CONFIG_DIR, macros, err, sizeof(err));
        if (!res) {
            json_free(before);
            send_fail(rq, err);
            goto done;
        }
        json_free(res);
        keep = jobj();
        for (k = 0; k < macros->len; k++)
            if (macros->items[k]->t == J_OBJ) {
                char nm[300];
                py_str(jget(macros->items[k], "name"), "", nm, sizeof(nm));
                str_trim(nm);
                str_upper(nm);
                jset(keep, nm, jbool(1));
            }
        scan = macros_scan_existing(CONFIG_DIR, err, sizeof(err));
        existing = scan ? jget(scan, "macros") : NULL;
        for (k = 0; existing && existing->t == J_ARR && k < existing->len; k++) {
            char nm[300];
            py_str(jget(existing->items[k], "name"), "", nm, sizeof(nm));
            str_trim(nm);
            str_upper(nm);
            jset(keep, nm, jbool(1));
        }
        json_free(scan);
        /* only the preferences of the macros deleted now go: the others can be of the SBC */
        for (k = 0; before && k < before->len; k++) {
            char nm[300];
            snprintf(nm, sizeof(nm), "%s", jstr_or(before->items[k], "name", ""));
            str_upper(nm);
            if (jget(keep, nm))
                continue;
            jset(keep, nm, jbool(0));
        }
        json_free(before);
        pthread_mutex_lock(&config_mu);
        cfgprefs = normalize_macro_preferences(jget(config, "macro_preferences"));
        kept = jobj();
        for (k = 0; k < cfgprefs->len; k++)
            if (!jget(keep, cfgprefs->keys[k]) || jbool_get(keep, cfgprefs->keys[k], 0))
                jset(kept, cfgprefs->keys[k], json_dup(cfgprefs->items[k]));
        jset(config, "macro_preferences", kept);
        save_config_data_only();
        pthread_mutex_unlock(&config_mu);
        json_free(cfgprefs);
        json_free(keep);
        {
            Json *j = jobj(), *cm = macros_read_custom(CONFIG_DIR, err, sizeof(err));
            jset(j, "ok", jbool(1));
            jset(j, "macros", cm ? cm : jarr());
            with_sbc(j);
            send_json(rq, 200, j);
        }
        goto done;
    }
    if (!strcmp(r, "/api/config")) {
        values = read_json_body(rq, err, sizeof(err));
        if (!values || values->t != J_OBJ) {
            send_fail(rq, values ? "'list' object has no attribute 'get'" : err);
            goto done;
        }
        if (post_config(rq, values, err, sizeof(err)) != 0) {
            send_fail(rq, err);
        } else {
            Json *j = jobj();
            hs_edited();                /* another name, one service less */
            jset(j, "ok", jbool(1));
            send_json(rq, 200, j);
        }
        goto done;
    }
    if (!strcmp(r, "/api/test-event")) {
        char key[64], ip[64];
        const char *tpl;
        Json *cfg;
        char *text;
        int photo;
        values = read_json_body(rq, err, sizeof(err));
        if (!values || values->t != J_OBJ) {
            send_fail(rq, values ? "'list' object has no attribute 'get'" : err);
            goto done;
        }
        py_str(jget(values, "event_key"), "", key, sizeof(key));
        str_trim(key);
        str_lower(key);
        tpl = template_for_event(key);
        if (!tpl) {
            send_fail(rq, "Unsupported notification event");
            goto done;
        }
        cfg = cfg_snapshot();
        if (!jbool_get(jget(cfg, "events"), key, 1)) {
            json_free(cfg);
            send_fail(rq, "Notification event is disabled");
            goto done;
        }
        {
            const char *state = runtime_state(cfg);
            if (strcmp(state, "soc") && strcmp(state, "tunneled")) {
                json_free(cfg);
                send_fail(rq, "Notifications are unavailable in the current printer mode");
                goto done;
            }
        }
        local_ip_text(ip, sizeof(ip));
        {
            const char *kv[] = {"ip", ip, "filename", "OpenCreator test print.gcode", "error", "Test error", NULL};
            text = notification_text(tpl, kv);
        }
        photo = jbool_get(jget(cfg, "event_screenshots"), key, 0);
        json_free(cfg);
        send_async(text, photo, NULL);
        free(text);
        {
            Json *j = jobj();
            jset(j, "ok", jbool(1));
            jset(j, "message", jstr("Test queued"));
            send_json(rq, 200, j);
        }
        goto done;
    }
    if (!strcmp(r, "/api/test")) {
        Json *cfg = cfg_snapshot(), *j;
        const char *state = runtime_state(cfg);
        char sid[200], *text;
        if (strcmp(state, "soc") && strcmp(state, "tunneled")) {
            j = jobj();
            jset(j, "ok", jbool(0));
            jset(j, "error", jstr(!strcmp(state, "disabled") ? "Service disabled"
                                                           : "Notifications are unavailable in the current printer mode"));
            json_free(cfg);
            send_json(rq, 200, j);
            return;
        }
        values = read_json_body(rq, err, sizeof(err));
        if (!values || values->t != J_OBJ) {
            json_free(cfg);
            send_fail(rq, values ? "'list' object has no attribute 'get'" : err);
            goto done;
        }
        py_str(jget(values, "service_id"), "", sid, sizeof(sid));
        str_trim(sid);
        if (sid[0]) {
            Json *all = jget(cfg, "services");
            size_t k;
            int found = 0;
            for (k = 0; all && k < all->len; k++)
                if (!strcmp(jstr_or(all->items[k], "id", ""), sid))
                    found = 1;
            if (!found) {
                json_free(cfg);
                send_fail(rq, "Unknown service");
                goto done;
            }
        }
        json_free(cfg);
        {
            const char *kv[] = {NULL};
            text = notification_text("test_message", kv);
        }
        send_async(text, 0, sid[0] ? sid : NULL);
        free(text);
        j = jobj();
        jset(j, "ok", jbool(1));
        jset(j, "message", jstr("Test queued"));
        send_json(rq, 200, j);
        goto done;
    }
    send_error_page(rq, 404);
done:
    json_free(values);
}

static void handle_delete(Req *rq)
{
    const char *prefix = "/api/macros/custom/";
    char name[200], err[300];
    int rc;

    if (!check_origin(rq)) {
        send_err(rq, 403, "Invalid request origin");
        return;
    }
    if (!require_auth(rq, NULL, 0))
        return;
    if (starts_with(rq->path, "/api/plugins/")) {
        if (plugin_set(rq->path + 13, -1) != 0)
            send_err(rq, 404, "Unknown plugin");
        else
            send_plugins(rq);
        return;
    }
    if (!starts_with(rq->path, prefix)) {
        send_error_page(rq, 404);
        return;
    }
    url_decode(rq->path + strlen(prefix), strlen(rq->path + strlen(prefix)), name, sizeof(name));
    {
        size_t k, n = strlen(name);
        int ok = n >= 1 && n <= 64;
        for (k = 0; ok && k < n; k++)
            if (!(isalnum((unsigned char)name[k]) || name[k] == '_'))
                ok = 0;
        if (!ok) {
            send_err(rq, 400, "Invalid macro name");
            return;
        }
    }
    rc = macros_delete_custom(CONFIG_DIR, name, err, sizeof(err));
    if (rc != 0) {
        send_err(rq, 400, err);
        return;
    }
    {
        Json *j = jobj(), *cm = macros_read_custom(CONFIG_DIR, err, sizeof(err));
        jset(j, "ok", jbool(1));
        jset(j, "macros", cm ? cm : jarr());
        with_sbc(j);
        send_json(rq, 200, j);
    }
}

static int active_conns;
static pthread_mutex_t conn_mu = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    int fd;
    struct sockaddr_in sa;
} ConnArg;

static void *conn_thread(void *arg)
{
    ConnArg *ca = arg;
    Req rq;

    memset(&rq, 0, sizeof(rq));
    rq.fd = ca->fd;
    rq.peer_ip = ntohl(ca->sa.sin_addr.s_addr);
    inet_ntop(AF_INET, &ca->sa.sin_addr, rq.peer, sizeof(rq.peer));
    free(ca);

    if (read_request(&rq) == 0) {
        if (!lan_allowed(rq.peer_ip)) {
            send_error_page(&rq, 403);
            LOGW("Blocked non-LAN client: %s", rq.peer);
        } else if (!strcmp(rq.method, "GET")) {
            handle_get(&rq);
        } else if (!strcmp(rq.method, "POST")) {
            handle_post(&rq);
        } else if (!strcmp(rq.method, "DELETE")) {
            handle_delete(&rq);
        } else {
            send_error_page(&rq, 400);
        }
    }
    free(rq.body);
    shutdown(rq.fd, SHUT_RDWR);
    close(rq.fd);
    pthread_mutex_lock(&conn_mu);
    active_conns--;
    pthread_mutex_unlock(&conn_mu);
    return NULL;
}

/* The custom macros on the SBC too: at the start, then every 5 minutes (it can have been off) */
static void *sync_thread(void *arg)
{
    (void)arg;
    for (;;) {
        Json *r = push_custom_macros();
        int failed = !strcmp(jstr_or(r, "status", ""), "failed");
        json_free(r);
        sleep(failed ? 60 : 300);
    }
    return NULL;
}

static void on_term(int sig)
{
    (void)sig;
    _exit(0);
}

static void spawn(void *(*fn)(void *), size_t stack)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, stack);
    if (pthread_create(&t, &at, fn, NULL) != 0)
        LOGE("pthread_create failed: %s", strerror(errno));
    pthread_attr_destroy(&at);
}

int main(void)
{
    int ls, one = 1;
    struct sockaddr_in sa;
    char exe_dir[512];
    ssize_t n;
    const char *d;

    /* plugin root = parent of the directory that holds this binary, unless overridden */
    d = getenv("OC_PLUGIN_ROOT");
    if (d && *d) {
        snprintf(ROOT, sizeof(ROOT), "%s", d);
    } else {
        n = readlink("/proc/self/exe", exe_dir, sizeof(exe_dir) - 1);
        if (n <= 0) {
            fprintf(stderr, "cannot locate plugin directory\n");
            return 1;
        }
        exe_dir[n] = '\0';
        {
            char *s = strrchr(exe_dir, '/');
            if (s) *s = '\0';
            s = strrchr(exe_dir, '/');
            if (s) *s = '\0';
        }
        snprintf(ROOT, sizeof(ROOT), "%s", exe_dir);
    }
    snprintf(DATA, sizeof(DATA), "%s", envd("OC_DATA_DIR", "/usr/data/opencreator/opencreator_notifier_data"));
    snprintf(LOG_FILE, sizeof(LOG_FILE), "%s", envd("OC_LOG_FILE", "/tmp/opencreator-notifier.log"));
    snprintf(CONFIG_DIR, sizeof(CONFIG_DIR), "%s", envd("OC_CONFIG_DIR", "/usr/data/opencreator/klipper/config"));
    snprintf(MODE_MARKER, sizeof(MODE_MARKER), "%s",
             envd("OC_MODE_MARKER", "/usr/data/opencreator/tunneled/tunneled.sh"));
    snprintf(API_CONFIG, sizeof(API_CONFIG), "%s", envd("OC_API_CONFIG", "/usr/data/opencreator/api-server.json"));
    snprintf(PY_SENDER, sizeof(PY_SENDER), "%s", envd("OC_PY_SENDER", "/usr/data/opencreator/sunrise-venv/bin/python"));
    snprintf(PY_BASE, sizeof(PY_BASE), "%s", envd("OC_PY_BASE", access(PY_SENDER, X_OK) == 0 ? PY_SENDER
                                                                       : "/usr/data/python-hf/bin/python3"));
    snprintf(CONFIG_FILE, sizeof(CONFIG_FILE), "%s/config.json", DATA);
    snprintf(MONITOR_STATE_FILE, sizeof(MONITOR_STATE_FILE), "%s/monitor-state.json", DATA);
    snprintf(SECRETS_FILE, sizeof(SECRETS_FILE), "%s/moonraker.secrets", DATA);
    snprintf(GEN_CONF, sizeof(GEN_CONF), "%s/moonraker-generated.conf", DATA);
    snprintf(LANG_DIR, sizeof(LANG_DIR), "%s/web/languages", ROOT);
    snprintf(USER_LANG_DIR, sizeof(USER_LANG_DIR), "%s/languages", DATA); /* uploaded: outside the git folder */
    snprintf(HELPER_SENDER, sizeof(HELPER_SENDER), "%s/app/oc_sender.py", ROOT);
    snprintf(HELPER_PROVIDERS, sizeof(HELPER_PROVIDERS), "%s/app/oc_providers.py", ROOT);
    snprintf(MOONRAKER, sizeof(MOONRAKER), "%s", envd("OC_MOONRAKER_URL", "http://127.0.0.1:7125"));
    {
        size_t l = strlen(MOONRAKER);
        while (l && MOONRAKER[l - 1] == '/')
            MOONRAKER[--l] = '\0';
    }
    WEB_PORT = atoi(envd("OC_WEB_PORT", "8888"));

    mkdir_p(DATA, 0755);
    log_open(LOG_FILE);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    /* one heap for all threads: connection/send threads would each keep their own arena */
#ifdef __GLIBC__
    mallopt(M_ARENA_MAX, 1);
    mallopt(M_TRIM_THRESHOLD, 64 * 1024);
#endif

    config = default_config();
    load_config();

    /* tunneled mode: follow the SBC (mDNS may need a minute after boot) */
    if (!getenv("OC_MOONRAKER_URL") && tunneled()) {
        char url[300];
        int k, ok = 0;
        for (k = 0; k < 12 && !ok; k++) {
            if (sbc_url(url, sizeof(url)) == 0) {
                snprintf(MOONRAKER, sizeof(MOONRAKER), "%s", url);
                ok = 1;
            } else {
                sleep(5);
            }
        }
        if (!ok) {
            LOGE("Invalid remote_host configuration: cannot resolve");
            fprintf(stderr, "[OpenCreator Notifier] Invalid remote_host configuration\n");
            return 1;
        }
    }

    spawn(monitor_thread, 256 * 1024);
    spawn(sync_thread, 192 * 1024);
    screen_start();

    ls = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((uint16_t)WEB_PORT);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, 16) != 0) {
        LOGE("Cannot listen on port %d: %s", WEB_PORT, strerror(errno));
        fprintf(stderr, "cannot listen on port %d: %s\n", WEB_PORT, strerror(errno));
        return 1;
    }
    LOGI("OpenCreator Notifier started; Moonraker: %s; Web: 0.0.0.0:%d", MOONRAKER, WEB_PORT);
    printf("OpenCreator Notifier listening on port %d\n", WEB_PORT);
    fflush(stdout);

    for (;;) {
        ConnArg *ca = malloc(sizeof(*ca));
        socklen_t sl = sizeof(ca->sa);
        pthread_t t;
        pthread_attr_t at;
        int busy;

        ca->fd = accept(ls, (struct sockaddr *)&ca->sa, &sl);
        if (ca->fd < 0) {
            free(ca);
            if (errno == EINTR || errno == ECONNABORTED)
                continue;
            sleep(1);
            continue;
        }
        pthread_mutex_lock(&conn_mu);
        busy = active_conns >= 24;
        if (!busy)
            active_conns++;
        pthread_mutex_unlock(&conn_mu);
        if (busy) {
            close(ca->fd);
            free(ca);
            continue;
        }
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 160 * 1024);
        if (pthread_create(&t, &at, conn_thread, ca) != 0) {
            pthread_mutex_lock(&conn_mu);
            active_conns--;
            pthread_mutex_unlock(&conn_mu);
            close(ca->fd);
            free(ca);
        }
        pthread_attr_destroy(&at);
    }
}
