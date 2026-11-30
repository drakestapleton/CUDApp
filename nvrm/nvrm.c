/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/*
 * nvrm.c -- PHYSICS native accelerator substrate (NVRM client), used by M16 qualification,
 * FORGE realization and the NVRM gates in this tree. M17 (OMEGA_BLACKWELL_VECTOR) was
 * qualified in aien-spark/omega, not here (aien-architecture doctrine/ROADMAP.md).
 * See nvrm.h. Sequence follows the NVIDIA open kernel module ABI (580.173.02).
 */

#include "nvrm.h"
#include "omega_ampere_qmd.h"
#include "omega_gpu_chip.h"
#include "cpu_barrier.h"
#include "cudapp_native.h"
#include "nvrm_policy.h"
#include "nvrm_struct.h"


#include <errno.h>
#include <stddef.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "nvos.h"
#include "nv-ioctl.h"
#include "nv-ioctl-numbers.h"
#include "nv_escape.h"
#include "uvm_linux_ioctl.h"
#include "uvm_ioctl.h"
#include "nv-unix-nvos-params-wrappers.h"
#include "class/clc361.h"
#include "class/cl0000.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "class/cl0070.h"
#include "class/cl003e.h"
#include "class/cl0040.h"
#include "class/cl90f1.h"
#include "class/cl9067.h"
#include "class/cla06c.h"
#include "class/clc96f.h"
#include "class/clcec0.h"
#include "class/clc661.h"
#include "alloc/alloc_channel.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl0080/ctrl0080gpu.h"
#include "ctrl/ctrl2080/ctrl2080gpu.h"
#include "ctrl/ctrl2080/ctrl2080gr.h"
#include "ctrl/ctrla06c.h"
#include "ctrl/ctrlc36f.h"
/* Keep the vendor C layout as an explicit differential oracle, not a fallback. */
#ifndef CUDAPP_MIGRATION_PENDING_C_NVRM
#define CUDAPP_MIGRATION_PENDING_C_NVRM 0
#endif

#if !CUDAPP_MIGRATION_PENDING_C_NVRM
static int rm_wire(void *out, size_t size, uint64_t op, const uint64_t fields[16]) {
    unsigned char bytes[64];
    uint64_t length = 0;
    if (omega_nvrm_wire_pack(&length, op, fields, 16, bytes, 64) || length != size) {
        errno = EPROTO;
        return -1;
    }
    memcpy(out, bytes, size);
    return 0;
}
/* Marshal API values, then let Omega own every byte of the UVM request,
 * including unused per-GPU attributes and ABI padding. */
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
static int uvm_wire(unsigned long cmd, void *params) {
    uint64_t a[16] = {0}, n = 0;
    unsigned char uuid[16] = {0}, bytes[56];
    size_t size = 0;
    switch (cmd) {
    case UVM_INITIALIZE: {
        UVM_INITIALIZE_PARAMS *p = params; a[0] = p->flags; size = sizeof *p; break;
    }
    case UVM_MM_INITIALIZE: {
        UVM_MM_INITIALIZE_PARAMS *p = params; a[0] = (uint32_t)p->uvmFd; size = sizeof *p; break;
    }
    case UVM_REGISTER_GPU: {
        UVM_REGISTER_GPU_PARAMS *p = params;
        memcpy(uuid, p->gpu_uuid.uuid, sizeof uuid);
        a[0] = (uint32_t)p->rmCtrlFd; a[1] = p->hClient; a[2] = p->hSmcPartRef;
        size = sizeof *p; break;
    }
    case UVM_UNREGISTER_GPU: {
        UVM_UNREGISTER_GPU_PARAMS *p = params;
        memcpy(uuid, p->gpu_uuid.uuid, sizeof uuid); size = sizeof *p; break;
    }
    case UVM_REGISTER_GPU_VASPACE: {
        UVM_REGISTER_GPU_VASPACE_PARAMS *p = params;
        memcpy(uuid, p->gpuUuid.uuid, sizeof uuid);
        a[0] = (uint32_t)p->rmCtrlFd; a[1] = p->hClient; a[2] = p->hVaSpace;
        size = sizeof *p; break;
    }
    case UVM_UNREGISTER_GPU_VASPACE: {
        UVM_UNREGISTER_GPU_VASPACE_PARAMS *p = params;
        memcpy(uuid, p->gpuUuid.uuid, sizeof uuid); size = sizeof *p; break;
    }
    case UVM_REGISTER_CHANNEL: {
        UVM_REGISTER_CHANNEL_PARAMS *p = params;
        memcpy(uuid, p->gpuUuid.uuid, sizeof uuid);
        a[0] = (uint32_t)p->rmCtrlFd; a[1] = p->hClient; a[2] = p->hChannel;
        a[3] = p->base; a[4] = p->length; size = sizeof *p; break;
    }
    case UVM_UNREGISTER_CHANNEL: {
        UVM_UNREGISTER_CHANNEL_PARAMS *p = params;
        memcpy(uuid, p->gpuUuid.uuid, sizeof uuid);
        a[0] = p->hClient; a[1] = p->hChannel; size = sizeof *p; break;
    }
    case UVM_CREATE_EXTERNAL_RANGE: {
        UVM_CREATE_EXTERNAL_RANGE_PARAMS *p = params;
        a[0] = p->base; a[1] = p->length; size = sizeof *p; break;
    }
    case UVM_FREE: {
        UVM_FREE_PARAMS *p = params;
        a[0] = p->base; a[1] = p->length; size = sizeof *p; break;
    }
    case UVM_MAP_EXTERNAL_ALLOCATION: {
        UVM_MAP_EXTERNAL_ALLOCATION_PARAMS *p = params;
        memcpy(uuid, p->perGpuAttributes[0].gpuUuid.uuid, sizeof uuid);
        a[0] = p->base; a[1] = p->length; a[2] = p->offset; a[3] = p->gpuAttributesCount;
        a[4] = (uint32_t)p->rmCtrlFd; a[5] = p->hClient; a[6] = p->hMemory;
        a[7] = p->perGpuAttributes[0].gpuMappingType;
        /* The client deliberately maps exactly one GPU. Never silently drop a
         * future multi-GPU caller's attributes. */
        if (a[3] != 1 || omega_nvrm_uvm_map_wire(&n, a, 16, uuid, 16,
                                               params, sizeof *p) || n != sizeof *p) {
            errno = EPROTO; return -1;
        }
        return 0;
    }
    default: errno = EINVAL; return -1;
    }
    if (omega_nvrm_uvm_wire(&n, cmd, a, 16, uuid, 16, bytes, sizeof bytes) || n != size) {
        errno = EPROTO; return -1;
    }
    memcpy(params, bytes, size);
    return 0;
}
#endif
#endif

static int fail(Nvrm *rm, const char *fmt, ...);

/* Pure class admission lives in seeded Omega. Class IDs are vendor constants:
 * open-gpu-doc clc7c0.h, clc56f.h, and vendored clc361.h / clc661.h. */
static int select_classes(Nvrm *rm, const uint32_t *classes, uint32_t count,
                          uint16_t vendor_id, uint16_t device_id) {
    rm->compute_class = rm->gpfifo_class = rm->usermode_class = 0;
    rm->target_sm = 0; rm->discrete = 0;
    uint64_t m[16] = {1, rm->sm_version,
        NV2080_CTRL_GR_INFO_SM_VERSION_8_06, NV2080_CTRL_GR_INFO_SM_VERSION_12_01,
        OMEGA_AMPERE_COMPUTE_B, OMEGA_AMPERE_GPFIFO_A, VOLTA_USERMODE_A,
        BLACKWELL_COMPUTE_B, BLACKWELL_CHANNEL_GPFIFO_A, HOPPER_USERMODE_A,
        0, 0, NV2080_CTRL_GR_INFO_SM_VERSION_10_04, vendor_id, device_id};
    /* Marshal the vendor's class-list presence, without selecting a target. */
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t k = 0; k < 3; k++) {
            if (classes[i] == m[4 + k]) m[10] |= 1u << k;
            if (classes[i] == m[7 + k]) m[11] |= 1u << k;
        }
    }
    uint32_t selected[64];
    if (omega_ampere_policy(m, selected) != 0)
        return fail(rm, "unsupported SM 0x%x or missing target classes", rm->sm_version);
    rm->target_sm = selected[0]; rm->discrete = (uint8_t)selected[1];
    rm->compute_class = selected[2]; rm->gpfifo_class = selected[3]; rm->usermode_class = selected[4];
    return 0;
}
#define NV_IOWR(nr, sz) _IOC(_IOC_READ | _IOC_WRITE, NV_IOCTL_MAGIC, (nr), (sz))
#include "native_client.h"

/* The platform marker poll's lookup (src/omega_gpu_platform_linux.c ref_poll_word). 0: cpu lies in one checked
 * live mapping of rm; *mapping and *offset are that mapping's token and byte offset and *ctx is rm's own transport
 * context, the only context the token is valid in. No registry, no global: the caller names the Nvrm. */
int omega_gpu_live_marker(const Nvrm *rm, const void *cpu, uint64_t *mapping, uint64_t *offset,
                          struct omega_native_context **ctx) {
    if (!ctx || !mapping || !offset) { errno = EINVAL; return -1; }
    *ctx = NULL;
#if NVRM_C_TRANSPORT
    (void)rm; (void)cpu;
    errno = ENOTSUP;
    return -1;
#else
    if (!rm) { errno = EINVAL; return -1; }
    if (nvrm_live_token(rm, cpu, sizeof(uint32_t), mapping, offset) != 0) return -1;
    *ctx = rm->omega_context;
    return 0;
#endif
}

static int fail(Nvrm *rm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rm->err, sizeof rm->err, fmt, ap);
    va_end(ap);
    return -1;
}

/* One /proc/meminfo value in kB, or 0 when it cannot be read. An RM_ALLOC
 * refused with NV_ERR_NO_MEMORY is only explained next to the size asked for
 * and the host's memory at that moment (sovereign-core #239). Both numbers
 * matter: the RM system-memory path failed on low MemFree while MemAvailable
 * was high (omega#327, two arms), so MemAvailable alone would read as fine. */
static unsigned long long meminfo_kb(const char *key) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[256];
    unsigned long long kb = 0;
    size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
        if (strncmp(line, key, klen) != 0 || line[klen] != ':') continue;
        if (sscanf(line + klen + 1, " %llu kB", &kb) != 1) kb = 0;
#else
        uint64_t state[2] = {0, 0}, matched = 0;
        if (omega_nvrm_counts(&matched, 0, line, strlen(line), key, klen, state, 2)) break;
        if (!matched) continue;
        kb = state[1];
#endif
        break;
    }
    fclose(f);
    return kb;
}

/* Rewrite rm->err after a failed memory RM_ALLOC so it also carries the
 * requested size, MemFree and MemAvailable. */
static int fail_alloc_context(Nvrm *rm, uint64_t size) {
    char prev[sizeof rm->err];
    memcpy(prev, rm->err, sizeof prev);
    return fail(rm, "%s for %llu bytes, MemFree %llu kB, MemAvailable %llu kB", prev,
                (unsigned long long)size, meminfo_kb("MemFree"), meminfo_kb("MemAvailable"));
}

