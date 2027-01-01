/*
 * xHCI (USB 3) host controller driver — minimal polling-based implementation
 * targeting USB HID Boot Protocol keyboards and pointing devices.
 *
 * Design notes:
 *  - Discovery is by PCI class code (0x0C0330) across all buses/functions so
 *    every xHCI controller on the system is brought up independently.
 *  - No interrupts are used: usb_poll() drains each controller's event ring
 *    and drives a per-port state machine (detect -> reset -> enable slot ->
 *    address -> configure -> HID boot protocol -> interrupt IN polling).
 *  - All ring/context structures are static (identity-mapped kernel memory).
 *  - PORTSC writes always use a neutralized value so RW1C/RW1CS bits (PED,
 *    change bits) are never accidentally cleared.
 *  - Keyboard reports are translated to set-1 PS/2 scancodes and injected
 *    through the shared keyboard pipeline; mouse boot reports go through the
 *    shared mouse pipeline, so USB input works everywhere PS/2 input did.
 *  - Endpoint context field layout verified against QEMU's hcd-xhci.c:
 *      EP type is dword1 bits [5:3] (4 = control, 7 = interrupt IN),
 *      max packet size dword1 [31:16], TR Deq Ptr dword2/3, avg TRB dword4.
 *    Slot context: speed dword0 [23:20], root hub port dword1 [23:16],
 *    context entries dword0 [31:27].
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

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096
#endif

/* ------------------------------------------------------------------ MMIO */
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
#define XHCI_USBSTS_HSE     (1u << 2)
#define XHCI_USBSTS_EINT    (1u << 3)
#define XHCI_USBSTS_PCD     (1u << 4)
#define XHCI_USBSTS_CNR     (1u << 11)
#define XHCI_USBSTS_HCE     (1u << 12)

/* PORTSC bit definitions (xHCI spec 5.4.8) */
#define PORTSC_CCS          (1u << 0)
#define PORTSC_PED          (1u << 1)
#define PORTSC_OC           (1u << 3)
#define PORTSC_PR           (1u << 4)
#define PORTSC_PLS_SHIFT    5
#define PORTSC_PLS_MASK     (0xFu << PORTSC_PLS_SHIFT)
#define PORTSC_PP           (1u << 9)
#define PORTSC_SPEED_SHIFT  10
#define PORTSC_SPEED_MASK   (0xFu << PORTSC_SPEED_SHIFT)
#define PORTSC_PIC_MASK     (0x3u << 14)
#define PORTSC_LWS          (1u << 16)
#define PORTSC_CSC          (1u << 17)
#define PORTSC_PEC          (1u << 18)
#define PORTSC_WRC          (1u << 19)
#define PORTSC_OCC          (1u << 20)
#define PORTSC_PRC          (1u << 21)
#define PORTSC_PLC          (1u << 22)
#define PORTSC_CEC          (1u << 23)
#define PORTSC_WPR          (1u << 31)
#define PORTSC_CHANGE       (PORTSC_CSC | PORTSC_PEC | PORTSC_WRC | \
                             PORTSC_OCC | PORTSC_PRC | PORTSC_PLC | PORTSC_CEC)
/* Linux xhci-port.h masks: RO bits preserved from hardware, RWS bits are
 * read/write sticky state we preserve; RW1C/RW1CS bits are kept 0 unless
 * intentionally cleared or set (PR/WPR). */
#define PORTSC_RO           ((1u << 0) | (1u << 3) | PORTSC_SPEED_MASK | (1u << 30))
#define PORTSC_RWS          (PORTSC_PLS_MASK | PORTSC_PP | PORTSC_PIC_MASK | (0x7u << 25))

#define XHCI_RTS_ERSTSZ(i)   (0x28 + (i) * 32)
#define XHCI_RTS_ERSTBA(i)   (0x30 + (i) * 32)
#define XHCI_RTS_ERDP(i)     (0x38 + (i) * 32)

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
#define TRB_TYPE_EVAL_CONTEXT 13

#define TRB_TYPE_SHIFT      10
#define TRB_TYPE_MASK       0x3F
#define TRB_IOC             (1u << 5)
#define TRB_IDT             (1u << 6)
#define TRB_CYCLE           (1u << 0)
#define TRB_TOGGLE_CYCLE    (1u << 1)   /* Link TRB: toggle consumer cycle */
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

/* --------------------------------------------------- static xHCI config */
#define MAX_CTRLS           8
#define MAX_SLOTS           16
#define CMD_RING_SIZE       32
#define EVT_RING_SIZE       64
#define XFER_RING_SIZE      32
#define MAX_CTX_SIZE        2176
#define MAX_DEV_CTX_SIZE    2048
#define MAX_PORT_LINES      16
/* Sanity bound for MMIO mapping; not a fixed page cap on the BAR itself. */
#define XHCI_MMIO_MAX       (16ULL * 1024ULL * 1024ULL)

/* per-controller diagnostics bits */
#define DIAG_BAR            (1u << 0)   /* BAR invalid (I/O, zero, type) */
#define DIAG_MAP            (1u << 1)   /* MMIO offsets invalid/too large*/
#define DIAG_HANDOFF        (1u << 2)   /* BIOS handoff timed out        */
#define DIAG_HCRST          (1u << 3)   /* HCRST did not self-clear      */
#define DIAG_CNR            (1u << 4)   /* CNR stuck                     */
#define DIAG_HALT           (1u << 5)   /* controller stop timed out     */
#define DIAG_RUN            (1u << 6)   /* controller start timed out    */
#define DIAG_HCE            (1u << 7)   /* host controller error         */
#define DIAG_HSE            (1u << 8)   /* host system error             */

typedef struct xfer_ring {
    trb_t   trbs[XFER_RING_SIZE];
    uint32  enqueue;        /* TRB index */
    uint8   pcs;            /* producer cycle state */
} xfer_ring_t;

#define HID_MAX_MOUSE_REPORTS 4

typedef struct hid_mouse_layout {
    uint8   used;
    uint8   report_id;
    uint8   uses_report_id;
    uint8   has_x;
    uint8   has_y;
    uint8   has_wheel;
    uint8   has_buttons;
    uint8   x_size;
    uint8   y_size;
    uint8   wheel_size;
    uint8   btn_size;
    uint8   btn_count;
    uint8   x_signed;
    uint8   y_signed;
    uint8   wheel_signed;
    uint32  bit_pos;        /* running payload bit offset for this report ID */
    uint32  payload_bits;   /* payload length covered by the report descriptor */
    uint32  x_bit;
    uint32  y_bit;
    uint32  wheel_bit;
    uint32  btn_bit;
} hid_mouse_layout_t;

typedef struct hid_mouse_report {
    sint32  dx;
    sint32  dy;
    sint32  wheel;
    uint32  buttons;
} hid_mouse_report_t;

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
    uint16  ep0_mps;
    uint16  ep0_new_mps;
    uint8   config_value;
    uint8   iface;
    uint8   iface_subclass;
    uint8   iface_boot;      /* subclass 1 with keyboard/mouse protocol */
    uint8   epin_outstanding;
    uint8   reset_active;
    uint8   reset_wpr;
    uint8   reset_attempts;
    uint8   reset_delay;
    uint16  reset_polls;
    uint16  reset_wpr_polls;
    uint16  desc_len;
    uint16  hid_desc_len;
    uint8   boot_protocol;
    uint8   report_layout_valid;
    uint8   armed_len;
    uint8   kbd_prev[8];
    hid_mouse_layout_t mouse_layouts[HID_MAX_MOUSE_REPORTS];
    xfer_ring_t ep0_ring __attribute__((aligned(64)));    /* TR Deq Ptr needs 16B */
    xfer_ring_t epin_ring __attribute__((aligned(64)));
} usb_dev_t;

#define DEV_EMPTY          0
#define DEV_WAIT_RESET     1
#define DEV_WAIT_SLOT      2
#define DEV_WAIT_ADDR_REQ  3
#define DEV_WAIT_ADDR      4
#define DEV_WAIT_DESC_FULL 6
#define DEV_WAIT_SETCONF   7
#define DEV_WAIT_SETPROTO  8
#define DEV_WAIT_CONFIG_REQ 9
#define DEV_WAIT_CONFIG_EP 10
#define DEV_FAILED         11
#define DEV_READY          12
#define DEV_WAIT_EVAL_REQ  13
#define DEV_WAIT_EVAL      14
#define DEV_WAIT_CFG_HDR   15
#define DEV_WAIT_DEVDESC   16
#define DEV_WAIT_REPORTDESC 17

#define CMD_NONE           0
#define CMD_ENABLE_SLOT    1
#define CMD_ADDRESS_DEV    2
#define CMD_CONFIG_EP      3
#define CMD_EVAL_CONTEXT   4

typedef struct xhci_ctrl {
    uint8   initialized;
    uint8   running;
    uint8   bus;
    uint8   dev;
    uint8   func;
    uint8   has_csz;
    uint8   has_ppc;
    uint8   cs;             /* context size: 32 or 64 bytes */
    uint8   cmd_pending;
    uint8   cmd_dev_idx;
    uint32  cmd_started;
    uint64_t bar;
    volatile uint8* mmio;
    volatile uint8* ops;
    volatile uint8* rts;
    volatile uint8* db;
    uint32  caplen;
    uint64  map_bytes;
    uint32  max_slots;
    uint32  max_ports;
    uint32  hccparams1;
    uint32  diag;
    uint32  last_sts;
    uint32  last_cmd;
    uint8   port_usb3[128];
    uint8   port_pwr_polls[128];
    uint32  portsc_snap[128];

    trb_t   cmd_ring[CMD_RING_SIZE] __attribute__((aligned(64)));
    uint32  cmd_enqueue;
    uint8   cmd_pcs;

    trb_t   evt_ring[EVT_RING_SIZE] __attribute__((aligned(64)));
    uint64_t erst_entry[2] __attribute__((aligned(64)));
    uint32  evt_dequeue;
    uint8   evt_cycle;

    uint64_t dcbaa[MAX_SLOTS + 1] __attribute__((aligned(64)));
    uint8   dev_ctx[MAX_SLOTS][MAX_DEV_CTX_SIZE] __attribute__((aligned(64)));
    uint8   in_ctx[MAX_SLOTS][MAX_CTX_SIZE] __attribute__((aligned(64)));

    usb_dev_t devs[MAX_SLOTS];

    /* data buffers for control transfers and HID reports */
    uint8   desc_buf[MAX_SLOTS][512] __attribute__((aligned(64)));
    uint8   report_buf[MAX_SLOTS][64] __attribute__((aligned(64)));

    struct { uint32 slot; uint32 epid; } kicks[32];
    uint32  kick_count;
} xhci_ctrl_t;

static xhci_ctrl_t g_ctrls[MAX_CTRLS] __attribute__((aligned(64)));
static uint32 g_ctrl_count = 0;
static uint32 g_poll_count = 0;
static uint8  g_ps2_disabled = 0;

static inline uint32 rd32(volatile uint8* base, uint64 off) {
    return *(volatile uint32*)(base + off);
}
static inline void wr32(volatile uint8* base, uint64 off, uint32 v) {
    *(volatile uint32*)(base + off) = v;
}
static inline uint32 rd_ops(xhci_ctrl_t* c, uint64 off) { return rd32(c->ops, off); }
static inline void wr_ops(xhci_ctrl_t* c, uint64 off, uint32 v) { wr32(c->ops, off, v); }
static inline uint32 rd_rts(xhci_ctrl_t* c, uint64 off) { return rd32(c->rts, off); }
static inline void wr_rts(xhci_ctrl_t* c, uint64 off, uint32 v) { wr32(c->rts, off, v); }

/* Translate an identity-mapped kernel pointer to its 64-bit physical address. */
static uint64 phys64(const void* p) {
    return virt_to_phys((uint64)(uintptr_t)p);
}

/* Write a full 64-bit DMA pointer into a TRB parameter field. */
static void trb_set_ptr(trb_t* t, uint64 addr) {
    t->p1 = (uint32)(addr & 0xFFFFFFFFu);
    t->p2 = (uint32)(addr >> 32);
}

/* Write a 64-bit register as low dword followed by high dword. */
static void wr64_reg(volatile uint8* base, uint64 off, uint64 value) {
    wr32(base, off, (uint32)(value & 0xFFFFFFFFu));
    wr32(base, off + 4u, (uint32)(value >> 32));
}

static void xhci_debug(const char* s) { debug_print(s); }
static void xhci_debug_hex(uint32 v) { debug_print_hex(v); }
static void xhci_debug_hex64(uint64 v) { debug_print_hex64(v); }

static void memzero(void* dst, uint32 n) {
    uint8* p = (uint8*)dst;
    for (uint32 i = 0; i < n; i++) p[i] = 0;
}

static uint32 portsc_neutral(uint32 psc) {
    return psc & (PORTSC_RO | PORTSC_RWS);
}

static void snapshot_status(xhci_ctrl_t* c) {
    if (c->ops) {
        c->last_sts = rd_ops(c, XHCI_USBSTS);
        c->last_cmd = rd_ops(c, XHCI_USBCMD);
    }
}

/* ------------------------------------------------- xECP / BIOS handoff
 * Walk the extended capability list. The Next pointer is a dword offset
 * relative to the current capability, not an absolute offset from BAR0. */
