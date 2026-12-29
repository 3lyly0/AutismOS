/*
 * xHCI (USB 3) host controller driver — minimal polling-based implementation
 * targeting USB HID Boot Protocol keyboards and pointing devices.
 *
 * Design notes:
 *  - QEMU's qemu-xhci device is the primary target, but discovery is by PCI
 *    class code (0x0C0330) so any standard xHCI controller is detected.
 *  - No interrupts are used: usb_poll() drains the event ring and drives a
 *    per-port state machine (detect -> reset -> enable slot -> address ->
 *    configure -> HID boot protocol -> interrupt IN polling).
 *  - All ring/context structures are static (identity-mapped kernel memory).
 *  - Keyboard reports are translated to set-1 PS/2 scancodes and injected
 *    through the shared keyboard pipeline; mouse boot reports go through the
 *    shared mouse pipeline, so USB input works everywhere PS/2 input did.
 *  - Endpoint context field layout verified against QEMU's hcd-xhci.c:
 *      EP type is dword1 bits [5:3] (4 = control, 7 = interrupt IN),
 *      max packet size dword1 [31:16], TR Deq Ptr dword2/3, avg TRB dword4.
 *    Slot context: speed dword0 [23:20], root hub port dword1 [23:16],
 *    context entries dword3 [31:27].
 */

#include <stdint.h>
#include "xhci.h"
#include "types.h"
#include "io_ports.h"
#include "pci.h"
#include "memory.h"
#include "keyboard.h"
#include "mouse.h"
#include "video.h"
#include "graphics.h"

static void kick_later(uint32 slot, uint32 epid);
static void kick_flush(void);

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096
#endif

/* forward declarations (BIOS handoff runs before the helper definitions) */
static inline uint32 rd32(volatile uint8* base, uint32 off);
static inline void wr32(volatile uint8* base, uint32 off, uint32 v);
static void xhci_debug(const char* s);
static void xhci_debug_hex(uint32 v);

/* ------------------------------------------------------------------ MMIO */
static volatile uint8* g_xhci_mmio = 0;      /* mapped BAR0            */
static volatile uint8* g_xhci_ops = 0;       /* BAR0 + CAPLENGTH       */
static volatile uint8* g_xhci_rts = 0;       /* BAR0 + RTSOFF          */
static volatile uint8* g_xhci_db = 0;        /* BAR0 + DBOFF           */
static uint32 g_xhci_max_slots = 0;
static uint32 g_xhci_max_ports = 0;
static uint8  g_xhci_present = 0;
static uint8  g_xhci_bus, g_xhci_dev, g_xhci_func;
static uint32 g_ctrl_bars[8];        /* all xHCI controllers found on PCI  */
static uint8 g_ctrl_bus[8];
static uint8 g_ctrl_dev[8];
static uint8 g_ctrl_func[8];
static uint32 g_ctrl_count = 0;
static uint32 g_ctrl_active = 0;     /* 1-based index of the active one    */
static uint32 g_wait_polls = 0;      /* bring-up wait poll counter         */

/* BIOS -> OS handoff: walk xECP, find USBLEGSUP (CapID 1), set the OS
 * Owned Semaphore, wait for the BIOS Owned bit to clear, and disable the
 * legacy SMI emulation (USBLEGCTLSTS). Required on real boards (AM4 etc.)
 * where the BIOS owns the controller until the OS claims it. */
static void xhci_bios_handoff(volatile uint8* mmio) {
    uint32 hcc = rd32(mmio, 0x10);
    uint32 ecp = (hcc >> 16) & 0xFFFF;
    if (ecp == 0) { xhci_debug("USB: no xECP\n"); return; }
    volatile uint8* cap = mmio + ecp * 4;
    uint32 guard = 64;
    while (guard--) {
        uint32 capval = rd32(cap, 0);
        uint32 id = capval & 0xFF;
        uint32 next = (capval >> 8) & 0xFF;
        if (id == 1) {                                   /* USBLEGSUP */
            volatile uint32* legsup = (volatile uint32*)cap;
            volatile uint32* ctlsts = (volatile uint32*)(cap + 4);
            uint32 v = *legsup;
            xhci_debug("USB: USBLEGSUP=0x");
            xhci_debug_hex(v);
            xhci_debug("\n");
            if (!(v & (1u << 16))) {                     /* BIOS not owned */
                *legsup = v | (1u << 24);                /* claim: OS owned */
                *ctlsts = 0;                             /* disable legacy SMI emulation */
                xhci_debug("USB: OS owned set\n");
                return;
            }
            *legsup = v | (1u << 24);                    /* request ownership */
            /* wait for the BIOS to release it (timeout ~2^28 loop-limited) */
            uint32 t = 2000000;
            while (t--) {
                v = *legsup;
                if (!(v & (1u << 16))) {
                    xhci_debug("USB: BIOS released controller\n");
                    *ctlsts = 0;                         /* disable legacy SMI emulation */
                    return;
                }
            }
            xhci_debug("USB: BIOS handoff timeout, forcing\n");
            /* force: clear BIOS owned despite the timeout (some SMM
             * implementations never acknowledge; ports still usually work) */
            v = *legsup;
            *legsup = (v & ~(1u << 16)) | (1u << 24);
            *ctlsts = 0;
            return;
        }
        if (next == 0) break;
        cap = mmio + next * 4;
    }
    xhci_debug("USB: USBLEGSUP not found\n");
}

static inline uint32 rd32(volatile uint8* base, uint32 off) {
    return *(volatile uint32*)(base + off);
}
static inline void wr32(volatile uint8* base, uint32 off, uint32 v) {
    *(volatile uint32*)(base + off) = v;
}
static inline uint32 rd_ops(uint32 off) { return rd32(g_xhci_ops, off); }
static inline void wr_ops(uint32 off, uint32 v) { wr32(g_xhci_ops, off, v); }
static inline uint32 rd_rts(uint32 off) { return rd32(g_xhci_rts, off); }
static inline void wr_rts(uint32 off, uint32 v) { wr32(g_xhci_rts, off, v); }