/* Free physically contiguous blocks of at least `order` pages across all zones
 * (/proc/buddyinfo), or ULLONG_MAX when the file cannot be read. Order 9 is the
 * 2 MiB block the channel's main context buffer needs. */
static unsigned long long buddy_free_blocks_ge(unsigned order) {
    FILE *f = fopen("/proc/buddyinfo", "r");
    if (!f) return ULLONG_MAX;
    char line[512];
    unsigned long long total = 0;
    while (fgets(line, sizeof line, f)) {
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
        const char *p = strstr(line, "zone");
        if (!p) continue;
        p += 4;
        while (*p == ' ') p++;
        while (*p && *p != ' ') p++;           /* zone name */
        unsigned long long n;
        for (unsigned o = 0; o < 32 && sscanf(p, " %llu", &n) == 1; o++) {
            if (o >= order) total += n;
            while (*p == ' ') p++;
            while (*p && *p != ' ') p++;
        }
#else
        uint64_t state[2] = {order, total}, unused;
        if (omega_nvrm_counts(&unused, 1, line, strlen(line), "", 0, state, 2)) {
            fclose(f);
            return ULLONG_MAX;
        }
        total = state[1];
#endif
    }
    fclose(f);
    return total;
}

/* Rewrite rm->err after the compute-object RM_ALLOC stayed NV_ERR_NO_MEMORY
 * through every retry, so the line names the attempts, the wait and the host's
 * supply of 2 MiB blocks at that moment. */
static int fail_channel_no_memory(Nvrm *rm, uint32_t attempts, uint32_t delay_ms) {
    char prev[sizeof rm->err];
    memcpy(prev, rm->err, sizeof prev);
    unsigned long long blocks = buddy_free_blocks_ge(9);
    char blocks_text[32];
    if (blocks == ULLONG_MAX) snprintf(blocks_text, sizeof blocks_text, "UNKNOWN");
    else snprintf(blocks_text, sizeof blocks_text, "%llu", blocks);
    return fail(rm, "%s after %u attempts over %u ms; MemFree %llu kB, free 2 MiB blocks %s", prev, attempts,
                (attempts > 1 ? attempts - 1 : 0) * delay_ms, meminfo_kb("MemFree"), blocks_text);
}

static int nv_ioctl(int fd, unsigned nr, void *arg, size_t sz) {
    return nvrm_rm_ioctl(fd, nr, arg, sz);
}

static int uvm(Nvrm *rm, int fd, unsigned long cmd, void *params, NV_STATUS *st);

static int rm_alloc(Nvrm *rm, uint32_t parent, uint32_t cls, void *params, uint32_t psz, uint32_t *out) {
    rm->last_rm_status = 0;
    if (cls == rm->compute_class && rm->inject_rm_alloc_no_memory) {
        rm->inject_rm_alloc_no_memory--;
        rm->last_rm_status = NV_ERR_NO_MEMORY;
        return fail(rm, "RM_ALLOC class 0x%x status 0x%x (NV_ERR_NO_MEMORY) [injected]", cls, NV_ERR_NO_MEMORY);
    }
    uint64_t hdec = nvrm_policy_hnext(cls, rm->next_handle, rm->rm_alloc_accepted);
    if (hdec & (1ull << 32))
        return fail(rm, "RM handle or accounting space exhausted");
    uint32_t new_handle = (uint32_t)hdec;
    if (hdec & (1ull << 33)) rm->next_handle++;
    NVOS21_PARAMETERS p;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&p, 0, sizeof p);
    p.hRoot = rm->root;
    p.hObjectParent = parent;
    p.hObjectNew = new_handle;
    p.hClass = cls;
    p.pAllocParms = NV_PTR_TO_NvP64(params);
    p.paramsSize = psz;
#else
    uint64_t fields[16] = {rm->root, parent,
        new_handle, cls, (uintptr_t)params, psz};
    if (rm_wire(&p, sizeof p, 1, fields)) return fail(rm, "RM_ALLOC wire refused");
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_RM_ALLOC, &p, sizeof p) != 0)
        return fail(rm, "RM_ALLOC class 0x%x ioctl errno %d", cls, errno);
    rm->last_rm_status = p.status;
    uint64_t sc = nvrm_policy_nrstat(p.status);
    if (sc != 0)
        return fail(rm, "RM_ALLOC class 0x%x status 0x%x%s", cls, p.status,
                    sc == 1 ? " (NV_ERR_NO_MEMORY)" : "");
    rm->rm_alloc_accepted++;
    *out = p.hObjectNew;
    return 0;
}

static int rm_free(Nvrm *rm, uint32_t parent, uint32_t obj) {
    if (!obj) return 0;
    if (rm->rm_free_accepted == UINT64_MAX) return fail(rm, "RM free accounting exhausted");
    if (rm->inject_rm_free_failure) {
        rm->inject_rm_free_failure = 0;
        return fail(rm, "injected RM_FREE failure for handle 0x%x", obj);
    }
    NVOS00_PARAMETERS f;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&f, 0, sizeof f);
    f.hRoot = rm->root;
    f.hObjectParent = parent;
    f.hObjectOld = obj;
#else
    uint64_t fields[16] = {rm->root, parent, obj};
    if (rm_wire(&f, sizeof f, 3, fields)) return fail(rm, "RM_FREE wire refused");
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_RM_FREE, &f, sizeof f) != 0)
        return fail(rm, "RM_FREE handle 0x%x errno %d", obj, errno);
    if (f.status != NV_OK) return fail(rm, "RM_FREE handle 0x%x status 0x%x", obj, f.status);
    rm->rm_free_accepted++;
    return 0;
}

static int uvm_free_checked(Nvrm *rm, uint64_t va, uint64_t size) {
    if (rm->inject_uvm_free_failure) {
        rm->inject_uvm_free_failure = 0;
        return fail(rm, "injected UVM_FREE failure for VA 0x%lx", (unsigned long)va);
    }
    UVM_FREE_PARAMS uf;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&uf, 0, sizeof uf);
    uf.base = va;
    uf.length = size;
#else
    NS_FILL(uf, 20, va, size);
#endif
    return uvm(rm, rm->fd_uvm, UVM_FREE, &uf, &uf.rmStatus);
}

static int dma_unmap_checked(Nvrm *rm, uint32_t hmem, uint64_t va, uint64_t size) {
    NVOS47_PARAMETERS p;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&p, 0, sizeof p);
    p.hClient = rm->root;
    p.hDevice = rm->device;
    p.hDma = rm->virtmem;
    p.hMemory = hmem;
    p.dmaOffset = va;
    p.size = size;
#else
    uint64_t fields[16] = {rm->root, rm->device, rm->virtmem, hmem, 0, va, size};
    if (rm_wire(&p, sizeof p, 6, fields)) return fail(rm, "RM_UNMAP_MEMORY_DMA wire refused");
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_RM_UNMAP_MEMORY_DMA, &p, sizeof p) != 0)
        return fail(rm, "RM_UNMAP_MEMORY_DMA errno %d", errno);
    if (p.status != NV_OK) return fail(rm, "RM_UNMAP_MEMORY_DMA status 0x%x", p.status);
    return 0;
}

static int rm_control(Nvrm *rm, uint32_t obj, uint32_t cmd, void *params, uint32_t psz) {
    NVOS54_PARAMETERS p;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&p, 0, sizeof p);
    p.hClient = rm->root;
    p.hObject = obj;
    p.cmd = cmd;
    p.params = NV_PTR_TO_NvP64(params);
    p.paramsSize = psz;
#else
    uint64_t fields[16] = {rm->root, obj, cmd, 0, (uintptr_t)params, psz};
    if (rm_wire(&p, sizeof p, 2, fields)) return fail(rm, "RM_CONTROL wire refused");
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_RM_CONTROL, &p, sizeof p) != 0)
        return fail(rm, "RM_CONTROL 0x%x ioctl errno %d", cmd, errno);
    if (p.status != 0) return fail(rm, "RM_CONTROL 0x%x status 0x%x", cmd, p.status);
    return 0;
}

static int uvm(Nvrm *rm, int fd, unsigned long cmd, void *params, NV_STATUS *st) {
#if !CUDAPP_MIGRATION_PENDING_C_NVRM && CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    if (uvm_wire(cmd, params)) return fail(rm, "UVM 0x%lx wire refused", cmd);
#endif
    if (nvrm_uvm_ioctl(fd, cmd, params) != 0) return fail(rm, "UVM 0x%lx errno %d", cmd, errno);
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    if (st && *st != NV_OK) return fail(rm, "UVM 0x%lx status 0x%x", cmd, *st);
#else
    (void)st;
    uint64_t size = 0, status = 0, unused = 0;
    if (omega_nvrm_struct(&size, 8, cmd, &unused, 1, params, 0) || !size ||
        omega_nvrm_struct(&status, 6, cmd, &unused, 1, params, size))
        return fail(rm, "UVM response decode refused");
    if (status != NV_OK) return fail(rm, "UVM 0x%lx status 0x%x", cmd, (unsigned)status);
#endif
    return 0;
}

static int open_dev_fd(Nvrm *rm) {
    char path[32];
    snprintf(path, sizeof path, "/dev/nvidia%u", rm->minor);
    int fd = nvrm_file_open(path);
    if (fd < 0) return fail(rm, "open %s errno %d", path, errno);
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    nv_ioctl_register_fd_t r = { .ctl_fd = rm->fd_ctl };
#else
    nv_ioctl_register_fd_t r;
    uint64_t fields[16] = {(uint32_t)rm->fd_ctl};
    if (rm_wire(&r, sizeof r, 7, fields)) { nvrm_file_close(fd); return fail(rm, "REGISTER_FD wire refused"); }
#endif
    if (nv_ioctl(fd, NV_ESC_REGISTER_FD, &r, sizeof r) != 0) { nvrm_file_close(fd); return fail(rm, "REGISTER_FD errno %d", errno); }
    return fd;
}

/* Map an RM memory object into this process at a fixed CPU address. */
static void *map_to_cpu(Nvrm *rm, uint32_t hmem, uint64_t size, void *target, uint32_t flags, int system) {
    int fd = system ? nvrm_file_open("/dev/nvidiactl") : open_dev_fd(rm);
    if (fd < 0) { fail(rm, "map fd"); return MAP_FAILED; }
    nv_ioctl_nvos33_parameters_with_fd m;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&m, 0, sizeof m);
    m.fd = fd;
    m.params.hClient = rm->root;
    m.params.hDevice = rm->device;
    m.params.hMemory = hmem;
    m.params.length = size;
    m.params.flags = flags;
#else
    uint64_t fields[16] = {rm->root, rm->device, hmem, 0, size, 0, flags, (uint32_t)fd};
    if (rm_wire(&m, sizeof m, 4, fields)) { nvrm_file_close(fd); fail(rm, "RM_MAP_MEMORY wire refused"); return MAP_FAILED; }
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_RM_MAP_MEMORY, &m, sizeof m) != 0 || m.params.status != 0) {
        fail(rm, "RM_MAP_MEMORY errno %d status 0x%x", errno, m.params.status);
        nvrm_file_close(fd);
        return MAP_FAILED;
    }
    void *p = nvrm_cpu_map(rm, fd, size, target);
    nvrm_file_close(fd);
    if (p == MAP_FAILED) fail(rm, "mmap errno %d", errno);
    return p;
}

