#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#define VR_DEST  "org.voidrose.Notify"
#define VR_PATH  "/org/voidrose/Notify"
#define VR_IFACE "org.voidrose.Notify"

static void usage(void) {
    fprintf(stderr,
            "Usage: wlnotifyctl <command>\n"
            "  dnd [on|off|toggle|status]  Get or set Do Not Disturb\n"
            "  dismiss [--all|<id>]        Dismiss top, specific, or all toasts\n"
            "  restore                     Restore latest dismissed notification\n"
            "  history [--clear]           List or clear notification history\n"
            "  reload                      Reload theme configuration\n");
}

static void format_age(int64_t ts, char *buf, size_t sz) {
    time_t now = time(NULL);
    int64_t d = (int64_t)now - ts;
    if (d < 60)        snprintf(buf, sz, "now");
    else if (d < 3600) snprintf(buf, sz, "%lldm", (long long)(d / 60));
    else if (d < 86400) snprintf(buf, sz, "%lldh", (long long)(d / 3600));
    else               snprintf(buf, sz, "%lldd", (long long)(d / 86400));
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        return 1;
    }

    sd_bus *bus = NULL;
    int r = sd_bus_open_user(&bus);
    if (r < 0) {
        fprintf(stderr, "wlnotifyctl: D-Bus connection failed: %s\n", strerror(-r));
        return 1;
    }

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *rep = NULL;
    int rc = 0;

    const char *cmd = argv[1];
    if (strcmp(cmd, "dnd") == 0) {
        const char *sub = (argc >= 3) ? argv[2] : "status";
        if (strcmp(sub, "status") == 0 || strcmp(sub, "get") == 0) {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "GetDnd", &err, &rep, "");
            if (r < 0) goto bus_err;
            int on = 0;
            sd_bus_message_read(rep, "b", &on);
            puts(on ? "on" : "off");
        } else if (strcmp(sub, "on") == 0) {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "SetDnd", &err, NULL, "b", 1);
            if (r < 0) goto bus_err;
        } else if (strcmp(sub, "off") == 0) {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "SetDnd", &err, NULL, "b", 0);
            if (r < 0) goto bus_err;
        } else if (strcmp(sub, "toggle") == 0) {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "ToggleDnd", &err, &rep, "");
            if (r < 0) goto bus_err;
            int on = 0;
            sd_bus_message_read(rep, "b", &on);
            puts(on ? "on" : "off");
        } else {
            usage();
            rc = 1;
        }
    } else if (strcmp(cmd, "dismiss") == 0) {
        if (argc >= 3 && (strcmp(argv[2], "--all") == 0 || strcmp(argv[2], "-a") == 0)) {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "DismissAll", &err, NULL, "");
            if (r < 0) goto bus_err;
        } else {
            uint32_t id = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 10) : 0;
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "Dismiss", &err, NULL, "u", id);
            if (r < 0) goto bus_err;
        }
    } else if (strcmp(cmd, "restore") == 0) {
        r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "Restore", &err, &rep, "");
        if (r < 0) goto bus_err;
    } else if (strcmp(cmd, "history") == 0) {
        if (argc >= 3 && (strcmp(argv[2], "--clear") == 0 || strcmp(argv[2], "-c") == 0)) {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "ClearHistory", &err, NULL, "");
            if (r < 0) goto bus_err;
        } else {
            r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "ListHistory", &err, &rep, "");
            if (r < 0) goto bus_err;
            if (sd_bus_message_enter_container(rep, 'a', "(ussssxsy)") >= 0) {
                uint32_t id = 0;
                const char *app = NULL, *sum = NULL, *body = NULL, *ico = NULL, *usb = NULL;
                int64_t ts = 0;
                uint8_t urg = 1;
                while (sd_bus_message_read(rep, "(ussssxsy)",
                                           &id, &app, &sum, &body, &ico, &ts, &usb, &urg) > 0) {
                    char age[32];
                    format_age(ts, age, sizeof(age));
                    if (body && body[0])
                        printf("#%-3u  %-4s  %s — %s\n", id, age, sum ? sum : "", body);
                    else
                        printf("#%-3u  %-4s  %s\n", id, age, sum ? sum : "");
                }
                sd_bus_message_exit_container(rep);
            }
        }
    } else if (strcmp(cmd, "reload") == 0) {
        r = sd_bus_call_method(bus, VR_DEST, VR_PATH, VR_IFACE, "Reload", &err, NULL, "");
        if (r < 0) goto bus_err;
    } else {
        usage();
        rc = 1;
    }

    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
    sd_bus_unref(bus);
    return rc;

bus_err:
    fprintf(stderr, "wlnotifyctl: %s\n", err.message ? err.message : strerror(-r));
    sd_bus_message_unref(rep);
    sd_bus_error_free(&err);
    sd_bus_unref(bus);
    return 1;
}