/* ------------------------------------------------- xHCI register offsets */
#define XHCI_HCSPARAMS1     0x04
#define XHCI_HCCPARAMS1     0x10
#define XHCI_DBOFF          0x14
#define XHCI_RTSOFF         0x18
#define XHCI_USBCMD         0x00
#define XHCI_USBSTS         0x04
#define XHCI_CRCR           0x18
#define XHCI_DCBAAP         0x30
#define XHCI_CONFIG         0x38
#define XHCI_PORTSC_BASE    0x400
#define XHCI_PORTSC(n)      (XHCI_PORTSC_BASE + ((n) - 1) * 16)

#define XHCI_USBCMD_RS      (1u << 0)
#define XHCI_USBCMD_HCRST   (1u << 1)
#define XHCI_USBSTS_HCH     (1u << 0)
#define XHCI_USBSTS_CNR     (1u << 11)
#define XHCI_PORTSC_CCS     (1u << 0)
#define XHCI_PORTSC_PED     (1u << 1)
#define XHCI_PORTSC_PR      (1u << 4)
#define XHCI_PORTSC_SPEED_S 10
#define XHCI_PORTSC_SPEED_M 0x0F
#define XHCI_PORTSC_CSC     (1u << 17)
#define XHCI_PORTSC_PEC     (1u << 18)
#define XHCI_PORTSC_WRC     (1u << 19)
#define XHCI_PORTSC_PRC     (1u << 20)
#define XHCI_PORTSC_PP      (1u << 9)   /* must stay set on any PORTSC write */

#define XHCI_RTS_ERSTSZ(i)   (0x28 + (i) * 32)
#define XHCI_RTS_ERSTBA(i)   (0x30 + (i) * 32)
#define XHCI_RTS_ERDP(i)     (0x38 + (i) * 32)
/* doorbell base resolved from DBOFF at runtime: g_xhci_db */

/* ------------------------------------------------------------------ TRBs */
#define TRB_SIZE            16

#define TRB_TYPE_NORMAL     1
#define TRB_TYPE_SETUP      2
#define TRB_TYPE_DATA       3
#define TRB_TYPE_STATUS     4
#define TRB_TYPE_LINK       6
#define TRB_TYPE_ENABLE_SLOT  9
#define TRB_TYPE_DISABLE_SLOT 10
#define TRB_TYPE_ADDRESS_DEV  11
#define TRB_TYPE_CONFIG_EP    12

#define TRB_TYPE_SHIFT      10
#define TRB_TYPE_MASK       0x3F
#define TRB_IOC             (1u << 5)
#define TRB_IDT             (1u << 6)
#define TRB_CYCLE           (1u << 0)
#define TRB_DIR_IN          (1u << 16)

#define EVT_TYPE_TRANSFER   32
#define EVT_TYPE_CMD        33
#define EVT_TYPE_PORT       34

typedef struct trb {
    uint32 p1;
    uint32 p2;
    uint32 status;
    uint32 control;
} trb_t;

/* --------------------------------------------------- static xHCI memory */
#define MAX_SLOTS           16
#define CMD_RING_SIZE       32
#define EVT_RING_SIZE       64
#define XFER_RING_SIZE      32

typedef struct xfer_ring {
    trb_t   trbs[XFER_RING_SIZE];
    uint32  enqueue;        /* TRB index */
    uint8   pcs;            /* producer cycle state */
} xfer_ring_t;

typedef struct usb_dev {
    uint8   slot;
    uint8   port;
    uint8   speed;
    uint8   state;
    uint8   is_keyboard;
    uint8   is_mouse;
    uint8   proto;
    uint8   ep_in_epid;     /* xHCI endpoint id of the interrupt IN EP */
    uint8   ep_in_mps;
    uint8   ep_in_interval;
    xfer_ring_t ep0_ring __attribute__((aligned(64)));    /* TR Deq Ptr needs 16B */
    xfer_ring_t epin_ring __attribute__((aligned(64)));
    uint8   epin_outstanding;   /* one interrupt TRB at a time */
    uint32  wait_polls;         /* reset wait poll counter (dead-port guard) */
} usb_dev_t;

#define DEV_EMPTY         0
#define DEV_WAIT_RESET    1
#define DEV_WAIT_SLOT     2
#define DEV_WAIT_ADDR     3
#define DEV_WAIT_DESC     4
#define DEV_WAIT_SETCONF  5
#define DEV_WAIT_SETPROTO 6
#define DEV_WAIT_IDLE_DONE 7
#define DEV_WAIT_DESC_FULL 8
#define DEV_WAIT_CONFIG_EP 9
#define DEV_FAILED       10
#define DEV_READY        11


static trb_t    g_cmd_ring[CMD_RING_SIZE] __attribute__((aligned(64)));
static uint32   g_cmd_enqueue, g_cmd_pcs;

static trb_t    g_evt_ring[EVT_RING_SIZE] __attribute__((aligned(64)));
static uint64   g_erst_entry[2] __attribute__((aligned(64)));
static uint32   g_evt_dequeue;
static uint8    g_evt_cycle;

static uint64   g_dcbaa[MAX_SLOTS + 1] __attribute__((aligned(64)));
static uint8    g_dev_ctx[MAX_SLOTS][1024] __attribute__((aligned(64)));
static uint8    g_in_ctx[MAX_SLOTS][1024] __attribute__((aligned(64)));

static usb_dev_t g_devs[MAX_SLOTS];

/* data buffers for control transfers and HID reports */
static uint8    g_desc_buf[MAX_SLOTS][512] __attribute__((aligned(16)));
static uint8    g_report_buf[MAX_SLOTS][16] __attribute__((aligned(16)));

static uint32   g_poll_count = 0;
static uint8    g_kbd_slot = 0;
static uint8    g_mouse_slot = 0;
static uint8    g_ps2_disabled = 0;

static uint32 virt_to_phys(void* p) { return (uint32)p; }

static void xhci_debug(const char* s) { debug_print(s); }
static void xhci_debug_hex(uint32 v) { debug_print_hex(v); }

