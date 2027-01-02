// SPDX-License-Identifier: BSD-2-Clause-Patent
// The user's choice of scan type, kept in the preferences of ErhaiPen.app, and on one screen how far the pen got.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <libproc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "PenSession.h"

#define APP CFSTR("org.erhai.pen")

static int number(CFTypeRef value, int missing) {
    int v = missing;
    if (value && CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberIntType, &v);
    if (value && CFGetTypeID(value) == CFBooleanGetTypeID()) v = CFBooleanGetValue(value);
    return v;
}

static int property(io_service_t service, CFStringRef key) {
    CFTypeRef value = IORegistryEntryCreateCFProperty(service, key, NULL, 0);
    const int v = number(value, -1);
    if (value) CFRelease(value);
    return v;
}

static int preference(CFStringRef key, int missing) {
    CFTypeRef value = CFPreferencesCopyAppValue(key, APP);
    const int v = number(value, missing);
    if (value) CFRelease(value);
    return v;
}

static bool docked(void) {
    io_service_t charger = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiPenCharger"));
    CFDictionaryRef state = IORegistryEntryCreateCFProperty(charger, CFSTR("PenCharger"), NULL, 0);
    const bool attached = state && number(CFDictionaryGetValue(state, CFSTR("Attached")), 0) == 1;
    if (state) CFRelease(state);
    IOObjectRelease(charger);
    return attached;
}

static const char *text(CFDictionaryRef state, CFStringRef key, char *out, size_t size) {
    CFStringRef value = CFDictionaryGetValue(state, key);
    if (!value || !CFStringGetCString(value, out, (CFIndex)size, kCFStringEncodingUTF8) || !out[0]) return "none";
    return out;
}

static void status(io_service_t touch) {
    static const char *const radio[] = {"not used yet", "resetting", "unsupported", "unauthorized", "off", "on"};
    CFDictionaryRef state = CFPreferencesCopyAppValue(CFSTR("State"), APP);
    char a[512], b[512], name[2 * MAXCOMLEN + 1] = "";
    if (state) {
        const unsigned power = (unsigned)number(CFDictionaryGetValue(state, CFSTR("Radio")), 0);
        proc_name(number(CFDictionaryGetValue(state, CFSTR("Process")), 0), name, sizeof(name));
        printf("app        %s\n", strcmp(name, "ErhaiPen") ? "not running, the next four lines are its last" : "running");
        printf("bluetooth  %s\n", power < 6 ? radio[power] : "unknown");
        printf("pen        %s: %s\n", text(state, CFSTR("Name"), a, sizeof(a)), text(state, CFSTR("Stage"), b, sizeof(b)));
        printf("firmware   %s, scan type %d\n", text(state, CFSTR("Firmware"), a, sizeof(a)), preference(CFSTR("PenType"), 0));
        printf("commands   %d acknowledged; last error: %s\n", number(CFDictionaryGetValue(state, CFSTR("Acknowledged")), 0),
               text(state, CFSTR("Error"), a, sizeof(a)));
        CFRelease(state);
    } else {
        puts("app        has not run for this user");
    }
    printf("tablet     pen %s\n", docked() ? "attached, scan off" : "not attached");
    const int choice = preference(CFSTR("ScanType"), -1);
    printf("scan       type %d, chosen by %s; %s%s\n", property(touch, CFSTR("ErhaiPenType")), choice < 0 ? "the pen" : "erhai-pen",
           property(touch, CFSTR("ErhaiPenScanError")) == 1 ? "the last change failed" : "no error",
           property(touch, CFSTR("TouchDisplayAsleep")) == 1 ? ", screen off" : "");
    printf("haptic     pref=%s type=%d level=%d; kernel=%d\n",
           preference(CFSTR("HapticEnabled"), 0) ? "on" : "off",
           preference(CFSTR("HapticType"), 0),
           preference(CFSTR("HapticLevel"), 5),
           property(touch, CFSTR("ErhaiPenHaptic")));
    printf("pulse      wave=%d strength=%d duration=%d\n",
           preference(CFSTR("PulseWave"), 2),
           preference(CFSTR("PulseStrength"), 255),
           preference(CFSTR("PulseDuration"), 2));
    printf("tuning     gamemode=%d sens=%d smooth=%d jitter=%d\n",
           property(touch, CFSTR("ErhaiTouchGameMode")),
           property(touch, CFSTR("ErhaiTouchSensLevel")),
           property(touch, CFSTR("ErhaiTouchSmoothLevel")),
           property(touch, CFSTR("ErhaiPenJitter")));
    printf("feel       pmin=%d pmax=%d gamma=%d tiltmax=%d tiltsmooth=%d tiltinv=%d palmhold=%d\n",
           property(touch, CFSTR("ErhaiPenPressureMin")),
           property(touch, CFSTR("ErhaiPenPressureMax")),
           property(touch, CFSTR("ErhaiPenPressureGamma")),
           property(touch, CFSTR("ErhaiPenTiltMaxDeg")),
           property(touch, CFSTR("ErhaiPenTiltSmooth")),
           property(touch, CFSTR("ErhaiPenTiltInvert")),
           property(touch, CFSTR("ErhaiPenPalmHoldMs")));
    char line[768] = "";
    size_t size = sizeof(line);
    sysctlbyname("machdep.erhai_touch_native", line, &size, NULL, 0);
    const char *frames = strstr(line, "penframes=");
    printf("frames     %s\n", frames ? frames : "not reported");
}