static void xhci_parse_ext_caps(xhci_ctrl_t* c) {
    uint32 hcc = rd32(c->mmio, XHCI_HCCPARAMS1);
    uint32 off = ((hcc >> 16) & 0xFFFFu) * 4u;
    uint32 guard = 64;

    if (off == 0) {
        xhci_debug("USB: no xECP\n");
        return;
    }

    while (off != 0 && guard--) {
        if (off + 4 > c->map_bytes) break;
        uint32 capval = rd32(c->mmio, off);
        uint32 id = capval & 0xFFu;
        uint32 next = (capval >> 8) & 0xFFu;

        if (id == 1) {                              /* USBLEGSUP */
            if (off + 8 > c->map_bytes) break;
            uint32 v = rd32(c->mmio, off);
            xhci_debug("USB: USBLEGSUP=0x");
            xhci_debug_hex(v);
            xhci_debug("\n");
            if (!(v & (1u << 16))) {                /* BIOS not owned */
                wr32(c->mmio, off, v | (1u << 24));
                wr32(c->mmio, off + 4, 0);
                xhci_debug("USB: OS owned set\n");
            } else {
                wr32(c->mmio, off, v | (1u << 24));
                uint32 t = 2000000;
                uint32 released = 0;
                while (t--) {
                    v = rd32(c->mmio, off);
                    if (!(v & (1u << 16))) {
                        released = 1;
                        break;
                    }
                }
                wr32(c->mmio, off + 4, 0);          /* disable legacy SMI */
                if (released) {
                    xhci_debug("USB: BIOS released controller\n");
                } else {
                    c->diag |= DIAG_HANDOFF;
                    xhci_debug("USB: BIOS handoff timeout\n");
                }
            }
        } else if (id == 2) {                       /* Supported Protocol */
            if (off + 12 <= c->map_bytes) {
                uint32 major = (capval >> 24) & 0xFFu;
                if (major == 3) {
                    uint32 pinfo = rd32(c->mmio, off + 8);
                    uint32 start = pinfo & 0xFFu;
                    uint32 count = (pinfo >> 8) & 0xFFu;
                    for (uint32 p = start; p < start + count && p < 128; p++) {
                        if (p >= 1) c->port_usb3[p] = 1;
                    }
                }
            }
        }

        if (next == 0) break;
        off += next * 4u;
    }
}

/* ------------------------------------------------------ controller reset */
static int xhci_reset_controller(xhci_ctrl_t* c) {
    uint32 cmd = rd_ops(c, XHCI_USBCMD);
    if (cmd & XHCI_USBCMD_RS) {
        wr_ops(c, XHCI_USBCMD, cmd & ~XHCI_USBCMD_RS);
        uint32 guard = 500000;
        while (!(rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_HCH) && guard--) { }
        if (!(rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_HCH)) {
            c->diag |= DIAG_HALT;
        }
    }

    uint32 guard = 1000000;
    while ((rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_CNR) && guard--) { }
    if (rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_CNR) {
        c->diag |= DIAG_CNR;
        return -1;
    }

    cmd = rd_ops(c, XHCI_USBCMD);
    wr_ops(c, XHCI_USBCMD, (cmd & ~XHCI_USBCMD_RS) | XHCI_USBCMD_HCRST);
    guard = 2000000;
    while ((rd_ops(c, XHCI_USBCMD) & XHCI_USBCMD_HCRST) && guard--) { }
    if (rd_ops(c, XHCI_USBCMD) & XHCI_USBCMD_HCRST) {
        c->diag |= DIAG_HCRST;
        return -1;
    }

    guard = 2000000;
    while ((rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_CNR) && guard--) { }
    uint32 sts = rd_ops(c, XHCI_USBSTS);
    if (sts & XHCI_USBSTS_CNR) {
        c->diag |= DIAG_CNR;
        return -1;
    }
    if (sts & XHCI_USBSTS_HCE) c->diag |= DIAG_HCE;
    if (sts & XHCI_USBSTS_HSE) c->diag |= DIAG_HSE;
    if (sts & (XHCI_USBSTS_HCE | XHCI_USBSTS_HSE)) {
        wr_ops(c, XHCI_USBSTS, sts & (XHCI_USBSTS_HSE | XHCI_USBSTS_HCE |
                                      XHCI_USBSTS_EINT | XHCI_USBSTS_PCD));
    }
    xhci_debug("USB: controller reset done\n");
    return 0;
}

/* --------------------------------------------------------- ring helpers */
static void ring_advance(xfer_ring_t* r) {
    r->enqueue++;
    if (r->enqueue == XFER_RING_SIZE - 1) {
        trb_t* link = &r->trbs[r->enqueue];
        trb_set_ptr(link, phys64(&r->trbs[0]));
        link->status = 0;
        link->control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_TOGGLE_CYCLE |
                        (r->pcs ? TRB_CYCLE : 0);
        r->enqueue = 0;
        r->pcs ^= 1;
    }
}

static void ring_reset(xfer_ring_t* r) {
    memzero(r->trbs, sizeof(r->trbs));
    trb_set_ptr(&r->trbs[XFER_RING_SIZE - 1], phys64(&r->trbs[0]));
    r->trbs[XFER_RING_SIZE - 1].control =
        (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_TOGGLE_CYCLE | TRB_CYCLE;
    r->enqueue = 0;
    r->pcs = 1;
}

/* Post a TRB with a raw 64-bit parameter pair (setup packets etc.). */
static trb_t* ring_post(xfer_ring_t* r, uint32 p1, uint32 p2, uint32 status, uint32 control) {
    trb_t* t = &r->trbs[r->enqueue];
    t->p1 = p1;
    t->p2 = p2;
    t->status = status;
    t->control = (control & ~TRB_CYCLE) | (r->pcs ? TRB_CYCLE : 0);
    ring_advance(r);
    return t;
}

/* Post a TRB whose parameter field is a full 64-bit DMA address. */
static trb_t* ring_post_ptr(xfer_ring_t* r, uint64 addr, uint32 status, uint32 control) {
    return ring_post(r, (uint32)(addr & 0xFFFFFFFFu), (uint32)(addr >> 32),
                     status, control);
}

static void cmd_post(xhci_ctrl_t* c, uint64 addr, uint32 status, uint32 control) {
    trb_t* t = &c->cmd_ring[c->cmd_enqueue];
    trb_set_ptr(t, addr);
    t->status = status;
    t->control = (control & ~TRB_CYCLE) | (c->cmd_pcs ? TRB_CYCLE : 0);
    c->cmd_enqueue++;
    if (c->cmd_enqueue == CMD_RING_SIZE - 1) {
        trb_t* link = &c->cmd_ring[c->cmd_enqueue];
        trb_set_ptr(link, phys64(&c->cmd_ring[0]));
        link->status = 0;
        link->control = (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_TOGGLE_CYCLE |
                        (c->cmd_pcs ? TRB_CYCLE : 0);
        c->cmd_enqueue = 0;
        c->cmd_pcs ^= 1;
    }
    wr32(c->db, 0, 0);               /* command ring doorbell (DB[0]) */
}

/* --------------------------- deferred doorbells ------------------------
 * Ringing a doorbell from inside the event-ring drain can re-enter the same
 * endpoint's kick path in the controller. All doorbell writes triggered
 * while draining are deferred to the end of evt_process(). */
static void kick_later(xhci_ctrl_t* c, uint32 slot, uint32 epid) {
    if (c->kick_count < 32) {
        c->kicks[c->kick_count].slot = slot;
        c->kicks[c->kick_count].epid = epid;
        c->kick_count++;
    }
}

static void kick_flush(xhci_ctrl_t* c) {
    for (uint32 i = 0; i < c->kick_count; i++) {
        wr32(c->db, c->kicks[i].slot * 4, c->kicks[i].epid);
    }
    c->kick_count = 0;
}

static usb_dev_t* dev_for_port(xhci_ctrl_t* c, uint32 port) {
    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        usb_dev_t* d = &c->devs[i];
        if (d->state != DEV_EMPTY && d->port == port) return d;
    }
    return 0;
}

static usb_dev_t* dev_for_slot(xhci_ctrl_t* c, uint32 slot) {
    if (slot < 1 || slot > MAX_SLOTS) return 0;
    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        usb_dev_t* d = &c->devs[i];
        if (d->slot == slot && d->state != DEV_EMPTY && d->state != DEV_FAILED) {
            return d;
        }
    }
    return 0;
}

static usb_dev_t* alloc_dev(xhci_ctrl_t* c, uint32 port) {
    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        if (c->cmd_pending != CMD_NONE && c->cmd_dev_idx == (uint8)i) continue;
        usb_dev_t* d = &c->devs[i];
        if (d->state != DEV_EMPTY) continue;
        d->slot = 0;
        d->port = (uint8)port;
        d->speed = 0;
        d->state = DEV_WAIT_RESET;
        d->is_keyboard = 0;
        d->is_mouse = 0;
        d->proto = 0;
        d->ep_in_epid = 0;
        d->ep_in_mps = 0;
        d->ep_in_interval = 0;
        d->ep0_mps = 0;
        d->ep0_new_mps = 0;
        d->config_value = 0;
        d->iface = 0;
        d->iface_subclass = 0;
        d->iface_boot = 0;
        d->epin_outstanding = 0;
        d->reset_active = 0;
        d->reset_wpr = 0;
        d->reset_attempts = 0;
        d->reset_delay = 0;
        d->reset_polls = 0;
        d->reset_wpr_polls = 0;
        d->desc_len = 0;
        d->hid_desc_len = 0;
        d->boot_protocol = 0;
        d->report_layout_valid = 0;
        d->armed_len = 0;
        memzero(d->mouse_layouts, sizeof(d->mouse_layouts));
        for (uint32 k = 0; k < 8; k++) d->kbd_prev[k] = 0;
        ring_reset(&d->ep0_ring);
        ring_reset(&d->epin_ring);
        return d;
    }
    return 0;
}

static void clear_dev(usb_dev_t* d) {
    d->state = DEV_EMPTY;
    d->slot = 0;
    d->port = 0;
    d->speed = 0;
    d->is_keyboard = 0;
    d->is_mouse = 0;
    d->proto = 0;
    d->ep_in_epid = 0;
    d->ep_in_mps = 0;
    d->ep_in_interval = 0;
    d->ep0_mps = 0;
    d->ep0_new_mps = 0;
    d->config_value = 0;
    d->iface = 0;
    d->iface_subclass = 0;
    d->iface_boot = 0;
    d->epin_outstanding = 0;
    d->reset_active = 0;
    d->reset_wpr = 0;
    d->reset_attempts = 0;
    d->reset_delay = 0;
    d->reset_polls = 0;
    d->reset_wpr_polls = 0;
    d->desc_len = 0;
    d->hid_desc_len = 0;
    d->boot_protocol = 0;
    d->report_layout_valid = 0;
    d->armed_len = 0;
    memzero(d->mouse_layouts, sizeof(d->mouse_layouts));
    for (uint32 k = 0; k < 8; k++) d->kbd_prev[k] = 0;
    ring_reset(&d->ep0_ring);
    ring_reset(&d->epin_ring);
}

/* control transfer on EP0: setup + optional data + status (IOC on status)
 *
 * Setup TRB parameter layout (64-bit LE = the 8-byte USB setup packet):
 *   p1 = bmRequestType[7:0] | bRequest[15:8] | wValue[31:16]
 *   p2 = wIndex[15:0]       | wLength[31:16]
 * Setup TRB control: TRT (bits 17:16) = 0 none / 2 IN data / 3 OUT data.
 */
static void ep0_transfer(xhci_ctrl_t* c, usb_dev_t* d, uint32 bmRequestType,
                         uint32 request, uint32 value, uint32 index,
                         uint32 length, uint8* data_buf) {
    uint32 setup_p1 = (bmRequestType & 0xFFu) |
                      ((request & 0xFFu) << 8) |
                      ((value & 0xFFFFu) << 16);
    uint32 setup_p2 = ((index & 0xFFFFu) << 0) |
                      ((length & 0xFFFFu) << 16);
    uint32 trt = (length && (bmRequestType & 0x80u)) ? 2u :   /* IN  data stage */
                 (length)                            ? 3u :   /* OUT data stage */
                 0u;                                        /* no data stage */
    ring_post(&d->ep0_ring, setup_p1, setup_p2,
              8u,
              (TRB_IDT | (trt << 16) | (TRB_TYPE_SETUP << TRB_TYPE_SHIFT)));
    if (length && data_buf) {
        uint32 dir = (bmRequestType & 0x80u) ? TRB_DIR_IN : 0;
        ring_post_ptr(&d->ep0_ring, phys64(data_buf), (length & 0x1FFFFu),
                      (dir | (TRB_TYPE_DATA << TRB_TYPE_SHIFT)));
    }
    uint32 dir_status = (length && (bmRequestType & 0x80u)) ? 0 : TRB_DIR_IN;
    ring_post(&d->ep0_ring, 0, 0,
              0,
              (TRB_IOC | dir_status | (TRB_TYPE_STATUS << TRB_TYPE_SHIFT)));
    kick_later(c, d->slot, 1);              /* EP0 doorbell (deferred) */
}

static void arm_interrupt_ep(xhci_ctrl_t* c, usb_dev_t* d) {
    /* post one read TRB; re-armed after each report event */
    uint32 len = d->ep_in_mps ? d->ep_in_mps : 8;
    if (len > 64) len = 64;
    if (len < 4) len = 4;
    uint8* buf = c->report_buf[d->slot - 1];
    memzero(buf, 64);
    d->armed_len = (uint8)len;
    ring_post_ptr(&d->epin_ring, phys64(buf), len,
                  (TRB_IOC | (TRB_TYPE_NORMAL << TRB_TYPE_SHIFT)));
    d->epin_outstanding = 1;
    kick_later(c, d->slot, d->ep_in_epid);
}

