#ifndef KEYDEBOUNCE_DEBOUNCE_H
#define KEYDEBOUNCE_DEBOUNCE_H

#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KEYDEBOUNCE_MAX_KEY KEY_MAX
#define KEYDEBOUNCE_DEFAULT_MS 65
#define KEYDEBOUNCE_MATCH_MAX 256

typedef enum {
    DEBOUNCE_FORWARD = 0,
    DEBOUNCE_DROP_BOUNCE = 1,
    DEBOUNCE_DROP_SUPPRESSED_UP = 2,
    DEBOUNCE_DROP_SUPPRESSED_REPEAT = 3,
} DebounceAction;

typedef struct {
    int default_ms;
    bool log_bounces;
    char device_path[KEYDEBOUNCE_MATCH_MAX];
    char match_name[KEYDEBOUNCE_MATCH_MAX];
    // Per-key override in ms; -1 means inherit default_ms, 0 disables debouncing for that key.
    int key_ms[KEYDEBOUNCE_MAX_KEY + 1];
} DebounceConfig;

typedef struct {
    DebounceConfig config;
    bool suppressed[KEYDEBOUNCE_MAX_KEY + 1];
    bool emitted_down[KEYDEBOUNCE_MAX_KEY + 1];
    int64_t last_up_us[KEYDEBOUNCE_MAX_KEY + 1];
    int64_t last_bounce_up_us[KEYDEBOUNCE_MAX_KEY + 1];
    int64_t last_down_us[KEYDEBOUNCE_MAX_KEY + 1];
    uint64_t total_events;
    uint64_t dropped_bounces;
} DebounceState;

// Initializes config with sensible defaults (55ms regular keys, 0ms modifiers).
void debounce_config_init(DebounceConfig *cfg);

// Loads INI-style key=value config file. Returns 0 on success, -1 if unreadable or invalid.
int debounce_config_load(DebounceConfig *cfg, const char *path, char *errbuf, size_t errbuf_len);

// Initializes runtime state from config.
void debounce_state_init(DebounceState *st, const DebounceConfig *cfg);

// Returns the effective debounce threshold in ms for a Linux KEY_* code.
int debounce_effective_ms(const DebounceConfig *cfg, unsigned int code);

// Processes a single EV_KEY event at monotonic timestamp now_us (microseconds).
// If gap_ms_out is non-NULL and DEBOUNCE_DROP_BOUNCE is returned, writes the measured bounce gap.
DebounceAction debounce_process_key(DebounceState *st, unsigned int code, int value,
                                    int64_t now_us, double *gap_ms_out);

#endif // KEYDEBOUNCE_DEBOUNCE_H
