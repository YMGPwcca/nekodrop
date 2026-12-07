/* SPDX-License-Identifier: GPL-2.0-only */
/* Private, bounded RX diagnostic. No packet storage, export or injection. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

#define SEC(x) __attribute__((section(x), used))
#define __uint(name, val) int (*name)[val]
#define __type(name, val) val *name
#define INLINE static __attribute__((always_inline)) inline

static void *(*map_lookup)(void *, const void *) = (void *)1;
static long (*read_kernel)(void *, u32, const void *) = (void *)113;

enum {
    ALL, DEVICE, NON_MPDU, LAYOUT_ERROR, MPDU, AP,
    TARGET, AWDL_ACTION, AWDL_DATA, TARGET_OTHER, NCOUNTERS
};
struct counts { u64 v[NCOUNTERS]; };
struct {
    __uint(type, 6); /* BPF_MAP_TYPE_PERCPU_ARRAY */
    __uint(max_entries, 1);
    __type(key, u32);
    __type(value, struct counts);
} counters SEC(".maps");

#define INC(k) __sync_fetch_and_add(&c->v[k], 1)

INLINE int mac_eq(const u8 *a, const u8 *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] &&
           a[3] == b[3] && a[4] == b[4] && a[5] == b[5];
}

SEC("tracepoint/iwlwifi/iwlwifi_dev_rx")
int neko_iwl_rx(void *ctx)
{
    const u8 *raw = ctx;
    u32 key = 0, devloc = 0, rxloc = 0;
    u8 hdr_offset = 0, h[24] = {}, vendor[5] = {};
    char dev[13] = {};
    const char wanted[13] = BDF_TEXT;
    const u8 target[6] = TARGET_BYTES;
    const u8 ap[6] = AP_BYTES;
    const u8 awdl_bssid[6] = {0, 0x25, 0, 0xff, 0x94, 0x73};
    struct counts *c = map_lookup(&counters, &key);
    if (!c)
        return 0;
    INC(ALL);
    if (read_kernel(&devloc, sizeof(devloc), raw + DEV_OFFSET) ||
        (devloc >> 16) != sizeof(dev) ||
        read_kernel(dev, sizeof(dev), raw + (devloc & 0xffff)))
        return 0;
#pragma unroll
    for (int i = 0; i < 13; i++)
        if (dev[i] != wanted[i])
            return 0;
    INC(DEVICE);
    if (read_kernel(&hdr_offset, sizeof(hdr_offset), raw + HDR_OFFSET) ||
        read_kernel(&rxloc, sizeof(rxloc), raw + RX_OFFSET)) {
        INC(LAYOUT_ERROR);
        return 0;
    }
    if (!hdr_offset) {
        INC(NON_MPDU);
        return 0;
    }

    /* iwl_rx_trace_len's hdr_offset is relative to iwl_cmd_header,
     * after the leading LE32 len_n_flags in the traced RX packet.
     * The tracepoint's actual fixed-field offsets are supplied at build time.
     */
    u32 pos = (u32)hdr_offset + 4;
    u32 n = rxloc >> 16;
    const u8 *frame = raw + (rxloc & 0xffff) + pos;
    if (n < pos + 2 || read_kernel(h, 2, frame)) {
        INC(LAYOUT_ERROR);
        return 0;
    }
    INC(MPDU);
    /* Only three-address management and data frames have addr2 here.
     * ACK/CTS and other control frames are not layout errors. */
    u8 type = h[0] & 0x0c;
    if ((h[0] & 3) || (type != 0 && type != 8))
        return 0;
    if (n < pos + sizeof(h) || read_kernel(h, sizeof(h), frame)) {
        INC(LAYOUT_ERROR);
        return 0;
    }
    if (mac_eq(h + 10, ap))
        INC(AP);
    if (!mac_eq(h + 10, target))
        return 0;
    INC(TARGET);
    if (mac_eq(h + 16, awdl_bssid)) {
        if (h[0] == 0xd0 && n >= pos + sizeof(h) + sizeof(vendor) &&
            !read_kernel(vendor, sizeof(vendor), frame + sizeof(h)) &&
            vendor[0] == 0x7f && vendor[1] == 0x00 &&
            vendor[2] == 0x17 && vendor[3] == 0xf2 && vendor[4] == 0x08) {
            INC(AWDL_ACTION);
            return 0;
        }
        if (type == 8 && !(h[1] & 3)) {
            INC(AWDL_DATA);
            return 0;
        }
    }
    INC(TARGET_OTHER);
    return 0;
}
/* Keep the ELF symbol distinct from the BPF license section. */
char neko_bpf_license[] SEC("license") = "GPL";