/* --------------------------------------------------- HID report handling */
static const uint8 kbd_usage_to_scancode[][2] = {
    {0x04, 0x1E}, {0x05, 0x30}, {0x06, 0x2E}, {0x07, 0x20},
    {0x08, 0x12}, {0x09, 0x21}, {0x0A, 0x22}, {0x0B, 0x23},
    {0x0C, 0x17}, {0x0D, 0x24}, {0x0E, 0x25}, {0x0F, 0x26},
    {0x10, 0x32}, {0x11, 0x31}, {0x12, 0x18}, {0x13, 0x19},
    {0x14, 0x10}, {0x15, 0x13}, {0x16, 0x1F}, {0x17, 0x14},
    {0x18, 0x16}, {0x19, 0x2F}, {0x1A, 0x11}, {0x1B, 0x2D},
    {0x1C, 0x15}, {0x1D, 0x2C},
    {0x1E, 0x02}, {0x1F, 0x03}, {0x20, 0x04}, {0x21, 0x05},
    {0x22, 0x06}, {0x23, 0x07}, {0x24, 0x08}, {0x25, 0x09},
    {0x26, 0x0A}, {0x27, 0x0B},
    {0x28, 0x1C}, {0x29, 0x01}, {0x2A, 0x0E}, {0x2B, 0x0F},
    {0x2C, 0x39}, {0x2D, 0x0C}, {0x2E, 0x0D}, {0x2F, 0x1A},
    {0x30, 0x1B}, {0x31, 0x2B}, {0x33, 0x27}, {0x34, 0x28},
    {0x35, 0x29}, {0x36, 0x33}, {0x37, 0x34}, {0x38, 0x35},
    {0x39, 0x3A},
    {0x3A, 0x3B}, {0x3B, 0x3C}, {0x3C, 0x3D}, {0x3D, 0x3E},
    {0x3E, 0x3F}, {0x3F, 0x40}, {0x40, 0x41}, {0x41, 0x42},
    {0x42, 0x43}, {0x43, 0x44}, {0x44, 0x57}, {0x45, 0x58},
    {0x47, 0x46},
    {0x49, 0x52}, {0x4A, 0x47}, {0x4B, 0x49}, {0x4C, 0x53},
    {0x4D, 0x4F}, {0x4E, 0x51}, {0x4F, 0x4D}, {0x50, 0x4B},
    {0x51, 0x50}, {0x52, 0x48}, {0x53, 0x45},
    {0x54, 0x35}, {0x55, 0x37}, {0x56, 0x4A}, {0x57, 0x4E},
    {0x58, 0x1C},
    {0x59, 0x4F}, {0x5A, 0x50}, {0x5B, 0x51}, {0x5C, 0x4B},
    {0x5D, 0x4C}, {0x5E, 0x4D}, {0x5F, 0x47}, {0x60, 0x48},
    {0x61, 0x49}, {0x62, 0x52}, {0x63, 0x53}, {0x64, 0x56},
    {0x65, 0x5D}, {0xE3, 0x5B}, {0xE7, 0x5C},
};

static uint8 usage_to_scancode(uint8 usage) {
    for (uint32 i = 0; i < sizeof(kbd_usage_to_scancode) / 2; i++) {
        if (kbd_usage_to_scancode[i][0] == usage) {
            return kbd_usage_to_scancode[i][1];
        }
    }
    return 0;
}

static int usage_needs_e0(uint8 usage) {
    switch (usage) {
        case 0x49: case 0x4A: case 0x4B: case 0x4C:
        case 0x4D: case 0x4E: case 0x4F: case 0x50:
        case 0x51: case 0x52: case 0x54: case 0x58:
        case 0x65: case 0xE3: case 0xE7:
            return 1;
        default:
            return 0;
    }
}

static uint8 modifier_to_scancode(uint8 bit) {
    switch (bit) {
        case 0: return 0x1D;   /* left ctrl  */
        case 1: return 0x2A;   /* left shift */
        case 2: return 0x38;   /* left alt   */
        case 3: return 0x5B;   /* left win (extended) */
        case 4: return 0x1D;   /* right ctrl (extended) */
        case 5: return 0x36;   /* right shift */
        case 6: return 0x38;   /* right alt (extended) */
        case 7: return 0x5C;   /* right win  */
    }
    return 0;
}

static int modifier_needs_e0(uint8 bit) {
    return bit == 3u || bit == 4u || bit == 6u || bit == 7u;
}

static void xhci_key_scancode(int scancode) {
    keyboard_process_scancode_source(scancode, INPUT_SOURCE_XHCI);
}

/* --------------------------------------------------- HID report descriptors */
static uint32 hid_read_le(const uint8* p, uint32 n) {
    uint32 v = 0;
    for (uint32 i = 0; i < n; i++) {
        v |= ((uint32)p[i]) << (8u * i);
    }
    return v;
}

static sint32 hid_item_signed(uint32 v, uint32 n) {
    if (n == 1) return (sint32)(sint8)(v & 0xFFu);
    if (n == 2) return (sint32)(sint16)(v & 0xFFFFu);
    return (sint32)v;
}

static hid_mouse_layout_t* hid_layout_get(usb_dev_t* d, uint8 report_id,
                                          uint8 uses_report_id) {
    for (uint32 i = 0; i < HID_MAX_MOUSE_REPORTS; i++) {
        hid_mouse_layout_t* L = &d->mouse_layouts[i];
        if (L->used && L->uses_report_id == uses_report_id &&
            L->report_id == report_id) {
            return L;
        }
    }
    for (uint32 i = 0; i < HID_MAX_MOUSE_REPORTS; i++) {
        hid_mouse_layout_t* L = &d->mouse_layouts[i];
        if (!L->used) {
            memzero(L, sizeof(*L));
            L->used = 1;
            L->report_id = report_id;
            L->uses_report_id = uses_report_id;
            return L;
        }
    }
    return 0;
}

static int hid_parse_mouse_report(usb_dev_t* d, const uint8* desc, uint32 len) {
    uint32 usage_page = 0;
    sint32 logical_min = 0;
    uint32 report_size = 0;
    uint32 report_count = 0;
    uint8 report_id = 0;
    uint8 uses_report_id = 0;

    uint32 usages[8];
    uint8 usage_pages[8];
    uint32 n_usages = 0;
    uint32 usage_min = 0, usage_max = 0;
    uint8 usage_min_page = 0;
    uint8 has_usage_min = 0, has_usage_max = 0;

    memzero(d->mouse_layouts, sizeof(d->mouse_layouts));
    d->report_layout_valid = 0;

    uint32 i = 0;
    while (i < len) {
        uint8 prefix = desc[i++];
        if (prefix == 0xFE) {                 /* long item */
            if (i + 2 > len) break;
            uint8 dsize = desc[i];
            i += 2;
            if (i + dsize > len) break;
            i += dsize;
            continue;
        }
        uint32 bsize = prefix & 0x3u;
        if (bsize == 3) bsize = 4;
        uint32 btype = (prefix >> 2) & 0x3u;
        uint32 btag = (prefix >> 4) & 0xFu;
        if (i + bsize > len) break;
        uint32 v = hid_read_le(desc + i, bsize);
        i += bsize;

        if (btype == 1) {                     /* global item */
            if (btag == 0x0) {
                usage_page = v & 0xFFFFu;
            } else if (btag == 0x1) {
                logical_min = hid_item_signed(v, bsize);
            } else if (btag == 0x7) {
                report_size = v;
            } else if (btag == 0x8) {
                report_id = (uint8)(v & 0xFFu);
                uses_report_id = 1;
            } else if (btag == 0x9) {
                report_count = v;
            }
        } else if (btype == 2) {              /* local item */
            if (btag == 0x0) {
                uint8 page = (uint8)(usage_page & 0xFFu);
                uint32 usage = v & 0xFFFFu;
                if (bsize == 4) {
                    page = (uint8)((v >> 16) & 0xFFu);
                }
                if (n_usages < 8) {
                    usages[n_usages] = usage;
                    usage_pages[n_usages] = page;
                    n_usages++;
                }
            } else if (btag == 0x1) {
                usage_min = v & 0xFFFFu;
                usage_min_page = (bsize == 4)
                    ? (uint8)((v >> 16) & 0xFFu)
                    : (uint8)(usage_page & 0xFFu);
                has_usage_min = 1;
            } else if (btag == 0x2) {
                usage_max = v & 0xFFFFu;
                has_usage_max = 1;
            }
        } else if (btype == 0) {              /* main item */
            if (btag == 0x8 && report_size > 0 && report_size <= 32 &&
                report_count > 0 && report_count <= 256) {
                hid_mouse_layout_t* L =
                    hid_layout_get(d, report_id, uses_report_id);
                if (L) {
                    for (uint32 j = 0; j < report_count; j++) {
                        uint8 page = 0;
                        uint32 usage = 0;
                        if (n_usages > 0) {
                            uint32 idx = j < n_usages ? j : (n_usages - 1u);
                            page = usage_pages[idx];
                            usage = usages[idx];
                        } else if (has_usage_min) {
                            usage = usage_min + j;
                            if (has_usage_max && usage > usage_max) {
                                usage = usage_max;
                            }
                            page = usage_min_page;
                        }
                        uint32 bit = L->bit_pos + j * report_size;
                        if (page == 0x09u && usage >= 1u) {
                            if (!L->has_buttons) {
                                L->has_buttons = 1;
                                L->btn_bit = bit;
                                L->btn_size = (uint8)report_size;
                                L->btn_count = (uint8)(report_count > 16u
                                                       ? 16u : report_count);
                            }
                        } else if (page == 0x01u) {
                            if (usage == 0x30u && !L->has_x) {
                                L->has_x = 1;
                                L->x_bit = bit;
                                L->x_size = (uint8)report_size;
                                L->x_signed = logical_min < 0 ? 1u : 0u;
                            } else if (usage == 0x31u && !L->has_y) {
                                L->has_y = 1;
                                L->y_bit = bit;
                                L->y_size = (uint8)report_size;
                                L->y_signed = logical_min < 0 ? 1u : 0u;
                            } else if (usage == 0x38u && !L->has_wheel) {
                                L->has_wheel = 1;
                                L->wheel_bit = bit;
                                L->wheel_size = (uint8)report_size;
                                L->wheel_signed = logical_min < 0 ? 1u : 0u;
                            }
                        }
                    }
                    uint32 advance = report_size * report_count;
                    if (advance > 0x100000u) advance = 0x100000u;
                    L->bit_pos += advance;
                    if (L->bit_pos > L->payload_bits) {
                        L->payload_bits = L->bit_pos;
                    }
                }
            }
            /* Locals are cleared after every main item. */
            n_usages = 0;
            has_usage_min = 0;
            has_usage_max = 0;
        }
    }

    for (uint32 k = 0; k < HID_MAX_MOUSE_REPORTS; k++) {
        hid_mouse_layout_t* L = &d->mouse_layouts[k];
        if (L->used && L->has_x && L->has_y) {
            d->report_layout_valid = 1;
            return 1;
        }
    }
    memzero(d->mouse_layouts, sizeof(d->mouse_layouts));
    return 0;
}

static uint32 hid_extract_bits(const uint8* data, uint32 len,
                               uint32 bit, uint32 size) {
    uint32 v = 0;
    for (uint32 i = 0; i < size && i < 32u; i++) {
        uint32 b = bit + i;
        uint32 byte = b >> 3;
        if (byte >= len) break;
        if ((data[byte] >> (b & 7u)) & 1u) {
            v |= (1u << i);
        }
    }
    return v;
}

static sint32 hid_extract_field(const uint8* data, uint32 len, uint32 bit,
                                uint32 size, uint8 is_signed) {
    uint32 v = hid_extract_bits(data, len, bit, size);
    if (is_signed && size > 0 && size < 32 &&
        (v & (1u << (size - 1u)))) {
        v |= ~((1u << size) - 1u);
    }
    return (sint32)v;
}

static int hid_field_fits(uint32 bit, uint32 size, uint32 payload_len) {
    if (size == 0 || size > 32 || payload_len == 0) return 0;
    uint32 last = bit + size - 1u;
    if (last < bit) return 0;
    return (last >> 3) < payload_len;
}

/* Signed 12-bit sign extension for packed HID mouse coordinates. */
static inline int16_t sign_extend_12(uint16_t v) {
    return (v & 0x800u) ? (int16_t)(v | 0xF000u) : (int16_t)v;
}

static int hid_decode_boot8(const uint8* data, uint32 len,
                            hid_mouse_report_t* out) {
    if (!data || !out || len < 3u) return 0;
    memzero(out, sizeof(*out));
    out->buttons = data[0] & 0x07u;
    out->dx = (sint32)(sint8)data[1];
    out->dy = (sint32)(sint8)data[2];
    out->wheel = (len >= 4u) ? (sint32)(sint8)data[3] : 0;
    return 1;
}

/* Native 4-byte packed form: [buttons, X12/Y12 packed little-endian]. */
static int hid_decode_packed12(const uint8* p, uint32 plen,
                               hid_mouse_report_t* out) {
    if (!p || !out || plen < 4u) return 0;
    memzero(out, sizeof(*out));
    out->buttons = p[0] & 0x07u;
    uint16 xraw = (uint16)p[1] | ((uint16)(p[2] & 0x0Fu) << 8);
    uint16 yraw = (uint16)(p[2] >> 4) | ((uint16)p[3] << 4);
    out->dx = (sint32)sign_extend_12(xraw);
    out->dy = (sint32)sign_extend_12(yraw);
    out->wheel = (plen >= 5u) ? (sint32)(sint8)p[4] : 0;
    return 1;
}

