/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Live cached EXPEED 7 ISP & View Assist color pipeline for Z5 II QEMU.
 *
 * Enabled via environment variable Z52_COLOR_PIPE:
 *   - unset / "off" : disabled (0% overhead, stock QEMU sRGB + BT.601 path)
 *   - "auto"        : Photo or Video-SDR -> stock sRGB; Video + N-Log -> live Log
 *                     (View Assist OFF) or live View Assist (View Assist ON in menu)
 *   - "log"         : force live recording ISP (M1 -> RGB15 -> M2) in any mode
 *   - "va"          : force live View Assist (M1 -> RGB15 -> Curve A -> VA_MAT -> VA_CURB)
 *
 * Cache discipline: hashes ~2 KB of live .data color tables (<1 us per tick).
 * Re-renders raw_pipeline_cache[ch] ONLY when resolution/format OR color tables change,
 * keeping steady-state Live View overhead at effectively 0%.
 */
#ifndef HW_ARM_NIKON_Z52_COLORPIPE_H
#define HW_ARM_NIKON_Z52_COLORPIPE_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define Z52_CP_MODE_OFF  0
#define Z52_CP_MODE_LOG  1
#define Z52_CP_MODE_VA   2
#define Z52_CP_MODE_AUTO 3

/* Z5 II C1.20 verified physical DRAM addresses (.data tables & display VA state) */
#define Z52_PA_M1_NLOG      0x0A029C68E2ULL /* 9 x int16_t (Q10) */
#define Z52_PA_RGB15_NLOG   0x0A029C6E84ULL /* 3 x 229 x uint16_t */
#define Z52_PA_M2_NLOG      0x0A029CB52EULL /* 9 x int16_t (Q9) */
#define Z52_PA_NODES        0x0A02AD552CULL /* 229 x uint16_t */
#define Z52_PA_VA_MAT_LCD       0x0A02810BA0ULL /* 24 B (9 x int16_t Q10 at +2) */
#define Z52_PA_VA_CURB_LCD      0x0A02811938ULL /* 128 B (33 outs + 31 nodes, u16) */
#define Z52_PA_DISP_VA_BLK      0x0A02F8E154ULL /* +0: disp_state (u32), +4: va_mode (u32, 1=N-Log VA), +8: hdr_flag (u8) */
/* Active Video File Type (item 0x0f06) & per-codec Tone Mode (items 0x0f3d/0x0f3e/0x0f4c/0x0f4d, 2=N-Log) */
#define Z52_PA_VIDEO_FILE_TYPE  0x0A03EA2360ULL /* u32: 1=H264-8, 2=H265-8, 3=H265-10-MOV, 4=H265-10-MP4, 5=RAW2, 6=N-RAW */
#define Z52_PA_TONE_H265_MP4    0x0A03EA243CULL /* item 0x0f3d (u32): 0=SDR, 1=HLG, 2=N-Log */
#define Z52_PA_TONE_H265_MOV    0x0A03EA2440ULL /* item 0x0f3e (u32): 0=SDR, 1=HLG, 2=N-Log */
#define Z52_PA_TONE_NRAW        0x0A03EA2588ULL /* item 0x0f4c (u32): 0=SDR, 1=HLG, 2=N-Log */
#define Z52_PA_TONE_RAW2        0x0A03EA258CULL /* item 0x0f4d (u32): 0=SDR, 1=HLG, 2=N-Log */
#define Z52_PA_VIEW_ASSIST_ITEM 0x0A03EA4F14ULL /* item 0x18c6 (u8): Custom Setting g14 View Assist (0=OFF, 1=ON) */

extern bool z52_lever_video;

typedef struct Z52ColorTables {
    int16_t  m1[9];
    uint16_t rgb15[3][229];
    int16_t  m2[9];
    uint16_t nodes[229];
    int16_t  va_mat[9];
    uint16_t va_curb[64];
} Z52ColorTables;

