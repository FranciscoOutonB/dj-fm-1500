/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 Francisco Outón */
/* A USB drive on the FM-1's port while it is a host (plat_usb_host): USB mass storage, bulk-only transport, SCSI
 * commands (READ CAPACITY, READ(10): reading only), 512-byte sectors. Device only; included by app.c after the
 * platform, so felucca-bsp's USB host (chip/usb_host.c, with patches/0001-usb-host-other-class.patch) is in scope:
 * its enumeration offers us each device that is not MIDI (app_usb_other); we take a drive, and from then on the main
 * loop drives it on host EP1 (TIMER5 leaves the SIE alone: uh.run stays 0). A drive that stops answering sets
 * uh.fault: the BSP resets the bus and enumerates again (a hub, the drive behind it).
 *
 * The main loop blocks while it reads (about 1 ms a sector at full speed); the network has its own task and the
 * packets keep their time meanwhile. */

static struct {
    uint8_t dev, ep_in, ep_out, mps_in, mps_out, iface;
    uint8_t ready;                       /* READ CAPACITY answered: msc_read works */
    uint8_t tries;
    uint32_t tag, blocks, bsize, fails, stalls;
    uint8_t phase;
    uint32_t t_ms;
    uint32_t offers;                     /* devices offered by the BSP's enumeration (not MIDI) */
    char diag[28];                       /* the last step, for the screen (BROWSE) */
} msc;

/* what happened last, for the screen: TEXT and a number (-1: none) */
static void msc_diag(const char *t, int32_t v)
{
    uint32_t n = 0, u;
    char d[12];
    int k = 0;
    while (*t && n < sizeof msc.diag - 13u)
        msc.diag[n++] = *t++;
    if (v >= 0) {
        msc.diag[n++] = ' ';
        u = (uint32_t)v;
        do
            d[k++] = (char)('0' + u % 10u);
        while (u /= 10u);
        while (k)
            msc.diag[n++] = d[--k];
    }
    msc.diag[n] = 0;
}

static uint8_t msc_cbw[32] __attribute__((aligned(4)));

/* every drive the hub has (a hub's own SD readers are drives too, empty or not): one is read; one that is empty, never
 * ready or not a rekordbox drive gives its turn to the next (msc_next) */
#define MSC_CANDS 4
static struct {
    uint8_t addr, port, in, out, mi, mo, iface, passed;
} mcand[MSC_CANDS];
static uint8_t mcand_n;

static void msc_use(int i)
{
    msc.dev = mcand[i].addr;
    msc.ep_in = mcand[i].in;
    msc.ep_out = mcand[i].out;
    msc.mps_in = mcand[i].mi;
    msc.mps_out = mcand[i].mo;
    msc.iface = mcand[i].iface;
    msc.ready = 0;
    msc.tries = 0;
    msc.t_ms = fm1_ms;
}

/* the drive being read is no good (why): the next one not passed over yet, or none. 1 = another one to try */
static int msc_next(const char *why)
{
    int i;
    for (i = 0; i < mcand_n; i++)
        if (mcand[i].addr == msc.dev)
            mcand[i].passed = 1;
    msc.dev = 0;
    msc.ready = 0;
    for (i = 0; i < mcand_n; i++)
        if (!mcand[i].passed) {
            msc_use(i);
            msc_diag("NEXT DRIVE", mcand[i].port);
            return 1;
        }
    msc_diag(why, -1);
    return 0;
}

/* ---------------------------------------------------------------- a USB audio device, looked at --- */
/* The first step towards sound out to a USB audio interface (the EP-136 K.O. Sidekick): a device of the audio class
 * offered by the enumeration is read and told on the screen (BROWSE, with no drive): its UAC version, its ids, its
 * first stream out (endpoint, sync, packet, channels, bits, rates) as the FM-1's full speed sees it. Nothing played. */
static struct {
    uint8_t found;
    char line[3][40];
} uad;

static char *uad_hex(char *q, uint32_t v, int n)
{
    static const char HX[] = "0123456789ABCDEF";
    while (n-- > 0)
        *q++ = HX[v >> (4 * n) & 15u];
    *q = 0;
    return q;
}
static char *uad_put(char *q, const char *s)
{
    while (*s)
        *q++ = *s++;
    *q = 0;
    return q;
}
static char *uad_int(char *q, uint32_t v)
{
    char d[12];
    int k = 0;
    do
        d[k++] = (char)('0' + v % 10u);
    while (v /= 10u);
    while (k)
        *q++ = d[--k];
    *q = 0;
    return q;
}

