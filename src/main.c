#define _GNU_SOURCE

#include "debounce.h"

#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define VIRTUAL_PREFIX "keydebounce: "

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static int64_t monotonic_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000);
}

static void print_usage(FILE *out) {
    fprintf(out,
            "keydebounce 0.1.0 — Linux evdev/uinput hardware keyboard debouncer\n\n"
            "Usage:\n"
            "  keydebounce [options]\n\n"
            "Options:\n"
            "  -c, --config <path>       Load config file (default: /etc/keydebounce/keydebounce.conf if present)\n"
            "  -d, --device <path>       Explicit /dev/input/... keyboard device path\n"
            "  -m, --match-name <text>   Match keyboard device whose name contains <text>\n"
            "  -t, --debounce-ms <ms>    Override default debounce threshold (0..500)\n"
            "  -q, --quiet               Disable bounce suppression log lines\n"
            "  -l, --list                List detected evdev keyboards and exit\n"
            "  -h, --help                Show this help\n");
}

static bool is_keyboard_device(const struct libevdev *dev) {
    const char *name = libevdev_get_name(dev);
    if (!name || strncmp(name, VIRTUAL_PREFIX, strlen(VIRTUAL_PREFIX)) == 0)
        return false;
    return libevdev_has_event_type(dev, EV_KEY)
        && libevdev_has_event_code(dev, EV_KEY, KEY_A)
        && libevdev_has_event_code(dev, EV_KEY, KEY_ENTER);
}

static void list_keyboards(void) {
    DIR *dir = opendir("/dev/input");
    if (!dir) {
        fprintf(stderr, "keydebounce: cannot open /dev/input: %s\n", strerror(errno));
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0)
            continue;
        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        struct libevdev *dev = NULL;
        if (libevdev_new_from_fd(fd, &dev) == 0) {
            if (is_keyboard_device(dev))
                printf("%s  %s\n", path, libevdev_get_name(dev));
            libevdev_free(dev);
        }
        close(fd);
    }
    closedir(dir);
}

static int find_matching_device(const char *match_name, char *out_path, size_t out_len) {
    DIR *dir = opendir("/dev/input");
    if (!dir)
        return -1;

    int found = -1;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0)
            continue;
        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        struct libevdev *dev = NULL;
        if (libevdev_new_from_fd(fd, &dev) == 0) {
            if (is_keyboard_device(dev)) {
                const char *name = libevdev_get_name(dev);
                if (name && strcasestr(name, match_name) != NULL) {
                    if (out_len > 0)
                        snprintf(out_path, out_len, "%.*s", (int)(out_len - 1), path);
                    found = 0;
                    libevdev_free(dev);
                    close(fd);
                    break;
                }
            }
            libevdev_free(dev);
        }
        close(fd);
    }
    closedir(dir);
    return found;
}

static bool any_key_pressed(struct libevdev *dev) {
    for (unsigned int code = 0; code <= KEYDEBOUNCE_MAX_KEY; ++code) {
        if (libevdev_has_event_code(dev, EV_KEY, code) && libevdev_get_event_value(dev, EV_KEY, code) != 0)
            return true;
    }
    return false;
}

// Wait briefly for held keys (like Enter after launching from a terminal) to release
// before EVIOCGRAB so Hyprland never sees a stuck key.
static void wait_for_keys_released(int fd, struct libevdev *dev) {
    const int64_t deadline = monotonic_now_us() + 2000000LL;
    while (!g_stop && monotonic_now_us() < deadline) {
        struct input_event ev;
        while (libevdev_next_event(dev, LIBEVDEV_READ_FLAG_NORMAL, &ev) == LIBEVDEV_READ_STATUS_SUCCESS) {
            // Drain pending events to keep libevdev's key state current.
        }
        if (!any_key_pressed(dev))
            return;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        poll(&pfd, 1, 25);
    }
}