/* --------------------------------------------------------- ring helpers */
static void ring_advance(xfer_ring_t* r) {
    r->enqueue++;
    if (r->enqueue == XFER_RING_SIZE - 1) {
        trb_t* link = &r->trbs[r->enqueue];
        link->p1 = virt_to_phys(&r->trbs[0]);
        link->p2 = 0;
        link->status = 0;
        link->control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | (r->pcs ? TRB_CYCLE : 0);
        r->enqueue = 0;
        r->pcs ^= 1;
    }
}

static void ring_reset(xfer_ring_t* r) {
    for (uint32 i = 0; i < XFER_RING_SIZE; i++) {
        r->trbs[i].p1 = r->trbs[i].p2 = r->trbs[i].status = r->trbs[i].control = 0;
    }
    r->trbs[XFER_RING_SIZE - 1].p1 = virt_to_phys(&r->trbs[0]);
    r->trbs[XFER_RING_SIZE - 1].control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_CYCLE;
    r->enqueue = 0;
    r->pcs = 1;
}

static trb_t* ring_post(xfer_ring_t* r, uint32 p1, uint32 p2, uint32 status, uint32 control) {
    trb_t* t = &r->trbs[r->enqueue];
    t->p1 = p1;
    t->p2 = p2;
    t->status = status;
    t->control = (control & ~TRB_CYCLE) | (r->pcs ? TRB_CYCLE : 0);
    ring_advance(r);
    return t;
}

static void cmd_post(uint32 p1, uint32 p2, uint32 status, uint32 control) {
    trb_t* t = &g_cmd_ring[g_cmd_enqueue];
    t->p1 = p1;
    t->p2 = p2;
    t->status = status;
    t->control = (control & ~TRB_CYCLE) | (g_cmd_pcs ? TRB_CYCLE : 0);
    g_cmd_enqueue++;
    if (g_cmd_enqueue == CMD_RING_SIZE - 1) {
        trb_t* link = &g_cmd_ring[g_cmd_enqueue];
        link->p1 = virt_to_phys(&g_cmd_ring[0]);
        link->p2 = 0;
        link->status = 0;
        link->control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | (g_cmd_pcs ? TRB_CYCLE : 0);
        g_cmd_enqueue = 0;
        g_cmd_pcs ^= 1;
    }
    wr32(g_xhci_db, 0, 0);               /* command ring doorbell (DB[0]) */
}

/* control transfer on EP0: setup + optional data + status (IOC on status)
 *
 * Setup TRB parameter layout (64-bit LE = the 8-byte USB setup packet):
 *   p1 = bmRequestType[7:0] | bRequest[15:8] | wValue[31:16]
 *   p2 = wIndex[15:0]       | wLength[31:16]
 * Setup TRB control: TRT (bits 17:16) = 0 none / 2 IN data / 3 OUT data.
 */
static void ep0_transfer(usb_dev_t* d, uint32 bmRequestType, uint32 request,
                         uint32 value, uint32 index, uint32 length,
                         uint8* data_buf) {
    uint32 setup_p1 = (bmRequestType & 0xFF) |
                      ((request & 0xFF) << 8) |
                      ((value & 0xFFFF) << 16);
    uint32 setup_p2 = ((index & 0xFFFF) << 0) |
                      ((length & 0xFFFF) << 16);
    uint32 trt = (length && (bmRequestType & 0x80)) ? 2u :   /* IN  data stage */
                 (length)                          ? 3u :   /* OUT data stage */
                 0u;                                        /* no data stage */
    /* status dword = transfer length; control dword = flags/type/cycle */
    ring_post(&d->ep0_ring, setup_p1, setup_p2,
              8u,
              (TRB_IDT | (trt << 16) | (TRB_TYPE_SETUP << TRB_TYPE_SHIFT)));
    if (length && data_buf) {
        uint32 dir = (bmRequestType & 0x80) ? TRB_DIR_IN : 0;
        ring_post(&d->ep0_ring, virt_to_phys(data_buf), 0,
                  (length & 0x1FFFF),
                  (dir | (TRB_TYPE_DATA << TRB_TYPE_SHIFT)));
    }
    uint32 dir_status = (bmRequestType & 0x80) ? 0 : TRB_DIR_IN;
    ring_post(&d->ep0_ring, 0, 0,
              0,
              (TRB_IOC | dir_status | (TRB_TYPE_STATUS << TRB_TYPE_SHIFT)));
    kick_later(d->slot, 1);              /* EP0 doorbell (deferred) */
}

void usb_hid_report(uint8 slot, uint8* data, uint32 len);

/* -------------------------------------------------- event ring handling */
static void arm_interrupt_ep(usb_dev_t* d) {
    /* post one read TRB; re-armed after each report event */
    ring_post(&d->epin_ring, virt_to_phys(g_report_buf[d->slot - 1]), 0,
              8u,
              (TRB_IOC | (TRB_TYPE_NORMAL << TRB_TYPE_SHIFT)));
    d->epin_outstanding = 1;
    kick_later(d->slot, d->ep_in_epid);
}