/* Native 16-bit little-endian form: [buttons, X16, Y16, (wheel)]. */
static int hid_decode_le16(const uint8* p, uint32 plen,
                           hid_mouse_report_t* out) {
    if (!p || !out || plen < 5u) return 0;
    memzero(out, sizeof(*out));
    out->buttons = p[0] & 0x07u;
    uint16 xraw = (uint16)p[1] | ((uint16)p[2] << 8);
    uint16 yraw = (uint16)p[3] | ((uint16)p[4] << 8);
    out->dx = (sint32)(int16_t)xraw;
    out->dy = (sint32)(int16_t)yraw;
    out->wheel = (plen >= 6u) ? (sint32)(sint8)p[5] : 0;
    return 1;
}

static const hid_mouse_layout_t* hid_pick_layout(
    const hid_mouse_layout_t* layouts, uint32 nlayouts,
    const uint8* data, uint32 len) {
    if (!layouts || !data || len == 0) return 0;
    for (uint32 i = 0; i < nlayouts; i++) {
        const hid_mouse_layout_t* L = &layouts[i];
        if (L->used && L->uses_report_id && data[0] == L->report_id) {
            return L;
        }
    }
    for (uint32 i = 0; i < nlayouts; i++) {
        const hid_mouse_layout_t* L = &layouts[i];
        if (L->used && !L->uses_report_id) {
            return L;
        }
    }
    return 0;
}

static uint32 hid_layout_wire_len(const hid_mouse_layout_t* L) {
    if (!L || !L->used) return 0;
    uint32 bits = L->payload_bits;
    uint32 end;
    if (L->has_x) {
        end = L->x_bit + L->x_size;
        if (end > bits) bits = end;
    }
    if (L->has_y) {
        end = L->y_bit + L->y_size;
        if (end > bits) bits = end;
    }
    if (L->has_wheel) {
        end = L->wheel_bit + L->wheel_size;
        if (end > bits) bits = end;
    }
    if (L->has_buttons) {
        uint32 count = L->btn_count ? (uint32)L->btn_count : 1u;
        end = L->btn_bit + (uint32)L->btn_size * count;
        if (end > bits) bits = end;
    }
    if (bits == 0) return 0;
    return ((bits + 7u) / 8u) + (L->uses_report_id ? 1u : 0u);
}

static int hid_layout_is_boot8(const hid_mouse_layout_t* L) {
    if (!L || !L->used || !L->has_x || !L->has_y) return 0;
    if (L->uses_report_id) return 0;
    if (L->x_size != 8u || L->y_size != 8u ||
        L->x_bit != 8u || L->y_bit != 16u) {
        return 0;
    }
    if (L->has_wheel &&
        (L->wheel_size != 8u || L->wheel_bit != 24u)) {
        return 0;
    }
    if (L->has_buttons && (L->btn_bit != 0u || L->btn_size != 1u)) {
        return 0;
    }
    return 1;
}

static int hid_decode_layout(const hid_mouse_layout_t* L,
                             const uint8* data, uint32 len,
                             hid_mouse_report_t* out) {
    if (!L || !L->used || !L->has_x || !L->has_y || !data || !out ||
        len == 0) {
        return 0;
    }
    uint32 off = 0;
    if (L->uses_report_id) {
        if (data[0] != L->report_id) return 0;
        off = 1;
    }
    if (len <= off) return 0;
    const uint8* payload = data + off;
    uint32 plen = len - off;
    if (!hid_field_fits(L->x_bit, L->x_size, plen) ||
        !hid_field_fits(L->y_bit, L->y_size, plen)) {
        return 0;
    }
    memzero(out, sizeof(*out));

    sint32 dx = 0;
    sint32 dy = 0;
    if (L->x_size == 12u && L->y_size == 12u) {
        uint16 xraw = (uint16)hid_extract_bits(payload, plen, L->x_bit, 12u);
        uint16 yraw = (uint16)hid_extract_bits(payload, plen, L->y_bit, 12u);
        dx = L->x_signed ? (sint32)sign_extend_12(xraw) : (sint32)xraw;
        dy = L->y_signed ? (sint32)sign_extend_12(yraw) : (sint32)yraw;
    } else if (L->x_size == 16u && L->y_size == 16u &&
               (L->x_bit & 7u) == 0u && (L->y_bit & 7u) == 0u) {
        uint16 xraw = (uint16)hid_extract_bits(payload, plen, L->x_bit, 16u);
        uint16 yraw = (uint16)hid_extract_bits(payload, plen, L->y_bit, 16u);
        dx = L->x_signed ? (sint32)(int16_t)xraw : (sint32)xraw;
        dy = L->y_signed ? (sint32)(int16_t)yraw : (sint32)yraw;
    } else {
        dx = hid_extract_field(payload, plen, L->x_bit, L->x_size,
                               L->x_signed);
        dy = hid_extract_field(payload, plen, L->y_bit, L->y_size,
                               L->y_signed);
    }
    out->dx = dx;
    out->dy = dy;

    if (L->has_wheel &&
        hid_field_fits(L->wheel_bit, L->wheel_size, plen)) {
        out->wheel = hid_extract_field(payload, plen, L->wheel_bit,
                                       L->wheel_size, L->wheel_signed);
    }
    if (L->has_buttons) {
        if (L->btn_size == 1u) {
            for (uint32 k = 0; k < L->btn_count && k < 3u; k++) {
                if (hid_extract_bits(payload, plen, L->btn_bit + k, 1u)) {
                    out->buttons |= (1u << k);
                }
            }
        } else if (L->btn_size <= 16u &&
                   hid_field_fits(L->btn_bit, L->btn_size, plen)) {
            uint32 raw = hid_extract_bits(payload, plen, L->btn_bit,
                                          L->btn_size);
            out->buttons = raw & 0x07u;
        }
    }
    return 1;
}

static int hid_decode_native_fallback(const uint8* data, uint32 len,
                                      uint8 boot_protocol,
                                      hid_mouse_report_t* out) {
    if (!data || !out || len == 0) return 0;
    if (len == 3u) return hid_decode_boot8(data, len, out);
    if (len == 4u) {
        if (boot_protocol) return hid_decode_boot8(data, len, out);
        return hid_decode_packed12(data, len, out);
    }
    if (len == 5u) {
        /* Report ID + 4-byte packed12, or buttons + two 16-bit LE axes. */
        if (data[0] >= 1u && data[0] <= 8u && (data[1] & 0xF8u) == 0u) {
            return hid_decode_packed12(data + 1u, len - 1u, out);
        }
        return hid_decode_le16(data, len, out);
    }
    if (len == 6u || len == 7u) {
        /* Report ID + buttons + 16-bit LE X/Y (+ optional wheel). */
        if (data[0] >= 1u && data[0] <= 16u && (data[1] & 0xF8u) == 0u) {
            return hid_decode_le16(data + 1u, len - 1u, out);
        }
        return hid_decode_le16(data, len, out);
    }
    if (len > 7u) {
        if (data[0] >= 1u && data[0] <= 16u && (data[1] & 0xF8u) == 0u) {
            return hid_decode_le16(data + 1u, len - 1u, out);
        }
        return hid_decode_le16(data, len, out);
    }
    return 0;
}

static int hid_decode_mouse_report(const hid_mouse_layout_t* layouts,
                                   uint32 nlayouts, uint8 boot_protocol,
                                   uint8 layout_valid, const uint8* data,
                                   uint32 len, hid_mouse_report_t* out) {
    if (!data || !out || len == 0) return 0;
    memzero(out, sizeof(*out));

    const hid_mouse_layout_t* L = 0;
    if (layout_valid) {
        L = hid_pick_layout(layouts, nlayouts, data, len);
    }

    if (boot_protocol) {
        if (len == 3u) return hid_decode_boot8(data, len, out);
        if (len == 4u) {
            if (L) {
                if (hid_layout_is_boot8(L)) {
                    return hid_decode_boot8(data, len, out);
                }
                if (hid_layout_wire_len(L) == 4u &&
                    hid_decode_layout(L, data, len, out)) {
                    return 1;
                }
            }
            return hid_decode_boot8(data, len, out);
        }
    }

    if (L) {
        if (hid_decode_layout(L, data, len, out)) return 1;
        if (layout_valid) return 0;
    } else if (layout_valid && !boot_protocol) {
        return 0;
    }
    return hid_decode_native_fallback(data, len, boot_protocol, out);
}

static void hid_log_append(char* out, uint32 cap, uint32* pos, const char* s) {
    while (*s && *pos + 1u < cap) {
        out[(*pos)++] = *s++;
    }
}

static void hid_log_hex2(char* out, uint32 cap, uint32* pos, uint8 v) {
    static const char hex[] = "0123456789abcdef";
    if (*pos + 1u < cap) out[(*pos)++] = hex[(v >> 4) & 0xFu];
    if (*pos + 1u < cap) out[(*pos)++] = hex[v & 0xFu];
}

static void hid_log_dec(char* out, uint32 cap, uint32* pos, sint32 v) {
    char tmp[12];
    uint32 n = 0;
    uint32 u;
    if (v < 0) {
        if (*pos + 1u < cap) out[(*pos)++] = '-';
        u = (uint32)(-v);
    } else {
        u = (uint32)v;
    }
    if (u == 0) {
        if (*pos + 1u < cap) out[(*pos)++] = '0';
        return;
    }
    while (u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    }
    while (n) {
        if (*pos + 1u < cap) out[(*pos)++] = tmp[--n];
    }
}

static void hid_log_mouse_move(const uint8* data, uint32 len,
                               sint32 dx, sint32 dy) {
    if (dx == 0 && dy == 0) return;
    char out[256];
    uint32 pos = 0;
    uint32 cap = sizeof(out);
    hid_log_append(out, cap, &pos, "[xHCI] mouse raw=");
    uint32 n = len > 64u ? 64u : len;
    for (uint32 i = 0; i < n; i++) {
        hid_log_hex2(out, cap, &pos, data[i]);
    }
    hid_log_append(out, cap, &pos, " dx=");
    hid_log_dec(out, cap, &pos, dx);
    hid_log_append(out, cap, &pos, " dy=");
    hid_log_dec(out, cap, &pos, dy);
    hid_log_append(out, cap, &pos, "\n");
    out[pos] = '\0';
    debug_print(out);
}

static void hid_emit_mouse(sint32 dx, sint32 dy_screen_down,
                           uint32 buttons, sint32 wheel) {
    if (dx > 127) dx = 127;
    if (dx < -127) dx = -127;
    if (dy_screen_down > 127) dy_screen_down = 127;
    if (dy_screen_down < -127) dy_screen_down = -127;
    if (wheel > 127) wheel = 127;
    if (wheel < -127) wheel = -127;

    /* PS/2-style pipeline: sign bits in b0, delta bytes signed, Y positive-up
     * (the input manager negates it back to screen-down). */
    sint32 ps_dy = -dy_screen_down;
    uint8 b0 = (uint8)(buttons & 0x07u) | 0x08u;
    uint8 dx8 = (uint8)(sint8)dx;
    uint8 dy8 = (uint8)(sint8)ps_dy;
    if (dx8 & 0x80u) b0 |= 0x10u;
    if (dy8 & 0x80u) b0 |= 0x20u;
    mouse_process_report_with_wheel(b0, dx8, dy8, wheel, INPUT_SOURCE_XHCI);
}

static void hid_report(usb_dev_t* d, uint8* data, uint32 len) {
    if (!d || d->state != DEV_READY) return;

    if (d->is_keyboard && len >= 8) {
        for (uint32 bit = 0; bit < 8; bit++) {
            uint8 now = (data[0] >> bit) & 1;
            uint8 was = (d->kbd_prev[0] >> bit) & 1;
            if (now != was) {
                uint8 sc = modifier_to_scancode((uint8)bit);
                if (sc) {
                    if (modifier_needs_e0((uint8)bit)) {
                        xhci_key_scancode(0xE0);
                    }
                    xhci_key_scancode(now ? sc : (sc | 0x80));
                }
            }
        }
        for (uint32 i = 2; i < 8; i++) {
            uint8 u = data[i];
            uint8 prev_u = d->kbd_prev[i];
            if (prev_u != 0 && prev_u != u) {
                uint8 sc = usage_to_scancode(prev_u);
                if (sc) {
                    if (usage_needs_e0(prev_u)) {
                        xhci_key_scancode(0xE0);
                    }
                    xhci_key_scancode(sc | 0x80);
                }
            }
        }
        for (uint32 i = 2; i < 8; i++) {
            uint8 u = data[i];
            if (u != 0 && u != d->kbd_prev[i]) {
                uint8 sc = usage_to_scancode(u);
                if (sc) {
                    if (usage_needs_e0(u)) {
                        xhci_key_scancode(0xE0);
                    }
                    xhci_key_scancode(sc);
                }
            }
        }
        for (uint32 i = 0; i < 8; i++) d->kbd_prev[i] = data[i];
    } else if (d->is_mouse) {
        hid_mouse_report_t rep;
        if (!hid_decode_mouse_report(d->mouse_layouts,
                                     HID_MAX_MOUSE_REPORTS,
                                     d->boot_protocol,
                                     d->report_layout_valid,
                                     data, len, &rep)) {
            return;
        }
        /* USB HID Y is positive-down for both native and boot reports. */
        hid_log_mouse_move(data, len, rep.dx, rep.dy);
        hid_emit_mouse(rep.dx, rep.dy, rep.buttons, rep.wheel);
    }
}

