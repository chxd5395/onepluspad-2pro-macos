/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Transplant ABL runtime nodes from the live Android FDT into Linux's DTB
 * using libfdt (EDK II FdtLib in UEFI, libfdt in host unit tests):
 *   - /hypervisor (Gunyah capability, watchdog IRQ and resource-manager RPC,
 *     read by Linux drivers/virt/gunyah/rsc_mgr.c), stripping phandle and
 *     linux,phandle so vendor phandles cannot collide with the Linux DTB;
 *   - /ddr-regions and /memory (read from /sys/firmware/fdt by
 *     tools/erhai-memory.py), optional when absent in the source FDT;
 *   - ABL's /chosen/bootargs as /chosen/erhai,abl-bootargs: the EFI stub
 *     replaces bootargs with the entry's command line, and the installer
 *     environment reads the serial number and lock state from ABL's.
 */
#pragma once

#ifdef MDE_CPU_AARCH64
#include <Library/BaseLib.h>
#include <Library/FdtLib.h>
typedef INT32  lfdt_i32;
typedef UINT32 lfdt_u32;
#define lfdt_32_to_cpu(x)                        Fdt32ToCpu(x)
#define lfdt_check_header(fdt)                   FdtCheckHeader(fdt)
#define lfdt_subnode_offset(fdt, parent, name)   FdtSubnodeOffset((fdt), (parent), (name))
#define lfdt_first_subnode(fdt, node)            FdtFirstSubnode((fdt), (node))
#define lfdt_next_subnode(fdt, node)             FdtNextSubnode((fdt), (node))
#define lfdt_get_name(fdt, node, lenp)           FdtGetName((fdt), (node), (lenp))
#define lfdt_first_prop_off(fdt, node)           FdtFirstPropertyOffset((fdt), (node))
#define lfdt_next_prop_off(fdt, off)             FdtNextPropertyOffset((fdt), (off))
#define lfdt_get_prop_by_off(fdt, off, lenp)     ((const struct lfdt_prop *)FdtGetPropertyByOffset((fdt), (off), (lenp)))
#define lfdt_get_string(fdt, stroff)             FdtGetString((fdt), (stroff), NULL)
#define lfdt_add_subnode(fdt, parent, name)      FdtAddSubnode((fdt), (parent), (name))
#define lfdt_del_node(fdt, node)                 FdtDelNode((fdt), (node))
#define lfdt_setprop(fdt, node, name, val, len)  FdtSetProp((fdt), (node), (name), (val), (UINT32)(len))
#define lfdt_streq(a, b)                         (AsciiStrCmp((a), (b)) == 0)
#define lfdt_same_bytes(a, b, n)                 (AsciiStrnCmp((a), (b), (n)) == 0)
typedef UINT64 lfdt_u64;
#else
#include <stdint.h>
#include <string.h>
typedef int32_t  lfdt_i32;
typedef uint32_t lfdt_u32;
extern int         fdt_check_header(const void *fdt);
extern int         fdt_subnode_offset(const void *fdt, int parentoffset, const char *name);
extern int         fdt_first_subnode(const void *fdt, int offset);
extern int         fdt_next_subnode(const void *fdt, int offset);
extern const char *fdt_get_name(const void *fdt, int nodeoffset, int *lenp);
extern int         fdt_first_property_offset(const void *fdt, int nodeoffset);
extern int         fdt_next_property_offset(const void *fdt, int offset);
extern const void *fdt_get_property_by_offset(const void *fdt, int offset, int *lenp);
extern const char *fdt_get_string(const void *fdt, int stroffset, int *lenp);
extern int         fdt_add_subnode(void *fdt, int parentoffset, const char *name);
extern int         fdt_del_node(void *fdt, int nodeoffset);
extern int         fdt_setprop(void *fdt, int nodeoffset, const char *name, const void *val, int len);
static inline lfdt_u32 lfdt_32_to_cpu(lfdt_u32 v) { return __builtin_bswap32(v); }
#define lfdt_check_header(fdt)                   fdt_check_header(fdt)
#define lfdt_subnode_offset(fdt, parent, name)   fdt_subnode_offset((fdt), (parent), (name))
#define lfdt_first_subnode(fdt, node)            fdt_first_subnode((fdt), (node))
#define lfdt_next_subnode(fdt, node)             fdt_next_subnode((fdt), (node))
#define lfdt_get_name(fdt, node, lenp)           fdt_get_name((fdt), (node), (lenp))
#define lfdt_first_prop_off(fdt, node)           fdt_first_property_offset((fdt), (node))
#define lfdt_next_prop_off(fdt, off)             fdt_next_property_offset((fdt), (off))
#define lfdt_get_prop_by_off(fdt, off, lenp)     ((const struct lfdt_prop *)fdt_get_property_by_offset((fdt), (off), (lenp)))
#define lfdt_get_string(fdt, stroff)             fdt_get_string((fdt), (stroff), NULL)
#define lfdt_add_subnode(fdt, parent, name)      fdt_add_subnode((fdt), (parent), (name))
#define lfdt_del_node(fdt, node)                 fdt_del_node((fdt), (node))
#define lfdt_setprop(fdt, node, name, val, len)  fdt_setprop((fdt), (node), (name), (val), (len))
#define lfdt_streq(a, b)                         (strcmp((a), (b)) == 0)
#define lfdt_same_bytes(a, b, n)                 (strncmp((a), (b), (n)) == 0)
typedef uint64_t lfdt_u64;
#endif