static int z52_colorpipe_mode(void)
{
    static int cached = -1;
    if (cached >= 0) {
        return cached;
    }
    const char *env = getenv("Z52_COLOR_PIPE");
    if (!env || !*env || strcmp(env, "off") == 0) {
        cached = Z52_CP_MODE_OFF;
    } else if (strcmp(env, "auto") == 0) {
        cached = Z52_CP_MODE_AUTO;
    } else if (strcmp(env, "va") == 0) {
        cached = Z52_CP_MODE_VA;
    } else if (strcmp(env, "log") == 0) {
        cached = Z52_CP_MODE_LOG;
    } else {
        cached = Z52_CP_MODE_OFF;
    }
    return cached;
}

static uint64_t z52_fnv1a64(uint64_t h, const void *buf, size_t n)
{
    const uint8_t *p = (const uint8_t *)buf;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static bool z52_colorpipe_read_tables(Z52ColorTables *t, int mode, bool is_video,
                                      int *out_effective_mode, uint64_t *out_hash)
{
    uint8_t va_mat_raw[24];
    int eff = mode;

    if (mode == Z52_CP_MODE_AUTO) {
        /* Log / View Assist only apply in Video mode with N-Log selected;
         * Photo mode and Video SDR/HLG stay normal sRGB. */
        if (!is_video && !z52_lever_video) {
            return false;
        }
        uint8_t u32_buf[4];
        if (address_space_read(&address_space_memory, Z52_PA_VIDEO_FILE_TYPE,
                               MEMTXATTRS_UNSPECIFIED, u32_buf, sizeof(u32_buf)) != MEMTX_OK) {
            return false;
        }
        uint32_t vft = ldl_le_p(u32_buf);
        hwaddr tone_pa = 0;
        switch (vft) {
        case 3: tone_pa = Z52_PA_TONE_H265_MOV; break;
        case 4: tone_pa = Z52_PA_TONE_H265_MP4; break;
        case 5: tone_pa = Z52_PA_TONE_RAW2;     break;
        case 6: tone_pa = Z52_PA_TONE_NRAW;     break;
        default:
            /* 8-bit H.264 / H.265 (SDR only) */
            return false;
        }
        if (address_space_read(&address_space_memory, tone_pa,
                               MEMTXATTRS_UNSPECIFIED, u32_buf, sizeof(u32_buf)) != MEMTX_OK) {
            return false;
        }
        uint32_t tone_mode = ldl_le_p(u32_buf);
        if (tone_mode != 2U) {
            /* SDR (0) or HLG (1) -> keep normal sRGB */
            return false;
        }
        /* Follow Nikon Z5 II's View Assist driver (sub_402D9620) and menu store (g14 item 0x18c6):
         * N-Log View Assist is active iff (disp_state | 1) != 3 && hdr_flag == 0 && (va_mode == 1 || g14 == 1). */
        uint8_t va_blk[9];
        uint8_t va_item = 0;
        if (address_space_read(&address_space_memory, Z52_PA_DISP_VA_BLK,
                               MEMTXATTRS_UNSPECIFIED, va_blk, sizeof(va_blk)) != MEMTX_OK) {
            return false;
        }
        (void)address_space_read(&address_space_memory, Z52_PA_VIEW_ASSIST_ITEM,
                                 MEMTXATTRS_UNSPECIFIED, &va_item, sizeof(va_item));
        uint32_t disp_state = ldl_le_p(va_blk + 0);
        uint32_t va_mode    = ldl_le_p(va_blk + 4);
        uint8_t  hdr_flag   = va_blk[8];
        eff = (((disp_state | 1U) != 3U) && hdr_flag == 0U && (va_mode == 1U || va_item == 1U))
              ? Z52_CP_MODE_VA : Z52_CP_MODE_LOG;
    }

    if (address_space_read(&address_space_memory, Z52_PA_M1_NLOG,
                           MEMTXATTRS_UNSPECIFIED, t->m1, sizeof(t->m1)) != MEMTX_OK ||
        address_space_read(&address_space_memory, Z52_PA_RGB15_NLOG,
                           MEMTXATTRS_UNSPECIFIED, t->rgb15, sizeof(t->rgb15)) != MEMTX_OK ||
        address_space_read(&address_space_memory, Z52_PA_M2_NLOG,
                           MEMTXATTRS_UNSPECIFIED, t->m2, sizeof(t->m2)) != MEMTX_OK ||
        address_space_read(&address_space_memory, Z52_PA_NODES,
                           MEMTXATTRS_UNSPECIFIED, t->nodes, sizeof(t->nodes)) != MEMTX_OK) {
        return false;
    }
    /* Sanity check: before .data is initialized, M1 is all zeros -> fall back cleanly */
    if (t->m1[0] == 0 && t->m1[4] == 0 && t->m1[8] == 0) {
        return false;
    }

    uint64_t h = 14695981039346656037ULL ^ (uint64_t)eff;
    h = z52_fnv1a64(h, t->m1, sizeof(t->m1));
    h = z52_fnv1a64(h, t->rgb15, sizeof(t->rgb15));
    h = z52_fnv1a64(h, t->m2, sizeof(t->m2));

    if (eff == Z52_CP_MODE_VA) {
        if (address_space_read(&address_space_memory, Z52_PA_VA_MAT_LCD,
                               MEMTXATTRS_UNSPECIFIED, va_mat_raw, sizeof(va_mat_raw)) != MEMTX_OK ||
            address_space_read(&address_space_memory, Z52_PA_VA_CURB_LCD,
                               MEMTXATTRS_UNSPECIFIED, t->va_curb, sizeof(t->va_curb)) != MEMTX_OK) {
            return false;
        }
        memcpy(t->va_mat, va_mat_raw + 2, sizeof(t->va_mat));
        h = z52_fnv1a64(h, t->va_mat, sizeof(t->va_mat));
        h = z52_fnv1a64(h, t->va_curb, sizeof(t->va_curb));
    }

    *out_effective_mode = eff;
    *out_hash = h ? h : 1ULL;
    return true;
}

static float z52_interp_rgb15(const float nodes[229], const uint16_t y[229], float x_lin)
{
    float n = x_lin / 0.00045f;
    if (n <= nodes[0]) {
        return y[0] / 32768.0f;
    }
    if (n >= nodes[228]) {
        return y[228] / 32768.0f;
    }
    int lo = 0, hi = 228;
    while (lo + 1 < hi) {
        int mid = (lo + hi) >> 1;
        if (nodes[mid] <= n) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    float span = nodes[hi] - nodes[lo];
    float frac = (span > 0.0f) ? (n - nodes[lo]) / span : 0.0f;
    return ((float)y[lo] + frac * ((float)y[hi] - (float)y[lo])) / 32768.0f;
}

static float z52_interp_va_curb(const uint16_t curb[64], float x)
{
    float v = CLAMP(x, 0.0f, 1.0f) * 8192.0f;
    float prev_n = 0.0f;
    for (int i = 0; i < 32; i++) {
        float next_n = (i < 31) ? (float)curb[33 + i] : 8192.0f;
        if (v <= next_n) {
            float span = next_n - prev_n;
            float frac = (span > 0.0f) ? (v - prev_n) / span : 0.0f;
            return ((float)curb[i] + frac * ((float)curb[i + 1] - (float)curb[i])) / 8192.0f;
        }
        prev_n = next_n;
    }
    return (float)curb[32] / 8192.0f;
}

static float z52_nlog_eotf(float log_norm)
{
    float c = CLAMP(log_norm, 0.0f, 1.0f) * 1023.0f;
    if (c < 452.0f) {
        float t = c / 650.0f;
        float lin = t * t * t - 0.0075f;
        return lin > 0.0f ? lin : 0.0f;
    }
    return expf((c - 619.0f) / 150.0f);
}

static void z52_mul3x3(const float a[9], const float b[9], float out[9])
{
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            out[r * 3 + c] = a[r * 3 + 0] * b[0 * 3 + c] +
                             a[r * 3 + 1] * b[1 * 3 + c] +
                             a[r * 3 + 2] * b[2 * 3 + c];
        }
    }
}