static int uad_probe(uint8_t addr, uint8_t mps, const uint8_t *d, uint32_t len)   /* 1: an audio device */
{
    uint32_t i = 0, rates[4], nrates = 0, adc = 0;
    uint8_t cls = 0, sub = 0, got_out = 0, n_out = 0, n_in = 0, ch = 0, bits = 0, slot = 0, ep = 0, sync = 0;
    uint16_t pkt = 0;
    uint8_t dev[18];
    char *q;
    while (i + 2u <= len) {
        uint32_t l = d[i];
        if (l < 2u || i + l > len)
            break;
        if (d[i + 1] == 4u && l >= 9u) {
            cls = d[i + 5];
            sub = d[i + 6];
        } else if (d[i + 1] == 0x24u && cls == 1u && sub == 1u && d[i + 2] == 1u && l >= 5u)
            adc = (uint32_t)(d[i + 3] | d[i + 4] << 8);   /* AudioControl's header: the UAC version */
        else if (d[i + 1] == 0x24u && cls == 1u && sub == 2u && !got_out) {
            if (d[i + 2] == 1u && adc >= 0x200u && l >= 11u)
                ch = d[i + 10];          /* UAC2's AS_GENERAL: the channels */
            else if (d[i + 2] == 2u && adc >= 0x200u && l >= 6u)
                slot = d[i + 4], bits = d[i + 5];   /* UAC2's FORMAT_TYPE_I */
            else if (d[i + 2] == 2u && l >= 8u) {   /* UAC1's FORMAT_TYPE_I: the rates listed */
                uint32_t k;
                ch = d[i + 4], slot = d[i + 5], bits = d[i + 6];
                for (k = 0; k < d[i + 7] && nrates < 4u && 8u + 3u * k + 3u <= l; k++)
                    rates[nrates++] = (uint32_t)(d[i + 8 + 3 * k] | d[i + 9 + 3 * k] << 8 | d[i + 10 + 3 * k] << 16);
            }
        } else if (d[i + 1] == 5u && l >= 7u && cls == 1u && sub == 2u && (d[i + 3] & 3u) == 1u) {
            if (d[i + 2] & 0x80u)        /* an isochronous stream in (a recording) */
                n_in++;
            else {
                n_out++;
                if (!got_out) {
                    got_out = 1;
                    ep = d[i + 2] & 15u;
                    sync = (d[i + 3] >> 2) & 3u;
                    pkt = (uint16_t)(d[i + 4] | d[i + 5] << 8) & 0x7FFu;
                }
            }
        }
        i += l;
    }
    if (!adc && !n_out && !n_in) {       /* not an audio device */
        uint32_t j;
        for (j = 0; j + 9u <= len; j += d[j] ? d[j] : 1u)
            if (d[j + 1] == 4u && d[j + 5] == 1u)
                break;
        if (j + 9u > len)
            return 0;
    }
    uad.found = 1;
    q = uad_put(uad.line[0], "AUDIO ");
    q = uad_put(q, adc >= 0x200u ? "UAC2" : adc ? "UAC1" : "UAC?");
    if (uh_ctl(addr, 0x80, 6, 0x0100, 0, 18, dev, mps) >= 12) {   /* the device's ids */
        q = uad_put(q, "  ");
        q = uad_hex(q, (uint32_t)(dev[8] | dev[9] << 8), 4);
        q = uad_put(q, ":");
        uad_hex(q, (uint32_t)(dev[10] | dev[11] << 8), 4);
    }
    if (!got_out) {
        q = uad_put(uad.line[1], "NO STREAM OUT AT FULL SPEED");
        uad_put(uad.line[2], n_in ? "(ONLY IN)" : "");
        return 1;
    }
    q = uad_put(uad.line[1], "OUT EP");
    q = uad_int(q, ep);
    q = uad_put(q, sync == 1 ? " ASYNC " : sync == 2 ? " ADAPT " : sync == 3 ? " SYNC " : " NOSYNC ");
    q = uad_int(q, pkt);
    q = uad_put(q, "B ");
    q = uad_int(q, ch);
    q = uad_put(q, "CH ");
    q = uad_int(q, bits);
    q = uad_put(q, "/");
    q = uad_int(q, slot * 8u);
    uad_put(q, "BIT");
    q = uad_put(uad.line[2], "OUTS ");
    q = uad_int(q, n_out);
    q = uad_put(q, " INS ");
    q = uad_int(q, n_in);
    if (nrates) {
        uint32_t k;
        q = uad_put(q, " HZ");
        for (k = 0; k < nrates; k++)
            q = uad_int(uad_put(q, " "), rates[k]);
    } else if (adc >= 0x200u)
        uad_put(q, " HZ: ASK ITS CLOCK");
    return 1;
}

