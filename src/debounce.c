#include "debounce.h"

#include <libevdev/libevdev.h>

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim_whitespace(char *s) {
    while (*s && isspace((unsigned char)*s))
        ++s;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    return s;
}

static bool is_default_exempt_modifier(unsigned int code) {
    switch (code) {
    case KEY_LEFTSHIFT:
    case KEY_RIGHTSHIFT:
    case KEY_LEFTCTRL:
    case KEY_RIGHTCTRL:
    case KEY_LEFTALT:
    case KEY_RIGHTALT:
    case KEY_LEFTMETA:
    case KEY_RIGHTMETA:
    case KEY_CAPSLOCK:
    case KEY_FN:
        return true;
    default:
        return false;
    }
}

void debounce_config_init(DebounceConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->default_ms = KEYDEBOUNCE_DEFAULT_MS;
    cfg->log_bounces = true;
    snprintf(cfg->match_name, sizeof(cfg->match_name), "Apple SPI Keyboard");
    for (int i = 0; i <= KEYDEBOUNCE_MAX_KEY; ++i)
        cfg->key_ms[i] = is_default_exempt_modifier((unsigned int)i) ? 0 : -1;
}

int debounce_config_load(DebounceConfig *cfg, const char *path, char *errbuf, size_t errbuf_len) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        if (errbuf && errbuf_len > 0)
            snprintf(errbuf, errbuf_len, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }

    char line[512];
    int lineno = 0;
    while (fgets(line, sizeof(line), fp)) {
        ++lineno;
        // Strip inline comments (# or ;).
        char *comment = strpbrk(line, "#;");
        if (comment)
            *comment = '\0';

        char *trimmed = trim_whitespace(line);
        if (*trimmed == '\0' || *trimmed == '[')
            continue;

        char *eq = strchr(trimmed, '=');
        if (!eq) {
            if (errbuf && errbuf_len > 0)
                snprintf(errbuf, errbuf_len, "%s:%d: expected key = value", path, lineno);
            fclose(fp);
            return -1;
        }
        *eq = '\0';
        char *key = trim_whitespace(trimmed);
        char *val = trim_whitespace(eq + 1);

        if (strcmp(key, "debounce_ms") == 0) {
            char *end = NULL;
            long ms = strtol(val, &end, 10);
            if (!end || *end != '\0' || ms < 0 || ms > 500) {
                if (errbuf && errbuf_len > 0)
                    snprintf(errbuf, errbuf_len, "%s:%d: debounce_ms must be 0..500", path, lineno);
                fclose(fp);
                return -1;
            }
            cfg->default_ms = (int)ms;
        } else if (strcmp(key, "log_bounces") == 0) {
            if (strcmp(val, "true") == 0 || strcmp(val, "1") == 0 || strcmp(val, "yes") == 0) {
                cfg->log_bounces = true;
            } else if (strcmp(val, "false") == 0 || strcmp(val, "0") == 0 || strcmp(val, "no") == 0) {
                cfg->log_bounces = false;
            } else {
                if (errbuf && errbuf_len > 0)
                    snprintf(errbuf, errbuf_len, "%s:%d: log_bounces must be true/false", path, lineno);
                fclose(fp);
                return -1;
            }
        } else if (strcmp(key, "device") == 0) {
            snprintf(cfg->device_path, sizeof(cfg->device_path), "%s", val);
        } else if (strcmp(key, "match_name") == 0) {
            snprintf(cfg->match_name, sizeof(cfg->match_name), "%s", val);
        } else if (strncmp(key, "KEY_", 4) == 0) {
            int code = libevdev_event_code_from_name(EV_KEY, key);
            if (code < 0 || code > KEYDEBOUNCE_MAX_KEY) {
                if (errbuf && errbuf_len > 0)
                    snprintf(errbuf, errbuf_len, "%s:%d: unknown key name '%s'", path, lineno, key);
                fclose(fp);
                return -1;
            }
            char *end = NULL;
            long ms = strtol(val, &end, 10);
            if (!end || *end != '\0' || ms < 0 || ms > 500) {
                if (errbuf && errbuf_len > 0)
                    snprintf(errbuf, errbuf_len, "%s:%d: %s threshold must be 0..500", path, lineno, key);
                fclose(fp);
                return -1;
            }
            cfg->key_ms[code] = (int)ms;
        } else {
            if (errbuf && errbuf_len > 0)
                snprintf(errbuf, errbuf_len, "%s:%d: unknown option '%s'", path, lineno, key);
            fclose(fp);
            return -1;
        }
    }

    fclose(fp);
    return 0;
}

void debounce_state_init(DebounceState *st, const DebounceConfig *cfg) {
    memset(st, 0, sizeof(*st));
    st->config = *cfg;
}

int debounce_effective_ms(const DebounceConfig *cfg, unsigned int code) {
    if (code > KEYDEBOUNCE_MAX_KEY)
        return 0;
    return cfg->key_ms[code] >= 0 ? cfg->key_ms[code] : cfg->default_ms;
}

DebounceAction debounce_process_key(DebounceState *st, unsigned int code, int value,
                                    int64_t now_us, double *gap_ms_out) {
    st->total_events += 1;
    if (code > KEYDEBOUNCE_MAX_KEY)
        return DEBOUNCE_FORWARD;

    if (value == 1) {
        const int threshold_ms = debounce_effective_ms(&st->config, code);
        if (threshold_ms > 0 && !st->emitted_down[code]) {
            const int64_t threshold_us = (int64_t)threshold_ms * 1000LL;
            const int64_t chatter_chain_us = (threshold_ms < 40 ? threshold_ms : 40) * 1000LL;
            bool is_bounce = false;
            int64_t gap_us = 0;

            if (st->last_up_us[code] > 0) {
                const int64_t real_gap = now_us - st->last_up_us[code];
                if (real_gap >= 0 && real_gap < threshold_us) {
                    is_bounce = true;
                    gap_us = real_gap;
                }
            }
            if (!is_bounce && st->last_bounce_up_us[code] > 0) {
                const int64_t bounce_gap = now_us - st->last_bounce_up_us[code];
                if (bounce_gap >= 0 && bounce_gap < chatter_chain_us) {
                    is_bounce = true;
                    gap_us = bounce_gap;
                }
            }
            if (is_bounce) {
                st->suppressed[code] = true;
                st->dropped_bounces += 1;
                if (gap_ms_out)
                    *gap_ms_out = (double)gap_us / 1000.0;
                return DEBOUNCE_DROP_BOUNCE;
            }
        }
        st->suppressed[code] = false;
        st->emitted_down[code] = true;
        st->last_down_us[code] = now_us;
        return DEBOUNCE_FORWARD;
    }

    if (value == 2) {
        if (st->suppressed[code])
            return DEBOUNCE_DROP_SUPPRESSED_REPEAT;
        return DEBOUNCE_FORWARD;
    }

    if (value == 0) {
        if (st->suppressed[code]) {
            // Track trailing bounce release separately so multi-bounce chains stay
            // filtered without extending the debounce window into a real next tap.
            st->last_bounce_up_us[code] = now_us;
            st->suppressed[code] = false;
            return DEBOUNCE_DROP_SUPPRESSED_UP;
        }
        st->last_up_us[code] = now_us;
        st->last_bounce_up_us[code] = 0;
        st->emitted_down[code] = false;
        return DEBOUNCE_FORWARD;
    }

    return DEBOUNCE_FORWARD;
}
