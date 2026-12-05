// GTA VI integration for the fused build: the radio wheel station, the silent-station
// cave, the radio-off cave and the one-shot name capture.
//
// Ported from GTA6-FM's src/player/game.c (the same logic and the same game offsets),
// with three changes that let one payload do everything and still live beside VI-Patch:
//
//   1. The code caves are assembled by src/asm/build_caves.sh into src/caves_gen.h
//      from the addresses in src/asm/addrs.inc, not pasted in as hex. Those addresses
//      sit in the gaps VI-Patch's caves.map reports as free, so this payload and a
//      separately installed VI-Patch do not overwrite each other's caves.
//   2. The silent-station cave reads the clone pointer from memory (G_CLONEP) instead
//      of lea-ing a fixed address, so the station can be cloned onto either page. The
//      usual page 0xE7C6000 is VI-Patch's clone when its Custom radio is on; 0xE7C3000
//      is used then. Nothing is ever written to VI-Patch's reservations.
//   3. If VI-Patch is running we do not install our caves at all when its Custom radio
//      already owns the sites: we attach to its station and hijack it in place (the
//      MVFG-style path upstream already had), rather than fight it for the hook.
//
// Everything below the cave installation is a straight port: the offsets, the wheel
// patching, the icon donor, the name capture object are GTA6-FM's, unchanged.
#include "gta_game.h"
#include "caves_gen.h"
#include "log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#ifdef YTR_PS5

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>
#include <ps5/kernel.h>

#define TITLE         "PPSA38500"
#define ST_SIZE       0x670u
#define AS_OFF        0x700u
#define AS_MAX        0x400u
#define OBJ_RVA       0xDCEC6C0u
#define O_TAB         0x8u
#define O_TAB_CNT     0x10u
#define O_LIST        0x40u
#define O_COUNT       0x840u
#define O_WHEEL       0x964u
#define O_CHANGE      0x978u
#define O_CUR         0xF68u
#define O_VEH         0xF98u
#define O_RADIO_ON    0x1008u
#define ST_ASSET      0x368u
#define O_MAPN        0xFA8u
#define O_MAPB        0xFB0u
#define E_ST          0x1C0u
#define E_REQ         0x200u
#define E_ON          0x3D7u
#define RC_HASH       0xF60CF1EAu
#define ICON_DONOR    0x914C61B6u
#define CUSTOM_HASH   0xFD094486u

#define RVA_PED       0xDCDBCB0u
#define RVA_ECS_STR   0xDCECE4Cu
#define RVA_ECS_WRD   0xDCECE58u
#define RVA_ECS_TBL   0xDCECE68u
#define ECS_SLOT_VEH  0x47
#define VEH_FLAG_IN   0x20

#define PAD0_HELD     0xE063660u
// Time flags: bit 0x04 of +0x00 = slow time (the radio wheel and the weapon wheel both set it),
// +0x01 = the game is paused. Console-verified in VI-Patch (its radio wheel / icon code gates on
// both), so it is the one honest "map or pause menu is open" signal the game offers. Read only.
#define RVA_TIMEFLAGS 0xADB71ACu

// Icon lookup tables (from VI-Patch's payload, RADIO-INJECT.md sec. 7 step 4): icon key -> texture.
// Read only, through the payload process; see icon_texture().
#define RVA_ICON_BUCKET 0xE379C10u
#define RVA_ICON_COUNT  0xE377C00u
#define RVA_ICON_OBJP   0xE376C00u
#define RVA_ICON_SLOTS  0xE76F230u

// The three bytes the game has at each hook site before anyone patches it; used to
// tell "untouched" from "already hooked by another payload".
static const uint8_t SITE_ORIG[7] = { 0x48, 0x8b, 0x3d, 0xb3, 0x54, 0xc5, 0x05 };
static const uint8_t S_ORIG[8]    = { 0x4c, 0x89, 0xff, 0xe8, 0x4e, 0x92, 0x03, 0xfa };

static pid_t g_pid = -1;
static uint64_t g_base;
static uint64_t g_clone, g_obj, g_dmap, g_cr3;
static int g_skip_installed, g_off_installed, g_cap_installed;
static uint64_t g_cap_tobj;
static int g_pad_last;
static int g_vipatch, g_inplace, g_ext_caves, g_ext_custom;
// wheel thumbnail: the texture our UI row's icon key resolves to, and its pixel plane once found
static uint64_t g_icon_tex, g_icon_plane;
static unsigned g_icon_writes;
static char g_icon_layout;                 // 'd' direct grcTexture, 'w' UI wrapper, 0 unknown
static uint64_t g_cap_site_bak;

int sceKernelGetAppInfo(int pid, void *info);
#endif

// ------------------------------------------------------------------ helpers

#ifdef YTR_PS5

static int rd(uint64_t a, void *v, size_t n) { return kernel_proc_copyout(g_pid, (intptr_t)a, v, n); }
static int wr(uint64_t a, const void *v, size_t n) { return kernel_proc_copyin(g_pid, v, (intptr_t)a, n); }
static uint64_t rq(uint64_t a) { uint64_t v = 0; rd(a, &v, 8); return v; }
static uint32_t rdw(uint64_t a) { uint32_t v = 0; rd(a, &v, 4); return v; }
static int grd(uint64_t va, void *dst, size_t n) { return g_pid >= 0 && !kernel_proc_copyout(g_pid, (intptr_t)va, dst, n); }