/* ---------------------------------------------------------------- the devices on the hub --- */
/* Behind a powered hub, every port's device is offered (patches/0001: app_usb_other, for each), and more than one
 * is kept: the drive (host EP1, usbmsc's) and a USB-MIDI controller (host EP2, here: the Sidekick's knobs, say), an
 * audio interface looked at. The FM-1's USB0 has one function address for all its endpoints (FADDR): the controller's
 * IN is asked (ReqPkt) only while nothing else is on the bus, and parked (hm_park) before any other transfer (the
 * drive's commands, the hub's). The hub's ports are looked at from here too, every 250 ms: a device plugged in is
 * enumerated, one unplugged forgotten, the others left as they are. All in the main loop. */
enum { UD_DRIVE = 1, UD_MIDI = 2, UD_AUDIO = 4 };
#define UD_MAX 7
static struct {
    uint8_t n;
    struct {
        uint8_t addr, port, kind;
    } d[UD_MAX];
    uint8_t poll_port;
    uint32_t poll_ms;
    uint8_t news;                        /* a device came or went (the screen says it) */
    char said[32];
} ud;
static struct {
    uint8_t addr, ep, port, started, armed, errs;
    uint32_t pkts, events, last;
} hm;
static uint8_t hm_rx[64 + 4] __attribute__((aligned(4)));

static void ud_add(uint8_t addr, uint8_t kind)
{
    uint8_t port = uh.why_port, i;
    for (i = 0; i < ud.n; i++)
        if (ud.d[i].addr == addr)
            break;
    if (i == ud.n) {
        if (ud.n >= UD_MAX)
            return;
        ud.n++;
    }
    ud.d[i].addr = addr, ud.d[i].port = port, ud.d[i].kind = kind;
    ud.news = 1;
}

/* the devices, for the screen: "P1 MIDI+AUDIO  P2 DRIVE" */
static const char *ud_text(char *t)
{
    char *q = t;
    uint8_t i;
    *q = 0;
    for (i = 0; i < ud.n && q - t < 40; i++) {
        uint8_t k = ud.d[i].kind;
        if (q != t)
            q = uad_put(q, "  ");
        if (ud.d[i].port)
            q = uad_int(uad_put(q, "P"), ud.d[i].port), q = uad_put(q, " ");
        q = uad_put(q, k & UD_DRIVE ? "DRIVE" : k & UD_MIDI ? "MIDI" : k & UD_AUDIO ? "AUDIO" : "OTHER");
        if ((k & UD_MIDI) && (k & UD_AUDIO))
            q = uad_put(q, "+AUDIO");
    }
    return t;
}

static void hm_ep_start(void)
{
    sie_wr(S_FADDR, hm.addr);
    sie_wr(S_INDEX, 2);
    fm1_usb_ep_rxbuf(2, hm_rx);
    sie_wr(S_RXMAXP, 0xFF);
    sie_wr(S_RXCSR1, 0x90);              /* clear data toggle, flush */
    sie_wr(S_RXCSR2, 0);
    sie_wr(S_RXTYPE, (uint32_t)(2u << 4 | hm.ep));   /* (asked as bulk, an interrupt endpoint too: no NAK limit) */
    sie_wr(S_RXINTERVAL, 0);
    fm1_usb_ep_enable(1u << 2);
    sie_wr(S_INDEX, 1);
    hm.started = 1;
    hm.armed = 0;
}

/* the packet in hm_rx: its events into the MIDI ring (as felucca-bsp's own host does: source 1) */
static void hm_take(void)
{
    uint32_t n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8), i;
    if (n > 64u)
        n = 64u;
    fm1_usb_rx_sync();
    for (i = 0; i + 3u < n; i += 4u) {
        uint32_t p = uh_midi_ok((uint32_t)hm_rx[i] | (uint32_t)hm_rx[i + 1] << 8 | (uint32_t)hm_rx[i + 2] << 16 |
                                (uint32_t)hm_rx[i + 3] << 24);
        if (p) {
            midi_enqueue(p, 1u);
            hm.events++;
            hm.last = p;
        }
    }
    hm.pkts++;
    hm.errs = 0;
    sie_wr(S_RXCSR1, 0x10u);             /* release it */
}

/* before any other transfer: the controller's IN stops being asked (what came in meanwhile is taken) */
static void hm_park(void)
{
    uint32_t csr, k;
    if (!hm.armed)
        return;
    sie_wr(S_INDEX, 2);
    csr = sie_rd(S_RXCSR1);
    if (!(csr & 0x01u) && (csr & 0x20u)) {
        sie_wr(S_RXCSR1, 0);             /* stop asking */
        for (k = 0; k < 64u; k++)        /* (an IN under way ends: a few microseconds) */
            csr = sie_rd(S_RXCSR1);
    }
    if (csr & 0x01u)
        hm_take();
    else if (csr & 0x4Cu)
        sie_wr(S_RXCSR1, 0);
    hm.armed = 0;
    sie_wr(S_INDEX, 1);
}

