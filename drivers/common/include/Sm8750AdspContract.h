/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The piano audio DSP (ADSP) client contract: what Sm8750Power offers the other native kexts that talk to the running DSP (Sm8750Audio's
 * adsp_apps, Sm8750Sensors' fastrpcglink-apps-dsp and its sensor QMI client, Sm8750UsbHost's USB-C port events), and the rules they keep. Include it as
 * <Sm8750AdspContract.h> (tooling/k27/build-native-kext.py puts package/include on every kext's include path); name
 * "org.erhai.driver.Sm8750Power" among the libraries of the client's descriptor and list the client after Sm8750Power in
 * configs/k27-native-kexts.txt, so the KC links these functions by name to Sm8750Power's single copy. docs/drivers/charging.md §9.
 *
 * The rules (the DSP also runs the charger firmware, and natively nothing restarts it: a DSP crash ends charging until the reboot):
 *   1. Only Sm8750Power starts the DSP (sm8750-power>=2). A client never starts, stops or restarts it, never votes its rails and never
 *      touches RPMh, AOSS or the PAS calls; nothing here offers that.
 *   2. Callbacks run on Sm8750Power's DSP thread with no lock held. They must not block, sleep or wait for another thread (the charger
 *      waits with them; Sm8750Power logs a callback that takes more than 20 ms); copy what is needed and wake the client's own thread.
 *      The data pointers are valid during the callback only.
 *   3. Sends are queued and go out from the DSP thread; a caller never waits. A full queue is refused (-1), never waited out. Each
 *      channel has its own buffers; the QRTR ports share the router's channel, of which Sm8750Power keeps a share for its own traffic.
 *   4. Stop for the rest of the boot on any sign of trouble in sm8750_adsp_health() (a fatal report, a crash reason, a new link or
 *      charger generation): docs/drivers/sensors.md §7 is the model (SensorsGuard.c).
 * Thread context only (not from an interrupt or with a spinlock held); every function returns at once. */
#ifndef SM8750_ADSP_CONTRACT_H
#define SM8750_ADSP_CONTRACT_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ---- GLINK channels (UniXNU-sheng's ShengAdsp client interface, renamed) ----
 * A client registers a channel by name at any time (before or after the DSP is up) and gets its state and messages through callbacks.
 * Six channels in all: Sm8750Power's IPCRTR and PMIC_RTR_ADSP_APPS, then four for clients (audio's adsp_apps, the sensors'
 * fastrpcglink-apps-dsp, two spare). A name already registered is refused. */
#define SM8750_ADSP_MAX_MESSAGE 1056u   /* one message, either way: 1024 bytes of QRTR data and its 32-byte header */
#define SM8750_ADSP_CHANNELS 6u

typedef struct Sm8750AdspChannel Sm8750AdspChannel;
typedef struct {
    void (*state)(void *context, int up);
    void (*receive)(void *context, const uint8_t *data, uint32_t length);
} Sm8750AdspClient;

/* Registers the channel; intent_size/intent_count are the receive buffers offered to the DSP (at most 24). initiator: we open it
 * (otherwise we answer the DSP's open). Returns null when the name is taken, the slots are full or memory is short. */
Sm8750AdspChannel *sm8750_adsp_channel(const char *name, uint32_t intent_size, uint32_t intent_count, int initiator,
                                     const Sm8750AdspClient *client, void *context);
/* Queues one message (at most SM8750_ADSP_MAX_MESSAGE bytes): 0 queued, -1 queue full or too big, -2 bad arguments. */
int sm8750_adsp_send(Sm8750AdspChannel *channel, const void *data, uint32_t length);

/* ---- QRTR client ports on Sm8750Power's IPC router (the IPCRTR channel) ----
 * A port follows one remote service: server() reports it appearing (up 1) and going (up 0) as the DSP's name service announces it
 * (instance as announced: version | instance << 8, or SM8750_QRTR_ANY), and receive() gets every data packet sent to the port, from any
 * node and port. Up to SM8750_QRTR_MAX_PORTS ports; local port numbers from SM8750_QRTR_FIRST_PORT. A port may be opened before the DSP
 * runs (or with Sm8750Power below level 2, when no server ever appears). */