static _Atomic uint64_t g_va_counter = 0x1000000000ull;
static atomic_flag g_va_slots_lock = ATOMIC_FLAG_INIT;
static uint64_t g_va_recycled[1024];
static uint32_t g_va_recycled_count;

static uint64_t acquire_va_slot(void) {
    while (atomic_flag_test_and_set_explicit(&g_va_slots_lock, memory_order_acquire)) { }
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
    uint64_t base = g_va_recycled_count ? g_va_recycled[--g_va_recycled_count] : 0;
#else
    uint64_t state[4] = {g_va_recycled_count, 0, 0, 0}, base = 0;
    int status = omega_nvrm_va(&base, 2, state, 4, g_va_recycled, 1024);
    g_va_recycled_count = (uint32_t)state[0];
    if (status) abort();
#endif
    atomic_flag_clear_explicit(&g_va_slots_lock, memory_order_release);
    if (!base) {
        uint64_t old = atomic_load_explicit(&g_va_counter, memory_order_relaxed);
        for (;;) {
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
            if (old > UINT64_MAX - 0x100000000ull) return 0;
            if (atomic_compare_exchange_weak_explicit(&g_va_counter, &old,
                    old + 0x100000000ull, memory_order_relaxed, memory_order_relaxed)) {
#else
            uint64_t next;
            if (omega_nvrm_alloc_scalar(&next, 0, old, 0, 0) || !next) return 0;
            if (atomic_compare_exchange_weak_explicit(&g_va_counter, &old,
                    next, memory_order_relaxed, memory_order_relaxed)) {
#endif
                base = old;
                break;
            }
        }
    }
    return base;
}

static void recycle_va_slot(uint64_t base) {
    while (atomic_flag_test_and_set_explicit(&g_va_slots_lock, memory_order_acquire)) { }
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
    if (g_va_recycled_count < 1024) g_va_recycled[g_va_recycled_count++] = base;
#else
    uint64_t state[4] = {g_va_recycled_count, 0, 0, base}, unused;
    if (omega_nvrm_va(&unused, 3, state, 4, g_va_recycled, 1024)) abort();
    g_va_recycled_count = (uint32_t)state[0];
#endif
    atomic_flag_clear_explicit(&g_va_slots_lock, memory_order_release);
}



/* CudaAuditFable RtMem F5: the bump allocator may only hand out VA inside this client's slot. The slot is the 4 GiB
 * units from va_slot_base up to the units va_next already covers; a request past them grows the slot only while it
 * is the newest one (the shared counter still points at its end), and the counter moves past the growth, so a later
 * acquire_va_slot starts above it. Otherwise the next slot belongs to another Nvrm and the request is refused.
 * Growing (not a hard 4 GiB cap) keeps single allocations above 4 GiB, which the 30B/35B weights need. */
static int va_slot_cover(Nvrm *rm, uint64_t end) {
    uint64_t o[4];
    uint64_t d = nvrm_policy_vcover(rm->va_slot_base, rm->va_next, end, o);
    if (d == 0) return 1; /* no slot, or the request is already covered */
    if (d != 1) return 0; /* refused: bad range or overflow */
    uint64_t owned_end = o[2], want_end = o[3];
    return atomic_compare_exchange_strong_explicit(&g_va_counter, &owned_end, want_end,
                                                   memory_order_relaxed, memory_order_relaxed) ? 1 : 0;
}

#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
#define CARD_GET(cards, i, field, member) ((cards)[i].member)
#else
#define CARD_GET(cards, i, field, member) ns_get((void *)(cards), sizeof(nv_ioctl_card_info_t) * 64, 16, field, i)
#endif
static int card_index(const nv_ioctl_card_info_t cards[64], const char *bdf) {
    if (bdf) {
        unsigned domain, bus, slot, function;
        char end, canonical[32];
        if (sscanf(bdf, "%x:%x:%x.%x%c", &domain, &bus, &slot, &function, &end) != 4 ||
            domain > 0xffff || bus > 0xff || slot > 0x1f || function > 7) return -1;
        snprintf(canonical, sizeof canonical, "%04x:%02x:%02x.%x", domain, bus, slot, function);
        if (strcmp(bdf, canonical) != 0) return -1;
        for (int i = 0; i < 64; i++)
            if (CARD_GET(cards, i, 0, valid) && CARD_GET(cards, i, 1, pci_info.domain) == domain &&
                CARD_GET(cards, i, 2, pci_info.bus) == bus && CARD_GET(cards, i, 3, pci_info.slot) == slot &&
                CARD_GET(cards, i, 4, pci_info.function) == function) return i;
        return -1;
    }
    for (int i = 0; i < 64; i++) if (CARD_GET(cards, i, 0, valid)) return i;
    return -1;
}
int nvrm_open(Nvrm *rm) {
    memset(rm, 0, sizeof *rm);
    /* D2/D6 library admission (om/admission/chip_admit.om): refuse a GPU CUDA++ has no target for from
     * sysfs alone, before the VA slot is taken and before any /dev/nvidia node is opened. */
    const char *bdf = getenv("CUDAPP_GPU_BDF");
    if (omega_gpu_chip_admit_open(bdf, rm->err, sizeof rm->err) != 0) return -1;
    rm->next_handle = 0xcf000001u;
    rm->va_next = acquire_va_slot();
    if (!rm->va_next) return fail(rm, "VA slot space exhausted");
    rm->va_slot_base = rm->va_next;
    rm->fd_ctl = nvrm_file_open("/dev/nvidiactl");
    rm->fd_uvm = nvrm_file_open("/dev/nvidia-uvm");
    rm->fd_uvm2 = nvrm_file_open("/dev/nvidia-uvm");
    if (rm->fd_ctl < 0 || rm->fd_uvm < 0 || rm->fd_uvm2 < 0) return fail(rm, "open control nodes errno %d", errno);

    if (rm_alloc(rm, 0, NV01_ROOT_CLIENT, NULL, 0, &rm->root)) return -1;

    UVM_INITIALIZE_PARAMS ui;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&ui, 0, sizeof ui);
#else
    NS_FILL(ui, 18, 0);
#endif
    if (uvm(rm, rm->fd_uvm, UVM_INITIALIZE, &ui, &ui.rmStatus)) return -1;
    UVM_MM_INITIALIZE_PARAMS mi;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&mi, 0, sizeof mi);
    mi.uvmFd = rm->fd_uvm;
#if !CUDAPP_MIGRATION_PENDING_C_NVRM
    if (uvm_wire(UVM_MM_INITIALIZE, &mi)) return fail(rm, "UVM_MM_INITIALIZE wire refused");
#endif
#else
    NS_FILL(mi, 19, (uint32_t)rm->fd_uvm);
#endif
    (void)nvrm_uvm_ioctl(rm->fd_uvm2, UVM_MM_INITIALIZE, &mi); /* libcuda also tolerates failure here */

    nv_ioctl_card_info_t cards[64];
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(cards, 0, sizeof cards);
#else
    NS_FILL(cards, 16, 0);
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_CARD_INFO, cards, sizeof cards) != 0) return fail(rm, "CARD_INFO errno %d", errno);
    int found = card_index(cards, bdf);
    if (found < 0) return fail(rm, "no GPU matches CUDAPP_GPU_BDF=%s (canonical dddd:bb:ss.f required)", bdf ? bdf : "");
    /* The same decision on the card the driver names, before its /dev/nvidiaN node is opened. */
    const nv_pci_info_t *pci = &cards[found].pci_info;
    uint32_t admitted_sm = 0;
    if (omega_gpu_chip_admit_card(pci->domain, pci->bus, pci->slot, pci->function, pci->vendor_id, pci->device_id,
                                  &admitted_sm, rm->err, sizeof rm->err) != 0) return -1;
    rm->gpu_id = (uint32_t)CARD_GET(cards, found, 5, gpu_id);
    rm->minor = (int)CARD_GET(cards, found, 6, minor_number);

    rm->fd_dev = open_dev_fd(rm);
    if (rm->fd_dev < 0) return -1;

    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS idinfo;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&idinfo, 0, sizeof idinfo);
    idinfo.gpuId = rm->gpu_id;
#else
    NS_FILL(idinfo, 1, rm->gpu_id);
#endif
    if (rm_control(rm, rm->root, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &idinfo, sizeof idinfo)) return -1;

    NV0080_ALLOC_PARAMETERS dp;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&dp, 0, sizeof dp);
    dp.deviceId = idinfo.deviceInstance;
    dp.hClientShare = rm->root;
    dp.vaMode = NV_DEVICE_ALLOCATION_VAMODE_OPTIONAL_MULTIPLE_VASPACES;
#else
    NS_FILL(dp, 2, NS_GET(idinfo, 1, 1), rm->root, NV_DEVICE_ALLOCATION_VAMODE_OPTIONAL_MULTIPLE_VASPACES);
#endif
    if (rm_alloc(rm, rm->root, NV01_DEVICE_0, &dp, sizeof dp, &rm->device)) return -1;
    NV2080_ALLOC_PARAMETERS sp;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&sp, 0, sizeof sp);
#else
    NS_FILL(sp, 3, 0);
#endif
    if (rm_alloc(rm, rm->device, NV20_SUBDEVICE_0, &sp, sizeof sp, &rm->subdevice)) return -1;
    NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS vp;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&vp, 0, sizeof vp);
    vp.limit = 0x1ffffffffffffull;
#else
    NS_FILL(vp, 4, 0, 0x1ffffffffffffull);
#endif
    if (rm_alloc(rm, rm->device, NV01_MEMORY_VIRTUAL, &vp, sizeof vp, &rm->virtmem)) return -1;

    NV2080_CTRL_GR_INFO gi;
    NV2080_CTRL_GR_GET_INFO_PARAMS gp;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    gi = (NV2080_CTRL_GR_INFO){ .index = NV2080_CTRL_GR_INFO_INDEX_SM_VERSION };
    memset(&gp, 0, sizeof gp);
    gp.grInfoListSize = 1;
    gp.grInfoList = NV_PTR_TO_NvP64(&gi);
#else
    NS_FILL(gi, 17, NV2080_CTRL_GR_INFO_INDEX_SM_VERSION);
    NS_FILL(gp, 6, 1, (uintptr_t)&gi);
#endif
    if (rm_control(rm, rm->subdevice, NV2080_CTRL_CMD_GR_GET_INFO, &gp, sizeof gp)) return -1;
    rm->sm_version = NS_VALUE(gi, 17, 1, gi.data);

    NV0080_CTRL_GPU_GET_CLASSLIST_PARAMS cl;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&cl, 0, sizeof cl);
#else
    NS_FILL(cl, 7, 0);
#endif
    if (rm_control(rm, rm->device, NV0080_CTRL_CMD_GPU_GET_CLASSLIST, &cl, sizeof cl)) return -1;
    uint32_t classes[512];
    uint32_t class_count = (uint32_t)NS_VALUE(cl, 7, 0, cl.numClasses);
    if (class_count > 512) return fail(rm, "too many classes");
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    cl.classList = NV_PTR_TO_NvP64(classes);
#else
    NS_FILL(cl, 7, class_count, (uintptr_t)classes);