static void hm_forget(void)
{
    hm_park();
    hm.addr = hm.started = hm.armed = 0;
}

/* main loop, every frame: the controller's packets, and asked again */
static void hm_service(void)
{
    uint32_t csr;
    if (!uh.other || !hm.addr)
        return;
    if (!hm.started)
        hm_ep_start();
    if (hm.armed) {
        sie_wr(S_INDEX, 2);
        csr = sie_rd(S_RXCSR1);
        if (csr & 0x40u) {               /* stalled: gone */
            sie_wr(S_RXCSR1, 0);
            sie_wr(S_INDEX, 1);
            hm.armed = 0;
            hm.addr = 0;
            return;
        }
        if (csr & 0x0Cu) {               /* no usable answer: asked again (a run of them: let go) */
            sie_wr(S_RXCSR1, 0);
            hm.armed = 0;
            if (++hm.errs >= 16u)
                hm.addr = 0;
        } else if (csr & 0x01u) {
            hm_take();
            hm.armed = 0;
        } else if (csr & 0x20u) {
            sie_wr(S_INDEX, 1);
            return;                      /* still asking */
        } else
            hm.armed = 0;
        sie_wr(S_INDEX, 1);
    }
    if (hm.addr && !hm.armed) {
        sie_wr(S_FADDR, hm.addr);
        sie_wr(S_INDEX, 2);
        sie_wr(S_RXCSR1, 0x20u);         /* ReqPkt: the controller's next packet (NAKs repeat until one comes) */
        sie_wr(S_INDEX, 1);
        hm.armed = 1;
    }
}

/* felucca-bsp's enumeration (FELUCCA_USB_HOST_BEGIN): a bus reset, the devices enumerated again from nothing */
void app_usb_begin(void)
{
    ud.n = 0;
    ud.news = 1;
    hm.addr = hm.started = hm.armed = 0;
    uad.found = 0;
    msc.dev = 0;
    msc.ready = 0;
    mcand_n = 0;
}

/* felucca-bsp's enumeration (FELUCCA_USB_HOST_OTHER): each device's configuration. 1 = taken */
int app_usb_other(uint8_t addr, uint8_t mps, const uint8_t *d, uint32_t len)
{
    uh_midi_t m;
    uint32_t i = 0;
    int audio;
    uint8_t cfg = 0, in = 0, out = 0, mi = 0, mo = 0, ok = 0, iface = 0;
    while (i + 2u <= len) {
        uint32_t l = d[i];
        if (l < 2u || i + l > len)
            break;
        if (d[i + 1] == 2u && l >= 9u)
            cfg = d[i + 5];
        else if (d[i + 1] == 4u && l >= 9u) {
            if (ok && in && out)
                break;                   /* the first usable interface */
            ok = d[i + 5] == 8u && d[i + 7] == 0x50u &&   /* mass storage, bulk-only */
                 (d[i + 6] == 6u || d[i + 6] == 5u || d[i + 6] == 2u);   /* SCSI (or its look-alikes) */
            iface = d[i + 2];
            in = out = 0;
        } else if (d[i + 1] == 5u && l >= 7u && ok && (d[i + 3] & 3u) == 2u) {
            uint8_t ea = d[i + 2];
            uint16_t m = (uint16_t)(d[i + 4] | d[i + 5] << 8);
            if (m > 64u)
                m = 64u;                 /* (full speed: 64 at most) */
            if ((ea & 0x80u) && !in) {
                in = ea & 15u;
                mi = (uint8_t)m;
            } else if (!(ea & 0x80u) && !out) {
                out = ea & 15u;
                mo = (uint8_t)m;
            }
        }
        i += l;
    }
    msc.offers++;
    if (!ok || !in || !out || mi < 8u || mo < 8u) {
        audio = uad_probe(addr, mps, d, len);   /* (an audio interface: looked at, for the screen) */
        if (!hm.addr && uh_parse_midi(d, len, &m) && m.in_ep) {   /* a MIDI controller: its knobs in */
            if (uh_ctl(addr, 0x00, 9, m.cfg, 0, 0, 0, mps) >= 0 &&   /* SET_CONFIGURATION */
                (!m.alt || uh_ctl(addr, 0x01, 11, m.alt, m.iface, 0, 0, mps) >= 0)) {   /* SET_INTERFACE */
                hm.addr = addr;
                hm.ep = m.in_ep;
                hm.port = uh.why_port;
                hm.started = hm.armed = hm.errs = 0;
                ud_add(addr, (uint8_t)(UD_MIDI | (audio ? UD_AUDIO : 0)));
                return 1;
            }
        }
        ud_add(addr, audio ? UD_AUDIO : 0);
        if (msc.dev)
            return 0;                    /* (the drive's line stays) */
        uint32_t j = 0;                  /* (the first interface's class / subclass / protocol, for the screen) */
        while (j + 9u <= len && !(d[j + 1] == 4u))
            j += d[j] ? d[j] : 1u;
        msc_diag(j + 9u <= len ? "NOT A DRIVE, CLASS" : "NOT A DRIVE", j + 9u <= len ? d[j + 5] * 10000 + d[j + 6] * 100 + d[j + 7] : -1);
        return 0;
    }
    if (uh_ctl(addr, 0x00, 9, cfg, 0, 0, 0, mps) < 0) {   /* SET_CONFIGURATION */
        msc_diag("SET CONFIG FAILED", -1);
        return 0;
    }
    ud_add(addr, UD_DRIVE);
    if (mcand_n < MSC_CANDS) {           /* kept: the first is read, the others wait their turn */
        mcand[mcand_n].addr = addr, mcand[mcand_n].port = uh.why_port;
        mcand[mcand_n].in = in, mcand[mcand_n].out = out, mcand[mcand_n].mi = mi, mcand[mcand_n].mo = mo;
        mcand[mcand_n].iface = iface, mcand[mcand_n].passed = 0;
        mcand_n++;
        if (!msc.dev) {
            msc_diag("DRIVE FOUND", addr);
            msc_use(mcand_n - 1);
        }
    }
    return 1;
}