static uint32_t joaat(const char *s) {
    uint32_t h = 0;
    for (; *s; s++) { uint8_t c = (uint8_t)*s; if (c >= 'A' && c <= 'Z') c |= 0x20; h += c; h += h << 10; h ^= h >> 6; }
    h += h << 3; h ^= h >> 11; return h + (h << 15);
}

static uint64_t proc_cr3(pid_t pid) {
    intptr_t proc = kernel_get_proc(pid);
    if (!proc || !KERNEL_OFFSET_VMSPACE_VM_PMAP) return 0;
    uint64_t vms = (uint64_t)kernel_getlong(proc + KERNEL_OFFSET_PROC_P_VMSPACE), d[2];
    if (!vms || kernel_copyout((intptr_t)(vms + KERNEL_OFFSET_VMSPACE_VM_PMAP + 32), d, sizeof d)) return 0;
    g_dmap = d[0] - d[1];
    return d[1];
}

static uint64_t v2p(uint64_t va, uint64_t *lim) {
    uint64_t e = g_cr3 & 0x000ffffffffff000ull;
    for (int sh = 39; sh >= 12; sh -= 9) {
        e = (uint64_t)kernel_getlong((intptr_t)(g_dmap + e + ((va >> sh) & 0x1ff) * 8));
        if (!(e & 1)) return (uint64_t)-1;
        if ((e & 0x80) || sh == 12) {
            e &= (1ull << 52) - (1ull << sh);
            e |= va & ((1ull << sh) - 1);
            if (lim) *lim = (e | ((1ull << sh) - 1)) + 1;
            return e;
        }
        e &= 0x000ffffffffff000ull;
    }
    return (uint64_t)-1;
}

// Raw physical read/write, for the cave area and state (virtual addressing through the
// game's page tables, since these are outside anything the process has mapped normally).
static int prw(uint64_t va, void *buf, size_t len, int w) {
    uint8_t *p = buf;
    while (len) {
        uint64_t lim = 0, pa = v2p(va, &lim);
        if (pa == (uint64_t)-1) return -1;
        size_t c = (size_t)(lim - pa);
        if (c > len) c = len;
        if (!c || lim <= pa) return -1;
        if (w ? kernel_copyin(p, (intptr_t)(g_dmap + pa), c) : kernel_copyout((intptr_t)(g_dmap + pa), p, c)) return -1;
        va += c; p += c; len -= c;
    }
    return 0;
}

static int title_of_pid(pid_t pid, char out[16]) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        size_t k;
        for (k = 0; k < 9; k++) {
            uint8_t c = info[i + k];
            if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) break;
        }
        if (k == 9) { memcpy(out, info + i, 9); out[9] = 0; return 0; }
    }
    return -1;
}