#endif
    if (rm_control(rm, rm->device, NV0080_CTRL_CMD_GPU_GET_CLASSLIST, &cl, sizeof cl)) return -1;
    class_count = (uint32_t)NS_VALUE(cl, 7, 0, cl.numClasses);
    if (class_count > 512 || select_classes(rm, classes, class_count,
            (uint16_t)CARD_GET(cards, found, 7, pci_info.vendor_id),
            (uint16_t)CARD_GET(cards, found, 8, pci_info.device_id))) return -1;
    if (rm->target_sm != admitted_sm)
        return fail(rm, "GPU admission admitted sm_%u but the driver classes select sm_%u; refused", admitted_sm,
                    rm->target_sm);
    if (rm_alloc(rm, rm->subdevice, rm->usermode_class, NULL, 0, &rm->usermode)) return -1;
    void *mmio = map_to_cpu(rm, rm->usermode, 0x10000, NULL, 0, 0);
    if (mmio == MAP_FAILED) return -1;
    rm->usermode_cpu = mmio;
    rm->doorbell = (volatile uint32_t *)((uint8_t *)mmio + NVC361_NOTIFY_CHANNEL_PENDING);

    NV_VASPACE_ALLOCATION_PARAMETERS vap;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&vap, 0, sizeof vap);
    vap.vaBase = 0x1000;
    vap.vaSize = 0x1fffffb000000ull;
    vap.flags = NV_VASPACE_ALLOCATION_FLAGS_ENABLE_PAGE_FAULTING | NV_VASPACE_ALLOCATION_FLAGS_IS_EXTERNALLY_OWNED;
#else
    NS_FILL(vap, 8, 0, NV_VASPACE_ALLOCATION_FLAGS_ENABLE_PAGE_FAULTING | NV_VASPACE_ALLOCATION_FLAGS_IS_EXTERNALLY_OWNED, 0x1fffffb000000ull, 0x1000);
#endif
    if (rm_alloc(rm, rm->device, FERMI_VASPACE_A, &vap, sizeof vap, &rm->vaspace)) return -1;

    NV2080_CTRL_GPU_GET_GID_INFO_PARAMS gid;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&gid, 0, sizeof gid);
    gid.flags = NV2080_GPU_CMD_GPU_GET_GID_FLAGS_FORMAT_BINARY;
    gid.length = 16;
#else
    NS_FILL(gid, 9, 0, NV2080_GPU_CMD_GPU_GET_GID_FLAGS_FORMAT_BINARY, 16);
#endif
    if (rm_control(rm, rm->subdevice, NV2080_CTRL_CMD_GPU_GET_GID_INFO, &gid, sizeof gid)) return -1;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memcpy(rm->gpu_uuid, gid.data, 16);
#else
    for (unsigned i = 0; i < sizeof rm->gpu_uuid; i++) rm->gpu_uuid[i] = (uint8_t)NS_GET(gid, 9, 3 + i);
#endif

    UVM_REGISTER_GPU_PARAMS rg;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&rg, 0, sizeof rg);
    memcpy(rg.gpu_uuid.uuid, rm->gpu_uuid, 16);
    rg.rmCtrlFd = -1;
#else
    uint64_t uuid[2];
    memcpy(uuid, rm->gpu_uuid, sizeof uuid);
    NS_FILL(rg, 21, uuid[0], uuid[1], UINT32_MAX);
#endif
    if (uvm(rm, rm->fd_uvm, UVM_REGISTER_GPU, &rg, &rg.rmStatus)) return -1;
    rm->gpu_registered = 1;
    UVM_REGISTER_GPU_VASPACE_PARAMS rv;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&rv, 0, sizeof rv);
    memcpy(rv.gpuUuid.uuid, rm->gpu_uuid, 16);
    rv.rmCtrlFd = rm->fd_ctl;
    rv.hClient = rm->root;
    rv.hVaSpace = rm->vaspace;
#else
    NS_FILL(rv, 23, uuid[0], uuid[1], (uint32_t)rm->fd_ctl, rm->root, rm->vaspace);
#endif
    if (uvm(rm, rm->fd_uvm, UVM_REGISTER_GPU_VASPACE, &rv, &rv.rmStatus)) return -1;
    rm->vas_registered = 1;
    return 0;
}

/* Return a freed VA range to the sorted, coalesced free list. */
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
static int va_release(Nvrm *rm, uint64_t va, uint64_t size) {
    uint64_t end;
    if (!size || __builtin_add_overflow(va, size, &end)) {
        rm->faulted = 1;
        return fail(rm, "invalid VA release extent");
    }
    uint32_t pos = 0;
    while (pos < rm->free_count && rm->free_list[pos].va < va) pos++;
    if ((pos && rm->free_list[pos - 1].va + rm->free_list[pos - 1].size > va) ||
        (pos < rm->free_count && end > rm->free_list[pos].va)) {
        rm->faulted = 1;
        return fail(rm, "overlapping VA release extent");
    }

    if (rm->free_count >= NVRM_MAX_FREE) {
        /* Free-list table full: leak this VA range (address space only --
         * no RM object, CPU mapping, or UVM range remains associated with it). */
        rm->faulted = 1;
        return fail(rm, "VA free-list full; VA 0x%lx quarantined", (unsigned long)va);
    }
    for (uint32_t i = rm->free_count; i > pos; i--) rm->free_list[i] = rm->free_list[i - 1];
    rm->free_list[pos].va = va;
    rm->free_list[pos].size = size;
    rm->free_count++;

    /* Coalesce with the following entry. */
    if (pos + 1 < rm->free_count && rm->free_list[pos].va + rm->free_list[pos].size == rm->free_list[pos + 1].va) {
        rm->free_list[pos].size += rm->free_list[pos + 1].size;
        for (uint32_t i = pos + 1; i + 1 < rm->free_count; i++) rm->free_list[i] = rm->free_list[i + 1];
        rm->free_count--;
    }
    /* Coalesce with the preceding entry. */
    if (pos > 0 && rm->free_list[pos - 1].va + rm->free_list[pos - 1].size == rm->free_list[pos].va) {
        rm->free_list[pos - 1].size += rm->free_list[pos].size;
        for (uint32_t i = pos; i + 1 < rm->free_count; i++) rm->free_list[i] = rm->free_list[i + 1];
        rm->free_count--;
    }
    return 0;
}

static uint64_t va_take(Nvrm *rm, uint64_t size, uint64_t align) {
    /* First-fit reuse from the free list (sorted ascending by va), splitting
     * off any leading alignment pad or trailing remainder as smaller free
     * entries. Falls back to the bump allocator when nothing fits. */
    for (uint32_t i = 0; i < rm->free_count; i++) {
        uint64_t base = rm->free_list[i].va;
        uint64_t sz = rm->free_list[i].size;
        uint64_t range_end;
        if (__builtin_add_overflow(base, sz, &range_end)) return 0;
        uint64_t aligned = nvrm_policy_palign(base, align);
        if (aligned == 0) return 0;
        uint64_t pad = aligned - base;
        if (pad > sz || size > sz - pad) continue;
        uint64_t used_end;
        if (__builtin_add_overflow(aligned, size, &used_end)) return 0;

        if (pad == 0 && used_end == range_end) {
            /* Exact fit: remove entry i. */
            for (uint32_t j = i; j + 1 < rm->free_count; j++) rm->free_list[j] = rm->free_list[j + 1];
            rm->free_count--;
        } else if (pad == 0) {
            /* Consume from the front: shrink entry i. */
            rm->free_list[i].va = used_end;
            rm->free_list[i].size = range_end - used_end;
        } else {
            /* Leading pad remains free at entry i. */
            rm->free_list[i].size = pad;
            if (used_end < range_end && rm->free_count < NVRM_MAX_FREE) {
                for (uint32_t j = rm->free_count; j > i + 1; j--) rm->free_list[j] = rm->free_list[j - 1];
                rm->free_list[i + 1].va = used_end;
                rm->free_list[i + 1].size = range_end - used_end;
                rm->free_count++;
            }
            else if (used_end < range_end) {
                /* Preserve the range intact rather than silently losing VA. */
                rm->free_list[i].size = sz;
                continue;
            }
        }
        return aligned;
    }

    uint64_t end;
    uint64_t va = nvrm_policy_palign(rm->va_next, align);
    if (va == 0) return 0;
    if (__builtin_add_overflow(va, size, &end)) return 0;
    if (!va_slot_cover(rm, end)) return 0;
    rm->va_next = end;
    return va;
}
#else
/* The unit mutates the borrowed range table in place. Only the atomic slot
 * reservation and the client-visible error effects remain in this shell. */
_Static_assert(sizeof(NvrmVaRange) == 2 * sizeof(uint64_t), "VA range wire layout");
_Static_assert(offsetof(NvrmVaRange, size) == sizeof(uint64_t), "VA size offset");
static int va_release(Nvrm *rm, uint64_t va, uint64_t size) {
    uint64_t state[4] = {rm->free_count, rm->va_next, size, va}, result;
    int status = omega_nvrm_va(&result, 1, state, 4, rm->free_list, NVRM_MAX_FREE * 2);
    if (status || result) {
        rm->faulted = 1;
        if (status) return fail(rm, "Omega VA release refused");
        if (result == 1) return fail(rm, "invalid VA release extent");
        if (result == 2) return fail(rm, "overlapping VA release extent");
        return fail(rm, "VA free-list full; VA 0x%lx quarantined", (unsigned long)va);
    }
    rm->free_count = (uint32_t)state[0];
    return 0;
}
static uint64_t va_take(Nvrm *rm, uint64_t size, uint64_t align) {
    uint64_t state[4] = {rm->free_count, rm->va_next, size, align}, va;
    if (omega_nvrm_va(&va, 0, state, 4, rm->free_list, NVRM_MAX_FREE * 2)) return 0;
    if (!va) return 0;
    if (state[1] != rm->va_next && !va_slot_cover(rm, state[1])) return 0;
    rm->free_count = (uint32_t)state[0];
    rm->va_next = state[1];
    return va;
}
#endif

static int uvm_map(Nvrm *rm, uint64_t va, uint64_t size, uint32_t hmem, int gpu_write,
                   uint8_t *uvm_created, uint8_t *dma_mapped) {
    UVM_CREATE_EXTERNAL_RANGE_PARAMS cr;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&cr, 0, sizeof cr);
    cr.base = va;
    cr.length = size;
#else
    NS_FILL(cr, 20, va, size);
#endif
    if (uvm(rm, rm->fd_uvm, UVM_CREATE_EXTERNAL_RANGE, &cr, &cr.rmStatus)) return -1;
    *uvm_created = 1;

    NVOS46_PARAMETERS d;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&d, 0, sizeof d);
    d.hClient = rm->root;
    d.hDevice = rm->device;
    d.hDma = rm->virtmem;
    d.hMemory = hmem;
    d.length = size;
    d.flags = (NVOS46_FLAGS_PAGE_SIZE_4KB << 8) | (NVOS46_FLAGS_CACHE_SNOOP_ENABLE << 4) |
              (NVOS46_FLAGS_DMA_OFFSET_FIXED_TRUE << 15) |
              (gpu_write ? 0u : NVOS46_FLAGS_ACCESS_READ_ONLY);
    d.dmaOffset = va;