static uint8_t *z52_colorpipe_render_yuv(const NikonRawPixels *p, unsigned w,
                                         unsigned h, unsigned stride, bool uv_half,
                                         const Z52ColorTables *t, int mode)
{
    if (!p || !w || !h || ((w | h | stride) & 1) || w > 4096 || h > 4096 ||
        stride < w || stride > 8192 || (uint64_t)stride * h > 16 * MiB) {
        return NULL;
    }

    /* Extended 229-node EXPEED 7 abscissa table (0..203 stock, 204..228 16-bit highlight ramp) */
    float nodes[229];
    for (int i = 0; i < 204; i++) {
        nodes[i] = (float)t->nodes[i];
    }
    for (int i = 204; i < 229; i++) {
        nodes[i] = 32768.0f + (65535.0f - 32768.0f) * (float)(i - 204) / 24.0f;
    }

    /* Combine BT.709 -> BT.2020 (D65) with live M1 (Q10) into a single 3x3 matrix */
    static const float bt709_to_2020[9] = {
        0.6274040f, 0.3292820f, 0.0433136f,
        0.0690970f, 0.9195400f, 0.0113612f,
        0.0163916f, 0.0880132f, 0.8955950f,
    };
    float m1_f[9], combined_m1[9], m2_f[9], va_m_f[9];
    for (int i = 0; i < 9; i++) {
        m1_f[i]   = (float)t->m1[i] / 1024.0f;
        m2_f[i]   = (float)t->m2[i] / 512.0f;
        va_m_f[i] = (float)t->va_mat[i] / 1024.0f;
    }
    z52_mul3x3(m1_f, bt709_to_2020, combined_m1);

    /* Precompute O(1) LUTs (4096 entries) so per-pixel work is tiny (<3 ms for 1024x682) */
    enum { LUT_N = 4096 };
    const float lin_max = 2.0f;
    float rgb15_lut[3][LUT_N];
    float curb_lut[LUT_N];
    for (int i = 0; i < LUT_N; i++) {
        float x = (float)i * (lin_max / (float)(LUT_N - 1));
        for (int c = 0; c < 3; c++) {
            rgb15_lut[c][i] = z52_interp_rgb15(nodes, t->rgb15[c], x);
        }
        if (mode == Z52_CP_MODE_VA) {
            curb_lut[i] = z52_interp_va_curb(t->va_curb, (float)i / (float)(LUT_N - 1));
        }
    }

    size_t ybytes = (size_t)stride * h;
    uint8_t *data = g_malloc(ybytes + ybytes / (uv_half ? 2 : 1));
    uint8_t *uv = data + ybytes;
    memset(data, 0, ybytes);
    memset(uv, 128, ybytes / (uv_half ? 2 : 1));

    const float inv_range = 1.0f / (float)(p->white > p->black ? (p->white - p->black) : 1U);
    const float lut_scale = (float)(LUT_N - 1) / lin_max;
    unsigned dymax = uv_half ? 2 : 1;

    for (unsigned y = 0; y < h; y += dymax) {
        for (unsigned x = 0; x < w; x += 2) {
            float u_sum = 0.0f, v_sum = 0.0f;
            for (unsigned dy = 0; dy < dymax; dy++) {
                unsigned py = y + dy;
                unsigned sy = MIN(p->height / 2 - 1, (uint64_t)py * (p->height / 2) / h) * 2;
                const uint16_t *row0 = p->samples + (size_t)sy * p->width;
                const uint16_t *row1 = row0 + p->width;
                for (unsigned dx = 0; dx < 2; dx++) {
                    unsigned px = x + dx;
                    unsigned sx = MIN(p->width / 2 - 1, (uint64_t)px * (p->width / 2) / w) * 2;

                    /* Linear RGGB demosaic in [0..1] */
                    float r_in = ((float)row0[sx] - (float)p->black) * inv_range;
                    float g_in = (0.5f * ((float)row0[sx + 1] + (float)row1[sx]) - (float)p->black) * inv_range;
                    float b_in = ((float)row1[sx + 1] - (float)p->black) * inv_range;
                    r_in = CLAMP(r_in, 0.0f, lin_max);
                    g_in = CLAMP(g_in, 0.0f, lin_max);
                    b_in = CLAMP(b_in, 0.0f, lin_max);

                    /* Stage 1: BT.709 -> BT.2020 -> M1 gamut */
                    float gm0 = CLAMP(combined_m1[0] * r_in + combined_m1[1] * g_in + combined_m1[2] * b_in, 0.0f, lin_max);
                    float gm1 = CLAMP(combined_m1[3] * r_in + combined_m1[4] * g_in + combined_m1[5] * b_in, 0.0f, lin_max);
                    float gm2 = CLAMP(combined_m1[6] * r_in + combined_m1[7] * g_in + combined_m1[8] * b_in, 0.0f, lin_max);

                    /* Stage 2: RGB15 Log OETF lookup */
                    float lr = rgb15_lut[0][(int)(gm0 * lut_scale + 0.5f)];
                    float lg = rgb15_lut[1][(int)(gm1 * lut_scale + 0.5f)];
                    float lb = rgb15_lut[2][(int)(gm2 * lut_scale + 0.5f)];

                    float Y, Cb, Cr;
                    if (mode == Z52_CP_MODE_LOG) {
                        /* Stage 3: Live M2 (Q9) RGB -> YCbCr */
                        Y  = m2_f[0] * lr + m2_f[1] * lg + m2_f[2] * lb;
                        Cb = m2_f[3] * lr + m2_f[4] * lg + m2_f[5] * lb;
                        Cr = m2_f[6] * lr + m2_f[7] * lg + m2_f[8] * lb;
                    } else {
                        /* Stage 4: View Assist (Curve A -> VA_MAT_LCD -> VA_CURB_LCD -> display YUV) */
                        float a0 = z52_nlog_eotf(lr) * 0.5f;
                        float a1 = z52_nlog_eotf(lg) * 0.5f;
                        float a2 = z52_nlog_eotf(lb) * 0.5f;
                        float d0 = CLAMP(va_m_f[0] * a0 + va_m_f[1] * a1 + va_m_f[2] * a2, 0.0f, 1.0f);
                        float d1 = CLAMP(va_m_f[3] * a0 + va_m_f[4] * a1 + va_m_f[5] * a2, 0.0f, 1.0f);
                        float d2 = CLAMP(va_m_f[6] * a0 + va_m_f[7] * a1 + va_m_f[8] * a2, 0.0f, 1.0f);
                        float dr = curb_lut[(int)(d0 * (float)(LUT_N - 1) + 0.5f)];
                        float dg = curb_lut[(int)(d1 * (float)(LUT_N - 1) + 0.5f)];
                        float db = curb_lut[(int)(d2 * (float)(LUT_N - 1) + 0.5f)];
                        /* Pack display RGB into BT.601 full-range YUV matching nikon-z63-scanout.h */
                        Y  =  0.299f * dr + 0.587f * dg + 0.114f * db;
                        Cb = -0.169f * dr - 0.331f * dg + 0.500f * db;
                        Cr =  0.500f * dr - 0.419f * dg - 0.081f * db;
                    }
                    data[(size_t)py * stride + px] = (uint8_t)CLAMP(lrintf(Y * 255.0f), 0, 255);
                    u_sum += Cb;
                    v_sum += Cr;
                }
            }
            float inv_cnt = 1.0f / (float)(2 * dymax);
            uv[(size_t)(y / dymax) * stride + x]     = (uint8_t)CLAMP(lrintf(u_sum * inv_cnt * 255.0f + 128.0f), 0, 255);
            uv[(size_t)(y / dymax) * stride + x + 1] = (uint8_t)CLAMP(lrintf(v_sum * inv_cnt * 255.0f + 128.0f), 0, 255);
        }
    }
    return data;
}

#endif /* HW_ARM_NIKON_Z52_COLORPIPE_H */