static pid_t find_gta(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t sz = 0;
    uint8_t *buf, *p;
    pid_t found = -1;
    char tid[16];
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    for (p = buf; p < buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        if (!title_of_pid(ki->ki_pid, tid) && !strcmp(tid, TITLE)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}

static int port_busy(int port) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int busy = bind(s, (struct sockaddr *)&a, sizeof a) != 0;
    close(s);
    return busy;
}

// ---- wheel / station ------------------------------------------------------

static void ui_entry(void) {
    if (!g_obj) return;
    uint64_t tab = 0;
    uint16_t cnt = 0;
    uint32_t wheel = 0;
    rd(g_obj + O_TAB, &tab, 8);
    rd(g_obj + O_TAB_CNT, &cnt, 2);
    rd(g_obj + O_WHEEL, &wheel, 4);
    if (!tab || !cnt || cnt > 64 || wheel > 64) { LOG("gta: ui table not as expected"); return; }

    static uint8_t t[64 * 0x18];
    static uint64_t list[64];
    if (rd(tab, t, (size_t)cnt * 0x18) || rd(g_obj + O_LIST, list, 8ull * wheel)) { LOG("gta: ui table unreadable"); return; }

    for (uint32_t i = 0; i < wheel; i++) {
        uint64_t as = 0;
        uint32_t h = 0;
        if (list[i] && !rd(list[i] + ST_ASSET, &as, 8) && as && !rd(as + 8, &h, 4) && h == CUSTOM_HASH) {
            LOG("gta: station %08x already on the wheel (index %u), leaving its name alone", CUSTOM_HASH, i);
            return;
        }
    }

    uint64_t donor_icon = 0;
    int donor_on_wheel = 0;
    for (int i = 0; i < cnt; i++) {
        uint32_t h;
        memcpy(&h, t + i * 0x18, 4);
        if (h == ICON_DONOR) { memcpy(&donor_icon, t + i * 0x18 + 8, 8); break; }
    }
    if (donor_icon) {
        for (uint32_t i = 0; i < wheel; i++) {
            uint64_t as = 0;
            uint32_t h = 0;
            if (list[i] && !rd(list[i] + ST_ASSET, &as, 8) && as && !rd(as + 8, &h, 4) && h == ICON_DONOR) {
                donor_on_wheel = 1;
                donor_icon = 0;
                break;
            }
        }
    }

    for (int i = 0; i < cnt; i++) {
        uint32_t h;
        memcpy(&h, t + i * 0x18, 4);
        if (h == RC_HASH) {
            uint64_t cur_icon = 0;
            memcpy(&cur_icon, t + i * 0x18 + 8, 8);
            if (donor_icon && cur_icon != donor_icon) {
                wr(tab + (uint64_t)i * 0x18 + 8, &donor_icon, 8);
                LOG("gta: custom entry icon updated (index %d)", i);
            }
            return;
        }
    }

    for (int i = 0; i < cnt; i++) {
        uint32_t h;
        memcpy(&h, t + i * 0x18, 4);
        if (h != CUSTOM_HASH) continue;
        uint32_t ne[4] = { RC_HASH, CUSTOM_HASH, 0, 0 };
        wr(tab + (uint64_t)i * 0x18, ne, 16);
        if (donor_icon) wr(tab + (uint64_t)i * 0x18 + 8, &donor_icon, 8);
        LOG("gta: custom entry %d patched, icon %s", i, donor_icon ? "donor" : (donor_on_wheel ? "none (donor on wheel)" : "none"));
        return;
    }
    LOG("gta: station %08x not in the name table", CUSTOM_HASH);
}

// Hijack a station the game already has, in place: no new memory, so it works whoever
// owns the clone page. This is how the fused payload attaches when VI-Patch's Custom
// radio is on, and how upstream GTA6-FM behaved under MVFG.
static int hijack_station(uint64_t st) {
    uint64_t asset = 0;
    if (rd(st + ST_ASSET, &asset, 8) || !asset) { LOG("gta: station asset unreadable"); return -1; }
    static uint8_t as[AS_MAX];
    if (rd(asset, as, AS_MAX)) { LOG("gta: station asset unreadable"); return -1; }
    uint32_t alen = AS_MAX;
    for (uint32_t k = 12; k + 5 <= AS_MAX; k++)
        if (as[k] == 0x10 && as[k + 2] == 0xa0 && as[k + 3] == 0xaa && as[k + 4] == 0xaa) { alen = k; break; }

    uint32_t h = joaat("VIP_RADIO_CUSTOM");
    wr(asset + 8, &h, 4);
    if (alen > 0x48) { uint32_t z = 0; wr(asset + 0x3c, &z, 4); }
    { uint32_t z = 0; wr(asset + 0x38, &z, 4); }
    { uint32_t m1 = 0xFFFFFFFFu; wr(st + 0x624, &m1, 4); }

    g_clone = st;
    LOG("gta: hijacked station %llx in place (no clone page, hash %08x)", (unsigned long long)st, h);
    return 0;
}

int gta_add_station(void) {
    if (g_pid < 0) return -1;
    g_obj = rq(g_base + OBJ_RVA);
    if (!g_obj) { LOG("gta: radio object is 0"); return -1; }
    uint32_t count = rdw(g_obj + O_COUNT), wheel = rdw(g_obj + O_WHEEL);
    if (count < 141 || count > 255 || (wheel != 22 && wheel != 23)) {
        LOG("gta: unexpected count/wheel (%u/%u)", count, wheel);
        return -1;
    }

    static uint64_t list[256];
    if (rd(g_obj + O_LIST, list, 8 * (count + 1))) { LOG("gta: wheel list unreadable"); return -1; }

    int in_list = -1;
    for (uint32_t i = 0; i < count; i++) if (list[i] == g_clone) in_list = (int)i;

    // VI-Patch's Custom station is already in the wheel: attach to it instead of
    // introducing a second one (which is what broke audio in upstream GTA6-FM).
    if (in_list < 0 && g_vipatch) {
        for (uint32_t i = 0; i < wheel; i++) {
            if (!list[i]) continue;
            uint64_t as = 0;
            uint32_t h = 0;
            if (!rd(list[i] + ST_ASSET, &as, 8) && as && !rd(as + 8, &h, 4) && h == RC_HASH) {
                g_clone = list[i];
                g_ext_custom = 1;
                LOG("gta: attaching to VI-Patch's Custom station (index %u, %llx)", i, (unsigned long long)g_clone);
                ui_entry();
                return 0;
            }
        }
    }

    // Pick an idle wheel station as the template, then either hijack it in place
    // (coexistence) or clone it onto our own page.
    uint64_t cur = rq(g_obj + O_CUR), tpl = 0;
    static uint8_t st[ST_SIZE];
    for (uint32_t i = 1; i < wheel && !tpl; i++) {
        if (list[i] == cur || !list[i] || rd(list[i], st, ST_SIZE)) continue;
        uint64_t s0, s18, s198, s270;
        memcpy(&s0, st, 8); memcpy(&s18, st + 0x18, 8); memcpy(&s198, st + 0x198, 8); memcpy(&s270, st + 0x270, 8);
        if (s0 == list[i] && s18 == s0 + 0x20 && s198 == s0 + 0x1A0 && s270 == s0 + 0x278) tpl = list[i];
    }
    if (!tpl) { LOG("gta: no idle wheel station to copy"); return -1; }

    if (g_inplace && in_list < 0) {
        if (hijack_station(tpl)) return -1;
        ui_entry();
        return 0;
    }

    uint64_t asset;
    memcpy(&asset, st + ST_ASSET, 8);
    static uint8_t as[AS_MAX];
    if (!asset || rd(asset, as, AS_MAX)) { LOG("gta: template asset unreadable"); return -1; }
    uint32_t alen = AS_MAX;
    for (uint32_t k = 12; k + 5 <= AS_MAX; k++)
        if (as[k] == 0x10 && as[k + 2] == 0xa0 && as[k + 3] == 0xaa && as[k + 4] == 0xaa) { alen = k; break; }

    uint64_t ca = g_clone + AS_OFF;
    uint64_t c0 = g_clone, c18 = g_clone + 0x20, c198 = g_clone + 0x1A0, c270 = g_clone + 0x278;
    memcpy(st, &c0, 8); memcpy(st + 0x18, &c18, 8); memcpy(st + 0x198, &c198, 8); memcpy(st + 0x270, &c270, 8);
    memcpy(st + ST_ASSET, &ca, 8);

    {
        uint32_t z32 = 0, ten = 0xa;
        uint64_t z64 = 0, m1 = ~0ull, x7f = 0x7f, c178 = 0x3e800000000ull, ff = 0xffffffffull, c3a8 = 0xbff0000000000000ull;
        memcpy(st + 0x14, &z32, 4);
        memset(st + 0x20, 0, 0x100);
        memcpy(st + 0x120, &ten, 4); memcpy(st + 0x124, &z64, 8); memcpy(st + 0x12c, &z32, 4);
        memset(st + 0x160, 0, 0x30);
        memcpy(st + 0x168, &m1, 8); memcpy(st + 0x170, &x7f, 8); memcpy(st + 0x178, &c178, 8);
        memcpy(st + 0x338, &ff, 8); memcpy(st + 0x340, &z32, 4);
        memcpy(st + 0x348, &x7f, 8); memcpy(st + 0x350, &x7f, 8);
        memset(st + 0x358, 0, 0x10); memset(st + 0x370, 0, 0x38);
        memcpy(st + 0x3a8, &c3a8, 8);
        memset(st + 0x3ef, 0, 0x612 - 0x3ef);
    }

    uint32_t h = joaat("VIP_RADIO_CUSTOM");
    memcpy(as + 8, &h, 4);
    if (alen > 0x48) { uint32_t z = 0; memcpy(as + 0x3c, &z, 4); memset(as + 0x40, 0, alen - 0x40); }
    { uint32_t z = 0; memcpy(as + 0x38, &z, 4); }

    static uint8_t zero[0x1000 - AS_OFF];
    if (prw(g_clone + AS_OFF, zero, sizeof zero, 1) || prw(g_clone + AS_OFF, as, alen, 1) || prw(g_clone, st, ST_SIZE, 1)) {
        LOG("gta: clone write failed at %llx", (unsigned long long)g_clone);
        return -1;
    }
    { uint32_t m1 = 0xFFFFFFFFu; prw(g_clone + 0x624, &m1, 4, 1); }

    LOG("gta: clone at %llx, asset hash %08x", (unsigned long long)g_clone, h);

    if (in_list >= 0) {
        uint32_t one = 1;
        wr(g_obj + O_CHANGE, &one, 4);
        ui_entry();
        return 0;
    }

    uint32_t c1 = count + 1, w1 = wheel + 1, one = 1;
    int r = wr(g_obj + O_LIST + 8ull * count, &list[wheel], 8);
    if (!r) r = wr(g_obj + O_COUNT, &c1, 4);
    if (!r) r = wr(g_obj + O_LIST + 8ull * wheel, &g_clone, 8);
    if (!r) r = wr(g_obj + O_WHEEL, &w1, 4);
    if (!r) r = wr(g_obj + O_CHANGE, &one, 4);
    if (r) { LOG("gta: wheel write failed"); return -1; }
    LOG("gta: station added to the wheel (slot %u)", wheel);

    ui_entry();
    return 0;
}

// ---- caves ----------------------------------------------------------------

// Install one cave + its site hook. Returns 1 ours, 0 someone else's (reused), -1 error.
static int install_cave(uint64_t site, uint64_t cave, const uint8_t *bytes, int len, const uint8_t *orig, int origlen) {
    uint8_t cur[256];
    if (prw(g_base + cave, cur, (size_t)len, 0)) { LOG("gta: cave 0x%llx unreadable", (unsigned long long)cave); return -1; }
    for (int i = 0; i < len; i++)
        if (cur[i] && cur[i] != bytes[i]) { LOG("gta: cave 0x%llx already in use", (unsigned long long)cave); return -1; }

    uint8_t s[8];
    if (prw(g_base + site, s, (size_t)origlen, 0)) { LOG("gta: site 0x%llx unreadable", (unsigned long long)site); return -1; }
    if (s[0] == 0xe9) { LOG("gta: site 0x%llx already hooked, leaving it", (unsigned long long)site); return 0; }
    if (memcmp(s, orig, (size_t)origlen)) { LOG("gta: site 0x%llx is not the stock instruction", (unsigned long long)site); return 0; }

    if (prw(g_base + cave, (void *)bytes, (size_t)len, 1)) { LOG("gta: cave 0x%llx write failed", (unsigned long long)cave); return -1; }
    int32_t rel = (int32_t)(cave - (site + 5));
    uint8_t j[8] = { 0xe9 };
    memcpy(j + 1, &rel, 4);
    for (int i = 5; i < origlen; i++) j[i] = 0x90;
    if (prw(g_base + site, j, (size_t)origlen, 1)) { LOG("gta: site 0x%llx hook failed", (unsigned long long)site); return -1; }

    LOG("gta: cave 0x%llx installed (%d B)", (unsigned long long)cave, len);
    return 1;
}

static void cap_install(void) {
    if (!g_cr3) return;
    uint8_t site[8];
    if (prw(g_base + GTA_CAP_SITE, site, 8, 0)) { LOG("gta: capture site unreadable"); return; }
    uint8_t cur[CAVE_CAP_LEN];
    if (prw(g_base + GTA_CAP_CAVE, cur, sizeof cur, 0)) { LOG("gta: capture cave unreadable"); return; }
    for (size_t i = 0; i < sizeof cur; i++)
        if (cur[i] && cur[i] != CAVE_CAP[i]) { LOG("gta: capture cave in use"); return; }

    static const uint8_t z[0x80];
    if (prw(g_base + GTA_CAP_RES, (void *)z, sizeof z, 1)) { LOG("gta: capture state not writable"); return; }
    if (prw(g_base + GTA_CAP_CAVE, (void *)CAVE_CAP, sizeof cur, 1)) { LOG("gta: capture cave write failed"); return; }

    // The cave ends by jumping to the game's own names routine (GTA_CAP_BACK) and the
    // "not ours" path goes to VI-Patch's names cave 2, so a VI-Patch Custom station
    // still gets its name. Write the hook, then remember what to put back.
    g_cap_site_bak = 0;
    memcpy(&g_cap_site_bak, site, 8);
    int32_t fwd = (int32_t)(GTA_CAP_CAVE - (GTA_CAP_SITE + 5));
    uint8_t j[8] = { 0xe9 };
    memcpy(j + 1, &fwd, 4);
    j[5] = 0x90; j[6] = 0x90; j[7] = 0x90;
    if (prw(g_base + GTA_CAP_SITE, j, 8, 1)) {
        LOG("gta: capture hook write failed");
        return;
    }
    g_cap_installed = 1;
    LOG("gta: name capture installed");
}

static void cap_poll(void) {
    if (g_cap_installed != 1) return;
    uint32_t hits = 0;
    if (prw(g_base + GTA_CAP_RES + 8, &hits, 4, 0) || !hits) return;

    uint64_t obj = 0;
    prw(g_base + GTA_CAP_RES, &obj, 8, 0);
    // One shot: restore the site so the game's own name text is not overwritten every
    // lookup. The captured object pointer is kept for game_update_name().
    if (prw(g_base + GTA_CAP_SITE, &g_cap_site_bak, 8, 1)) LOG("gta: capture site restore failed");
    g_cap_installed = 2;

    uint64_t vt = 0, str = 0;
    char old[64] = {0};
    if (!obj || rd(obj, &vt, 8) || rd(obj + 8, &str, 8) || !str || rd(str, old, sizeof old - 1)) {
        LOG("gta: captured object unreadable (hits %u)", hits);
        return;
    }
    if (vt != g_base + 0xA7B7D20u - 0x400000u) { LOG("gta: captured object has an unexpected vtable"); return; }
    g_cap_tobj = obj;
    LOG("gta: captured the station name text (\"%s\", hits %u)", old, hits);
}

int gta_install(void) {
    if (g_pid < 0 || !g_obj) { LOG("gta: no game or no radio object"); return -1; }
    g_cr3 = proc_cr3(g_pid);
    if (!g_cr3) { LOG("gta: cannot read the game's page tables"); return -1; }

    if (g_ext_caves) { LOG("gta: VI-Patch owns the caves, reusing them"); return 1; }

    // Nothing to hijack means nothing to keep silent, so only clone onto our own page
    // when we added the station ourselves.
    if (!g_ext_custom) {
        uint32_t zero[4] = { 0, 0, 0, 0 };
        prw(g_base + GTA_STATE, zero, sizeof zero, 1);
        prw(g_base + GTA_STATE + 0x18, &g_clone, 8, 1);     // G_CLONEP

        int r = install_cave(GTA_SKIP_SITE, GTA_SKIP_CAVE, CAVE_SKIP, CAVE_SKIP_LEN, S_ORIG, 8);
        if (r < 0) return -1;
        g_skip_installed = r;

        r = install_cave(GTA_OFF_SITE, GTA_OFF_CAVE, CAVE_OFF, CAVE_OFF_LEN, SITE_ORIG, 7);
        if (r < 0) return -1;
        g_off_installed = r;
    } else {
        LOG("gta: station belongs to VI-Patch, not installing the silent/off caves");
    }

    cap_install();
    return 1;
}

void gta_uninstall(void) {
    if (g_pid < 0 || !g_cr3) return;
    if (g_ext_caves) return;
    if (g_skip_installed) { prw(g_base + GTA_SKIP_SITE, (void *)S_ORIG, 8, 1); g_skip_installed = 0; }
    if (g_off_installed) { prw(g_base + GTA_OFF_SITE, (void *)SITE_ORIG, 7, 1); g_off_installed = 0; }
    if (g_cap_installed) { prw(g_base + GTA_CAP_SITE, &g_cap_site_bak, 8, 1); g_cap_installed = 0; }
    LOG("gta: caves removed");
}

// ---- polling --------------------------------------------------------------

int gta_is_custom(void) {
    if (g_pid < 0 || !g_obj) return -1;
    cap_poll();

    uint64_t veh = rq(g_obj + O_VEH), cur = rq(g_obj + O_CUR);
    uint8_t on = 0;
    rd(g_obj + O_RADIO_ON, &on, 1);
    if (!cur) return -1;
    int is_custom = (cur == g_clone && veh && on == 1);

    // Keep our station silent: the game would otherwise start its own stream for it.
    if (is_custom && g_off_installed) {
        uint32_t n = rdw(g_obj + O_MAPN);
        uint64_t tb = rq(g_obj + O_MAPB), hit = 0, any = 0;
        if (n && tb && n <= 4096) {
            static uint8_t bk[0x110];
            for (uint32_t b = 0; b < n; b++) {
                if (rd(tb + (uint64_t)b * 0x110, bk, sizeof bk)) break;
                for (int s = 0; s < 16; s++) {
                    if (bk[s] & 0x80) continue;
                    uint64_t e;
                    memcpy(&e, bk + 0x18 + s * 16, 8);
                    if (!e) continue;
                    uint64_t est = rq(e + E_ST);
                    uint8_t eon = 0;
                    rd(e + E_ON, &eon, 1);
                    if (est == g_clone && g_clone) { if (eon) hit = e; else if (!any) any = e; }
                }
            }
        }
        uint64_t em = hit ? hit : any;
        if (em) {
            uint8_t eon = 0;
            rd(em + E_ON, &eon, 1);
            if (eon) {
                uint32_t v = 2;
                uint64_t p = em;
                prw(g_base + GTA_OFF_STATE_REQV, &v, 4, 1);
                prw(g_base + GTA_OFF_STATE_REQP, &p, 8, 1);
            }
        }
    }
    return is_custom ? 1 : 0;
}

void gta_set_name(const char *title) {
    if (!g_cap_tobj || g_cap_installed != 2) return;
    uint64_t vt = 0, str = 0;
    if (rd(g_cap_tobj, &vt, 8) || rd(g_cap_tobj + 8, &str, 8) || !str) return;
    if (vt != g_base + 0xA7B7D20u - 0x400000u) return;

    const char *text = (title && title[0]) ? title : "Custom";
    size_t tl = strlen(text);
    if (tl > 30) tl = 30;
    char buf[32];
    memcpy(buf, text, tl);
    buf[tl] = 0;

    char cur[32] = {0};
    rd(str, cur, sizeof cur - 1);
    if (strncmp(cur, buf, tl + 1)) wr(str, buf, tl + 1);
    wr(g_base + GTA_NAME_BUF, buf, tl + 1);
}

// ---- wheel thumbnail ------------------------------------------------------
// The station's wheel row borrows the donor station's icon key (ui_entry() copies it into the UI table),
// so the picture the wheel draws is the one the game made for THAT key. We do not make a texture: making
// one needs a UI thread to call the game's image factory, and this payload already owns the only site that
// reaches one (0x1F6B340) for the station name. Instead we find the texture the game already made for the
// donor key and write our cover straight into its pixel memory. VI-Patch verified on a console
// (2026-12-04) that such a write shows at once, even with the wheel open, and that no new texture is
// needed per song - so this is the whole live-update mechanism.
//
// Two things this must never do, both learned from VI-Patch on hardware:
//   - never put our own texture into the game's streaming icon slot (its unload path frees that slot
//     through the streaming pool; ours is not from that pool -> int 0x41, VI-Patch issue #135).
//     We only ever WRITE PIXELS into a texture the game itself owns, so there is nothing to free.
//   - never dereference inside the game: every step here runs in the payload process through
//     kernel_proc_copyout, where a bad address is an error instead of a fault.

// Our UI row's icon key (ui_entry() sets it to the donor's). Read live rather than cached: the game
// rebuilds the table when a save loads, and a stale key would point at the wrong texture.
static uint64_t icon_key(void) {
    uint64_t tab = 0;
    uint16_t cnt = 0;
    if (!g_obj || !g_clone) return 0;
    if (rd(g_obj + O_TAB, &tab, 8) || !tab) return 0;
    if (rd(g_obj + O_TAB_CNT, &cnt, 2) || !cnt || cnt > 64) return 0;
    static uint8_t t[64 * 0x18];
    if (rd(tab, t, (size_t)cnt * 0x18)) return 0;
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t h;
        memcpy(&h, t + i * 0x18, 4);
        if (h != RC_HASH) continue;
        uint64_t key;
        memcpy(&key, t + i * 0x18 + 8, 8);
        return key;
    }
    return 0;
}