static void evt_process(void) {
    uint32 processed = 0;
    for (;;) {
        trb_t* e = &g_evt_ring[g_evt_dequeue];
        if (((e->control & TRB_CYCLE) ? 1u : 0u) != g_evt_cycle) {
            break;
        }
        uint32 type = (e->control >> TRB_TYPE_SHIFT) & TRB_TYPE_MASK;
        uint32 cc = (e->status >> 24) & 0xFF;
        uint32 slot = (e->control >> 24) & 0xFF;
        processed++;
        xhci_debug("USB evt: type=");
        xhci_debug_hex(type);
        xhci_debug(" cc=");
        xhci_debug_hex(cc);
        xhci_debug(" slot=");
        xhci_debug_hex(slot);
        xhci_debug("\n");

        if (type == EVT_TYPE_PORT) {
            uint32 port = (e->p1 >> 24) & 0xFF;
            uint32 psc = rd_ops(XHCI_PORTSC(port));
            wr_ops(XHCI_PORTSC(port), psc | (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC |
                    XHCI_PORTSC_PRC | XHCI_PORTSC_WRC));
            /* port bring-up is handled by the direct scan in usb_poll() */
        } else if (type == EVT_TYPE_CMD && cc == 1) {
            usb_dev_t* d = (slot >= 1 && slot <= MAX_SLOTS) ? &g_devs[slot - 1] : 0;
            if (d && d->state == DEV_WAIT_ADDR) {
                /* Address Device succeeded: read the 9-byte config header */
                d->state = DEV_WAIT_DESC;
                            ep0_transfer(d, 0x80, 0x06, 0x0200, 0, 9, g_desc_buf[d->slot - 1]);
            } else if (d && d->state == DEV_WAIT_SLOT) {
                d->slot = (uint8)slot;
                d->state = DEV_WAIT_ADDR;
                xhci_debug("USB: slot ");
                xhci_debug_hex(d->slot);
                xhci_debug(" enabled\n");

                for (uint32 i = 0; i < 1024; i++) g_in_ctx[d->slot - 1][i] = 0;
                uint32* icc = (uint32*)&g_in_ctx[d->slot - 1][0];
                icc[1] = 0x3;                                   /* add slot + EP0 */
                uint32* sc = (uint32*)&g_in_ctx[d->slot - 1][32];
                sc[0] = (d->speed << 20);                       /* speed, route 0 */
                sc[1] = ((uint32)d->port << 16);                /* root hub port  */
                sc[3] = (1u << 27);                             /* context entries=1 */
                uint32* ep0 = (uint32*)&g_in_ctx[d->slot - 1][64];
                ep0[1] = (4u << 3) | (64u << 16);               /* control, mps 64 */
                ep0[2] = (virt_to_phys(&d->ep0_ring.trbs[0]) & ~0xFu) | 1u;
                ep0[3] = 0;
                ep0[4] = 8;
                ring_reset(&d->ep0_ring);

                g_dcbaa[d->slot] = virt_to_phys(&g_dev_ctx[d->slot - 1][0]);
                xhci_debug("USB: input ctx phys = 0x");
                xhci_debug_hex(virt_to_phys(&g_in_ctx[d->slot - 1][0]));
                xhci_debug(" slot speed=");
                xhci_debug_hex(d->speed);
                xhci_debug(" port=");
                xhci_debug_hex(d->port);
                xhci_debug("\n");
                /* param = input context pointer; control[31:24] = slot id */
                cmd_post(virt_to_phys(&g_in_ctx[d->slot - 1][0]), 0, 0,
                         ((uint32)d->slot << 24) |
                         (TRB_TYPE_ADDRESS_DEV << TRB_TYPE_SHIFT));
            } else if (d && d->state == DEV_WAIT_CONFIG_EP) {
                d->state = DEV_READY;
                arm_interrupt_ep(d);
                if (d->is_keyboard) { g_kbd_slot = d->slot; xhci_debug("USB: keyboard READY\n"); }
                if (d->is_mouse)    { g_mouse_slot = d->slot; xhci_debug("USB: mouse READY\n"); }
                /* when USB HID takes over, disable the PS/2 ports so input
                 * comes from exactly one source (re-enabled on reboot) */
                if (!g_ps2_disabled && (g_kbd_slot || g_mouse_slot)) {
                    outportb(0x64, 0xAD);   /* disable PS/2 keyboard port */
                    outportb(0x64, 0xA7);   /* disable PS/2 mouse port    */
                    g_ps2_disabled = 1;
                    xhci_debug("USB: PS/2 ports disabled\n");
                }
            }
        } else if (type == EVT_TYPE_TRANSFER) {
            if (processed < 24) {
                xhci_debug("USB xfer evt: ep=");
                xhci_debug_hex((e->control >> 16) & 0xFFFF);
                xhci_debug(" cc=");
                xhci_debug_hex(cc);
                xhci_debug(" slot=");
                xhci_debug_hex(slot);
                xhci_debug("\n");
            }
            uint32 ep = (e->control >> 16) & 0x1F;   /* EP Context Index [20:16] */
            usb_dev_t* d = (slot >= 1 && slot <= MAX_SLOTS) ? &g_devs[slot - 1] : 0;
            if (!d) goto next_event;

            if (ep == 1) {
                /* EP0 control transfer completed */
                if (d->state == DEV_WAIT_DESC) {
                    uint32 total = g_desc_buf[d->slot - 1][2] | (g_desc_buf[d->slot - 1][3] << 8);
                    if (!total || total > 256) total = 128;
                    xhci_debug("USB: config total len ");
                    xhci_debug_hex(total);
                    xhci_debug("\n");
                    d->state = DEV_WAIT_DESC_FULL;
                    ep0_transfer(d, 0x80, 0x06, 0x0200, 0, total, g_desc_buf[d->slot - 1]);
                } else if (d->state == DEV_WAIT_DESC_FULL) {
                    /* parse the full config descriptor */
                    uint32 i = 0;
                    d->is_keyboard = d->is_mouse = 0;
                    d->proto = 0;
                    d->ep_in_epid = 0;
                    while (i + 2 <= 255 && g_desc_buf[d->slot - 1][i] != 0) {
                        uint8 len = g_desc_buf[d->slot - 1][i];
                        uint8 dtype = g_desc_buf[d->slot - 1][i + 1];
                        if (dtype == 0x04 && len >= 8) {          /* interface */
                            uint8 cls = g_desc_buf[d->slot - 1][i + 5];
                            uint8 pr = g_desc_buf[d->slot - 1][i + 7];
                            if (cls == 0x03 && (pr == 1 || pr == 2)) {
                                d->proto = pr;
                                d->is_keyboard = (pr == 1);
                                d->is_mouse = (pr == 2);
                            }
                        }
                        if (dtype == 0x05 && len >= 6) {          /* endpoint */
                            uint8 ep_addr = g_desc_buf[d->slot - 1][i + 2];
                            uint8 ep_attr = g_desc_buf[d->slot - 1][i + 3];
                            uint8 ep_mps = g_desc_buf[d->slot - 1][i + 4];
                            uint8 ep_int = g_desc_buf[d->slot - 1][i + 6];
                            if ((ep_addr & 0x80) && ((ep_attr & 0x03) == 0x03) && d->proto) {
                                d->ep_in_epid = (uint8)(((ep_addr & 0x0F) * 2) + 1);
                                d->ep_in_mps = (ep_mps > 8) ? 8 : ep_mps;
                                if (d->ep_in_mps < 4) d->ep_in_mps = 4;
                                d->ep_in_interval = ep_int ? ep_int : 10;
                                break;
                            }
                        }
                        i += len;
                    }
                    if (!d->ep_in_epid) {
                        d->state = DEV_FAILED;
                        xhci_debug("USB: no HID int IN endpoint found\n");
                        goto next_event;
                    }
                    d->state = DEV_WAIT_SETCONF;
                    ep0_transfer(d, 0x00, 0x09, 0x0001, 0, 0, 0);   /* SET_CONFIGURATION(1) */
                } else if (d->state == DEV_WAIT_SETCONF) {
                    d->state = DEV_WAIT_SETPROTO;
                    ep0_transfer(d, 0x21, 0x0B, 0x0000, 0, 0, 0);   /* SET_PROTOCOL(boot), iface 0 */
                } else if (d->state == DEV_WAIT_SETPROTO) {
                    /* SET_IDLE is optional for boot-protocol devices and QEMU
                     * stalls it — skip it and go straight to Configure EP */
                    d->state = DEV_WAIT_CONFIG_EP;
                    for (uint32 i2 = 0; i2 < 1024; i2++) g_in_ctx[d->slot - 1][i2] = 0;
                    uint32* icc = (uint32*)&g_in_ctx[d->slot - 1][0];
                    /* Configure EP add flags: (flags & 3) must equal 1 —
                     * bit0 (slot ctx) SET, bit1 (EP0 ctx) CLEAR */
                    icc[1] = 0x1 | (1u << (d->ep_in_epid));
                    uint32* sc = (uint32*)&g_in_ctx[d->slot - 1][32];
                    sc[0] = (d->speed << 20);
                    sc[1] = ((uint32)d->port << 16);
                    sc[3] = ((uint32)d->ep_in_epid << 27);           /* context entries */
                    uint32 epid = d->ep_in_epid;
                    uint32* ep = (uint32*)&g_in_ctx[d->slot - 1][64 + (epid - 1) * 32];
                    ep[1] = (7u << 3) | ((uint32)d->ep_in_mps << 16); /* interrupt IN, mps */
                    ep[2] = (virt_to_phys(&d->epin_ring.trbs[0]) & ~0xFu) | 1u;
                    ep[3] = 0;
                    ep[4] = 8;
                    ring_reset(&d->epin_ring);
                    d->epin_outstanding = 0;
                    cmd_post(virt_to_phys(&g_in_ctx[d->slot - 1][0]), 0, 0,
                             ((uint32)d->slot << 24) |
                             (TRB_TYPE_CONFIG_EP << TRB_TYPE_SHIFT));
                }
            } else if (d->ep_in_epid && ep == d->ep_in_epid && d->state == DEV_READY) {
                /* HID report arrived */
                usb_hid_report(d->slot, g_report_buf[d->slot - 1], 8);
                d->epin_outstanding = 0;
                arm_interrupt_ep(d);
            }
        }

next_event:
        g_evt_dequeue++;
        if (g_evt_dequeue == EVT_RING_SIZE) {
            g_evt_dequeue = 0;
            g_evt_cycle ^= 1;
        }
        if (processed > 200) break;
    }
    wr_rts(XHCI_RTS_ERDP(0), (virt_to_phys(&g_evt_ring[g_evt_dequeue]) & ~0xFu) | 0x8);
    wr_rts(XHCI_RTS_ERDP(0) + 4, 0);
    kick_flush();
}