static void release_emitted_keys(struct libevdev_uinput *uidev, DebounceState *st) {
    bool released_any = false;
    for (unsigned int code = 0; code <= KEYDEBOUNCE_MAX_KEY; ++code) {
        if (st->emitted_down[code]) {
            libevdev_uinput_write_event(uidev, EV_KEY, code, 0);
            st->emitted_down[code] = false;
            released_any = true;
        }
    }
    if (released_any)
        libevdev_uinput_write_event(uidev, EV_SYN, SYN_REPORT, 0);
}

static int run_session(const char *dev_path, const DebounceConfig *cfg) {
    int fd = open(dev_path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "keydebounce: failed to open %s: %s\n", dev_path, strerror(errno));
        return -1;
    }

    struct libevdev *dev = NULL;
    int rc = libevdev_new_from_fd(fd, &dev);
    if (rc < 0) {
        fprintf(stderr, "keydebounce: libevdev init failed on %s: %s\n", dev_path, strerror(-rc));
        close(fd);
        return -1;
    }

    const char *orig_name = libevdev_get_name(dev);
    char virt_name[256];
    snprintf(virt_name, sizeof(virt_name), VIRTUAL_PREFIX "%s", orig_name ? orig_name : "keyboard");

    // Clone the physical keyboard's capabilities onto a virtual uinput device so
    // Hyprland/libinput recognizes every key, LED, and media/Fn code identically.
    struct libevdev *clone = libevdev_new();
    libevdev_set_name(clone, virt_name);
    libevdev_set_id_bustype(clone, libevdev_get_id_bustype(dev));
    libevdev_set_id_vendor(clone, libevdev_get_id_vendor(dev));
    libevdev_set_id_product(clone, libevdev_get_id_product(dev));
    libevdev_set_id_version(clone, libevdev_get_id_version(dev));

    for (unsigned int type = 0; type < EV_CNT; ++type) {
        if (!libevdev_has_event_type(dev, type))
            continue;
        if (type == EV_SYN || type == EV_LED || type == EV_REP)
            continue;
        const int max_code = libevdev_event_type_get_max(type);
        if (max_code < 0)
            continue;
        for (unsigned int code = 0; code <= (unsigned int)max_code; ++code) {
            if (libevdev_has_event_code(dev, type, code))
                libevdev_enable_event_code(clone, type, code, NULL);
        }
    }

    struct libevdev_uinput *uidev = NULL;
    rc = libevdev_uinput_create_from_device(clone, LIBEVDEV_UINPUT_OPEN_MANAGED, &uidev);
    libevdev_free(clone);
    if (rc < 0) {
        fprintf(stderr, "keydebounce: failed to create uinput device: %s\n", strerror(-rc));
        libevdev_free(dev);
        close(fd);
        return -1;
    }

    wait_for_keys_released(fd, dev);

    rc = libevdev_grab(dev, LIBEVDEV_GRAB);
    if (rc < 0) {
        fprintf(stderr, "keydebounce: EVIOCGRAB failed on %s: %s\n", dev_path, strerror(-rc));
        libevdev_uinput_destroy(uidev);
        libevdev_free(dev);
        close(fd);
        return -1;
    }

    fprintf(stderr, "keydebounce: debouncing '%s' (%s) -> '%s' (default=%dms)\n",
            orig_name ? orig_name : "unknown", dev_path, virt_name, cfg->default_ms);
    fflush(stderr);

    DebounceState state;
    debounce_state_init(&state, cfg);

    bool need_syn = false;
    while (!g_stop) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int prc = poll(&pfd, 1, 500);
        if (prc < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (prc == 0)
            continue;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
            break;

        struct input_event ev;
        for (;;) {
            rc = libevdev_next_event(dev, LIBEVDEV_READ_FLAG_NORMAL, &ev);
            if (rc == LIBEVDEV_READ_STATUS_SYNC) {
                while (rc == LIBEVDEV_READ_STATUS_SYNC)
                    rc = libevdev_next_event(dev, LIBEVDEV_READ_FLAG_SYNC, &ev);
                if (rc == -EAGAIN)
                    break;
            }
            if (rc == -EAGAIN)
                break;
            if (rc < 0) {
                if (rc == -ENODEV)
                    fprintf(stderr, "keydebounce: device disconnected, waiting to reconnect...\n");
                goto cleanup;
            }

            if (ev.type == EV_KEY) {
                double gap_ms = 0.0;
                const int64_t now_us = monotonic_now_us();
                DebounceAction action = debounce_process_key(&state, ev.code, ev.value, now_us, &gap_ms);
                if (action == DEBOUNCE_FORWARD) {
                    libevdev_uinput_write_event(uidev, ev.type, ev.code, ev.value);
                    need_syn = true;
                } else if (action == DEBOUNCE_DROP_BOUNCE && cfg->log_bounces) {
                    const char *kname = libevdev_event_code_get_name(EV_KEY, ev.code);
                    fprintf(stderr, "keydebounce: dropped bounce %s (gap=%.1fms < %dms, total=%llu)\n",
                            kname ? kname : "KEY_?", gap_ms,
                            debounce_effective_ms(cfg, ev.code),
                            (unsigned long long)state.dropped_bounces);
                    fflush(stderr);
                }
            } else if (ev.type == EV_SYN) {
                if (need_syn) {
                    libevdev_uinput_write_event(uidev, EV_SYN, SYN_REPORT, 0);
                    need_syn = false;
                }
            } else if (ev.type != EV_MSC) {
                libevdev_uinput_write_event(uidev, ev.type, ev.code, ev.value);
                need_syn = true;
            }
        }
    }