static void msc_ep_start(void)
{
    sie_wr(S_FADDR, msc.dev);
    sie_wr(S_INDEX, 1);
    fm1_usb_ep_rxbuf(1, uh_rx);
    sie_wr(S_RXMAXP, 0xFF);
    sie_wr(S_RXCSR1, 0x90);              /* clear data toggle, flush */
    sie_wr(S_RXCSR2, 0);
    sie_wr(S_RXTYPE, (uint32_t)(2u << 4 | msc.ep_in));
    sie_wr(S_RXINTERVAL, 0);
    fm1_usb_ep_txbuf(1, ep1tx);
    sie_wr(S_TXMAXP, 0xFF);
    sie_wr(S_TXCSR1, 0x48);              /* ClrDataTog | FlushFIFO */
    sie_wr(S_TXCSR2, 0x20);              /* the TX half of the endpoint */
    sie_wr(S_TXTYPE, (uint32_t)(2u << 4 | msc.ep_out));
    sie_wr(S_TXINTERVAL, 0);
    fm1_usb_ep_enable(1u << 1);
}

static void msc_lost(void)
{
    msc.ready = 0;
    msc.dev = 0;
    uh.fault = 1;                        /* the BSP's task: bus reset, enumerate again */
}

/* how long one packet is waited for. A stick was seen to say nothing for over 5 s in the middle of a read, 7 times
 * in 4 minutes; reset while it was busy (the bus, or its bulk side after 2.5 s) it answered nothing more, not even
 * its descriptor, until unplugged. So: waited for, a long time, the same packet still asked (-3 after it: lost);
 * the decks keep their tracks meanwhile (audio.c bad_ms) */
#define MSC_PATIENCE 20000u
/* during a long wait (from t): the drive unplugged (the line idle for 30 ms; an end of packet idles it briefly) */
static int msc_gone(uint32_t t)
{
    static uint32_t low_ms, low_t;
    if (fm1_ms - t < 100u || low_t != t)
        low_ms = 0, low_t = t;
    if (fm1_ms - t < 100u || fm1_usb_line()) {
        low_ms = 0;
        return 0;
    }
    if (!low_ms)
        low_ms = fm1_ms ? fm1_ms : 1u;
    return fm1_ms - low_ms > 30u;
}

/* a packet waited for over 2 ms: the decks' frames decoded meanwhile (audio.c au_idle), every 4 ms */
static void au_idle(void);
static void msc_wait_decode(uint32_t t)
{
    static uint32_t last;
    (void)t;
    if (fm1_ms - last >= 4u) {
        au_idle();
        last = fm1_ms;
    }
}