#else
    uint64_t fields[16] = {rm->root, rm->device, rm->virtmem, hmem, 0, size,
        (NVOS46_FLAGS_PAGE_SIZE_4KB << 8) | (NVOS46_FLAGS_CACHE_SNOOP_ENABLE << 4) |
        (NVOS46_FLAGS_DMA_OFFSET_FIXED_TRUE << 15) | (gpu_write ? 0u : NVOS46_FLAGS_ACCESS_READ_ONLY),
        0, 0, va};
    if (rm_wire(&d, sizeof d, 5, fields)) return fail(rm, "RM_MAP_MEMORY_DMA wire refused");
#endif
    if (nv_ioctl(rm->fd_ctl, NV_ESC_RM_MAP_MEMORY_DMA, &d, sizeof d) != 0 || d.status != 0)
        return fail(rm, "RM_MAP_MEMORY_DMA errno %d status 0x%x", errno, d.status);
    if (d.dmaOffset != va) return fail(rm, "dmaOffset mismatch");
    *dma_mapped = 1;

    static UVM_MAP_EXTERNAL_ALLOCATION_PARAMS ma;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&ma, 0, sizeof ma);
    ma.base = va;
    ma.length = size;
    ma.rmCtrlFd = rm->fd_ctl;
    ma.hClient = rm->root;
    ma.hMemory = hmem;
    ma.gpuAttributesCount = 1;
    memcpy(ma.perGpuAttributes[0].gpuUuid.uuid, rm->gpu_uuid, 16);
    ma.perGpuAttributes[0].gpuMappingType = gpu_write ? UvmGpuMappingTypeReadWriteAtomic : UvmGpuMappingTypeReadOnly;
#else
    uint64_t uuid[2];
    memcpy(uuid, rm->gpu_uuid, sizeof uuid);
    NS_FILL(ma, 26, va, size, 0, uuid[0], uuid[1],
            gpu_write ? UvmGpuMappingTypeReadWriteAtomic : UvmGpuMappingTypeReadOnly,
            1, (uint32_t)rm->fd_ctl, rm->root, hmem);
#endif
    return uvm(rm, rm->fd_uvm, UVM_MAP_EXTERNAL_ALLOCATION, &ma, &ma.rmStatus);
}

static void quarantine_allocation(Nvrm *rm, uint32_t h, uint64_t va, uint64_t size,
                                  void *cpu, uint8_t uvm_live, uint8_t dma_live) {
    NvrmLiveAlloc *e = &rm->live[rm->live_count++];
    *e = (NvrmLiveAlloc){ .handle = h, .va = va, .size = size, .cpu = cpu,
                         .uvm_live = uvm_live, .dma_live = dma_live,
                         .rm_live = 1, .cpu_live = 1, .quarantined = 1 };
    nvrm_mapping_transfer(rm, e);
    rm->faulted = 1;
}

static int alloc_with_cacheability(Nvrm *rm, uint64_t size, NvrmMem *out, uint32_t gpu_cacheable,
                                   int local, int gpu_write);

/* Coherent, CPU-mapped, GPU-mapped buffer at one shared virtual address. */
int nvrm_alloc(Nvrm *rm, uint64_t size, NvrmMem *out) {
    return nvrm_alloc_access(rm, size, out, 1);
}

int nvrm_alloc_access(Nvrm *rm, uint64_t size, NvrmMem *out, int gpu_write) {
    return alloc_with_cacheability(rm, size, out, NVOS32_ATTR2_GPU_CACHEABLE_YES, 0, gpu_write);
}

/* Same buffer, but the graphics chip does not keep it in its L2. The CPU
 * mapping is already uncached, so a CPU store reaches memory; without this a
 * resident chip program polling the buffer keeps reading its own L2 copy and
 * never sees the store. For memory both sides poll, not for bulk data. */
int nvrm_alloc_gpu_uncached(Nvrm *rm, uint64_t size, NvrmMem *out) {
    return nvrm_alloc_gpu_uncached_access(rm, size, out, 1);
}

int nvrm_alloc_gpu_uncached_access(Nvrm *rm, uint64_t size, NvrmMem *out, int gpu_write) {
    return alloc_with_cacheability(rm, size, out, NVOS32_ATTR2_GPU_CACHEABLE_NO, 0, gpu_write);
}

int nvrm_alloc_vram(Nvrm *rm, uint64_t size, NvrmMem *out) {
    return nvrm_alloc_vram_access(rm, size, out, 1);
}

int nvrm_alloc_vram_access(Nvrm *rm, uint64_t size, NvrmMem *out, int gpu_write) {
    if (!rm || !rm->discrete || rm->target_sm != 86)
        return rm ? fail(rm, "local framebuffer requires SM86") : -1;
    return alloc_with_cacheability(rm, size, out, NVOS32_ATTR2_GPU_CACHEABLE_NO, 1, gpu_write);
}

int nvrm_vram_info(Nvrm *rm, uint64_t *free_bytes, uint64_t *total_bytes) {
    if (!rm || !free_bytes || !total_bytes || !rm->discrete) return -1;
    /* NVIDIA nvos.h NVOS32_FUNCTION_INFO, Info.attr LOCATION_VIDMEM.
     * This ioctl queries the selected device's framebuffer heap, not host RAM. */
    NVOS32_PARAMETERS p;
#if CUDAPP_MIGRATION_PENDING_C_NVRM
    memset(&p, 0, sizeof p);
    p.hRoot = rm->root;
    p.hObjectParent = rm->device;
    p.function = NVOS32_FUNCTION_INFO;
    p.data.Info.attr = NVOS32_ATTR_LOCATION_VIDMEM << 25;
#else
    uint64_t fields[16] = {rm->root, rm->device, NVOS32_FUNCTION_INFO, NVOS32_ATTR_LOCATION_VIDMEM << 25};
    uint64_t bytes = 0;
    if (omega_nvrm_heap_wire(&bytes, fields, 16, (unsigned char *)&p, sizeof p) || bytes != sizeof p)
        return fail(rm, "VID_HEAP_INFO wire refused");
#endif
    int iorc = nv_ioctl(rm->fd_ctl, NV_ESC_RM_VID_HEAP_CONTROL, &p, sizeof p);
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    uint64_t status = p.status, total = p.total, avail = p.free;
#else
    uint64_t status = 0, total = 0, avail = 0, a[1] = {0};
    if (omega_nvrm_struct(&status, 7, 0, a, 1, &p, sizeof p)) return fail(rm, "heap status decode refused");
    a[0] = 1;
    if (omega_nvrm_struct(&total, 7, 0, a, 1, &p, sizeof p)) return fail(rm, "heap total decode refused");
    a[0] = 2;
    if (omega_nvrm_struct(&avail, 7, 0, a, 1, &p, sizeof p)) return fail(rm, "heap free decode refused");
#endif
    if (iorc != 0 || status)
        return fail(rm, "VID_HEAP_INFO errno %d status 0x%x", errno, (unsigned)status);
    if (!total || avail > total) return fail(rm, "invalid framebuffer heap information");
    *free_bytes = avail;
    *total_bytes = total;
    return 0;
}

static int alloc_with_cacheability(Nvrm *rm, uint64_t size, NvrmMem *out, uint32_t gpu_cacheable,
                                   int local, int gpu_write) {
    if (!rm || !out || !size || rm->faulted || (gpu_write != 0 && gpu_write != 1) || size > SIZE_MAX - 0xfffULL)
        return rm ? fail(rm, "invalid or overflowed allocation size") : -1;
    size = (size + 0xfff) & ~0xfffull;
    if (rm->live_count >= NVRM_MAX_LIVE) return fail(rm, "live allocation table full (%d)", NVRM_MAX_LIVE);
    uint64_t va = va_take(rm, size, 0x1000);
    if (!va) return fail(rm, "GPU VA exhausted: this client's VA slot is full (the next slot belongs to another client) or the VA overflowed");
    /* Reserve the CPU range first so the fixed mapping can never clobber anything. */
    void *res = nvrm_cpu_reserve(rm, va, size);
    if (res != (void *)va) {
        if (res != MAP_FAILED) nvrm_cpu_drop(rm, res, size);
        rm->faulted = 1;
        return fail(rm, "VA 0x%lx unavailable", (unsigned long)va);
    }

    NV_MEMORY_ALLOCATION_PARAMS mp;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&mp, 0, sizeof mp);
    mp.owner = rm->root;
    mp.type = NVOS32_TYPE_IMAGE;
    mp.flags = NVOS32_ALLOC_FLAGS_MAP_NOT_REQUIRED | NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED |
               NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE | NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT;
    /* GB10 stays coherent system memory. Discrete payloads explicitly request
     * LOCAL_USER / VIDMEM; failure must never fall back into host RAM. */
    mp.attr = (NVOS32_ATTR_PHYSICALITY_ALLOW_NONCONTIGUOUS << 27) |
              ((local ? NVOS32_ATTR_LOCATION_VIDMEM : NVOS32_ATTR_LOCATION_PCI) << 25);
    mp.attr2 = (gpu_cacheable << 2) | NVOS32_ATTR2_ZBC_PREFER_NO_ZBC;
    mp.format = 6;
    mp.size = size;
    mp.alignment = 0x1000;
    mp.limit = size - 1;
#else
    NS_FILL(mp, 10, rm->root, NVOS32_TYPE_IMAGE,
        NVOS32_ALLOC_FLAGS_MAP_NOT_REQUIRED | NVOS32_ALLOC_FLAGS_MEMORY_HANDLE_PROVIDED |
        NVOS32_ALLOC_FLAGS_ALIGNMENT_FORCE | NVOS32_ALLOC_FLAGS_IGNORE_BANK_PLACEMENT,
        (NVOS32_ATTR_PHYSICALITY_ALLOW_NONCONTIGUOUS << 27) |
        ((local ? NVOS32_ATTR_LOCATION_VIDMEM : NVOS32_ATTR_LOCATION_PCI) << 25),
        (gpu_cacheable << 2) | NVOS32_ATTR2_ZBC_PREFER_NO_ZBC, 6, size, 0x1000, size - 1);