struct lfdt_prop {
    lfdt_u32 tag;
    lfdt_u32 len;
    lfdt_u32 nameoff;
    char     data[];
};

static int lfdt_copy_subtree(const void *src, lfdt_i32 src_off, void *dst, lfdt_i32 dst_parent,
                             const char *name, unsigned depth)
{
    if (depth > 8u) return -1;
    lfdt_i32 dst_node = lfdt_add_subnode(dst, dst_parent, name);
    if (dst_node < 0) return dst_node;

    for (lfdt_i32 poff = lfdt_first_prop_off(src, src_off); poff >= 0; poff = lfdt_next_prop_off(src, poff)) {
        lfdt_i32 plen = 0;
        const struct lfdt_prop *prop = lfdt_get_prop_by_off(src, poff, &plen);
        if (!prop || plen < 0) return -1;
        const char *pname = lfdt_get_string(src, (lfdt_i32)lfdt_32_to_cpu(prop->nameoff));
        if (!pname) return -1;
        if (lfdt_streq(pname, "phandle") || lfdt_streq(pname, "linux,phandle")) continue;
        int rc = lfdt_setprop(dst, dst_node, pname, prop->data, plen);
        if (rc < 0) return rc;
    }
    for (lfdt_i32 child = lfdt_first_subnode(src, src_off); child >= 0; child = lfdt_next_subnode(src, child)) {
        lfdt_i32 nlen = 0;
        const char *cname = lfdt_get_name(src, child, &nlen);
        if (!cname || nlen <= 0) return -1;
        int rc = lfdt_copy_subtree(src, child, dst, dst_node, cname, depth + 1u);
        if (rc < 0) return rc;
    }
    return 0;
}