/* one packet out on bulk OUT: 0, -2 a stall, -1 no answer */
static int msc_out(const uint8_t *p, uint32_t n)
{
    uint32_t t = fm1_ms, csr, i, errs = 0;
    for (i = 0; i < n; i++)
        ep1tx[i] = p[i];
    sie_wr(S_INDEX, 1);
    fm1_usb_ep_send(1, ep1tx, n);
    sie_wr(S_TXCSR1, 0x01u);
    for (;;) {
        sie_wr(S_INDEX, 1);              /* (again at each look: whoever ran meanwhile may have left another) */
        csr = sie_rd(S_TXCSR1);
        if (csr & 0x20u) {               /* RxStall */
            sie_wr(S_TXCSR1, 0);
            return -2;
        }
        if (csr & 0x84u) {               /* error / NAK timeout: again */
            if (++errs > 8u)
                return -1;
            sie_wr(S_TXCSR1, 0x01u);
        } else if (!(csr & 0x03u))
            return 0;                    /* ACKed */
        if (fm1_ms - t > MSC_PATIENCE) { /* (a drive busy inside itself: seen over 1.5 s) */
            sie_wr(S_TXCSR1, 0x08u);     /* the packet taken back (FlushFIFO) */
            return -3;
        }
        fm1_wdt_feed();
        if (msc_gone(t))
            return -3;
        if (fm1_ms - t >= 2u) {
            msc_wait_decode(t);
            plat_yield();
        }                /* WiFi's tasks meanwhile, once the drive is slow to answer (a packet's
                                          * usual wait is microseconds: yielding at each made a read ~10 ms) */
    }
}

/* one packet in on bulk IN into dst (up to max): its length, -2 a stall, -1 no answer */
static int msc_in(uint8_t *dst, uint32_t max)
{
    uint32_t t = fm1_ms, csr, n, i, errs = 0;
    sie_wr(S_INDEX, 1);
    sie_wr(S_RXCSR1, 0x20u);             /* ReqPkt */
    for (;;) {
        sie_wr(S_INDEX, 1);
        csr = sie_rd(S_RXCSR1);
        if (csr & 0x40u) {               /* RxStall */
            sie_wr(S_RXCSR1, 0);
            return -2;
        }
        if (csr & 0x0Cu) {               /* error / data error */
            if (++errs > 8u)
                return -1;
            sie_wr(S_RXCSR1, 0x20u);
        } else if (csr & 0x01u) {
            n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
            if (n > 64u)
                n = 64u;
            fm1_usb_rx_sync();
            for (i = 0; i < n && i < max; i++)
                dst[i] = uh_rx[i];
            sie_wr(S_RXCSR1, 0x10u);     /* release it */
            return (int)n;
        }
        if (fm1_ms - t > MSC_PATIENCE) { /* (a drive spinning up, a slow first read, one busy inside itself: a
                                          * stick was seen to stop answering for over 1.5 s, then lost and reset
                                          * while still busy it answered no descriptor) */
            sie_wr(S_RXCSR1, 0);
            return -3;
        }
        fm1_wdt_feed();
        if (msc_gone(t))
            return -3;
        if (fm1_ms - t >= 2u) {
            msc_wait_decode(t);
            plat_yield();
        }                /* WiFi's tasks meanwhile, once the drive is slow to answer */
    }
}

static void msc_clear_halt(uint8_t ep_addr)
{
    uh_ctl(msc.dev, 0x02, 1, 0, ep_addr, 0, 0, 64);   /* CLEAR_FEATURE(ENDPOINT_HALT) */
    sie_wr(S_INDEX, 1);
    if (ep_addr & 0x80u)
        sie_wr(S_RXCSR1, 0x90);          /* the host's toggle starts again too */
    else
        sie_wr(S_TXCSR1, 0x48);
}

static void msc_reset_recovery(void)
{
    uh_ctl(msc.dev, 0x21, 0xFF, 0, msc.iface, 0, 0, 64);   /* Bulk-Only Mass Storage Reset */
    msc_clear_halt((uint8_t)(0x80u | msc.ep_in));
    msc_clear_halt(msc.ep_out);
    sie_wr(S_FADDR, msc.dev);
}