#endif
    uint32_t h;
    if (rm_alloc(rm, rm->device, local ? NV01_MEMORY_LOCAL_USER : NV01_MEMORY_SYSTEM, &mp, sizeof mp, &h)) {
        if (nvrm_cpu_drop(rm, res, size) != 0) rm->faulted = 1;
        if (local && !rm->faulted && rm->last_rm_status != 0) {
            (void)va_release(rm, va, size);
            return -1;
        }
        rm->faulted = 1; /* unknown driver state: do not recycle this VA */
        return fail_alloc_context(rm, size);
    }
    void *cpu = map_to_cpu(rm, h, size, (void *)va, 0, !local);
    if (cpu != (void *)va) {
        char why[sizeof rm->err];
        memcpy(why, rm->err, sizeof why);
        quarantine_allocation(rm, h, va, size, (void *)va, 0, 0);
        if (local) {
            NvrmMem failed = {.handle = h, .va = va, .size = size, .cpu = (void *)va};
            if (nvrm_free(rm, &failed) == 0) rm->faulted = 0;
        }
        return fail(rm, "cpu map at 0x%lx failed: %s", (unsigned long)va, why);
    }
    uint8_t uvm_created = 0, dma_mapped = 0;
    if (uvm_map(rm, va, size, h, gpu_write, &uvm_created, &dma_mapped)) {
        quarantine_allocation(rm, h, va, size, cpu, uvm_created, dma_mapped);
        if (local) {
            char why[sizeof rm->err];
            memcpy(why, rm->err, sizeof why);
            NvrmMem failed = {.handle = h, .va = va, .size = size, .cpu = cpu};
            if (nvrm_free(rm, &failed) == 0) rm->faulted = 0;
            memcpy(rm->err, why, sizeof rm->err);
        }
        return -1;
    }
    out->handle = h;
    out->va = va;
    out->size = size;
    out->cpu = cpu;
    memset(cpu, 0, size);

    rm->live[rm->live_count].handle = h;
    rm->live[rm->live_count].va = va;
    rm->live[rm->live_count].size = size;
    rm->live[rm->live_count].cpu = cpu;
    rm->live[rm->live_count].uvm_live = 1;
    rm->live[rm->live_count].dma_live = 1;
    rm->live[rm->live_count].rm_live = 1;
    rm->live[rm->live_count].cpu_live = 1;
    nvrm_mapping_transfer(rm, &rm->live[rm->live_count]);
    rm->live_count++;
    return 0;
}

static int copy_live(Nvrm *rm, const NvrmMem *m, uint64_t off, size_t bytes) {
    if (!rm || !m || rm->faulted || !bytes || off > m->size || bytes > m->size - off) return -1;
    for (uint32_t i = 0; i < rm->live_count; i++) {
        const NvrmLiveAlloc *a = &rm->live[i];
        if (a->handle == m->handle && a->va == m->va && a->size == m->size &&
            a->cpu == m->cpu && a->cpu_live && a->rm_live && !a->quarantined) return 0;
    }
    return fail(rm, "copy requires a live allocation and an in-bounds span");
}

int nvrm_copy_to(Nvrm *rm, const NvrmMem *m, uint64_t off, const void *src, size_t bytes) {
    if (!src || copy_live(rm, m, off, bytes)) return -1;
    volatile uint8_t *dst = (volatile uint8_t *)m->cpu + off;
    const uint8_t *in = src;
    for (size_t i = 0; i < bytes; i++) dst[i] = in[i];
    nvrm_cpu_barrier();
    return 0;
}

int nvrm_copy_from(Nvrm *rm, const NvrmMem *m, uint64_t off, void *dst, size_t bytes) {
    if (!dst || copy_live(rm, m, off, bytes)) return -1;
    nvrm_cpu_barrier();
    const volatile uint8_t *src = (const volatile uint8_t *)m->cpu + off;
    uint8_t *out = dst;
    for (size_t i = 0; i < bytes; i++) out[i] = src[i];
    nvrm_cpu_barrier();
    return 0;
}

/* Reverse of nvrm_alloc(): drop the UVM external range, free the RM memory
 * object, unmap the CPU range, and return the VA range to the free list. */
int nvrm_free(Nvrm *rm, NvrmMem *m) {
    if (!rm || !m) return -1;

    /* Idempotent: freeing an already-zeroed NvrmMem is a silent no-op. */
    if (m->handle == 0 && m->va == 0 && m->size == 0 && m->cpu == NULL) return 0;

    /* Reject anything that is not a currently-live allocation (e.g. a stale
     * copy of an NvrmMem that was already freed elsewhere) without touching
     * the driver at all. */
    int idx = -1;
    for (uint32_t i = 0; i < rm->live_count; i++) {
        if (rm->live[i].va == m->va && rm->live[i].handle == m->handle && rm->live[i].size == m->size) {
            if (idx >= 0) { rm->faulted = 1; return fail(rm, "duplicate live allocation table entry"); }
            idx = (int)i;
        }
    }
    if (idx < 0)
        return fail(rm, "nvrm_free: va 0x%lx handle 0x%x size 0x%lx is not a live allocation",
                    (unsigned long)m->va, m->handle, (unsigned long)m->size);

    NvrmLiveAlloc *live = &rm->live[idx];
    if (live->cpu != m->cpu || !m->cpu || !m->size ||
        (m->va & 0xfff) || (m->size & 0xfff)) {
        rm->faulted = 1;
        return fail(rm, "nvrm_free: allocation table identity corrupt");
    }
    /* Every completed step is irreversible. Preserve the stage flags if the
     * next step fails, and quarantine the VA until all releases are proven. */
    if (live->uvm_live) {
        if (uvm_free_checked(rm, m->va, m->size) != 0) {
            live->quarantined = 1;
            rm->faulted = 1;
            return -1;
        }
        live->uvm_live = 0;
    }
    if (live->dma_live) {
        if (dma_unmap_checked(rm, m->handle, m->va, m->size) != 0) {
            live->quarantined = 1;
            rm->faulted = 1;
            return -1;
        }
        live->dma_live = 0;
    }
    if (live->rm_live) {
        if (rm_free(rm, rm->device, m->handle) != 0) {
            live->quarantined = 1;
            rm->faulted = 1;
            return -1;
        }
        live->rm_live = 0;
    }
    if (live->cpu_live) {
        if (nvrm_cpu_drop(rm, m->cpu, m->size) != 0) {
            live->quarantined = 1;
            rm->faulted = 1;
            return fail(rm, "munmap VA 0x%lx errno %d", (unsigned long)m->va, errno);
        }
        live->cpu_live = 0;
    }

    /* Remove from the live table (swap with last). */
    rm->live[idx] = rm->live[rm->live_count - 1];
    rm->live_count--;

    if (va_release(rm, m->va, m->size) != 0) return -1;

    memset(m, 0, sizeof *m);
    return 0;
}

/* One more GPFIFO channel in rm->chgroup on its own asynchronous subcontext: the same steps as channel 0 below (ring + USERD
 * GPU-uncached, notifier, GPFIFO, compute object, work-submit token, UVM_REGISTER_CHANNEL). */
static int chan_extra(Nvrm *rm, NvrmChan *c) {
    /* NVIDIA nvos.h:3195-3243, FERMI_CONTEXT_SHARE_A represents a subcontext.
     * Reusing channel 0's context share serialized the C4 event control on GB10;
     * a separate ASYNC allocation lets the independent queue run before its peer.
     * n_extra is counted before this call, so partial construction is unwound too. */
    NV_CTXSHARE_ALLOCATION_PARAMETERS cs;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&cs, 0, sizeof cs);
    cs.hVASpace = rm->vaspace;
    cs.flags = NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_ASYNC;
#else
    NS_FILL(cs, 13, rm->vaspace, NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_ASYNC);
#endif
    if (rm_alloc(rm, rm->chgroup, FERMI_CONTEXT_SHARE_A, &cs, sizeof cs, &c->ctxshare)) return -1;
    c->entries = 1024;
    if (nvrm_alloc_gpu_uncached(rm, 0x10000, &c->fifo)) return -1;
    if (nvrm_alloc(rm, 0x100000, &c->notifier)) return -1;
    NV_CHANNEL_ALLOC_PARAMS gp;
    c->userd_off = c->entries * 8;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&gp, 0, sizeof gp);
    gp.gpFifoOffset = c->fifo.va;
    gp.gpFifoEntries = c->entries;
    gp.hObjectError = c->notifier.handle;
    gp.hObjectBuffer = c->fifo.handle;
    gp.hUserdMemory[0] = c->fifo.handle;
    gp.userdOffset[0] = c->userd_off;
    gp.engineType = 0;
    gp.hContextShare = c->ctxshare;
#else
    NS_FILL(gp, 11, c->notifier.handle, c->fifo.handle, c->fifo.va, c->entries,
            c->ctxshare, 0, c->fifo.handle, c->userd_off, 0);
#endif
    if (rm_alloc(rm, rm->chgroup, rm->gpfifo_class, &gp, sizeof gp, &c->gpfifo)) return -1;
    if (rm_alloc(rm, c->gpfifo, rm->compute_class, NULL, 0, &c->compute_obj)) return -1;
    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tk;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    tk.workSubmitToken = UINT32_MAX;
#else
    NS_FILL(tk, 14, UINT32_MAX);
#endif
    if (rm_control(rm, c->gpfifo, NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &tk, sizeof tk)) return -1;
    c->token = (uint32_t)NS_VALUE(tk, 14, 0, tk.workSubmitToken);
    UVM_REGISTER_CHANNEL_PARAMS rc;
    c->channel_va = va_take(rm, 0x4000000, 0x1000);
    if (!c->channel_va) { rm->faulted = 1; return fail(rm, "channel VA exhausted (extra channel)"); }
    c->channel_va_size = 0x4000000;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&rc, 0, sizeof rc);
    memcpy(rc.gpuUuid.uuid, rm->gpu_uuid, 16);
    rc.rmCtrlFd = rm->fd_ctl;
    rc.hClient = rm->root;
    rc.hChannel = c->gpfifo;
    rc.base = c->channel_va;
    rc.length = c->channel_va_size;
#else
    uint64_t uuid[2];
    memcpy(uuid, rm->gpu_uuid, sizeof uuid);
    NS_FILL(rc, 24, uuid[0], uuid[1], (uint32_t)rm->fd_ctl, rm->root, c->gpfifo,
            c->channel_va, c->channel_va_size);
#endif
    if (uvm(rm, rm->fd_uvm, UVM_REGISTER_CHANNEL, &rc, &rc.rmStatus)) {
        rm->faulted = 1;
        return -1;
    }
    c->registered = 1;
    c->put = c->retired = 0;
    return 0;
}

static int chan_extra_destroy(Nvrm *rm, NvrmChan *c) {
    if (c->registered) {
        UVM_UNREGISTER_CHANNEL_PARAMS p;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
        memset(&p, 0, sizeof p);
        memcpy(p.gpuUuid.uuid, rm->gpu_uuid, sizeof rm->gpu_uuid);
        p.hClient = rm->root;
        p.hChannel = c->gpfifo;
#else
        uint64_t uuid[2];
        memcpy(uuid, rm->gpu_uuid, sizeof uuid);
        NS_FILL(p, 25, uuid[0], uuid[1], rm->root, c->gpfifo);
#endif
        if (uvm(rm, rm->fd_uvm, UVM_UNREGISTER_CHANNEL, &p, &p.rmStatus)) return -1;
        c->registered = 0;
    }
    if (c->compute_obj && rm_free(rm, c->gpfifo, c->compute_obj)) return -1;
    c->compute_obj = 0;
    if (c->gpfifo && rm_free(rm, rm->chgroup, c->gpfifo)) return -1;
    c->gpfifo = 0;
    if (c->ctxshare && rm_free(rm, rm->chgroup, c->ctxshare)) return -1;
    c->ctxshare = 0;
    if (c->fifo.handle && nvrm_free(rm, &c->fifo)) return -1;
    if (c->notifier.handle && nvrm_free(rm, &c->notifier)) return -1;
    if (c->channel_va_size) {
        if (va_release(rm, c->channel_va, c->channel_va_size) != 0) return -1;
        c->channel_va = 0;
        c->channel_va_size = 0;
    }
    c->put = c->retired = 0;
    return 0;
}