/* --------------------------------------------------- context builders */
static uint32 ep0_mps_for_speed(uint8 speed) {
    switch (speed) {
        case 1: return 8;     /* full speed  */
        case 2: return 8;     /* low speed   */
        case 3: return 64;    /* high speed  */
        case 4:
        case 5:
        case 6:
        case 7: return 512;   /* super speed */
        default: return 8;
    }
}

static void build_address_ctx(xhci_ctrl_t* c, usb_dev_t* d) {
    uint8* in = c->in_ctx[d->slot - 1];
    uint32 cs = c->cs;
    memzero(in, MAX_CTX_SIZE);

    uint32 mps = d->ep0_mps ? (uint32)d->ep0_mps : ep0_mps_for_speed(d->speed);
    uint32* icc = (uint32*)in;
    icc[1] = 0x3u;                                  /* add slot + EP0 */
    uint32* sc = (uint32*)(in + cs);
    sc[0] = ((uint32)d->speed << 20) | (1u << 27);  /* speed, route 0, ctx entries=1 */
    sc[1] = ((uint32)d->port << 16);                /* root hub port  */
    uint32* ep0 = (uint32*)(in + 2 * cs);
    ep0[0] = 0;
    /* type=control, CErr=3, max packet size [31:16] */
    ep0[1] = (4u << 3) | (3u << 1) | (mps << 16);
    uint64 ep0_ring_phys = phys64(&d->ep0_ring.trbs[0]);
    ep0[2] = ((uint32)ep0_ring_phys & ~0xFu) | 1u;
    ep0[3] = (uint32)(ep0_ring_phys >> 32);
    ep0[4] = 8;
}

/* Interval encoding in endpoint contexts: period = 2^Interval * 125us.
 * HS/SS descriptors carry the exponent directly (bInterval = 1..16);
 * FS/LS descriptors carry milliseconds (1..255), so convert with fls(b*8)-1. */
static uint32 endpoint_interval_exp(uint8 speed, uint8 raw) {
    uint32 bi = raw ? (uint32)raw : 1u;
    if (speed >= 3) {                       /* high speed / super speed */
        if (bi > 16u) bi = 16u;
        return bi - 1u;
    }
    uint32 v = bi * 8u;
    uint32 fls = 0;
    while (v) {
        fls++;
        v >>= 1;
    }
    if (fls > 0) fls--;
    if (fls < 3u) fls = 3u;
    if (fls > 10u) fls = 10u;
    return fls;
}

static void build_eval_ctx(xhci_ctrl_t* c, usb_dev_t* d) {
    uint8* in = c->in_ctx[d->slot - 1];
    uint8* out = c->dev_ctx[d->slot - 1];
    uint32 cs = c->cs;
    memzero(in, MAX_CTX_SIZE);

    uint32* icc = (uint32*)in;
    icc[0] = 0;                                     /* drop none */
    icc[1] = 0x2u;                                  /* add EP0 only */
    /* Device context: slot at 0, EP0 at 1*cs. */
    uint32* sc_in = (uint32*)(in + cs);
    uint32* sc_out = (uint32*)out;
    for (uint32 k = 0; k < cs / 4u; k++) sc_in[k] = sc_out[k];
    uint32* ep_in = (uint32*)(in + 2 * cs);
    uint32* ep_out = (uint32*)(out + cs);
    for (uint32 k = 0; k < cs / 4u; k++) ep_in[k] = ep_out[k];
    ep_in[0] &= ~0x7u;                              /* EP state must be 0 */
    ep_in[1] &= ~(0xFFFFu << 16);
    ep_in[1] |= ((uint32)d->ep0_new_mps << 16);
}

static void build_config_ep_ctx(xhci_ctrl_t* c, usb_dev_t* d) {
    uint8* in = c->in_ctx[d->slot - 1];
    uint8* out = c->dev_ctx[d->slot - 1];
    uint32 cs = c->cs;
    uint32 epid = d->ep_in_epid;
    if (epid == 0 || epid > 31) return;
    memzero(in, MAX_CTX_SIZE);

    uint32* icc = (uint32*)in;
    /* Configure EP add flags: bit0 = slot ctx, bit(epid) = endpoint ctx */
    icc[1] = 0x1u | (1u << epid);
    uint32* sc = (uint32*)(in + cs);
    uint32* sc_out = (uint32*)out;
    for (uint32 k = 0; k < cs / 4u; k++) sc[k] = sc_out[k];
    sc[0] &= ~(0x1Fu << 27);
    sc[0] |= ((uint32)epid << 27);                  /* context entries */
    /* Input context endpoint offsets: EP0 at 2*cs, EP DCI at (DCI+1)*cs. */
    uint32* ep = (uint32*)(in + (epid + 1u) * cs);
    uint32 iv = endpoint_interval_exp(d->speed, d->ep_in_interval);
    ep[0] = (iv & 0xFFu) << 16;                     /* interval */
    /* type=interrupt IN, CErr=3, max packet size */
    ep[1] = (7u << 3) | (3u << 1) | ((uint32)d->ep_in_mps << 16);
    uint64 epin_ring_phys = phys64(&d->epin_ring.trbs[0]);
    ep[2] = ((uint32)epin_ring_phys & ~0xFu) | 1u;
    ep[3] = (uint32)(epin_ring_phys >> 32);
    ep[4] = ((uint32)d->ep_in_mps << 16) | (uint32)d->ep_in_mps;
}

static void maybe_disable_ps2(usb_dev_t* d) {
    if (!g_ps2_disabled && (d->is_keyboard || d->is_mouse)) {
        outportb(0x64, 0xAD);   /* disable PS/2 keyboard port */
        outportb(0x64, 0xA7);   /* disable PS/2 mouse port    */
        g_ps2_disabled = 1;
        xhci_debug("USB: PS/2 ports disabled\n");
    }
}

/* -------------------------------------------------- command scheduling */
static void ctrl_post_commands(xhci_ctrl_t* c) {
    if (c->cmd_pending != CMD_NONE) return;

    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        usb_dev_t* d = &c->devs[i];
        if (d->state == DEV_WAIT_SLOT && d->slot == 0) {
            c->cmd_pending = CMD_ENABLE_SLOT;
            c->cmd_dev_idx = (uint8)i;
            c->cmd_started = g_poll_count;
            xhci_debug("USB: enable slot for port ");
            xhci_debug_hex(d->port);
            xhci_debug("\n");
            cmd_post(c, 0, 0, (TRB_TYPE_ENABLE_SLOT << TRB_TYPE_SHIFT));
            return;
        }
        if (d->state == DEV_WAIT_ADDR_REQ && d->slot >= 1) {
            build_address_ctx(c, d);
            memzero(c->dev_ctx[d->slot - 1], MAX_DEV_CTX_SIZE);
            c->dcbaa[d->slot] = phys64(c->dev_ctx[d->slot - 1]);
            c->cmd_pending = CMD_ADDRESS_DEV;
            c->cmd_dev_idx = (uint8)i;
            c->cmd_started = g_poll_count;
            d->state = DEV_WAIT_ADDR;
            xhci_debug("USB: address device slot ");
            xhci_debug_hex(d->slot);
            xhci_debug(" speed=");
            xhci_debug_hex(d->speed);
            xhci_debug(" port=");
            xhci_debug_hex(d->port);
            xhci_debug("\n");
            cmd_post(c, phys64(c->in_ctx[d->slot - 1]), 0,
                     ((uint32)d->slot << 24) |
                     (TRB_TYPE_ADDRESS_DEV << TRB_TYPE_SHIFT));
            return;
        }
        if (d->state == DEV_WAIT_CONFIG_REQ && d->slot >= 1) {
            build_config_ep_ctx(c, d);
            c->cmd_pending = CMD_CONFIG_EP;
            c->cmd_dev_idx = (uint8)i;
            c->cmd_started = g_poll_count;
            d->state = DEV_WAIT_CONFIG_EP;
            cmd_post(c, phys64(c->in_ctx[d->slot - 1]), 0,
                     ((uint32)d->slot << 24) |
                     (TRB_TYPE_CONFIG_EP << TRB_TYPE_SHIFT));
            return;
        }
        if (d->state == DEV_WAIT_EVAL_REQ && d->slot >= 1) {
            build_eval_ctx(c, d);
            c->cmd_pending = CMD_EVAL_CONTEXT;
            c->cmd_dev_idx = (uint8)i;
            c->cmd_started = g_poll_count;
            d->state = DEV_WAIT_EVAL;
            xhci_debug("USB: evaluate context slot ");
            xhci_debug_hex(d->slot);
            xhci_debug(" mps=");
            xhci_debug_hex(d->ep0_new_mps);
            xhci_debug("\n");
            cmd_post(c, phys64(c->in_ctx[d->slot - 1]), 0,
                     ((uint32)d->slot << 24) |
                     (TRB_TYPE_EVAL_CONTEXT << TRB_TYPE_SHIFT));
            return;
        }
    }
}

static void cmd_complete(xhci_ctrl_t* c, uint32 cc, uint32 slot) {
    uint8 pending = c->cmd_pending;
    uint8 idx = c->cmd_dev_idx;
    c->cmd_pending = CMD_NONE;
    if (pending == CMD_NONE || idx >= MAX_SLOTS) return;
    usb_dev_t* d = &c->devs[idx];

    if (cc != 1) {
        xhci_debug("USB: command failed cc=");
        xhci_debug_hex(cc);
        xhci_debug("\n");
        if (d->state != DEV_EMPTY) d->state = DEV_FAILED;
        return;
    }

    switch (pending) {
        case CMD_ENABLE_SLOT:
            if (d->state != DEV_WAIT_SLOT) return;
            if (slot < 1 || slot > MAX_SLOTS || slot > c->max_slots) {
                d->state = DEV_FAILED;
                return;
            }
            d->slot = (uint8)slot;
            d->state = DEV_WAIT_ADDR_REQ;
            xhci_debug("USB: slot ");
            xhci_debug_hex(d->slot);
            xhci_debug(" enabled\n");
            break;
        case CMD_ADDRESS_DEV:
            if (d->state != DEV_WAIT_ADDR) return;
            (void)slot;
            memzero(c->desc_buf[d->slot - 1], 512);
            d->state = DEV_WAIT_DEVDESC;
            ep0_transfer(c, d, 0x80, 0x06, 0x0100, 0, 8,
                         c->desc_buf[d->slot - 1]);
            break;
        case CMD_EVAL_CONTEXT:
            if (d->state != DEV_WAIT_EVAL) return;
            (void)slot;
            d->ep0_mps = d->ep0_new_mps;
            d->ep0_new_mps = 0;
            memzero(c->desc_buf[d->slot - 1], 512);
            d->state = DEV_WAIT_CFG_HDR;
            ep0_transfer(c, d, 0x80, 0x06, 0x0200, 0, 9,
                         c->desc_buf[d->slot - 1]);
            break;
        case CMD_CONFIG_EP:
            if (d->state != DEV_WAIT_CONFIG_EP) return;
            (void)slot;
            d->state = DEV_READY;
            arm_interrupt_ep(c, d);
            if (d->is_keyboard) xhci_debug("USB: keyboard READY\n");
            if (d->is_mouse) xhci_debug("USB: mouse READY\n");
            maybe_disable_ps2(d);
            break;
    }
}

static void begin_mouse_report_desc(xhci_ctrl_t* c, usb_dev_t* d) {
    if (d->is_mouse && d->hid_desc_len > 0 && d->slot >= 1) {
        uint32 rlen = d->hid_desc_len;
        if (rlen > 512) rlen = 512;
        memzero(c->desc_buf[d->slot - 1], 512);
        d->state = DEV_WAIT_REPORTDESC;
        ep0_transfer(c, d, 0x81, 0x06, 0x2200, d->iface, rlen,
                     c->desc_buf[d->slot - 1]);
    } else {
        d->state = DEV_WAIT_CONFIG_REQ;
    }
}