/* one SCSI command: CBW, the data in (n bytes into dst), CSW. 0 = passed, 1 = failed (sense), < 0 = transport */
static int msc_cmd(const uint8_t *cdb, uint32_t cdb_len, uint8_t *dst, uint32_t n)
{
    uint8_t csw[16];
    uint32_t got = 0, i;
    int r;
    if (!msc.dev)
        return -1;
    hm_park();                           /* (the controller's IN, if one is asked) */
    sie_wr(S_FADDR, msc.dev);
    msc.tag++;
    for (i = 0; i < 31u; i++)
        msc_cbw[i] = 0;
    msc_cbw[0] = 'U', msc_cbw[1] = 'S', msc_cbw[2] = 'B', msc_cbw[3] = 'C';
    msc_cbw[4] = (uint8_t)msc.tag, msc_cbw[5] = (uint8_t)(msc.tag >> 8);
    msc_cbw[6] = (uint8_t)(msc.tag >> 16), msc_cbw[7] = (uint8_t)(msc.tag >> 24);
    msc_cbw[8] = (uint8_t)n, msc_cbw[9] = (uint8_t)(n >> 8), msc_cbw[10] = (uint8_t)(n >> 16);
    msc_cbw[11] = (uint8_t)(n >> 24);
    msc_cbw[12] = n ? 0x80u : 0;         /* data in */
    msc_cbw[13] = 0;                     /* LUN 0 */
    msc_cbw[14] = (uint8_t)cdb_len;
    for (i = 0; i < cdb_len; i++)
        msc_cbw[15 + i] = cdb[i];
    msc.phase = 1;                       /* (where a command stopped: 1 its CBW, 2 its data, 3 its status) */
    r = msc_out(msc_cbw, 31);
    if (r == -2) {
        msc_reset_recovery();
        return -2;
    }
    if (r < 0)
        return r;
    msc.phase = 2;
    while (got < n) {
        r = msc_in(dst + got, n - got);
        if (r == -2) {                   /* the data stalled: the CSW still comes */
            msc_clear_halt((uint8_t)(0x80u | msc.ep_in));
            break;
        }
        if (r < 0)
            return r;
        got += (uint32_t)r;
        if ((uint32_t)r < msc.mps_in)
            break;                       /* short: the data ended */
    }
    msc.phase = 3;
    r = msc_in(csw, sizeof csw);
    if (r == -2) {
        msc_clear_halt((uint8_t)(0x80u | msc.ep_in));
        r = msc_in(csw, sizeof csw);
    }
    if (r == -3)
        return -3;                       /* (never answered: no reset on top of it) */
    if (r < 13 || csw[0] != 'U' || csw[1] != 'S' || csw[2] != 'B' || csw[3] != 'S') {
        msc_reset_recovery();
        return -1;
    }
    if (csw[12] == 2u) {                 /* phase error */
        msc_reset_recovery();
        return -1;
    }
    return csw[12] ? 1 : 0;
}

/* the drive's first commands: what it is, ready, how big. 1 = ready, 0 = not yet, -1 = given up */
static int msc_start(void)
{
    static const uint8_t inquiry[6] = {0x12, 0, 0, 0, 36, 0}, tur[6] = {0}, sense[6] = {0x03, 0, 0, 0, 18, 0},
                         cap[10] = {0x25};
    uint8_t b[36];
    int r;
    if (msc.tries == 0) {
        msc_ep_start();
        if ((r = msc_cmd(inquiry, 6, b, 36)) < 0) {
            if (!msc_next("INQUIRY FAILED"))
                msc_lost();
            return -1;
        }
    }
    if (++msc.tries > 40u) {             /* about 4 s of "not ready" */
        if (!msc_next("NEVER READY"))
            msc_lost();
        return -1;
    }
    r = msc_cmd(tur, 6, 0, 0);
    if (r < 0) {
        msc_diag("TEST UNIT FAILED", -r);
        msc_lost();
        return -1;
    }
    if (r) {
        msc_diag("NOT READY YET", msc.tries);
        if (msc_cmd(sense, 6, b, 18) == 0 && (b[2] & 15u) == 2u && b[12] == 0x3Au) {   /* (a unit attention: the
                                          * medium changed; it clears) NOT READY, MEDIUM NOT PRESENT: an empty reader */
            msc_next("EMPTY CARD READER");
            return -1;
        }
        return 0;
    }
    if ((r = msc_cmd(cap, 10, b, 8)) != 0) {
        msc_diag("CAPACITY FAILED", r < 0 ? -r : 100);
        return 0;
    }
    msc.blocks = ((uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]) + 1u;
    msc.bsize = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    if (msc.bsize != 512u) {             /* (4K-sector drives: not read) */
        msc_diag("SECTOR SIZE", (int32_t)msc.bsize);
        msc_next("SECTOR SIZE NOT 512");
        return -1;
    }
    msc.ready = 1;
    msc_diag("READY, MB", (int32_t)(msc.blocks / 2048u));
    return 1;
}

/* fat.h's block reader: count sectors from lba into buf. 0 = read */
static int msc_read(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    uint8_t cdb[10];
    int r, k;
    (void)ctx;
    if (!msc.ready)
        return -1;
    for (k = 0; k < 4; k++) {            /* (again after a failure: a drive that stopped answering is reset on its
                                          * bulk side and asked again; lost only when it is gone or never answers) */
        cdb[0] = 0x28, cdb[1] = 0;
        cdb[2] = (uint8_t)(lba >> 24), cdb[3] = (uint8_t)(lba >> 16), cdb[4] = (uint8_t)(lba >> 8);
        cdb[5] = (uint8_t)lba, cdb[6] = 0;
        cdb[7] = (uint8_t)(count >> 8), cdb[8] = (uint8_t)count, cdb[9] = 0;
        r = msc_cmd(cdb, 10, buf, count * 512u);
        if (r == 0)
            return 0;
        if (r < 0 && r != -2) {
            static const char *const PH[] = {"STOPPED, ASKED AGAIN", "STOPPED AT CBW", "STOPPED AT DATA",
                                             "STOPPED AT STATUS"};
            if (!fm1_usb_line() || k == 3 || r == -3)
                break;                   /* (unplugged, the last try, or it never answered: lost) */
            msc.stalls++;
            msc_diag(PH[msc.phase & 3u], (int32_t)msc.stalls);
            msc_reset_recovery();
        }
    }
    msc.fails++;
    msc_diag(r < 0 ? "READ FAILED AT" : "READ ERROR AT", (int32_t)(lba & 0x7FFFFFFFu));
    msc_lost();
    return -1;
}