// Resolve an icon key to the texture the game made for it. Layout from VI-Patch's payload (game
// 0x2917FA0, read here without calling it):
//   bucket  [0xE379C10 + (key & 0xFFF) * 8]      entries, low 41 bits == key >> 23
//   count   u16 [0xE377C00 + (key & 0xFFF) * 2]
//   object  [[0xE376C00 + page * 8]] + off       page = bits 41..48, off = (bits 49..63) * 8
//   slot    [0xE76F230] + (u16 [object + 6] << 4); +0 = texture
// The row only exists after the wheel has drawn it once, so a miss here is normal before then.
static uint64_t icon_texture(uint64_t key) {
    uint64_t bucket = 0, base = 0, slotbase = 0;
    uint16_t n = 0;
    if (grd(g_base + RVA_ICON_BUCKET + (uint64_t)(key & 0xFFF) * 8, &bucket, 8) || !bucket) return 0;
    if (grd(g_base + RVA_ICON_COUNT + (uint64_t)(key & 0xFFF) * 2, &n, 2) || !n || n > 512) return 0;
    if (grd(g_base + RVA_ICON_OBJP, &base, 8) || !base) return 0;
    if (grd(g_base + RVA_ICON_SLOTS, &slotbase, 8) || !slotbase) return 0;

    static uint64_t ent[512];
    if (n > sizeof ent / sizeof *ent) return 0;
    if (grd(bucket, ent, (size_t)n * 8)) return 0;

    uint64_t want = (uint64_t)key >> 23;
    for (uint32_t i = 0; i < n; i++) {
        if ((ent[i] & 0x1FFFFFFFFFfull) != want) continue;
        uint32_t page = (uint32_t)((ent[i] >> 41) & 0xFF);
        uint64_t off = (ent[i] >> 49) * 8;
        uint64_t pagep = 0, obj = 0;
        if (grd(base + (uint64_t)page * 8, &pagep, 8) || !pagep) return 0;
        if (grd(pagep + off, &obj, 8) || !obj) return 0;
        uint16_t idx = 0;
        if (grd(obj + 6, &idx, 2)) return 0;
        uint64_t tex = 0;
        if (grd(slotbase + (uint64_t)idx * 0x10, &tex, 8) || !tex) return 0;
        return tex;
    }
    return 0;
}