/* --------------------------- deferred doorbells ------------------------
 * Ringing a doorbell from inside the event-ring drain re-enters the same
 * endpoint's kick path in the controller (QEMU asserts on this). All
 * doorbell writes triggered while draining are deferred to usb_poll(). */
static struct { uint32 slot; uint32 epid; } g_pending_kicks[16];
static uint32 g_pending_kick_count = 0;

static void kick_later(uint32 slot, uint32 epid) {
    if (g_pending_kick_count < 16) {
        g_pending_kicks[g_pending_kick_count].slot = slot;
        g_pending_kicks[g_pending_kick_count].epid = epid;
        g_pending_kick_count++;
    }
}

static void kick_flush(void) {
    for (uint32 i = 0; i < g_pending_kick_count; i++) {
        wr32(g_xhci_db, g_pending_kicks[i].slot * 4, g_pending_kicks[i].epid);
    }
    g_pending_kick_count = 0;
}

/* --------------------------------------------------- HID report handling */
static const uint8 kbd_usage_to_scancode[][2] = {
    {0x04, 0x1E}, {0x05, 0x1F}, {0x06, 0x20}, {0x07, 0x21}, {0x08, 0x22},
    {0x09, 0x23}, {0x0A, 0x24}, {0x0B, 0x25}, {0x0C, 0x26}, {0x0D, 0x27},
    {0x0E, 0x2C}, {0x0F, 0x28}, {0x10, 0x29}, {0x11, 0x2A}, {0x12, 0x2B},
    {0x13, 0x2C}, {0x14, 0x2D}, {0x15, 0x2E}, {0x16, 0x2F}, {0x17, 0x30},
    {0x18, 0x31}, {0x19, 0x32}, {0x1A, 0x33}, {0x1B, 0x34}, {0x1C, 0x35},
    {0x1D, 0x36}, {0x1E, 0x02}, {0x1F, 0x03}, {0x20, 0x04}, {0x21, 0x05},
    {0x22, 0x06}, {0x23, 0x07}, {0x24, 0x08}, {0x25, 0x09}, {0x26, 0x0A},
    {0x27, 0x0B}, {0x28, 0x1C}, {0x29, 0x01}, {0x2A, 0x0E}, {0x2B, 0x0F},
    {0x2C, 0x39}, {0x2D, 0x0C}, {0x2E, 0x0D}, {0x2F, 0x1A}, {0x30, 0x1B},
    {0x31, 0x2B}, {0x33, 0x27}, {0x34, 0x28}, {0x35, 0x29}, {0x36, 0x33},
    {0x37, 0x34}, {0x38, 0x35}, {0x39, 0x3A}, {0x3A, 0x3B}, {0x3B, 0x3C},
    {0x3C, 0x3D}, {0x3D, 0x3E}, {0x3E, 0x3F}, {0x3F, 0x40}, {0x40, 0x41},
    {0x41, 0x42}, {0x42, 0x43}, {0x43, 0x44}, {0x45, 0x46}, {0x46, 0x46},
    {0x47, 0x45}, {0x48, 0x47}, {0x49, 0x48}, {0x4A, 0x49}, {0x4B, 0x4A},
    {0x4C, 0x4B}, {0x4D, 0x4C}, {0x4E, 0x4D}, {0x4F, 0x4F}, {0x50, 0x50},
    {0x51, 0x51}, {0x52, 0x52}, {0x53, 0x53}, {0x64, 0x5B}, {0x65, 0x5C},
};