/* -------------------------------------------------- event ring handling */
static void handle_ep0_done(xhci_ctrl_t* c, usb_dev_t* d, uint32 cc) {
    if (cc != 1 && cc != 13) {          /* success or short packet */
        xhci_debug("USB: EP0 error cc=");
        xhci_debug_hex(cc);
        xhci_debug(" state=");
        xhci_debug_hex(d->state);
        xhci_debug("\n");
        if (d->state == DEV_WAIT_SETPROTO) {
            /* Boot-protocol request can fail on odd devices; fall back to
             * fetching and parsing the HID report descriptor instead. */
            d->boot_protocol = 0;
            xhci_debug("USB: SET_PROTOCOL failed cc=");
            xhci_debug_hex(cc);
            xhci_debug("\n");
            begin_mouse_report_desc(c, d);
        } else if (d->state == DEV_WAIT_REPORTDESC) {
            xhci_debug("USB: report descriptor fetch failed cc=");
            xhci_debug_hex(cc);
            xhci_debug("; using fallback layout\n");
            d->report_layout_valid = 0;
            memzero(d->mouse_layouts, sizeof(d->mouse_layouts));
            d->state = DEV_WAIT_CONFIG_REQ;
        } else {
            d->state = DEV_FAILED;
        }
        return;
    }

    uint8* desc = c->desc_buf[d->slot - 1];
    switch (d->state) {
        case DEV_WAIT_DEVDESC: {
            uint32 code = desc[7];
            uint32 target = 0;
            if (d->speed >= 4 && code == 9) {
                target = 512;
            } else if (code == 8 || code == 16 || code == 32 || code == 64) {
                target = code;
            }
            if (!target) {
                xhci_debug("USB: bad EP0 max packet ");
                xhci_debug_hex(code);
                xhci_debug("\n");
                d->state = DEV_FAILED;
                break;
            }
            if (target != (uint32)d->ep0_mps) {
                d->ep0_new_mps = (uint16)target;
                d->state = DEV_WAIT_EVAL_REQ;
                xhci_debug("USB: EP0 max packet update ");
                xhci_debug_hex(target);
                xhci_debug("\n");
                break;
            }
            memzero(desc, 512);
            d->state = DEV_WAIT_CFG_HDR;
            ep0_transfer(c, d, 0x80, 0x06, 0x0200, 0, 9, desc);
            break;
        }
        case DEV_WAIT_CFG_HDR: {
            uint32 total = desc[2] | ((uint32)desc[3] << 8);
            if (!total || total > 512) total = 128;
            d->desc_len = (uint16)total;
            d->config_value = desc[5] ? desc[5] : 1;
            xhci_debug("USB: config total len ");
            xhci_debug_hex(total);
            xhci_debug("\n");
            d->state = DEV_WAIT_DESC_FULL;
            ep0_transfer(c, d, 0x80, 0x06, 0x0200, 0, total, desc);
            break;
        }
        case DEV_WAIT_DESC_FULL: {
            uint32 limit = d->desc_len;
            if (limit > 512) limit = 512;
            uint32 i = 0;
            d->is_keyboard = d->is_mouse = 0;
            d->proto = 0;
            d->iface = 0;
            d->iface_subclass = 0;
            d->iface_boot = 0;
            d->ep_in_epid = 0;
            d->ep_in_mps = 0;
            d->ep_in_interval = 0;
            d->hid_desc_len = 0;
            d->boot_protocol = 0;
            d->report_layout_valid = 0;
            d->armed_len = 0;
            memzero(d->mouse_layouts, sizeof(d->mouse_layouts));

            /* Keep HID descriptor and endpoint selection scoped to a single
             * HID interface, and only treat subclass 1 as boot-capable. */
            uint8 cur_valid = 0;
            uint8 cur_iface = 0;
            uint8 cur_subclass = 0;
            uint8 cur_proto = 0;
            uint8 cur_boot = 0;
            uint16 cur_hid_len = 0;
            uint8 found = 0;
            while (i + 2 <= limit && desc[i] != 0) {
                uint8 len = desc[i];
                uint8 dtype = desc[i + 1];
                if (len < 2 || i + len > limit) break;
                if (dtype == 0x04 && len >= 9) {          /* interface */
                    cur_iface = desc[i + 2];
                    uint8 cls = desc[i + 5];
                    cur_subclass = desc[i + 6];
                    cur_proto = desc[i + 7];
                    cur_valid = (cls == 0x03u &&
                                 (cur_proto == 1u || cur_proto == 2u));
                    cur_boot = (cur_valid && cur_subclass == 1u);
                    cur_hid_len = 0;
                } else if (dtype == 0x21 && len >= 9 && cur_valid) {
                    if (desc[i + 5] >= 1u && desc[i + 6] == 0x22u) {
                        uint16 wl = (uint16)((uint32)desc[i + 7] |
                                             ((uint32)desc[i + 8] << 8));
                        if (wl) cur_hid_len = wl;
                    }
                } else if (dtype == 0x05 && len >= 7 && cur_valid) {
                    uint8 ep_addr = desc[i + 2];
                    uint8 ep_attr = desc[i + 3];
                    uint32 ep_mps = (uint32)desc[i + 4] |
                                    ((uint32)desc[i + 5] << 8);
                    ep_mps &= 0x7FFu;
                    uint8 ep_int = desc[i + 6];
                    if ((ep_addr & 0x80u) &&
                        ((ep_attr & 0x03u) == 0x03u)) {
                        d->proto = cur_proto;
                        d->iface = cur_iface;
                        d->iface_subclass = cur_subclass;
                        d->iface_boot = cur_boot;
                        d->is_keyboard = (cur_proto == 1u);
                        d->is_mouse = (cur_proto == 2u);
                        d->hid_desc_len = cur_hid_len;
                        d->ep_in_epid =
                            (uint8)(((ep_addr & 0x0Fu) * 2u) + 1u);
                        if (ep_mps > 64u) ep_mps = 64u;
                        if (ep_mps < 4u) ep_mps = 4u;
                        d->ep_in_mps = (uint8)ep_mps;
                        d->ep_in_interval = ep_int ? ep_int : 10u;
                        found = 1;
                        break;
                    }
                }
                i += len;
            }
            if (!found) {
                d->state = DEV_FAILED;
                xhci_debug("USB: no HID int IN endpoint found\n");
                break;
            }
            d->state = DEV_WAIT_SETCONF;
            ep0_transfer(c, d, 0x00, 0x09,
                         (uint32)(d->config_value ? d->config_value : 1),
                         0, 0, 0);                              /* SET_CONFIGURATION */
            break;
        }
        case DEV_WAIT_SETCONF:
            if (d->iface_boot) {
                d->state = DEV_WAIT_SETPROTO;
                ep0_transfer(c, d, 0x21, 0x0B, 0x0000, d->iface, 0, 0);
            } else {
                xhci_debug("USB: HID interface not boot subclass\n");
                begin_mouse_report_desc(c, d);
            }
            break;
        case DEV_WAIT_SETPROTO:
            d->boot_protocol = 1;
            xhci_debug("USB: HID boot protocol selected\n");
            /* Also parse the native descriptor for mice so Report IDs and
             * 12/16-bit native formats remain identifiable. */
            begin_mouse_report_desc(c, d);
            break;
        case DEV_WAIT_REPORTDESC: {
            uint32 rlen = d->hid_desc_len;
            if (rlen > 512) rlen = 512;
            if (hid_parse_mouse_report(d, desc, rlen)) {
                xhci_debug("USB: mouse report descriptor parsed\n");
            } else {
                xhci_debug("USB: mouse report descriptor parse failed; "
                           "using fallback layout\n");
            }
            d->state = DEV_WAIT_CONFIG_REQ;
            break;
        }
        default:
            break;
    }
}

static void evt_process(xhci_ctrl_t* c) {
    uint32 processed = 0;
    for (;;) {
        trb_t* e = &c->evt_ring[c->evt_dequeue];
        if (((e->control & TRB_CYCLE) ? 1u : 0u) != c->evt_cycle) {
            break;
        }
        uint32 type = (e->control >> TRB_TYPE_SHIFT) & TRB_TYPE_MASK;
        uint32 cc = (e->status >> 24) & 0xFFu;
        uint32 slot = (e->control >> 24) & 0xFFu;
        processed++;

        if (type == EVT_TYPE_PORT) {
            uint32 port = (e->p1 >> 24) & 0xFFu;
            if (port >= 1 && port <= c->max_ports && port < 128) {
                uint32 psc = rd_ops(c, XHCI_PORTSC(port));
                if (psc & PORTSC_CHANGE) {
                    wr_ops(c, XHCI_PORTSC(port),
                           portsc_neutral(psc) | (psc & PORTSC_CHANGE));
                }
            }
        } else if (type == EVT_TYPE_CMD) {
            cmd_complete(c, cc, slot);
        } else if (type == EVT_TYPE_TRANSFER) {
            uint32 ep = (e->control >> 16) & 0x1Fu;   /* EP Context Index [20:16] */
            usb_dev_t* d = dev_for_slot(c, slot);
            if (d) {
                if (ep == 1) {
                    handle_ep0_done(c, d, cc);
                } else if (d->ep_in_epid && ep == d->ep_in_epid &&
                           d->state == DEV_READY) {
                    if (cc == 1 || cc == 13) {
                        uint32 rlen = d->armed_len ? d->armed_len : 8u;
                        uint32 residual = e->status & 0xFFFFFFu;
                        uint32 xfer_len = residual <= rlen
                            ? rlen - residual : rlen;
                        if (xfer_len > 0) {
                            hid_report(d, c->report_buf[d->slot - 1],
                                       xfer_len);
                        }
                    }
                    d->epin_outstanding = 0;
                    if (d->state == DEV_READY) arm_interrupt_ep(c, d);
                }
            }
        }

        c->evt_dequeue++;
        if (c->evt_dequeue == EVT_RING_SIZE) {
            c->evt_dequeue = 0;
            c->evt_cycle ^= 1;
        }
        if (processed > 200) break;
    }
    uint64 evt_deq_phys = phys64(&c->evt_ring[c->evt_dequeue]);
    wr64_reg(c->rts, XHCI_RTS_ERDP(0),
             (evt_deq_phys & ~0xFULL) | 0x8ULL);
    kick_flush(c);
}

/* -------------------------------------------------- port state machine */
static void port_reset_success(usb_dev_t* d, uint32 psc) {
    d->reset_active = 0;
    d->reset_wpr = 0;
    d->reset_attempts = 0;
    d->reset_delay = 0;
    d->reset_polls = 0;
    d->reset_wpr_polls = 0;
    d->speed = (uint8)((psc & PORTSC_SPEED_MASK) >> PORTSC_SPEED_SHIFT);
    d->slot = 0;
    d->ep0_mps = (uint16)ep0_mps_for_speed(d->speed);
    d->ep0_new_mps = 0;
    ring_reset(&d->ep0_ring);
    ring_reset(&d->epin_ring);
    d->state = DEV_WAIT_SLOT;
}

static void handle_port_reset(xhci_ctrl_t* c, usb_dev_t* d, uint32 port, uint32 psc) {
    if (psc & PORTSC_PR) {
        d->reset_polls++;
        if (d->reset_polls > 2000) {             /* > 2 s at 1 kHz polling */
            d->state = DEV_FAILED;
            xhci_debug("USB: port reset stuck, port ");
            xhci_debug_hex(port);
            xhci_debug("\n");
        }
        return;
    }

    if (d->reset_wpr) {
        if (psc & PORTSC_PED) {
            port_reset_success(d, psc);
            xhci_debug("USB: port ");
            xhci_debug_hex(port);
            xhci_debug(" warm reset complete speed=");
            xhci_debug_hex(d->speed);
            xhci_debug("\n");
            return;
        }
        d->reset_wpr_polls++;
        if (d->reset_wpr_polls <= 1000) return;  /* ~1 s wait for PED */
        d->reset_wpr = 0;
        d->reset_active = 0;
        if (d->reset_attempts >= 4) {
            d->state = DEV_FAILED;
            xhci_debug("USB: warm reset failed, port ");
            xhci_debug_hex(port);
            xhci_debug("\n");
            return;
        }
        d->reset_delay = 50;
        return;
    }

    if (d->reset_active) {
        d->reset_active = 0;
        if (psc & PORTSC_PED) {
            port_reset_success(d, psc);
            xhci_debug("USB: port ");
            xhci_debug_hex(port);
            xhci_debug(" reset complete speed=");
            xhci_debug_hex(d->speed);
            xhci_debug("\n");
            return;
        }
        /* reset finished but port did not enable: retry */
        if (d->reset_attempts >= 4) {
            d->state = DEV_FAILED;
            xhci_debug("USB: port reset failed, port ");
            xhci_debug_hex(port);
            xhci_debug("\n");
            return;
        }
        d->reset_delay = 50;                     /* ~50 ms before retry */
        return;
    }

    if (d->reset_delay) {
        d->reset_delay--;
        return;
    }

    /* Port already enabled (e.g. left enabled by firmware/handoff). */
    if (psc & PORTSC_PED) {
        port_reset_success(d, psc);
        xhci_debug("USB: port already enabled ");
        xhci_debug_hex(port);
        xhci_debug(" speed=");
        xhci_debug_hex(d->speed);
        xhci_debug("\n");
        return;
    }

    d->reset_attempts++;
    if (d->reset_attempts > 4) {
        d->state = DEV_FAILED;
        return;
    }

    uint32 reset_bit = PORTSC_PR;
    uint8 warm = 0;
    if (c->port_usb3[port]) {
        reset_bit = PORTSC_WPR;                 /* warm reset for USB3 */
        warm = 1;
    }
    xhci_debug("USB: reset port ");
    xhci_debug_hex(port);
    xhci_debug(warm ? " (warm)\n" : "\n");
    wr_ops(c, XHCI_PORTSC(port), portsc_neutral(psc) | reset_bit);
    d->reset_active = 1;
    d->reset_polls = 0;
    d->reset_wpr = warm;
    d->reset_wpr_polls = 0;
}