// Is this really a 128x128 RGBA picture whose pixel memory we can write? Returns the pixel address, or 0.
// Two layouts exist in the game and the wheel's slot can hold either, so both are tried:
//   - a grcTexture: pixels at +0x18, size not always page-aligned (VI-Patch saw 0x...ac00)
//   - a UI texture wrapper: pixels at [[+0x60] + 0x18]
// Both report 128x128 at +0x38 (VI-Patch's tex_dims_ok reads that on both kinds). Each candidate is probed
// at both ends before a single byte is written, because a region can be readable at its start and unmapped
// at its end. Which layout hit is logged, so a console run says immediately whether this guess held.
static uint64_t icon_plane_at(uint64_t mem) {
    if (!mem || (mem & 0xFF)) return 0;
    uint8_t probe[8] = { 0 };
    if (rd(mem, probe, sizeof probe)) return 0;
    if (rd(mem + 128 * 512 - 8, probe, sizeof probe)) return 0;
    return mem;
}

static uint64_t icon_plane(uint64_t tex) {
    if (!tex || (tex & 7)) return 0;
    uint16_t wh[2] = { 0, 0 };
    if (grd(tex + 0x38, wh, 4)) return 0;
    if (wh[0] != 0x80 || wh[1] != 0x80) return 0;

    uint64_t mem = 0;
    if (!grd(tex + 0x18, &mem, 8) && (g_icon_plane = icon_plane_at(mem))) {
        g_icon_layout = 'd';                 // direct: a grcTexture
        return g_icon_plane;
    }
    uint64_t wrap = 0;
    if (!grd(tex + 0x60, &wrap, 8) && wrap && !grd(wrap + 0x18, &mem, 8) && (g_icon_plane = icon_plane_at(mem))) {
        g_icon_layout = 'w';                 // wrapped: a UI texture around a grcTexture
        return g_icon_plane;
    }
    g_icon_layout = 0;
    return 0;
}