static inline int linux_fdt_transplant(const void *abl_fdt, void *linux_fdt)
{
    static const char *const root_nodes[] = { "hypervisor", "ddr-regions", "memory" };
    if (!abl_fdt || !linux_fdt || lfdt_check_header(abl_fdt) != 0 || lfdt_check_header(linux_fdt) != 0) {
        return -1;
    }
    for (unsigned i = 0; i < 3u; ++i) {
        lfdt_i32 src = lfdt_subnode_offset(abl_fdt, 0, root_nodes[i]);
        if (src < 0) continue;
        lfdt_i32 nlen = 0;
        const char *actual = lfdt_get_name(abl_fdt, src, &nlen);
        if (!actual || nlen <= 0) return -1;
        for (lfdt_i32 old = lfdt_subnode_offset(linux_fdt, 0, root_nodes[i]);
             old >= 0;
             old = lfdt_subnode_offset(linux_fdt, 0, root_nodes[i])) {
            int rc = lfdt_del_node(linux_fdt, old);
            if (rc < 0) return rc;
        }
        int rc = lfdt_copy_subtree(abl_fdt, src, linux_fdt, 0, actual, 0u);
        if (rc < 0) return rc;
    }
    lfdt_i32 abl_chosen = lfdt_subnode_offset(abl_fdt, 0, "chosen");
    for (lfdt_i32 poff = abl_chosen < 0 ? -1 : lfdt_first_prop_off(abl_fdt, abl_chosen); poff >= 0;
         poff = lfdt_next_prop_off(abl_fdt, poff)) {
        lfdt_i32 plen = 0;
        const struct lfdt_prop *prop = lfdt_get_prop_by_off(abl_fdt, poff, &plen);
        if (!prop || plen < 0) return -1;
        const char *pname = lfdt_get_string(abl_fdt, (lfdt_i32)lfdt_32_to_cpu(prop->nameoff));
        if (!pname || !lfdt_streq(pname, "bootargs")) continue;
        lfdt_i32 chosen = lfdt_subnode_offset(linux_fdt, 0, "chosen");
        if (chosen < 0) chosen = lfdt_add_subnode(linux_fdt, 0, "chosen");
        if (chosen < 0) return chosen;
        int rc = lfdt_setprop(linux_fdt, chosen, "erhai,abl-bootargs", prop->data, plen);
        if (rc < 0) return rc;
    }
    return 0;
}

/*
 * Publish the UEFI-computed installed-OS bitmap (bit STAGE0_ID_*) as a
 * big-endian u32 at /chosen/erhai,installed-os in the Linux FDT.
 */
static inline int linux_fdt_set_installed_os(void *linux_fdt, lfdt_u32 installed_os)
{
    if (!linux_fdt || lfdt_check_header(linux_fdt) != 0) {
        return -1;
    }
    lfdt_i32 chosen = lfdt_subnode_offset(linux_fdt, 0, "chosen");
    if (chosen < 0) {
        chosen = lfdt_add_subnode(linux_fdt, 0, "chosen");
        if (chosen < 0) return chosen;
    }
    unsigned char be[4];
    be[0] = (unsigned char)((installed_os >> 24) & 0xFFu);
    be[1] = (unsigned char)((installed_os >> 16) & 0xFFu);
    be[2] = (unsigned char)((installed_os >> 8) & 0xFFu);
    be[3] = (unsigned char)(installed_os & 0xFFu);
    return lfdt_setprop(linux_fdt, chosen, "erhai,installed-os", be, 4);
}

/*
 * Put Linux's ramoops region where XNU writes its log. Its own address is the last MiB of a 12 GB tablet, which one with
 * 8 GB does not have.
 */
static inline int linux_fdt_set_ramoops(void *linux_fdt, lfdt_u64 base)
{
    lfdt_i32 reserved = lfdt_subnode_offset(linux_fdt, 0, "reserved-memory");
    for (lfdt_i32 node = reserved < 0 ? -1 : lfdt_first_subnode(linux_fdt, reserved); node >= 0;
         node = lfdt_next_subnode(linux_fdt, node)) {
        lfdt_i32 nlen = 0;
        const char *name = lfdt_get_name(linux_fdt, node, &nlen);
        if (!name || nlen < 8 || !lfdt_same_bytes(name, "ramoops@", 8)) continue;
        const lfdt_u32 reg[4] = {lfdt_32_to_cpu((lfdt_u32)(base >> 32)), lfdt_32_to_cpu((lfdt_u32)base),
                                 0, lfdt_32_to_cpu(0x100000u)};
        return lfdt_setprop(linux_fdt, node, "reg", reg, sizeof(reg));
    }
    return 0;
}