/* main loop, every frame: the drive's state. 0 none, 1 starting, 2 ready */
static int msc_poll(void)
{
    static const uint8_t tur[6] = {0};
    if (!uh.other || !msc.dev) {
        msc.ready = 0;
        return 0;
    }
    if (!msc.ready) {
        if (fm1_ms - msc.t_ms >= 100u) {
            msc.t_ms = fm1_ms;
            msc_start();
        }
        return msc.ready ? 2 : msc.dev ? 1 : 0;
    }
    if (fm1_ms - msc.t_ms >= 2000u) {    /* still there? (behind a hub the line says nothing) */
        msc.t_ms = fm1_ms;
        if (msc_cmd(tur, 6, 0, 0) < 0) {
            msc_diag("DRIVE STOPPED ANSWERING", -1);
            msc_lost();
        }
    }
    return msc.ready ? 2 : 0;
}

static const char *msc_diag_text(void) { return msc.diag; }

/* a hub port emptied (or its device replaced): what was on it, forgotten */
static void ud_gone(uint8_t port)
{
    uint8_t i = 0;
    while (i < ud.n) {
        if (ud.d[i].port != port) {
            i++;
            continue;
        }
        {
            uint8_t c, gone = ud.d[i].addr, was = gone == msc.dev;
            for (c = 0; c < mcand_n; c++)
                if (mcand[c].addr == gone) {
                    mcand[c] = mcand[--mcand_n];
                    break;
                }
            if (was) {
                msc.dev = 0;
                msc.ready = 0;
                msc_diag("DRIVE UNPLUGGED", -1);
                msc_next("DRIVE UNPLUGGED");
            }
        }
        if (ud.d[i].addr == hm.addr)
            hm_forget();
        if (ud.d[i].kind & UD_AUDIO)
            uad.found = 0;
        ud.d[i] = ud.d[--ud.n];
        ud.news = 1;
    }
}

/* main loop: one hub port looked at every 250 ms while the app has its devices (the BSP's task leaves them to us) */
static void ud_hub_poll(void)
{
    uint8_t b[4], p;
    uh_midi_t m;
    if (!uh.other || !uh.hub_addr || !uh.hub_ports || fm1_ms - ud.poll_ms < 250u)
        return;
    ud.poll_ms = fm1_ms;
    p = ud.poll_port = ud.poll_port >= uh.hub_ports ? 1u : (uint8_t)(ud.poll_port + 1u);
    hm_park();
    if (!uh_hub_status(p, b) || !(b[2] & 1u))   /* (the connection's change, cleared there) */
        return;
    ud_gone(p);                          /* gone, or another in its place */
    if (!(b[0] & 1u) || (b[1] & 2u))     /* nothing there now (or low speed) */
        return;
    uh_wait(100);                        /* a device just plugged in settles before its port's reset */
    if (uh_hub_status(p, b))
        (void)uh_hub_port_probe(p, (uint32_t)(b[0] | b[1] << 8), &m);
}

/* main loop, every frame (app.c): the controller's packets, the hub's ports */
static void usbdev_frame(void)
{
    if (!uh.other) {
        hm.armed = 0;
        return;
    }
    hm_service();
    ud_hub_poll();
}

/* the controller's last message, for the screen: "MIDI IN B0 0A 7F  #123" (what its knobs send: the mapping's map) */
static const char *hm_text(char *t)
{
    char *q = uad_put(t, "MIDI IN");
    if (hm.events) {
        int k;
        for (k = 1; k <= 3; k++)
            q = uad_hex(uad_put(q, " "), hm.last >> (8 * k) & 0xFFu, 2);
    } else
        q = uad_put(q, " -");
    uad_int(uad_put(q, "  #"), hm.events);
    return t;
}

/* the drive read has no rekordbox library (a camera's card in the hub's reader, say): another drive, if the hub has
 * one not tried yet. 1 = switched */
static int msc_try_other(void)
{
    int i;
    for (i = 0; i < mcand_n; i++)
        if (!mcand[i].passed && mcand[i].addr != msc.dev)
            return msc_next("NOT A REKORDBOX DRIVE");
    return 0;
}