// Copy a 128x128 RGBA cover into an already-validated icon plane (128 rows of 512 B).
// This is the whole per-song update: one 64 KB copy, no texture, no UI thread.
int gta_write_icon(uint64_t plane, const unsigned char *rgba128) {
    if (g_pid < 0 || !plane || !rgba128) return -1;
    if (wr(plane, rgba128, 128 * 128 * 4)) return -1;
    g_icon_writes++;
    return 0;
}

// Offer a 128x128 RGBA cover for the station's wheel row (NULL clears it).
// 1 = written, 0 = no icon key yet or the row has not been drawn, -1 = error.
int gta_set_icon(const unsigned char *rgba128) {
    if (g_pid < 0) return -1;
    if (!rgba128) { g_icon_plane = 0; return 0; }
    uint64_t plane = icon_plane(g_icon_tex);
    if (!plane) {
        uint64_t key = icon_key();
        if (!key) return 0;                     // no donor icon yet: nothing to draw into
        uint64_t tex = icon_texture(key);
        if (!tex) { g_icon_tex = 0; return 0; } // the wheel has not drawn the row yet
        plane = icon_plane(tex);
        if (!plane) { g_icon_tex = 0; return -1; }
        g_icon_tex = tex;
        g_icon_plane = plane;
        LOG("gta: wheel icon texture %llx, pixels %llx (%s)", (unsigned long long)tex, (unsigned long long)plane, g_icon_layout == 'w' ? "wrapped" : "direct");
    }
    if (gta_write_icon(plane, rgba128)) { LOG("gta: writing the thumbnail failed"); return -1; }
    return 1;
}