static void ctrl_poll(xhci_ctrl_t* c) {
    evt_process(c);

    if (c->cmd_pending != CMD_NONE &&
        (uint32)(g_poll_count - c->cmd_started) > 3000) {
        xhci_debug("USB: command timeout type=");
        xhci_debug_hex(c->cmd_pending);
        xhci_debug("\n");
        if (c->cmd_dev_idx < MAX_SLOTS) {
            usb_dev_t* td = &c->devs[c->cmd_dev_idx];
            if (td->state != DEV_EMPTY) td->state = DEV_FAILED;
        }
        c->cmd_pending = CMD_NONE;
    }

    ctrl_post_commands(c);

    /* re-kick EP0 rings waiting for completion (defensive: a kick can be
     * dropped if the controller was busy when it was rung) */
    if (g_poll_count % 8 == 0) {
        for (uint32 i = 0; i < MAX_SLOTS; i++) {
            usb_dev_t* d = &c->devs[i];
            if (d->slot && (d->state == DEV_WAIT_DEVDESC ||
                            d->state == DEV_WAIT_CFG_HDR ||
                            d->state == DEV_WAIT_DESC_FULL ||
                            d->state == DEV_WAIT_SETCONF ||
                            d->state == DEV_WAIT_SETPROTO ||
                            d->state == DEV_WAIT_REPORTDESC)) {
                wr32(c->db, d->slot * 4, 1);
            }
        }
    }

    /* Direct port scan: devices connected at controller start may never
     * produce a Port Status Change event, so scan PORTSC ourselves. */
    for (uint32 port = 1; port <= c->max_ports && port < 128; port++) {
        uint32 psc = rd_ops(c, XHCI_PORTSC(port));
        uint32 change = psc & PORTSC_CHANGE;
        if (change) {
            wr_ops(c, XHCI_PORTSC(port), portsc_neutral(psc) | change);
            psc = rd_ops(c, XHCI_PORTSC(port));
        }

        if (c->has_ppc) {
            if (!(psc & PORTSC_PP)) {
                wr_ops(c, XHCI_PORTSC(port), portsc_neutral(psc) | PORTSC_PP);
                c->port_pwr_polls[port] = 0;
                psc = rd_ops(c, XHCI_PORTSC(port));
                c->portsc_snap[port] = psc;
                continue;
            }
            if (c->port_pwr_polls[port] < 100) {  /* power-good settle */
                c->port_pwr_polls[port]++;
                c->portsc_snap[port] = psc;
                continue;
            }
        }

        usb_dev_t* d = dev_for_port(c, port);
        if (!(psc & PORTSC_CCS)) {
            if (d) clear_dev(d);
            c->portsc_snap[port] = psc;
            continue;
        }

        if (!d) {
            d = alloc_dev(c, port);
            if (!d) {
                c->portsc_snap[port] = psc;
                continue;
            }
        }

        if (d->state == DEV_WAIT_RESET) {
            handle_port_reset(c, d, port, psc);
        }
        c->portsc_snap[port] = psc;
    }

    c->last_sts = rd_ops(c, XHCI_USBSTS);
    c->last_cmd = rd_ops(c, XHCI_USBCMD);
    if (c->last_sts & XHCI_USBSTS_HCE) c->diag |= DIAG_HCE;
    if (c->last_sts & XHCI_USBSTS_HSE) c->diag |= DIAG_HSE;
}

/* ----------------------------------------------------------- init / poll */
static void setup_controller(xhci_ctrl_t* c) {
    if (c->diag & DIAG_BAR) {
        xhci_debug("USB: xHCI BAR invalid or I/O\n");
        return;
    }

    uint16 pci_cmd = pci_read_word(c->bus, c->dev, c->func, PCI_COMMAND);
    pci_write_word(c->bus, c->dev, c->func, PCI_COMMAND,
                   pci_cmd | PCI_CMD_MEMORY | PCI_CMD_BUS_MASTER);

    uint64 bar_base = c->bar & ~0xFFFULL;
    uint64 bar_page_off = c->bar & (PAGE_SIZE - 1u);
    /* Map the first page uncached before touching any capability register. */
    if (mmio_map_phys(bar_base, PAGE_SIZE, PAGE_WRITE) == 0) {
        c->diag |= DIAG_MAP;
        xhci_debug("USB: xHCI MMIO first page map failed BAR=");
        xhci_debug_hex64(c->bar);
        xhci_debug("\n");
        return;
    }

    volatile uint8* probe = (volatile uint8*)(uintptr_t)c->bar;
    uint32 caplen = probe[0] & 0xFFu;
    uint32 hcs1 = rd32(probe, XHCI_HCSPARAMS1);
    uint32 hcc = rd32(probe, XHCI_HCCPARAMS1);
    uint32 db_off = rd32(probe, XHCI_DBOFF);
    uint32 rts_off = rd32(probe, XHCI_RTSOFF);

    uint32 max_ports = (hcs1 >> 24) & 0xFFu;
    if (max_ports > 127) max_ports = 127;
    uint32 max_slots = hcs1 & 0xFFu;
    if (max_slots > MAX_SLOTS) max_slots = MAX_SLOTS;
    uint32 xecp_off = ((hcc >> 16) & 0xFFFFu) * 4u;

    if (caplen < 0x20u || caplen >= PAGE_SIZE ||
        max_ports == 0 || max_slots == 0 ||
        db_off == 0 || rts_off == 0) {
        c->diag |= DIAG_MAP;
        xhci_debug("USB: xHCI MMIO offsets invalid\n");
        return;
    }

    uint64 ops_end = (uint64)caplen + XHCI_PORTSC_BASE + (uint64)max_ports * 16u;
    uint64 rts_end = (uint64)rts_off + 0x40u;
    uint64 db_end = (uint64)db_off + ((uint64)max_slots + 1u) * 4u;
    uint64 ecp_end = xecp_off ? ((uint64)xecp_off + PAGE_SIZE) : 0u;
    uint64 need = ops_end;
    if (rts_end > need) need = rts_end;
    if (db_end > need) need = db_end;
    if (ecp_end > need) need = ecp_end;
    if (need > XHCI_MMIO_MAX) {
        c->diag |= DIAG_MAP;
        xhci_debug("USB: xHCI MMIO range too large\n");
        return;
    }
    uint64 map_size =
        (bar_page_off + need + PAGE_SIZE - 1u) & ~((uint64)PAGE_SIZE - 1u);
    uint64 mapped = mmio_map_phys(bar_base, map_size, PAGE_WRITE);
    if (mapped != bar_base) {
        c->diag |= DIAG_MAP;
        xhci_debug("USB: xHCI MMIO map failed BAR=");
        xhci_debug_hex64(c->bar);
        xhci_debug(" size=");
        xhci_debug_hex64(map_size);
        xhci_debug("\n");
        return;
    }
    uint64 pte = get_pte(c->bar);
    if ((pte & (PAGE_PRESENT | PAGE_PCD | PAGE_PWT)) !=
        (PAGE_PRESENT | PAGE_PCD | PAGE_PWT)) {
        c->diag |= DIAG_MAP;
        xhci_debug("USB: xHCI MMIO PTE missing uncached flags\n");
        return;
    }

    c->mmio = (volatile uint8*)(uintptr_t)c->bar;
    c->caplen = caplen;
    c->map_bytes = map_size;
    c->ops = c->mmio + caplen;
    c->rts = c->mmio + rts_off;
    c->db = c->mmio + db_off;
    c->max_slots = max_slots;
    c->max_ports = max_ports;
    c->hccparams1 = hcc;
    c->has_csz = (hcc & (1u << 2)) ? 1 : 0;
    c->has_ppc = (hcc & (1u << 3)) ? 1 : 0;
    c->cs = c->has_csz ? 64 : 32;
    c->initialized = 1;

    xhci_debug("USB: xHCI ");
    xhci_debug_hex((((uint32)c->bus) << 8) | (((uint32)c->dev) << 3) | c->func);
    xhci_debug(" BAR=");
    xhci_debug_hex64(c->bar);
    xhci_debug(" map=");
    xhci_debug_hex64(map_size);
    xhci_debug(" ports=");
    xhci_debug_hex(max_ports);
    xhci_debug(" slots=");
    xhci_debug_hex(max_slots);
    xhci_debug(" cs=");
    xhci_debug_hex(c->cs);
    xhci_debug(" RTSOFF=");
    xhci_debug_hex(rts_off);
    xhci_debug(" DBOFF=");
    xhci_debug_hex(db_off);
    xhci_debug("\n");

    /* claim the controller from the BIOS before touching op registers */
    xhci_parse_ext_caps(c);

    if (xhci_reset_controller(c) != 0) {
        snapshot_status(c);
        return;
    }

    /* command ring: link TRB at the end, producer cycle state = 1 */
    memzero(c->cmd_ring, sizeof(c->cmd_ring));
    trb_set_ptr(&c->cmd_ring[CMD_RING_SIZE - 1], phys64(&c->cmd_ring[0]));
    c->cmd_ring[CMD_RING_SIZE - 1].control =
        (TRB_TYPE_LINK << TRB_TYPE_SHIFT) | TRB_TOGGLE_CYCLE | TRB_CYCLE;
    c->cmd_enqueue = 0;
    c->cmd_pcs = 1;

    memzero(c->evt_ring, sizeof(c->evt_ring));
    c->evt_dequeue = 0;
    c->evt_cycle = 1;
    memzero(c->dcbaa, sizeof(c->dcbaa));
    c->cmd_pending = CMD_NONE;
    c->cmd_dev_idx = 0;
    c->kick_count = 0;

    for (uint32 i = 0; i < MAX_SLOTS; i++) {
        usb_dev_t* d = &c->devs[i];
        d->state = DEV_EMPTY;
        d->slot = 0;
        d->port = 0;
        d->speed = 0;
        d->is_keyboard = 0;
        d->is_mouse = 0;
        d->proto = 0;
        d->ep_in_epid = 0;
        d->ep_in_mps = 0;
        d->ep_in_interval = 0;
        d->ep0_mps = 0;
        d->ep0_new_mps = 0;
        d->config_value = 0;
        d->iface = 0;
        d->iface_subclass = 0;
        d->iface_boot = 0;
        d->epin_outstanding = 0;
        d->reset_active = 0;
        d->reset_wpr = 0;
        d->reset_attempts = 0;
        d->reset_delay = 0;
        d->reset_polls = 0;
        d->reset_wpr_polls = 0;
        d->desc_len = 0;
        d->hid_desc_len = 0;
        d->boot_protocol = 0;
        d->report_layout_valid = 0;
        d->armed_len = 0;
        memzero(d->mouse_layouts, sizeof(d->mouse_layouts));
        for (uint32 k = 0; k < 8; k++) d->kbd_prev[k] = 0;
        ring_reset(&d->ep0_ring);
        ring_reset(&d->epin_ring);
    }
    for (uint32 i = 0; i < 128; i++) {
        c->port_pwr_polls[i] = 0;
        c->portsc_snap[i] = 0;
    }

    /* 64-bit registers are written low + high with the real high dword of
     * each DMA address, so nothing relies on buffers living below 4 GiB. */
    wr64_reg(c->ops, XHCI_DCBAAP, phys64(c->dcbaa) & ~0x3FULL);
    wr64_reg(c->ops, XHCI_CRCR, (phys64(c->cmd_ring) & ~0x3FULL) | 1ULL);

    wr_rts(c, XHCI_RTS_ERSTSZ(0), 1);
    c->erst_entry[0] = phys64(c->evt_ring);
    c->erst_entry[1] = EVT_RING_SIZE;
    wr64_reg(c->rts, XHCI_RTS_ERSTBA(0), phys64(c->erst_entry) & ~0x3FULL);
    wr64_reg(c->rts, XHCI_RTS_ERDP(0), phys64(&c->evt_ring[0]) & ~0xFULL);

    wr_ops(c, XHCI_CONFIG, c->max_slots & 0xFFu);
    uint32 cmd = rd_ops(c, XHCI_USBCMD);
    wr_ops(c, XHCI_USBCMD, (cmd & ~XHCI_USBCMD_HCRST) | XHCI_USBCMD_RS);
    uint32 guard = 2000000;
    while ((rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_HCH) && guard--) { }
    if (rd_ops(c, XHCI_USBSTS) & XHCI_USBSTS_HCH) {
        c->diag |= DIAG_RUN;
        snapshot_status(c);
        xhci_debug("USB: controller did not start\n");
        return;
    }
    c->running = 1;
    snapshot_status(c);
    xhci_debug("USB: controller running, polling ports\n");
}

void usb_xhci_init(void) {
    g_ctrl_count = 0;

    /* Scan ALL buses/functions for xHCI class 0x0C0330 controllers. */
    for (uint32 bus = 0; bus < 256 && g_ctrl_count < MAX_CTRLS; bus++) {
        for (uint32 dev = 0; dev < 32 && g_ctrl_count < MAX_CTRLS; dev++) {
            uint32 v = pci_read_long((uint8)bus, (uint8)dev, 0, 0x00);
            if ((v & 0xFFFFu) == 0xFFFFu) continue;
            uint32 hdr = (pci_read_long((uint8)bus, (uint8)dev, 0, 0x0C) >> 16) & 0xFFu;
            uint32 nfunc = (hdr & 0x80u) ? 8u : 1u;
            uint32 cls0 = 0;
            for (uint32 func = 0; func < nfunc && g_ctrl_count < MAX_CTRLS; func++) {
                if (func == 0) {
                    cls0 = pci_read_long((uint8)bus, (uint8)dev, 0, 0x08);
                } else {
                    uint32 vf = pci_read_long((uint8)bus, (uint8)dev,
                                              (uint8)func, 0x00);
                    if ((vf & 0xFFFFu) == 0xFFFFu) continue;
                    cls0 = pci_read_long((uint8)bus, (uint8)dev,
                                         (uint8)func, 0x08);
                }
                uint32 cls = cls0 >> 8;
                if ((cls & 0xFFFFFFu) != 0x0C0330u) continue;

                xhci_ctrl_t* c = &g_ctrls[g_ctrl_count];
                c->bus = (uint8)bus;
                c->dev = (uint8)dev;
                c->func = (uint8)func;
                c->diag = 0;
                c->bar = 0;
                c->mmio = 0;
                c->ops = 0;
                c->rts = 0;
                c->db = 0;
                c->caplen = 0;
                c->map_bytes = 0;
                c->max_slots = 0;
                c->max_ports = 0;
                c->initialized = 0;
                c->running = 0;

                uint64 bar = 0;
                if (pci_read_bar64((uint8)bus, (uint8)dev, (uint8)func,
                                   0, &bar) != 0) {
                    c->diag |= DIAG_BAR;          /* I/O or invalid BAR */
                } else {
                    c->bar = bar;
                }
                g_ctrl_count++;
            }
        }
    }

    if (g_ctrl_count == 0) {
        xhci_debug("USB: no xHCI controller found\n");
        return;
    }

    /* Bring up every controller independently and keep them all running. */
    for (uint32 i = 0; i < g_ctrl_count; i++) {
        setup_controller(&g_ctrls[i]);
    }
}