static uint8 kbd_prev[8];

static uint8 usage_to_scancode(uint8 usage) {
    for (uint32 i = 0; i < sizeof(kbd_usage_to_scancode) / 2; i++) {
        if (kbd_usage_to_scancode[i][0] == usage) {
            return kbd_usage_to_scancode[i][1];
        }
    }
    return 0;
}

static uint8 modifier_to_scancode(uint8 bit) {
    switch (bit) {
        case 0: return 0x1D;   /* left ctrl  */
        case 1: return 0x2A;   /* left shift */
        case 2: return 0x38;   /* left alt   */
        case 3: return 0x5B;   /* left win (extended) */
        case 4: return 0x1D;   /* right ctrl */
        case 5: return 0x36;   /* right shift */
        case 6: return 0x38;   /* right alt  */
        case 7: return 0x5C;   /* right win  */
    }
    return 0;
}

void usb_hid_report(uint8 slot, uint8* data, uint32 len) {
    usb_dev_t* d = (slot >= 1 && slot <= MAX_SLOTS) ? &g_devs[slot - 1] : 0;
    if (!d || d->state != DEV_READY) return;

    if (d->is_keyboard && len >= 8) {
        for (uint32 bit = 0; bit < 8; bit++) {
            uint8 now = (data[0] >> bit) & 1;
            uint8 was = (kbd_prev[0] >> bit) & 1;
            if (now != was) {
                uint8 sc = modifier_to_scancode((uint8)bit);
                if (sc) {
                    if (sc == 0x5B || sc == 0x5C) {
                        keyboard_process_scancode(0xE0);
                    }
                    keyboard_process_scancode(now ? sc : (sc | 0x80));
                }
            }
        }
        for (uint32 i = 2; i < 8; i++) {
            uint8 u = data[i];
            uint8 prev_u = kbd_prev[i];
            if (prev_u != 0 && prev_u != u) {
                uint8 sc = usage_to_scancode(prev_u);
                if (sc) {
                    if (sc == 0x48 || sc == 0x50 || sc == 0x4B || sc == 0x4D ||
                        sc == 0x5B || sc == 0x5C) {
                        keyboard_process_scancode(0xE0);
                    }
                    keyboard_process_scancode(sc | 0x80);
                }
            }
        }
        for (uint32 i = 2; i < 8; i++) {
            uint8 u = data[i];
            if (u != 0 && u != kbd_prev[i]) {
                uint8 sc = usage_to_scancode(u);
                if (sc) {
                    if (sc == 0x48 || sc == 0x50 || sc == 0x4B || sc == 0x4D ||
                        sc == 0x5B || sc == 0x5C) {
                        keyboard_process_scancode(0xE0);
                    }
                    keyboard_process_scancode(sc);
                }
            }
        }
        for (uint32 i = 0; i < 8; i++) kbd_prev[i] = data[i];
    } else if (d->is_mouse && len >= 3) {
        /* USB HID deltas are signed and Y is positive-down. Convert to the
         * shared PS/2 report format: sign bits live in b0, Y is positive-up. */
        sint32 usb_dy_up = -(sint32)(sint8)data[2];
        if (usb_dy_up > 127) usb_dy_up = 127;
        uint8 b0 = (uint8)(data[0] & 0x07) | 0x08;
        uint8 dx8 = data[1];
        uint8 dy8 = (uint8)usb_dy_up;
        if (dx8 & 0x80) b0 |= 0x10;
        if (dy8 & 0x80) b0 |= 0x20;
        mouse_process_report(b0, dx8, dy8);
    }
}