// 1 = a thumbnail is in use, 0 = not (yet), -1 = no game.
int gta_icon_state(void) {
    if (g_pid < 0) return -1;
    return g_icon_plane ? 1 : 0;
}

int gta_in_vehicle(void) {
    if (g_pid < 0) return -1;
    uint64_t ped = 0, words = 0, tbl = 0, cbase = 0, cstride = 0;
    uint32_t id = 0, slots = 0, fl = 0;
    uint16_t w = 0;
    if (!grd(g_base + RVA_PED, &ped, 8) || !ped || !grd(ped + 0x9C, &id, 4)) return -1;
    if ((id & 0x3E0000) != 0x60000) return -1;
    if (!grd(g_base + RVA_ECS_STR, &slots, 4) || !grd(g_base + RVA_ECS_WRD, &words, 8) || !words) return -1;
    uint32_t idx = (id & 0x1FFFF) * slots + ECS_SLOT_VEH;
    if (!grd(words + (uint64_t)idx * 2, &w, 2)) return -1;
    if (w == 0xFFFF) return 0;
    if (!grd(g_base + RVA_ECS_TBL, &tbl, 8) || !tbl) return -1;
    if (!grd(tbl + ECS_SLOT_VEH * 0x10, &cbase, 8) || !grd(tbl + ECS_SLOT_VEH * 0x10 + 8, &cstride, 8)) return -1;
    if (!grd(w * cstride + cbase + 0x10, &fl, 4)) return -1;
    return (fl & VEH_FLAG_IN) ? 1 : 0;
}