int usb_xhci_selftest(void) {
    /* Pure decoder checks; no controller or hardware access. */
    static usb_dev_t dummy;
    hid_mouse_report_t r;

    if (sign_extend_12(0x7FFu) != 2047 ||
        sign_extend_12(0x800u) != -2048 ||
        sign_extend_12(0xFFFu) != -1) {
        debug_print("XHCI: decoder selftest FAIL sign_extend_12\n");
        return -1;
    }

    const uint8 boot_pkt[3] = { 0x02u, 0x05u, 0xFBu };
    if (!hid_decode_boot8(boot_pkt, 3, &r) ||
        r.buttons != 2 || r.dx != 5 || r.dy != -5) {
        debug_print("XHCI: decoder selftest FAIL boot8\n");
        return -1;
    }

    const uint8 p12_pkt[4] = { 0x01u, 0x34u, 0xEFu, 0x7Fu };
    if (!hid_decode_packed12(p12_pkt, 4, &r) ||
        r.buttons != 1 || r.dx != -204 || r.dy != 2046) {
        debug_print("XHCI: decoder selftest FAIL packed12\n");
        return -1;
    }

    const uint8 le16_pkt[5] = { 0x03u, 0xFEu, 0xFFu, 0x05u, 0x00u };
    if (!hid_decode_le16(le16_pkt, 5, &r) ||
        r.buttons != 3 || r.dx != -2 || r.dy != 5) {
        debug_print("XHCI: decoder selftest FAIL le16\n");
        return -1;
    }

    /* Report ID 1, 3 buttons + 5 pad bits, then two signed 12-bit axes. */
    static const uint8 desc[] = {
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
        0x85, 0x01,
        0x09, 0x01, 0xA1, 0x00,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
        0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
        0x95, 0x01, 0x75, 0x05, 0x81, 0x03,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
        0x16, 0x00, 0xF8, 0x26, 0xFF, 0x07,
        0x75, 0x0C, 0x95, 0x02, 0x81, 0x06,
        0xC0, 0xC0
    };
    memzero(&dummy, sizeof(dummy));
    if (!hid_parse_mouse_report(&dummy, desc, sizeof(desc)) ||
        !dummy.report_layout_valid || !dummy.mouse_layouts[0].used ||
        dummy.mouse_layouts[0].report_id != 1 ||
        dummy.mouse_layouts[0].uses_report_id != 1) {
        debug_print("XHCI: decoder selftest FAIL parse report id\n");
        return -1;
    }

    const uint8 native_pkt[5] = { 0x01u, 0x01u, 0xFFu, 0xEFu, 0xFFu };
    if (!hid_decode_mouse_report(dummy.mouse_layouts,
                                 HID_MAX_MOUSE_REPORTS, 0, 1,
                                 native_pkt, 5, &r) ||
        r.buttons != 1 || r.dx != -1 || r.dy != -2) {
        debug_print("XHCI: decoder selftest FAIL native report id\n");
        return -1;
    }
    const uint8 other_id[5] = { 0x02u, 0x01u, 0xFFu, 0xEFu, 0xFFu };
    if (hid_decode_mouse_report(dummy.mouse_layouts,
                                HID_MAX_MOUSE_REPORTS, 0, 1,
                                other_id, 5, &r)) {
        debug_print("XHCI: decoder selftest FAIL report id filter\n");
        return -1;
    }
    if (!hid_decode_mouse_report(dummy.mouse_layouts,
                                 HID_MAX_MOUSE_REPORTS, 1, 1,
                                 boot_pkt, 3, &r) ||
        r.dx != 5 || r.dy != -5) {
        debug_print("XHCI: decoder selftest FAIL boot priority\n");
        return -1;
    }
    if (!hid_decode_mouse_report(0, 0, 0, 0, p12_pkt, 4, &r) ||
        r.dx != -204 || r.dy != 2046) {
        debug_print("XHCI: decoder selftest FAIL fallback packed12\n");
        return -1;
    }

    debug_print("XHCI: decoder selftest PASS\n");
    return 0;
}

void usb_poll(void) {
    g_poll_count++;
    for (uint32 i = 0; i < g_ctrl_count; i++) {
        xhci_ctrl_t* c = &g_ctrls[i];
        if (c->initialized && c->running) {
            ctrl_poll(c);
        } else if (c->initialized && c->ops && (g_poll_count % 64 == 0)) {
            snapshot_status(c);
        }
    }
}

/* --------------------------------------------------------- on-screen status */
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

static void status_put_dec(char* buf, uint32 size, uint32* pos, uint32 v) {
    char tmp[11];
    uint32 n = 0;
    if (v == 0) {
        status_putc(buf, size, pos, '0');
        return;
    }
    while (v && n < 10) {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n) status_putc(buf, size, pos, tmp[--n]);
}

static void status_put_hex2(char* buf, uint32 size, uint32* pos, uint32 v) {
    static const char hex[] = "0123456789abcdef";
    status_putc(buf, size, pos, hex[(v >> 4) & 0xFu]);
    status_putc(buf, size, pos, hex[v & 0xFu]);
}

static void status_put_hex8(char* buf, uint32 size, uint32* pos, uint32 v) {
    static const char hex[] = "0123456789abcdef";
    for (uint32 i = 0; i < 8; i++) {
        uint32 shift = (7u - i) * 4u;
        status_putc(buf, size, pos, hex[(v >> shift) & 0xFu]);
    }
}

static void status_put_hex64(char* buf, uint32 size, uint32* pos, uint64 v) {
    static const char hex[] = "0123456789abcdef";
    for (uint32 i = 0; i < 16; i++) {
        uint32 shift = (15u - i) * 4u;
        status_putc(buf, size, pos, hex[(v >> shift) & 0xFu]);
    }
}

static void build_status_text(char* buf, uint32 size) {
    uint32 pos = 0;
    uint32 active = 0, rdy = 0, kbd = 0, mse = 0;

    for (uint32 i = 0; i < g_ctrl_count; i++) {
        xhci_ctrl_t* c = &g_ctrls[i];
        if (c->initialized && c->running) active++;
        for (uint32 j = 0; j < MAX_SLOTS; j++) {
            usb_dev_t* d = &c->devs[j];
            if (d->state == DEV_READY) {
                rdy++;
                if (d->is_keyboard) kbd++;
                if (d->is_mouse) mse++;
            }
        }
    }

    status_puts(buf, size, &pos, "[xHCI] ctrls=");
    status_put_dec(buf, size, &pos, g_ctrl_count);
    status_puts(buf, size, &pos, " active=");
    status_put_dec(buf, size, &pos, active);
    status_puts(buf, size, &pos, " rdy=");
    status_put_dec(buf, size, &pos, rdy);
    status_puts(buf, size, &pos, " kbd=");
    status_put_dec(buf, size, &pos, kbd);
    status_puts(buf, size, &pos, " mse=");
    status_put_dec(buf, size, &pos, mse);
    status_putc(buf, size, &pos, '\n');

    for (uint32 i = 0; i < g_ctrl_count; i++) {
        xhci_ctrl_t* c = &g_ctrls[i];
        status_putc(buf, size, &pos, 'C');
        status_put_dec(buf, size, &pos, i);
        status_putc(buf, size, &pos, ' ');
        status_put_hex2(buf, size, &pos, c->bus);
        status_putc(buf, size, &pos, ':');
        status_put_hex2(buf, size, &pos, c->dev);
        status_putc(buf, size, &pos, '.');
        status_put_hex2(buf, size, &pos, c->func);
        status_puts(buf, size, &pos, " P=");
        status_put_dec(buf, size, &pos, c->max_ports);
        status_puts(buf, size, &pos, " STS=0x");
        status_put_hex8(buf, size, &pos, c->last_sts);
        status_puts(buf, size, &pos, " CMD=0x");
        status_put_hex8(buf, size, &pos, c->last_cmd);
        status_puts(buf, size, &pos, " BAR=0x");
        status_put_hex64(buf, size, &pos, c->bar);
        status_puts(buf, size, &pos, " F=");

        char flags[16];
        uint32 fp = 0;
        if (c->diag & DIAG_BAR) flags[fp++] = 'B';
        if (c->diag & DIAG_MAP) flags[fp++] = 'M';
        if (c->diag & DIAG_HANDOFF) flags[fp++] = 'L';
        if (c->diag & DIAG_HCRST) flags[fp++] = 'R';
        if (c->diag & DIAG_CNR) flags[fp++] = 'C';
        if (c->diag & DIAG_HALT) flags[fp++] = 'H';
        if (c->diag & DIAG_RUN) flags[fp++] = 'S';
        if (c->diag & DIAG_HCE) flags[fp++] = 'E';
        if (c->diag & DIAG_HSE) flags[fp++] = 'X';
        if (fp == 0) {
            if (!c->initialized) {
                flags[fp++] = '?';
            } else {
                flags[fp++] = 'o';
                flags[fp++] = 'k';
            }
        }
        flags[fp] = '\0';
        status_puts(buf, size, &pos, flags);
        status_putc(buf, size, &pos, '\n');
    }

    uint32 port_lines = 0;
    uint32 skipped = 0;
    for (uint32 pass = 0; pass < 2; pass++) {
        for (uint32 ci = 0; ci < g_ctrl_count; ci++) {
            xhci_ctrl_t* c = &g_ctrls[ci];
            if (c->max_ports == 0) continue;
            for (uint32 port = 1; port <= c->max_ports && port < 128; port++) {
                uint32 psc = c->portsc_snap[port];
                uint32 ccs = (psc & PORTSC_CCS) ? 1u : 0u;
                uint32 ped = (psc & PORTSC_PED) ? 1u : 0u;
                uint32 pr = (psc & PORTSC_PR) ? 1u : 0u;
                uint32 pls = (psc & PORTSC_PLS_MASK) >> PORTSC_PLS_SHIFT;
                uint32 pp = (psc & PORTSC_PP) ? 1u : 0u;
                uint32 sp = (psc & PORTSC_SPEED_MASK) >> PORTSC_SPEED_SHIFT;

                if (pass == 0) {
                    if (!ccs) continue;
                } else {
                    if (ccs) continue;
                    uint32 nonbase = ped ||
                                     (c->has_ppc && !pp) ||
                                     (pls != 5);
                    if (!nonbase) continue;
                }
                if (port_lines >= MAX_PORT_LINES) {
                    skipped++;
                    continue;
                }
                status_putc(buf, size, &pos, 'C');
                status_put_dec(buf, size, &pos, ci);
                status_puts(buf, size, &pos, " p");
                status_put_dec(buf, size, &pos, port);
                status_puts(buf, size, &pos, " CCS=");
                status_put_dec(buf, size, &pos, ccs);
                status_puts(buf, size, &pos, " PED=");
                status_put_dec(buf, size, &pos, ped);
                status_puts(buf, size, &pos, " PR=");
                status_put_dec(buf, size, &pos, pr);
                status_puts(buf, size, &pos, " PLS=");
                status_put_dec(buf, size, &pos, pls);
                status_puts(buf, size, &pos, " PP=");
                status_put_dec(buf, size, &pos, pp);
                status_puts(buf, size, &pos, " SP=");
                status_put_dec(buf, size, &pos, sp);
                status_putc(buf, size, &pos, '\n');
                port_lines++;
            }
        }
    }
    if (skipped) {
        status_puts(buf, size, &pos, "ports +");
        status_put_dec(buf, size, &pos, skipped);
        status_puts(buf, size, &pos, " more\n");
    }
    buf[pos] = '\0';
}

static int status_text_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static void status_text_copy(char* dst, const char* src, uint32 cap) {
    uint32 i = 0;
    while (i + 1 < cap && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Status text is rebuilt here and mirrored to serial on change. Diagnostics
 * stay serial-only; nothing is drawn on the desktop. */
static char g_usb_status_text[4096];
static char g_usb_status_prev[4096];
static uint32 g_usb_status_version;

void usb_draw_status(void) {
    build_status_text(g_usb_status_text, sizeof(g_usb_status_text));
    if (!status_text_eq(g_usb_status_text, g_usb_status_prev)) {
        status_text_copy(g_usb_status_prev, g_usb_status_text,
                         sizeof(g_usb_status_prev));
        debug_print(g_usb_status_text);    /* mirror status changes to serial */
        g_usb_status_version++;
        if (g_usb_status_version == 0) {
            g_usb_status_version = 1;
        }
    }
}

const char* usb_get_status_text(void) {
    return g_usb_status_text;
}

uint32 usb_get_status_version(void) {
    return g_usb_status_version;
}