#define SM8750_QRTR_ANY 0xffffffffu
#define SM8750_QRTR_MAX_PORTS 8u
#define SM8750_QRTR_FIRST_PORT 16u
#define SM8750_QRTR_MAX_DATA 1024u      /* one data packet's payload (sends; the router receives up to 2016) */

typedef struct {
    void (*server)(void *context, int up, uint32_t node, uint32_t port, uint32_t instance);
    void (*receive)(void *context, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length);
} Sm8750QrtrClient;
typedef struct {
    int up;                            /* the followed service is announced now */
    uint32_t node, port, instance;     /* where (valid while up) */
    uint32_t generation;               /* moves on every change (appeared, gone, moved) */
} Sm8750QrtrServer;

/* Opens a port: its number (>= SM8750_QRTR_FIRST_PORT), or -1 all taken, -2 bad arguments. When the service is announced already, the
 * first server() call comes from the DSP thread soon after. */
int sm8750_qrtr_open(uint32_t service, uint32_t instance, const Sm8750QrtrClient *client, void *context);
/* The followed service as last seen: 0 and *out filled, -1 not an open port. */
int sm8750_qrtr_server(int port, Sm8750QrtrServer *out);
/* Queues one data packet from port to node:to_port: 0 queued, -1 queue full (or the router's share for Sm8750Power reached), -2 bad
 * arguments or too long, -3 no router link yet (the DSP is not up). */
int sm8750_qrtr_send(int port, uint32_t node, uint32_t to_port, const void *data, uint32_t length);
/* Closes the port (the DSP is told: DEL_CLIENT). No callback for it runs once this returns (called from the port's own callback, the
 * callback in progress is the last). */
void sm8750_qrtr_close(int port);

/* ---- health (read only) ---- */
#define SM8750_ADSP_HEALTH_VERSION 1u
typedef struct {
    uint32_t version;                  /* SM8750_ADSP_HEALTH_VERSION */
    int32_t stage;                     /* Sm8750Power's bring-up stage (18 DSP ready, 20 a channel up); negative: the stage that failed */
    uint32_t dsp_up;                   /* ready on SMP2P, no fatal bit, GLINK up and the router's channel up */
    uint32_t fatal;                    /* the SMP2P fatal bit now (slave-kernel bit 0) */
    uint32_t fatal_reports;            /* fatal reports since the start (it never goes back down) */
    uint32_t link_generation;          /* moves each time a channel that was up goes down, or the GLINK transport breaks */
    uint32_t charger_pd;               /* msm/adsp/charger_pd's servreg state: 0x1fffffff up, 0 unknown */
    uint32_t charger_generation;       /* charger_pd's transitions to up */
    uint32_t quiet;                    /* 0: no owner asks the clients to hold their traffic */
    char crash[80];                    /* the SMEM crash reason (item 423) read at the last fatal report; empty when none */
} Sm8750AdspHealth;
void sm8750_adsp_health(Sm8750AdspHealth *out);

/* The charger domain's state (as in the health): 0 unknown, 0x1fffffff up, ...; *ups (optional) its transitions to up. */
uint32_t sm8750_qrtr_charger_pd(uint32_t *ups);

/* ---- the USB-C port's notifications ----
 * The DSP's port notifications (PMIC GLINK owner 0x800c, opcode 0x16: orientation, mux, alternate mode, DisplayPort's pin assignment and
 * HPD), as they arrive. The port has one owner. event() runs on the DSP's thread, rule 2 above; the data are valid during the call.
 * true: the owner has the switches to set first and calls sm8750_port_done() after it; the firmware's port state machine stands until
 * then. false, or no owner yet: the notification is acknowledged at once. Registered for the rest of the boot. */
void sm8750_port_events(bool (*event)(void *context, const uint8_t *data, uint32_t length), void *context);
void sm8750_port_done(void);

/* ---- the battery gauge's authentication ----
 * Copies at most capacity bytes of SMEM item 418 (SMEM_RESERVED_BOOT_INFO_FOR_APPS), oplus_gauge_auth_info_type, where XBL leaves the
 * challenge and HMAC the pack's gauge answers it with: the item's size, or -1 when XBL left no such item. Call it after a frame from the
 * DSP: Sm8750Power maps SMEM before it starts the DSP. Read only. */
int32_t sm8750_smem_gauge_auth_info(void *out, uint32_t capacity);

#ifdef __cplusplus
}
#endif
#endif