/* One decision per compute-object RM_ALLOC attempt: 0 = allocated, 1 = retry
 * after NV_ERR_NO_MEMORY, 2 = NO_MEMORY budget spent, 3 = any other failure.
 * The policy signature is (failed, tries, budget, nomem). Keep the call here,
 * where tests/test_ampere_runtime.c checks it on the success path too. */
static uint64_t channel_retry_decision(const Nvrm *rm, int arc, uint32_t budget) {
    return nvrm_policy_retry(arc != 0, rm->channel_no_memory_retries, budget,
                             rm->last_rm_status == NV_ERR_NO_MEMORY);
}

int nvrm_channel(Nvrm *rm) { return nvrm_channel_n(rm, 0); }

int nvrm_channel_n(Nvrm *rm, uint32_t extra) {
    if (!rm) return -1;
    uint64_t adm = nvrm_policy_chadm(rm->faulted, rm->chgroup, rm->channel_registered,
                                     rm->n_extra, extra, NVRM_MAX_EXTRA_CHANNELS);
    if (adm == 1) return fail(rm, "channel construction requires clean state");
    if (adm == 2) return fail(rm, "extra channels %u > %d", extra, NVRM_MAX_EXTRA_CHANNELS);
    NV_CHANNEL_GROUP_ALLOCATION_PARAMETERS cg;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&cg, 0, sizeof cg);
    cg.engineType = NV2080_ENGINE_TYPE_GRAPHICS;
#else
    NS_FILL(cg, 12, 0, NV2080_ENGINE_TYPE_GRAPHICS);
#endif
    if (rm_alloc(rm, rm->device, KEPLER_CHANNEL_GROUP_A, &cg, sizeof cg, &rm->chgroup)) return -1;
    NV_CTXSHARE_ALLOCATION_PARAMETERS cs;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&cs, 0, sizeof cs);
    cs.hVASpace = rm->vaspace;
    cs.flags = NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_ASYNC;
#else
    NS_FILL(cs, 13, rm->vaspace, NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_ASYNC);
#endif
    if (rm_alloc(rm, rm->chgroup, FERMI_CONTEXT_SHARE_A, &cs, sizeof cs, &rm->ctxshare)) return -1;

    rm->entries = 1024;
    /* CPU publishes new queue entries and USERD GPPut after each completion.
     * A GPU-cached allocation can retain their previous contents on GB10;
     * CPU store barriers alone do not invalidate that cached copy. */
    if (nvrm_alloc_gpu_uncached(rm, 0x10000, &rm->fifo)) return -1;
    if (nvrm_alloc(rm, 0x100000, &rm->notifier)) return -1;

    NV_CHANNEL_ALLOC_PARAMS gp;
    rm->userd_off = rm->entries * 8; /* USERD follows the ring. */
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&gp, 0, sizeof gp);
    gp.gpFifoOffset = rm->fifo.va;
    gp.gpFifoEntries = rm->entries;
    gp.hObjectError = rm->notifier.handle;
    gp.hObjectBuffer = rm->fifo.handle;
    gp.hUserdMemory[0] = rm->fifo.handle;
    gp.userdOffset[0] = rm->userd_off;
    gp.engineType = 0;
    gp.hContextShare = rm->ctxshare;
#else
    NS_FILL(gp, 11, rm->notifier.handle, rm->fifo.handle, rm->fifo.va, rm->entries,
            rm->ctxshare, 0, rm->fifo.handle, rm->userd_off, 0);
#endif
    if (rm_alloc(rm, rm->chgroup, rm->gpfifo_class, &gp, sizeof gp, &rm->gpfifo)) return -1;
    /* NV_ERR_NO_MEMORY here is the host lacking one free 2 MiB block for the
     * channel's main context buffer at this instant (see nvrm.h, omega#523).
     * Retry that one RM_ALLOC, bounded; any other status is final at once. */
    uint32_t delay_ms = rm->channel_no_memory_retry_ms ? rm->channel_no_memory_retry_ms
                                                       : NVRM_CHANNEL_NO_MEMORY_RETRY_MS;
    const uint32_t budget = NVRM_CHANNEL_NO_MEMORY_RETRIES;
    rm->channel_no_memory_retries = 0;
    for (;;) {
        int arc = rm_alloc(rm, rm->gpfifo, rm->compute_class, NULL, 0, &rm->compute_obj);
        uint64_t rd = channel_retry_decision(rm, arc, budget);
        if (rd == 0) break;
        if (rd == 3) return -1;
        if (rd == 2) return fail_channel_no_memory(rm, rm->channel_no_memory_retries + 1, delay_ms);
        rm->channel_no_memory_retries++;
        usleep((useconds_t)delay_ms * 1000u);
    }

    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS tk;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    tk.workSubmitToken = UINT32_MAX;
#else
    NS_FILL(tk, 14, UINT32_MAX);
#endif
    if (rm_control(rm, rm->gpfifo, NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &tk, sizeof tk)) return -1;
    rm->token = (uint32_t)NS_VALUE(tk, 14, 0, tk.workSubmitToken);

    /* The VA space is UVM-owned: UVM must bind the channel's context buffers before RM will schedule it. */
    UVM_REGISTER_CHANNEL_PARAMS rc;
    rm->channel_va = va_take(rm, 0x4000000, 0x1000);
    if (!rm->channel_va) { rm->faulted = 1; return fail(rm, "channel VA exhausted"); }
    rm->channel_va_size = 0x4000000;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    memset(&rc, 0, sizeof rc);
    memcpy(rc.gpuUuid.uuid, rm->gpu_uuid, 16);
    rc.rmCtrlFd = rm->fd_ctl;
    rc.hClient = rm->root;
    rc.hChannel = rm->gpfifo;
    rc.base = rm->channel_va;
    rc.length = rm->channel_va_size;
#else
    uint64_t uuid[2];
    memcpy(uuid, rm->gpu_uuid, sizeof uuid);
    NS_FILL(rc, 24, uuid[0], uuid[1], (uint32_t)rm->fd_ctl, rm->root, rm->gpfifo,
            rm->channel_va, rm->channel_va_size);
#endif
    if (uvm(rm, rm->fd_uvm, UVM_REGISTER_CHANNEL, &rc, &rc.rmStatus)) {
        rm->faulted = 1;
        return -1;
    }
    rm->channel_registered = 1;

    for (uint32_t i = 0; i < extra; i++) {
        rm->n_extra = i + 1; /* counted first: destroy undoes a half-built channel */
        if (chan_extra(rm, &rm->extra[i])) return -1;
    }

    NVA06C_CTRL_GPFIFO_SCHEDULE_PARAMS sch;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
    sch = (NVA06C_CTRL_GPFIFO_SCHEDULE_PARAMS){ .bEnable = 1 };
#else
    NS_FILL(sch, 15, 1);
#endif
    if (rm_control(rm, rm->chgroup, NVA06C_CTRL_CMD_GPFIFO_SCHEDULE, &sch, sizeof sch)) return -1;
    rm->put = 0;
    rm->retired = 0;
    return 0;
}

int nvrm_channel_destroy(Nvrm *rm) {
    if (!rm) return -1;
    while (rm->n_extra) {
        if (chan_extra_destroy(rm, &rm->extra[rm->n_extra - 1])) { rm->faulted = 1; return -1; }
        rm->n_extra--;
    }
    if (rm->channel_registered) {
        UVM_UNREGISTER_CHANNEL_PARAMS p;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
        memset(&p, 0, sizeof p);
        memcpy(p.gpuUuid.uuid, rm->gpu_uuid, sizeof rm->gpu_uuid);
        p.hClient = rm->root;
        p.hChannel = rm->gpfifo;
#else
        uint64_t uuid[2];
        memcpy(uuid, rm->gpu_uuid, sizeof uuid);
        NS_FILL(p, 25, uuid[0], uuid[1], rm->root, rm->gpfifo);
#endif
        if (uvm(rm, rm->fd_uvm, UVM_UNREGISTER_CHANNEL, &p, &p.rmStatus)) {
            rm->faulted = 1;
            return -1;
        }
        rm->channel_registered = 0;
    }
    if (rm->compute_obj && rm_free(rm, rm->gpfifo, rm->compute_obj)) goto failed;
    rm->compute_obj = 0;
    if (rm->gpfifo && rm_free(rm, rm->chgroup, rm->gpfifo)) goto failed;
    rm->gpfifo = 0;
    if (rm->ctxshare && rm_free(rm, rm->chgroup, rm->ctxshare)) goto failed;
    rm->ctxshare = 0;
    if (rm->chgroup && rm_free(rm, rm->device, rm->chgroup)) goto failed;
    rm->chgroup = 0;
    if (rm->fifo.handle && nvrm_free(rm, &rm->fifo)) goto failed;
    if (rm->notifier.handle && nvrm_free(rm, &rm->notifier)) goto failed;
    if (rm->channel_va_size) {
        if (va_release(rm, rm->channel_va, rm->channel_va_size) != 0) goto failed;
        rm->channel_va = 0;
        rm->channel_va_size = 0;
    }
    rm->put = rm->retired = 0;
    return 0;
failed:
    rm->faulted = 1;
    return -1;
}

/* GP entry per clc96f.h: ENTRY0 GET 31:2 (VA low, dword aligned), ENTRY1 GET_HI 7:0,
 * LEVEL 9:9, LENGTH 30:10 in dwords, SYNC 31:31 = PROCEED. Bit 41 is ENTRY1 bit 9 set, which
 * clc96f.h names LEVEL_SUBROUTINE (MAIN is 0). The M16 chip receipts ran with this bit set, so it
 * stays until a GPU window qualifies LEVEL_MAIN. */
uint64_t nvrm_gp_entry(uint64_t va, uint32_t nwords) {
    return nvrm_policy_gpentry(va, nwords);
}

volatile uint32_t *nvrm_userd_gpput(Nvrm *rm) {
    return (volatile uint32_t *)((uint8_t *)rm->fifo.cpu + rm->userd_off + offsetof(Nvc96fControl, GPPut));
}

/* Ampere admits only its implemented launch protocol, below both m16 and the
 * platform queue. Omega decodes the envelope and applies method/class policy. */
static int validate_ampere_push(Nvrm *rm, const NvrmMem *pb, uint32_t off, uint32_t nwords) {
    if (!rm->discrete) return 0;
    if (!pb->cpu) return fail(rm, "Ampere pushbuffer has no CPU mapping");
    const uint32_t *w = (const uint32_t *)((const uint8_t *)pb->cpu + off);
#if CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC
    for (uint32_t i = 0; i < nwords;) {
        const uint32_t h = w[i++], count = (h >> 16) & 0x1fffu;
        if ((h >> 28) != 2 || !count || count > nwords - i)
            return fail(rm, "Ampere push packet envelope refused");
        const uint64_t m[16] = {4, (h & 0x1fffu) << 2, count, (h >> 13) & 7u,
            w[i], OMEGA_AMPERE_COMPUTE_B, 0x02b4, 0x02c0, 0x005c, 0x0028,
            0x021c, (1u << 0) | (1u << 4) | (1u << 12)};
        if (omega_ampere_policy(m, NULL)) return fail(rm, "Ampere method/class refused before submission");
        i += count;
    }
#else
    uint64_t result;
    if (omega_nvrm_alloc_push(&result, w, nwords))
        return fail(rm, "Omega Ampere push validation refused");
    if (result == 1) return fail(rm, "Ampere push packet envelope refused");
    if (result == 2) return fail(rm, "Ampere method/class refused before submission");
#endif
    return 0;
}