/* ----------------------------------------------------------- init / poll */
/* bring-up for one controller instance (called per PCI device found) */
static void usb_xhci_init_controller(uint32 found_bar, uint8 bus, uint8 dev, uint8 func) {
    g_xhci_bus = bus;
    g_xhci_dev = dev;
    g_xhci_func = func;
    xhci_debug("USB: xHCI BAR0 = 0x");
    xhci_debug_hex(found_bar);
    xhci_debug("\n");

    /* enable memory space + bus mastering so the controller can DMA */
    uint16 pci_cmd = pci_read_word(g_xhci_bus, g_xhci_dev, g_xhci_func, PCI_COMMAND);
    pci_write_word(g_xhci_bus, g_xhci_dev, g_xhci_func, PCI_COMMAND,
                   pci_cmd | PCI_CMD_MEMORY | PCI_CMD_BUS_MASTER);
    xhci_debug("USB: PCI cmd enabled (mem + bus master)\n");

    for (uint32 p = 0; p < 16; p++) {
        uint32 page = (found_bar & ~0xFFF) + p * PAGE_SIZE;
        map_page(page, page, 0x3);
        asm volatile("invlpg (%0)" : : "r"(page) : "memory");
    }
    g_xhci_mmio = (volatile uint8*)(found_bar & ~0xFFF);

    /* claim the controller from the BIOS before touching anything */
    xhci_bios_handoff(g_xhci_mmio);

    uint32 caplen = g_xhci_mmio[0] & 0xFF;
    g_xhci_ops = g_xhci_mmio + caplen;
    uint32 params1 = rd32(g_xhci_mmio, XHCI_HCSPARAMS1);
    g_xhci_max_slots = (params1 >> 0) & 0xFF;
    g_xhci_max_ports = (params1 >> 24) & 0xFF;
    /* Runtime and doorbell offsets come from the capability registers
     * (RTSOFF at 0x18, DBOFF at 0x14). Note HCCPARAMS1 lives at 0x10,
     * NOT 0x08 (that is HCSPARAMS2). */
    uint32 db_off = rd32(g_xhci_mmio, XHCI_DBOFF);
    uint32 rts_off = rd32(g_xhci_mmio, XHCI_RTSOFF);
    g_xhci_rts = g_xhci_mmio + rts_off;
    g_xhci_db = g_xhci_mmio + db_off;
    xhci_debug("USB: RTSOFF=0x");
    xhci_debug_hex(rts_off);
    xhci_debug(" DBOFF=0x");
    xhci_debug_hex(db_off);
    xhci_debug("\n");
    if (g_xhci_max_slots > MAX_SLOTS) g_xhci_max_slots = MAX_SLOTS;


    uint32 cmd = rd_ops(XHCI_USBCMD);
    wr_ops(XHCI_USBCMD, cmd | XHCI_USBCMD_HCRST);
    uint32 guard = 1000000;
    while ((rd_ops(XHCI_USBSTS) & XHCI_USBSTS_CNR) && guard--) { }
    xhci_debug("USB: controller reset done\n");

    /* command ring: link TRB at the end, producer cycle state = 1 */
    for (uint32 i = 0; i < CMD_RING_SIZE; i++) {
        g_cmd_ring[i].p1 = 0; g_cmd_ring[i].p2 = 0;
        g_cmd_ring[i].status = 0; g_cmd_ring[i].control = 0;
    }
    g_cmd_ring[CMD_RING_SIZE - 1].p1 = virt_to_phys(&g_cmd_ring[0]);
    g_cmd_ring[CMD_RING_SIZE - 1].control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_CYCLE;
    g_cmd_enqueue = 0;
    g_cmd_pcs = 1;

    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        g_devs[i].state = DEV_EMPTY;
        g_devs[i].slot = 0;
        g_devs[i].port = 0;
        g_devs[i].ep_in_epid = 0;
        g_devs[i].epin_outstanding = 0;
        ring_reset(&g_devs[i].ep0_ring);
        ring_reset(&g_devs[i].epin_ring);
        g_dcbaa[i + 1] = 0;
    }
    for (uint32 i = 0; i < EVT_RING_SIZE; i++) g_evt_ring[i].p1 = g_evt_ring[i].p2 = 0;
    g_evt_dequeue = 0;
    g_evt_cycle = 1;

    /* 64-bit registers are written low + high: QEMU (and real controllers)
     * latch the ring/context base on the HIGH dword write. */
    wr_ops(XHCI_DCBAAP, virt_to_phys(g_dcbaa));
    wr_ops(XHCI_DCBAAP + 4, 0);
    wr_ops(XHCI_CRCR, (virt_to_phys(g_cmd_ring) & ~0x3Fu) | 1u);  /* RCS=1 */
    wr_ops(XHCI_CRCR + 4, 0);

    wr_rts(XHCI_RTS_ERSTSZ(0), 1);
    g_erst_entry[0] = virt_to_phys(g_evt_ring);
    g_erst_entry[1] = EVT_RING_SIZE;
    wr_rts(XHCI_RTS_ERSTBA(0), (virt_to_phys(g_erst_entry) & ~0x3F));
    wr_rts(XHCI_RTS_ERSTBA(0) + 4, 0);
    wr_rts(XHCI_RTS_ERDP(0), (virt_to_phys(&g_evt_ring[0]) & ~0xFu));
    wr_rts(XHCI_RTS_ERDP(0) + 4, 0);

    wr_ops(XHCI_CONFIG, (g_xhci_max_slots & 0xFF));
    wr_ops(XHCI_USBCMD, rd_ops(XHCI_USBCMD) | XHCI_USBCMD_RS);
    guard = 1000000;
    while ((rd_ops(XHCI_USBSTS) & XHCI_USBSTS_HCH) && guard--) { }
    xhci_debug("USB: controller running, polling ports\n");
    g_xhci_present = 1;
}

void usb_xhci_init(void) {
    /* scan ALL xHCI class devices (AM4 boards have CPU + chipset ones) */
    g_ctrl_count = 0;
    for (uint32 bus = 0; bus < 8; bus++) {
        for (uint32 dev = 0; dev < 32; dev++) {
            uint32 v = pci_read_long((uint8)bus, (uint8)dev, 0, 0x00);
            if ((v & 0xFFFF) == 0xFFFF) continue;
            uint32 cls = pci_read_long((uint8)bus, (uint8)dev, 0, 0x08) >> 8;
            if ((cls & 0xFFFFFF) != 0x0C0330) continue;
            uint32 lo = pci_read_long((uint8)bus, (uint8)dev, 0, 0x10);
            uint32 hi = ((lo & 0x6) == 0x4) ?
                        pci_read_long((uint8)bus, (uint8)dev, 0, 0x14) : 0;
            if (!(lo & 0x1) && g_ctrl_count < 8) {
                uint64_t bar = ((uint64_t)hi << 32) | (uint64_t)(lo & 0xFFFFFFF0u);
                g_ctrl_bars[g_ctrl_count] = (uint32)bar;
                g_ctrl_bus[g_ctrl_count] = (uint8)bus;
                g_ctrl_dev[g_ctrl_count] = (uint8)dev;
                g_ctrl_func[g_ctrl_count] = 0;
                g_ctrl_count++;
            }
        }
    }
    if (g_ctrl_count == 0) {
        xhci_debug("USB: no xHCI controller found\n");
        return;
    }

    /* bring up each controller in turn until a HID device is READY */
    for (uint32 c = 0; c < g_ctrl_count; c++) {
        g_ctrl_active = c + 1;
        g_wait_polls = 0;
        usb_xhci_init_controller(g_ctrl_bars[c], g_ctrl_bus[c], g_ctrl_dev[c], g_ctrl_func[c]);
        /* bring-up wait: state machine driven by usb_poll() */
        while (g_wait_polls < 4000) {
            usb_poll();
            uint8 ready = 0;
            for (uint32 i = 0; i < MAX_SLOTS; i++) {
                if (g_devs[i].state == DEV_READY) ready = 1;
            }
            if (ready) break;
            g_wait_polls++;
        }
        uint8 got = 0;
        for (uint32 i = 0; i < MAX_SLOTS; i++) {
            if (g_devs[i].state == DEV_READY) got = 1;
        }
        if (got) {
            xhci_debug("USB: controller has READY device(s)\n");
            return;                     /* keep this controller active */
        }
        xhci_debug("USB: no devices on this controller, trying next\n");
        /* halt this controller and reset our state for the next attempt */
        wr_ops(XHCI_USBCMD, rd_ops(XHCI_USBCMD) & ~XHCI_USBCMD_RS);
        g_xhci_present = 0;
        g_kbd_slot = 0;
        g_mouse_slot = 0;
    }
    xhci_debug("USB: no HID devices on any controller\n");
    g_ctrl_active = 0;
}