cleanup:
    release_emitted_keys(uidev, &state);
    libevdev_grab(dev, LIBEVDEV_UNGRAB);
    libevdev_uinput_destroy(uidev);
    libevdev_free(dev);
    close(fd);
    return g_stop ? 0 : 1;
}

int main(int argc, char *argv[]) {
    DebounceConfig cfg;
    debounce_config_init(&cfg);

    const char *config_path = NULL;
    const char *cli_device = NULL;
    const char *cli_match = NULL;
    int cli_debounce_ms = -1;
    bool cli_quiet = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--list") == 0) {
            list_keyboards();
            return 0;
        } else if ((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--config") == 0) && i + 1 < argc) {
            config_path = argv[++i];
        } else if ((strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--device") == 0) && i + 1 < argc) {
            cli_device = argv[++i];
        } else if ((strcmp(argv[i], "-m") == 0 || strcmp(argv[i], "--match-name") == 0) && i + 1 < argc) {
            cli_match = argv[++i];
        } else if ((strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--debounce-ms") == 0) && i + 1 < argc) {
            cli_debounce_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            cli_quiet = true;
        } else {
            fprintf(stderr, "keydebounce: unknown argument '%s'\n", argv[i]);
            print_usage(stderr);
            return 1;
        }
    }

    const char *default_cfg = "/etc/keydebounce/keydebounce.conf";
    const char *path_to_load = config_path ? config_path : (access(default_cfg, R_OK) == 0 ? default_cfg : NULL);
    if (path_to_load) {
        char errbuf[256];
        if (debounce_config_load(&cfg, path_to_load, errbuf, sizeof(errbuf)) != 0) {
            fprintf(stderr, "keydebounce: config error: %s\n", errbuf);
            return 1;
        }
    }

    if (cli_device)
        snprintf(cfg.device_path, sizeof(cfg.device_path), "%s", cli_device);
    if (cli_match)
        snprintf(cfg.match_name, sizeof(cfg.match_name), "%s", cli_match);
    if (cli_debounce_ms >= 0)
        cfg.default_ms = cli_debounce_ms;
    if (cli_quiet)
        cfg.log_bounces = false;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    while (!g_stop) {
        char resolved_path[KEYDEBOUNCE_MATCH_MAX];
        if (cfg.device_path[0] != '\0') {
            snprintf(resolved_path, sizeof(resolved_path), "%s", cfg.device_path);
        } else if (find_matching_device(cfg.match_name, resolved_path, sizeof(resolved_path)) != 0) {
            fprintf(stderr, "keydebounce: waiting for keyboard matching '%s'...\n", cfg.match_name);
            fflush(stderr);
            sleep(2);
            continue;
        }

        int rc = run_session(resolved_path, &cfg);
        if (rc == 0 || g_stop)
            break;
        sleep(1);
    }

    return 0;
}