/* GPFIFO submit stores (C4 streams, CUDApp#115). The Omega path is
 * native/streams/submit.om on the client's mapping context: the fifo and
 * usermode pages are owned handles there, each store one aligned access
 * bracketed by DSB SY / MFENCE, the barrier nvrm_cpu_barrier issues below.
 * CUDAPP_MIGRATION_PENDING_C_SUBMIT=1 (or the C transport, which has no
 * handles) keeps the C stores as the differential oracle. */
#ifndef CUDAPP_MIGRATION_PENDING_C_SUBMIT
#define CUDAPP_MIGRATION_PENDING_C_SUBMIT 0
#endif
#define NVRM_C_SUBMIT (NVRM_C_TRANSPORT || CUDAPP_MIGRATION_PENDING_C_SUBMIT)
static int nvrm_publish(Nvrm *rm, const NvrmMem *fifo, uint32_t entries, uint32_t put,
                        uint32_t userd_off, uint64_t va, uint32_t nwords) {
#if NVRM_C_SUBMIT
    (void)rm;
    volatile uint64_t *ring = (volatile uint64_t *)fifo->cpu;
    ring[put % entries] = nvrm_gp_entry(va, nwords);
    nvrm_cpu_barrier();
    *(volatile uint32_t *)((uint8_t *)fifo->cpu + userd_off + offsetof(Nvc96fControl, GPPut)) = (put + 1u) % entries;
    nvrm_cpu_barrier();
    return 0;
#else
    uint64_t token = 0, base = 0, result = 0;
    /* The ring starts at the mapping: GP slot offsets are relative to the handle. */
    if (nvrm_live_token(rm, fifo->cpu, fifo->size, &token, &base)) return -1;
    if (base) { errno = EFAULT; return -1; }
    uint32_t status = omega2_ctx_streams_gp_publish(rm->omega_context, &result, token, entries, put,
                                                    (uint64_t)userd_off + offsetof(Nvc96fControl, GPPut), va, nwords);
    return nvrm_native_ok(status, result);
#endif
}
static int nvrm_doorbell(Nvrm *rm, uint32_t token) {
#if NVRM_C_SUBMIT
    *rm->doorbell = token;
    return 0;
#else
    uint64_t result = 0;
    if (!rm->omega_usermode_mapping || !rm->omega_context) { errno = EINVAL; return -1; }
    uint32_t status = omega2_ctx_streams_ring(rm->omega_context, &result, rm->omega_usermode_mapping,
                                              NVC361_NOTIFY_CHANNEL_PENDING, token);
    return nvrm_native_ok(status, result);
#endif
}

int nvrm_enqueue(Nvrm *rm, const NvrmMem *pb, uint32_t off, uint32_t nwords) {
    if (!rm || !pb || rm->faulted || !rm->gpfifo || !rm->fifo.cpu || rm->entries < 2)
        return rm ? fail(rm, "channel not ready") : -1;
    uint64_t sp = nvrm_policy_pspan(off, nwords, pb->size, pb->va);
    if (sp == 1) return fail(rm, "bad pushbuffer span");
    if (validate_ampere_push(rm, pb, off, nwords)) return -1;
    if (sp == 2) return fail(rm, "pushbuffer VA overflow");
    uint64_t full = nvrm_policy_pfull(rm->put, rm->retired, rm->entries);
    if (full) return fail(rm, "GPFIFO full: %u entries unretired", rm->put - rm->retired);
    if (nvrm_publish(rm, &rm->fifo, rm->entries, rm->put, rm->userd_off, pb->va + off, nwords))
        return fail(rm, "GPFIFO publish refused");
    rm->put++;
    return 0;
}

void nvrm_retire(Nvrm *rm, uint32_t upto) {
    if (upto - rm->retired <= rm->put - rm->retired) rm->retired = upto;
}

void nvrm_ring(Nvrm *rm) {
    if (nvrm_doorbell(rm, rm->token)) rm->faulted = 1;  /* NVC361_NOTIFY_CHANNEL_PENDING */
}

int nvrm_submit(Nvrm *rm, const NvrmMem *pb, uint32_t off, uint32_t nwords) {
    if (nvrm_enqueue(rm, pb, off, nwords)) return -1;
    nvrm_ring(rm);
    return 0;
}

/* nvrm_enqueue + nvrm_ring for an extra channel: the same GP entry, barriers and USERD GPPut, its own ring and token. */
int nvrm_chan_submit(Nvrm *rm, uint32_t ch, const NvrmMem *pb, uint32_t off, uint32_t nwords) {
    if (!rm || !pb || rm->faulted || ch == 0 || ch > rm->n_extra) return rm ? fail(rm, "extra channel %u not ready", ch) : -1;
    NvrmChan *c = &rm->extra[ch - 1];
    if (!c->gpfifo || !c->fifo.cpu || c->entries < 2) return fail(rm, "extra channel %u not ready", ch);
    uint64_t sp = nvrm_policy_pspan(off, nwords, pb->size, pb->va);
    if (sp == 1) return fail(rm, "bad pushbuffer span");
    if (sp == 2) return fail(rm, "pushbuffer VA overflow");
    if (validate_ampere_push(rm, pb, off, nwords)) return -1;
    uint64_t full = nvrm_policy_pfull(c->put, c->retired, c->entries);
    if (full) return fail(rm, "GPFIFO full (channel %u): %u entries unretired", ch, c->put - c->retired);
    if (nvrm_publish(rm, &c->fifo, c->entries, c->put, c->userd_off, pb->va + off, nwords))
        return fail(rm, "GPFIFO publish refused (channel %u)", ch);
    c->put++;
    /* NVC361_NOTIFY_CHANNEL_PENDING: one doorbell page, the token names the channel */
    if (nvrm_doorbell(rm, c->token)) return fail(rm, "doorbell refused (channel %u)", ch);
    return 0;
}

void nvrm_chan_retire(Nvrm *rm, uint32_t ch, uint32_t upto) {
    if (!rm || ch == 0 || ch > rm->n_extra) return;
    NvrmChan *c = &rm->extra[ch - 1];
    if (upto - c->retired <= c->put - c->retired) c->retired = upto;
}

uint32_t nvrm_chan_put(const Nvrm *rm, uint32_t ch) {
    if (!rm) return 0;
    if (ch == 0) return rm->put;
    return ch <= rm->n_extra ? rm->extra[ch - 1].put : 0;
}

int nvrm_close(Nvrm *rm) {
    if (!rm) return -1;
    if (rm->root && nvrm_channel_destroy(rm)) rm->faulted = 1;
    /* Release every remaining allocation, including caller-owned buffers and
     * allocations left behind by an interrupted construction path. */
    for (uint32_t i = rm->live_count; i > 0;) {
        NvrmLiveAlloc e = rm->live[--i];
        NvrmMem m = { .handle = e.handle, .va = e.va, .size = e.size, .cpu = e.cpu };
        if (nvrm_free(rm, &m) != 0) {
            rm->faulted = 1;
            /* Closing the client tears down driver state. The CPU mapping is
             * process state, so explicitly unmap it even on teardown error. */
            if (e.cpu_live && e.cpu) (void)nvrm_cpu_drop(rm, e.cpu, e.size);
        } else if (i < rm->live_count) i++;
    }
    if (rm->usermode_cpu) {
        if (nvrm_cpu_drop(rm, rm->usermode_cpu, 0x10000) != 0) rm->faulted = 1;
        else {
            rm->usermode_cpu = NULL;
            rm->doorbell = NULL;
        }
    }
    if (rm->vas_registered) {
        UVM_UNREGISTER_GPU_VASPACE_PARAMS p;
        int packed = 0;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
        memset(&p, 0, sizeof p);
        memcpy(p.gpuUuid.uuid, rm->gpu_uuid, sizeof rm->gpu_uuid);
#else
        uint64_t uuid[2];
        memcpy(uuid, rm->gpu_uuid, sizeof uuid);
        packed = NS_PACK(p, 22, uuid[0], uuid[1]);
#endif
        if (packed || uvm(rm, rm->fd_uvm, UVM_UNREGISTER_GPU_VASPACE, &p, &p.rmStatus)) rm->faulted = 1;
        rm->vas_registered = 0;
    }
    if (rm->gpu_registered) {
        UVM_UNREGISTER_GPU_PARAMS p;
        int packed = 0;
#if CUDAPP_MIGRATION_PENDING_C_NVRM_STRUCT
        memset(&p, 0, sizeof p);
        memcpy(p.gpu_uuid.uuid, rm->gpu_uuid, sizeof rm->gpu_uuid);
#else
        uint64_t uuid[2];
        memcpy(uuid, rm->gpu_uuid, sizeof uuid);
        packed = NS_PACK(p, 22, uuid[0], uuid[1]);
#endif
        if (packed || uvm(rm, rm->fd_uvm, UVM_UNREGISTER_GPU, &p, &p.rmStatus)) rm->faulted = 1;
        rm->gpu_registered = 0;
    }
    /* Free root children explicitly so a clean close proves every RM object
     * was accepted for release; parent teardown alone hides leaked handles. */
    if (rm->usermode && rm_free(rm, rm->subdevice, rm->usermode)) rm->faulted = 1;
    rm->usermode = 0;
    if (rm->vaspace && rm_free(rm, rm->device, rm->vaspace)) rm->faulted = 1;
    rm->vaspace = 0;
    if (rm->virtmem && rm_free(rm, rm->device, rm->virtmem)) rm->faulted = 1;
    rm->virtmem = 0;
    if (rm->subdevice && rm_free(rm, rm->device, rm->subdevice)) rm->faulted = 1;
    rm->subdevice = 0;
    if (rm->device && rm_free(rm, rm->root, rm->device)) rm->faulted = 1;
    rm->device = 0;
    if (rm->root && rm_free(rm, rm->root, rm->root)) rm->faulted = 1;
    rm->root = 0;
    /* F12: clear each descriptor after closing it, so a second nvrm_close cannot close a number reused since */
    if (rm->fd_dev > 0) nvrm_file_close(rm->fd_dev);
    rm->fd_dev = 0;
    if (rm->fd_uvm2 > 0) nvrm_file_close(rm->fd_uvm2);
    rm->fd_uvm2 = 0;
    if (rm->fd_uvm > 0) nvrm_file_close(rm->fd_uvm);
    rm->fd_uvm = 0;
    if (rm->fd_ctl > 0) nvrm_file_close(rm->fd_ctl);
    rm->fd_ctl = 0;
    if (nvrm_mapping_finish(rm)) rm->faulted = 1;
    if (!rm->faulted && rm->live_count == 0 && !rm->channel_registered &&
        rm->va_slot_base && rm->va_next >= rm->va_slot_base &&
        rm->va_next - rm->va_slot_base <= 0x100000000ull)
        recycle_va_slot(rm->va_slot_base);
    rm->va_slot_base = 0;
    return rm->faulted ? -1 : 0;
}
