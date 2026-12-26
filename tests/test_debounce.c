#define _POSIX_C_SOURCE 200809L

#include "debounce.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                             \
        }                                                                        \
    } while (0)

static void test_normal_typing_and_intentional_double(void) {
    DebounceConfig cfg;
    debounce_config_init(&cfg);
    DebounceState st;
    debounce_state_init(&st, &cfg);

    // First press of 't' at t=100ms, released at t=140ms.
    CHECK(debounce_process_key(&st, KEY_T, 1, 100000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_T, 0, 140000, NULL) == DEBOUNCE_FORWARD);

    // Intentional double 't' 95ms after release (well above 55ms default) passes through.
    CHECK(debounce_process_key(&st, KEY_T, 1, 235000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_T, 0, 275000, NULL) == DEBOUNCE_FORWARD);

    // Pressing a different key immediately (1ms later) is never debounced.
    CHECK(debounce_process_key(&st, KEY_E, 1, 276000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_E, 0, 310000, NULL) == DEBOUNCE_FORWARD);
    CHECK(st.dropped_bounces == 0);
}

static void test_butterfly_bounce_and_multi_chatter(void) {
    DebounceConfig cfg;
    debounce_config_init(&cfg);
    cfg.default_ms = 55;
    DebounceState st;
    debounce_state_init(&st, &cfg);

    // Real press of 's' held 40ms, released at 140ms.
    CHECK(debounce_process_key(&st, KEY_S, 1, 100000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_S, 0, 140000, NULL) == DEBOUNCE_FORWARD);

    // Phantom bounce 18ms later -> suppressed (both down, repeat, and matching up).
    double gap = 0.0;
    CHECK(debounce_process_key(&st, KEY_S, 1, 158000, &gap) == DEBOUNCE_DROP_BOUNCE);
    CHECK(gap > 17.9 && gap < 18.1);
    CHECK(debounce_process_key(&st, KEY_S, 2, 162000, NULL) == DEBOUNCE_DROP_SUPPRESSED_REPEAT);
    CHECK(debounce_process_key(&st, KEY_S, 0, 168000, NULL) == DEBOUNCE_DROP_SUPPRESSED_UP);

    // Second chatter bounce 22ms after the suppressed release (50ms after real release) -> suppressed.
    CHECK(debounce_process_key(&st, KEY_S, 1, 190000, &gap) == DEBOUNCE_DROP_BOUNCE);
    CHECK(gap > 49.9 && gap < 50.1);
    CHECK(debounce_process_key(&st, KEY_S, 0, 196000, NULL) == DEBOUNCE_DROP_SUPPRESSED_UP);
    CHECK(st.dropped_bounces == 2);
    CHECK(!st.emitted_down[KEY_S]);

    // Intentional next press 100ms after real release (44ms after trailing bounce) passes cleanly.
    CHECK(debounce_process_key(&st, KEY_S, 1, 240000, NULL) == DEBOUNCE_FORWARD);
    CHECK(st.emitted_down[KEY_S]);
    CHECK(debounce_process_key(&st, KEY_S, 0, 280000, NULL) == DEBOUNCE_FORWARD);
    CHECK(!st.emitted_down[KEY_S]);
}

static void test_release_chatter_after_long_hold(void) {
    DebounceConfig cfg;
    debounce_config_init(&cfg);
    DebounceState st;
    debounce_state_init(&st, &cfg);

    // Long hold (400ms) with auto-repeats, followed by release bounce 15ms after release.
    CHECK(debounce_process_key(&st, KEY_D, 1, 100000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_D, 2, 350000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_D, 0, 500000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_D, 1, 515000, NULL) == DEBOUNCE_DROP_BOUNCE);
    CHECK(debounce_process_key(&st, KEY_D, 0, 525000, NULL) == DEBOUNCE_DROP_SUPPRESSED_UP);
    CHECK(st.dropped_bounces == 1);
}

static void test_modifiers_exempt_by_default(void) {
    DebounceConfig cfg;
    debounce_config_init(&cfg);
    DebounceState st;
    debounce_state_init(&st, &cfg);

    CHECK(debounce_effective_ms(&cfg, KEY_LEFTSHIFT) == 0);
    CHECK(debounce_effective_ms(&cfg, KEY_LEFTMETA) == 0);
    CHECK(debounce_effective_ms(&cfg, KEY_A) == KEYDEBOUNCE_DEFAULT_MS);

    // Rapid 10ms Left Shift tap is never suppressed.
    CHECK(debounce_process_key(&st, KEY_LEFTSHIFT, 1, 100000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_LEFTSHIFT, 0, 120000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_LEFTSHIFT, 1, 130000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_LEFTSHIFT, 0, 150000, NULL) == DEBOUNCE_FORWARD);
    CHECK(st.dropped_bounces == 0);
}

static void test_config_parser_and_per_key_overrides(void) {
    char tmpl[] = "/tmp/keydebounce-test-XXXXXX";
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0);
    FILE *fp = fdopen(fd, "w");
    CHECK(fp != NULL);
    fprintf(fp,
            "# Comment line\n"
            "debounce_ms = 60\n"
            "log_bounces = false\n"
            "match_name = Apple SPI Keyboard\n"
            "KEY_S = 80 # noisy butterfly switch\n"
            "KEY_BACKSPACE = 0\n");
    fclose(fp);

    DebounceConfig cfg;
    debounce_config_init(&cfg);
    char errbuf[256] = {0};
    CHECK(debounce_config_load(&cfg, tmpl, errbuf, sizeof(errbuf)) == 0);
    unlink(tmpl);

    CHECK(cfg.default_ms == 60);
    CHECK(cfg.log_bounces == false);
    CHECK(strcmp(cfg.match_name, "Apple SPI Keyboard") == 0);
    CHECK(debounce_effective_ms(&cfg, KEY_S) == 80);
    CHECK(debounce_effective_ms(&cfg, KEY_BACKSPACE) == 0);
    CHECK(debounce_effective_ms(&cfg, KEY_A) == 60);

    DebounceState st;
    debounce_state_init(&st, &cfg);
    CHECK(debounce_process_key(&st, KEY_S, 1, 100000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_S, 0, 130000, NULL) == DEBOUNCE_FORWARD);
    // 70ms gap is below KEY_S=80 override -> dropped!
    CHECK(debounce_process_key(&st, KEY_S, 1, 200000, NULL) == DEBOUNCE_DROP_BOUNCE);
    CHECK(debounce_process_key(&st, KEY_S, 0, 210000, NULL) == DEBOUNCE_DROP_SUPPRESSED_UP);

    // Backspace override = 0 -> rapid 15ms tap passes!
    CHECK(debounce_process_key(&st, KEY_BACKSPACE, 1, 100000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_BACKSPACE, 0, 110000, NULL) == DEBOUNCE_FORWARD);
    CHECK(debounce_process_key(&st, KEY_BACKSPACE, 1, 125000, NULL) == DEBOUNCE_FORWARD);
}

int main(void) {
    test_normal_typing_and_intentional_double();
    test_butterfly_bounce_and_multi_chatter();
    test_release_chatter_after_long_hold();
    test_modifiers_exempt_by_default();
    test_config_parser_and_per_key_overrides();
    printf("All keydebounce tests passed.\n");
    return 0;
}