// Is the game paused? That covers the pause menu and the map (both stop the game), and it is what
// VI-Patch gates its own radio wheel code on (0xADB71AD == 0 means "not paused").
// Returns 1 = paused, 0 = playing, -1 = can't tell.
int gta_game_paused(void) {
    if (g_pid < 0) return -1;
    unsigned char tf[2] = { 0, 0 };
    if (grd(g_base + RVA_TIMEFLAGS, tf, 2)) return -1;
    return tf[1] ? 1 : 0;
}

int gta_poll_pad(void) {
    if (g_pid < 0) return 0;
    uint32_t h = 0;
    if (rd(g_base + PAD0_HELD, &h, 4)) return 0;
    int nx = (h & 0x2008) == 0x2008, pv = (h & 0x8008) == 0x8008;
    int was_nx = (g_pad_last & 0x2008) == 0x2008, was_pv = (g_pad_last & 0x8008) == 0x8008;
    g_pad_last = (int)h;
    if (nx && !was_nx) return 1;
    if (pv && !was_pv) return -1;
    return 0;
}

void gta_tune_custom(void) {
    if (g_pid < 0 || !g_obj || !g_clone) return;
    if (rq(g_obj + O_CUR) == g_clone) return;
    wr(g_obj + O_CUR, &g_clone, 8);
    uint32_t one = 1;
    wr(g_obj + O_CHANGE, &one, 4);
}

int gta_check_readd(void) {
    if (g_pid < 0 || !g_obj) return 0;
    uint64_t obj = rq(g_base + OBJ_RVA);
    if (!obj) return 0;
    g_obj = obj;
    uint32_t count = rdw(obj + O_COUNT), wheel = rdw(obj + O_WHEEL);
    if (count < 1 || count > 255) return 0;
    static uint64_t list[256];
    if (rd(obj + O_LIST, list, 8ull * count)) return 0;
    for (uint32_t i = 0; i < count; i++)
        if (list[i] == g_clone) return 0;
    return count == 141 && wheel == 22;
}

// ---- lifecycle ------------------------------------------------------------

int gta_attach(void) {
    if (g_pid >= 0) return 0;
    g_pid = find_gta();
    if (g_pid < 0) return -1;
    g_base = 0x400000;

    g_vipatch = port_busy(47991);
    // Clone page: ours by default. If VI-Patch's Custom radio is running it owns
    // 0xE7C6000, so we hijack a station in place instead of cloning (no new memory).
    g_clone = g_base + 0xE7C6000u;
    g_inplace = 0;

    struct stat sb;
    if (stat("/data/ps5-fg-mvfg", &sb) == 0 && (sb.st_mode & S_IFMT) == S_IFDIR) {
        g_inplace = 1;
        LOG("gta: MVFG present, station will be hijacked in place");
    }
    if (g_vipatch) {
        g_inplace = 1;
        g_ext_caves = 1;
        LOG("gta: VI-Patch present, attaching to its Custom station and caves");
    }
    if (g_inplace) g_clone = g_base + 0xE7C3000u;   // spare page, never VI-Patch's

    LOG("gta: GTA VI pid %d, base 0x%llx, clone 0x%llx%s", (int)g_pid,
        (unsigned long long)g_base, (unsigned long long)g_clone, g_inplace ? " (in place)" : "");
    return 0;
}

int gta_detach(void) { return g_pid; }

int gta_coexist_info(void) { return g_vipatch | (g_inplace << 1) | (g_ext_custom << 2); }

#else  /* !YTR_PS5: host build has no game to talk to */

int gta_attach(void) { return -1; }
int gta_detach(void) { return -1; }
int gta_add_station(void) { return -1; }
int gta_install(void) { return -1; }
void gta_uninstall(void) {}
int gta_is_custom(void) { return -1; }
void gta_set_name(const char *title) { (void)title; }
int gta_in_vehicle(void) { return -1; }
int gta_game_paused(void) { return -1; }
int gta_set_icon(const unsigned char *rgba128) { (void)rgba128; return -2; }
int gta_icon_state(void) { return -2; }
int gta_write_icon(uint64_t plane, const unsigned char *rgba128) { (void)plane; (void)rgba128; return -1; }
int gta_poll_pad(void) { return 0; }
void gta_tune_custom(void) {}
int gta_check_readd(void) { return 0; }
int gta_coexist_info(void) { return 0; }

#endif