static int choose(io_service_t touch, int choice) {
    CFNumberRef value = choice < 0 ? NULL : CFNumberCreate(NULL, kCFNumberIntType, &choice);
    CFPreferencesSetAppValue(CFSTR("ScanType"), value, APP);
    if (value) CFRelease(value);
    CFPreferencesAppSynchronize(APP);
    const bool attached = docked();
    const int type = penScanType(attached, choice, preference(CFSTR("PenType"), 0));
    value = CFNumberCreate(NULL, kCFNumberIntType, &type);
    const kern_return_t rc = IORegistryEntrySetCFProperty(touch, CFSTR("ErhaiPenType"), value);
    CFRelease(value);
    if (rc != KERN_SUCCESS) {
        fprintf(stderr, "Pen request failed: 0x%x\n", rc);
        return 1;
    }
    if (attached) puts("The pen is attached; this applies once it is lifted.");
    else if (choice < 0 && !type) puts("No pen has told its type yet; this applies once one connects.");
    return 0;
}

static int set_bool_prop(io_service_t touch, CFStringRef key, bool enabled) {
    const kern_return_t rc = IORegistryEntrySetCFProperty(touch, key, enabled ? kCFBooleanTrue : kCFBooleanFalse);
    if (rc == kIOReturnUnsupported) {
        fprintf(stderr, "Property unsupported by running kernel (upgrade/flash patched ErhaiTouch)\n");
        return 1;
    }
    if (rc != KERN_SUCCESS) {
        fprintf(stderr, "Request failed: 0x%x\n", rc);
        return 1;
    }
    return 0;
}

static int set_num_prop(io_service_t touch, CFStringRef key, int val) {
    CFNumberRef num = CFNumberCreate(NULL, kCFNumberIntType, &val);
    const kern_return_t rc = IORegistryEntrySetCFProperty(touch, key, num);
    CFRelease(num);
    if (rc == kIOReturnUnsupported) {
        fprintf(stderr, "Property unsupported by running kernel (upgrade/flash patched ErhaiTouch)\n");
        return 1;
    }
    if (rc != KERN_SUCCESS) {
        fprintf(stderr, "Request failed: 0x%x\n", rc);
        return 1;
    }
    return 0;
}

static bool parse_int(const char *s, int lo, int hi, int *out) {
    if (!s || !*s) return false;
    char *end = NULL;
    const long v = strtol(s, &end, 10);
    if (!end || *end != '\0' || v < lo || v > hi) return false;
    *out = (int)v;
    return true;
}

static int set_haptic(io_service_t touch, bool enabled, int type, int level) {
    CFPreferencesSetAppValue(CFSTR("HapticEnabled"), enabled ? kCFBooleanTrue : kCFBooleanFalse, APP);
    CFNumberRef t = CFNumberCreate(NULL, kCFNumberIntType, &type);
    CFNumberRef lv = CFNumberCreate(NULL, kCFNumberIntType, &level);
    CFPreferencesSetAppValue(CFSTR("HapticType"), t, APP);
    CFPreferencesSetAppValue(CFSTR("HapticLevel"), lv, APP);
    CFRelease(t);
    CFRelease(lv);
    CFPreferencesAppSynchronize(APP);
    CFNotificationCenterPostNotification(CFNotificationCenterGetDistributedCenter(),
                                         CFSTR("org.erhai.pen.hapticChanged"), NULL, NULL, true);
    const int rc = set_bool_prop(touch, CFSTR("ErhaiPenHaptic"), enabled);
    if (rc != 0) puts("Preference saved and sent to ErhaiPen; kernel haptic gate requires patched ErhaiTouch.");
    return rc;
}