static void status_putc(char* buf, uint32 size, uint32* pos, char c) {
    if (*pos + 1 < size) {
        buf[(*pos)++] = c;
    }
}

static void status_puts(char* buf, uint32 size, uint32* pos, const char* s) {
    while (*s) {
        status_putc(buf, size, pos, *s++);
    }
}

/* on-screen status line, drawn over the desktop (top-left) */
void usb_draw_status(void) {
    if (!g_xhci_mmio) return;
    char line[128];
    uint32 pos = 0;
    status_puts(line, sizeof(line), &pos, "[xHCI] ctrls=");
    status_putc(line, sizeof(line), &pos, (char)('0' + g_ctrl_count));
    status_puts(line, sizeof(line), &pos, " active=");
    status_putc(line, sizeof(line), &pos, (char)('0' + g_ctrl_active));
    status_puts(line, sizeof(line), &pos, " | ");
    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        if (g_devs[i].state == DEV_READY && g_devs[i].port) {
            const char* kind = g_devs[i].is_keyboard ? "kbd" : (g_devs[i].is_mouse ? "mse" : "dev");
            status_putc(line, sizeof(line), &pos, 'P');
            if (g_devs[i].port >= 10) {
                status_putc(line, sizeof(line), &pos, (char)('0' + (g_devs[i].port / 10)));
            }
            status_putc(line, sizeof(line), &pos, (char)('0' + (g_devs[i].port % 10)));
            status_putc(line, sizeof(line), &pos, ':');
            status_puts(line, sizeof(line), &pos, kind);
            status_putc(line, sizeof(line), &pos, ' ');
        }
    }
    line[pos] = '\0';
    graphics_draw_text_fb_direct(8, 8, line, 0x40, 0xFF, 0xE0, 2);
}

void usb_poll(void) {
    if (!g_xhci_present) return;
    g_poll_count++;
    evt_process();
    /* re-kick EP0 rings waiting for completion (defensive: a kick can be
     * dropped if the controller was busy when it was rung) */
    if (g_poll_count % 8 == 0) {
        for (uint32 i = 0; i < MAX_SLOTS; i++) {
            usb_dev_t* d = &g_devs[i];
            if (d->slot && (d->state == DEV_WAIT_DESC || d->state == DEV_WAIT_DESC_FULL ||
                d->state == DEV_WAIT_SETCONF || d->state == DEV_WAIT_SETPROTO ||
                d->state == DEV_WAIT_IDLE_DONE)) {
                wr32(g_xhci_db, d->slot * 4, 1);
            }
        }
    }

    /*
     * Direct port scan: devices connected at controller start may never
     * produce a Port Status Change event (QEMU drops the pre-run events),
     * so we scan PORTSC registers ourselves.
     */
    for (uint32 port = 1; port <= g_xhci_max_ports; port++) {
        uint32 psc = rd_ops(XHCI_PORTSC(port));
        if (psc & (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | XHCI_PORTSC_WRC | XHCI_PORTSC_PRC)) {
            wr_ops(XHCI_PORTSC(port), psc | XHCI_PORTSC_PP | (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC |
                   XHCI_PORTSC_WRC | XHCI_PORTSC_PRC));
            psc = rd_ops(XHCI_PORTSC(port));
        }

        usb_dev_t* d = 0;
        for (uint32 i = 0; i < MAX_SLOTS; i++) {
            if (g_devs[i].port == port && g_devs[i].state != DEV_EMPTY) { d = &g_devs[i]; break; }
        }

        if (!(psc & XHCI_PORTSC_CCS)) {
            continue;                                    /* nothing connected */
        }

        if (!d) {
            for (uint32 i = 0; i < MAX_SLOTS; i++) {
                if (g_devs[i].state == DEV_EMPTY) {
                    d = &g_devs[i];
                    d->port = (uint8)port;
                    d->state = DEV_WAIT_RESET;
                    break;
                }
            }
            if (!d) continue;
        }

        if (d->state == DEV_WAIT_RESET) {
            if (d->wait_polls > 4000) {              /* dead port: give up */
                d->state = DEV_FAILED;
                continue;
            }
            d->wait_polls++;
            if (psc & XHCI_PORTSC_PED) {
                /* reset completed: port enabled, bring up the device */
                d->speed = (psc >> XHCI_PORTSC_SPEED_S) & XHCI_PORTSC_SPEED_M;
                d->state = DEV_WAIT_SLOT;
                ring_reset(&d->ep0_ring);
                cmd_post(0, 0, 0, (TRB_TYPE_ENABLE_SLOT << TRB_TYPE_SHIFT));
            } else if (!(psc & XHCI_PORTSC_PR)) {
                /* issue the reset; PED appears when it completes */
                xhci_debug("USB: sending reset to port ");
                xhci_debug_hex(port);
                xhci_debug("\n");
                wr_ops(XHCI_PORTSC(port), XHCI_PORTSC_PR | XHCI_PORTSC_PP);
            }
        }
    }
}