static void usage(void) {
    fprintf(stderr,
            "Usage:\n"
            "  erhai-pen status|on [1-6]|off\n"
            "  erhai-pen haptic on [type 0-3] [level 1-5]\n"
            "  erhai-pen haptic off\n"
            "  erhai-pen pulse <wave 1-4> <strength 0-255> <duration 1-255>\n"
            "  erhai-pen vibe [wave 1-4] [strength 0-255] [duration 0-255 (0=continuous)]\n"
            "  erhai-pen vibestop\n"
            "  erhai-pen pressure <min 0-4096> <max 4096-16384> <gamma 35-300>\n"
            "  erhai-pen tilt <maxdeg 30-90> <smooth 0-8> [invert 0-3]\n"
            "  erhai-pen palmhold <0-600>\n"
            "  erhai-pen gamemode on|off\n"
            "  erhai-pen sens <0-255>\n"
            "  erhai-pen smooth <0-255>\n"
            "  erhai-pen jitter <0-255>\n");
}

int main(int argc, char **argv) {
    const char *verb = argc > 1 ? argv[1] : "";
    int choice = -1;
    bool is_scan = false;
    if (argc == 2 && (!strcmp(verb, "status") || !strcmp(verb, "vibe") || !strcmp(verb, "vibestop"))) {
    } else if (!strcmp(verb, "vibe") && argc == 5) {
    } else if (!strcmp(verb, "pulse") && argc == 5) {
    } else if (argc == 2 && (!strcmp(verb, "on") || !strcmp(verb, "off"))) {
        is_scan = true;
        if (!strcmp(verb, "off")) choice = 0;
    } else if (argc == 3 && !strcmp(verb, "on") && argv[2][0] >= '1' && argv[2][0] <= '6' && !argv[2][1]) {
        is_scan = true;
        choice = argv[2][0] - '0';
    } else if (!strcmp(verb, "haptic") && argc >= 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
    } else if (!strcmp(verb, "pressure") && argc == 5) {
    } else if (!strcmp(verb, "tilt") && (argc == 4 || argc == 5)) {
    } else if (!strcmp(verb, "palmhold") && argc == 3) {
    } else if (!strcmp(verb, "gamemode") && argc == 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
    } else if ((!strcmp(verb, "sens") || !strcmp(verb, "smooth") || !strcmp(verb, "jitter")) && argc == 3) {
    } else {
        usage();
        return 2;
    }
    if (!strcmp(verb, "vibestop")) {
        CFNotificationCenterPostNotification(CFNotificationCenterGetDistributedCenter(),
                                             CFSTR("org.erhai.pen.stopFunctionVibe"), NULL, NULL, true);
        return 0;
    }
    if (!strcmp(verb, "vibe")) {
        CFStringRef obj = NULL;
        if (argc == 5) {
            int w = 2, s = 255, d = 2;
            if (!parse_int(argv[2], 1, 4, &w) || !parse_int(argv[3], 0, 255, &s) || !parse_int(argv[4], 0, 255, &d)) {
                usage();
                return 2;
            }
            char buf[32];
            snprintf(buf, sizeof(buf), "%d,%d,%d", w, s, d);
            obj = CFStringCreateWithCString(NULL, buf, kCFStringEncodingUTF8);
        }
        CFNotificationCenterPostNotification(CFNotificationCenterGetDistributedCenter(),
                                             CFSTR("org.erhai.pen.triggerFunctionVibe"), obj, NULL, true);
        if (obj) CFRelease(obj);
        return 0;
    }
    if (!strcmp(verb, "pulse")) {
        int w = 2, s = 255, d = 2;
        if (!parse_int(argv[2], 1, 4, &w) || !parse_int(argv[3], 0, 255, &s) || !parse_int(argv[4], 1, 255, &d)) {
            usage();
            return 2;
        }
        CFNumberRef cw = CFNumberCreate(NULL, kCFNumberIntType, &w);
        CFNumberRef cs = CFNumberCreate(NULL, kCFNumberIntType, &s);
        CFNumberRef cd = CFNumberCreate(NULL, kCFNumberIntType, &d);
        CFPreferencesSetAppValue(CFSTR("PulseWave"), cw, APP);
        CFPreferencesSetAppValue(CFSTR("PulseStrength"), cs, APP);
        CFPreferencesSetAppValue(CFSTR("PulseDuration"), cd, APP);
        CFRelease(cw); CFRelease(cs); CFRelease(cd);
        CFPreferencesAppSynchronize(APP);
        CFNotificationCenterPostNotification(CFNotificationCenterGetDistributedCenter(),
                                             CFSTR("org.erhai.pen.triggerFunctionVibe"), NULL, NULL, true);
        return 0;
    }
    io_service_t touch = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiTouchHID"));
    if (!touch) {
        fprintf(stderr, "Touch controller unavailable\n");
        return 1;
    }
    int result = 0;
    if (!strcmp(verb, "status")) {
        status(touch);
    } else if (is_scan) {
        result = choose(touch, choice);
    } else if (!strcmp(verb, "haptic")) {
        const bool enabled = !strcmp(argv[2], "on");
        int type = preference(CFSTR("HapticType"), 0);
        int level = preference(CFSTR("HapticLevel"), 5);
        if (enabled && argc >= 4 && !parse_int(argv[3], 0, 3, &type)) { usage(); result = 2; }
        else if (enabled && argc >= 5 && !parse_int(argv[4], 1, 5, &level)) { usage(); result = 2; }
        else if (argc > (enabled ? 5 : 3)) { usage(); result = 2; }
        else result = set_haptic(touch, enabled, type, level);
    } else if (!strcmp(verb, "pressure")) {
        int pmin = 0, pmax = 16384, gamma = 100;
        if (!parse_int(argv[2], 0, 4096, &pmin) ||
            !parse_int(argv[3], 4096, 16384, &pmax) ||
            !parse_int(argv[4], 35, 300, &gamma) ||
            pmax <= pmin) {
            usage();
            result = 2;
        } else {
            result = set_num_prop(touch, CFSTR("ErhaiPenPressureMin"), pmin);
            if (!result) result = set_num_prop(touch, CFSTR("ErhaiPenPressureMax"), pmax);
            if (!result) result = set_num_prop(touch, CFSTR("ErhaiPenPressureGamma"), gamma);
        }
    } else if (!strcmp(verb, "tilt")) {
        int maxdeg = 60, smooth = 3, inv = 0;
        if (!parse_int(argv[2], 30, 90, &maxdeg) ||
            !parse_int(argv[3], 0, 8, &smooth) ||
            (argc == 5 && !parse_int(argv[4], 0, 3, &inv))) {
            usage();
            result = 2;
        } else {
            result = set_num_prop(touch, CFSTR("ErhaiPenTiltMaxDeg"), maxdeg);
            if (!result) result = set_num_prop(touch, CFSTR("ErhaiPenTiltSmooth"), smooth);
            if (!result && argc == 5) result = set_num_prop(touch, CFSTR("ErhaiPenTiltInvert"), inv);
        }
    } else if (!strcmp(verb, "palmhold")) {
        int hold = 180;
        if (!parse_int(argv[2], 0, 600, &hold)) { usage(); result = 2; }
        else result = set_num_prop(touch, CFSTR("ErhaiPenPalmHoldMs"), hold);
    } else if (!strcmp(verb, "gamemode")) {
        result = set_bool_prop(touch, CFSTR("ErhaiTouchGameMode"), !strcmp(argv[2], "on"));
    } else {
        int val = 0;
        if (!parse_int(argv[2], 0, 255, &val)) { usage(); result = 2; }
        else if (!strcmp(verb, "sens")) result = set_num_prop(touch, CFSTR("ErhaiTouchSensLevel"), val);
        else if (!strcmp(verb, "smooth")) result = set_num_prop(touch, CFSTR("ErhaiTouchSmoothLevel"), val);
        else result = set_num_prop(touch, CFSTR("ErhaiPenJitter"), val);
    }
    IOObjectRelease(touch);
    return result;
}
