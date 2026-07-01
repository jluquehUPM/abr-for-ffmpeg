/*
 * Adaptive Bitrate (ABR) selection module for libavformat.
 * Shared between the HLS demuxer (hls.c) and the DASH demuxer (dashdec.c).
 * Copyright (c) 2026 Jorge Luque Hernandez
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "abr.h"
#include "libavutil/error.h"
#include "libavutil/mem.h"

/* ------------------------------------------------------------------ */
/* EWMA algorithm                                                       */
/* ------------------------------------------------------------------ */

typedef struct EWMAPriv {
    double bw_est;      /* current bandwidth estimate, bps            */
    double alpha;       /* smoothing factor (default 0.3)             */
    int    initialized; /* 0 until the first valid sample is received */
} EWMAPriv;

static int ewma_init(void *priv, const int64_t *bitrates, int n)
{
    EWMAPriv *p = (EWMAPriv *)priv;
    (void)bitrates; (void)n;   /* not needed at init time */
    p->alpha       = 0.3;
    p->bw_est      = 0.0;
    p->initialized = 0;
    return 0;
}

static void ewma_update(void *priv, int64_t bytes, int64_t t1_us, int64_t t2_us)
{
    EWMAPriv *p = (EWMAPriv *)priv;
    double s, dt;

    if (bytes <= 0 || t2_us <= t1_us)
        return;

    dt = (double)(t2_us - t1_us);
    s  = (double)bytes * 8.0 * 1000000.0 / dt;  /* bytes→bits, µs→s: result in bps */

    if (!p->initialized) {
        p->bw_est      = s;   /* first sample: direct assignment avoids cold-start bias */
        p->initialized = 1;
    } else {
        p->bw_est = p->alpha * s + (1.0 - p->alpha) * p->bw_est;
    }
}

static int ewma_select(void *priv, const int64_t *bitrates, int n)
{
    EWMAPriv *p = (EWMAPriv *)priv;
    double threshold;
    int i;

    if (!p->initialized)
        return 0;                        /* cold start: lowest quality */

    threshold = p->bw_est * 0.8;        /* safety factor: use 80% of the estimate */

    /* iterate highest→lowest; return the first bitrate that fits */
    for (i = n - 1; i >= 0; i--) {
        if ((double)bitrates[i] <= threshold)
            return i;
    }
    return 0;                            /* nothing fits: lowest quality */
}

const ABRAlgorithm abr_ewma = {
    .name           = "ewma",
    .priv_data_size = sizeof(EWMAPriv),
    .init           = ewma_init,
    .update         = ewma_update,
    .select         = ewma_select,
    .uninit         = NULL,              /* EWMAPriv holds no heap resources */
};

/* ------------------------------------------------------------------ */
/* Infrastructure                                                       */
/* ------------------------------------------------------------------ */

ABRContext *abr_alloc(const ABRAlgorithm *alg,
                      const int64_t *bitrates, int n_variants)
{
    ABRContext *ctx = NULL;
    int64_t    *sb  = NULL;   /* sorted_bitrates */
    int        *so  = NULL;   /* sorted_to_orig  */
    int         n_valid = 0;
    int         i, j, k;

    if (!alg || !bitrates || n_variants <= 0)
        return NULL;

    /* first pass: count valid (non-zero) variants */
    for (i = 0; i < n_variants; i++)
        if (bitrates[i] > 0)
            n_valid++;

    if (n_valid == 0)
        return NULL;

    sb = av_malloc_array(n_valid, sizeof(*sb));
    so = av_malloc_array(n_valid, sizeof(*so));
    if (!sb || !so)
        goto fail;

    /* second pass: fill arrays with valid entries */
    j = 0;
    for (i = 0; i < n_variants; i++) {
        if (bitrates[i] > 0) {
            sb[j] = bitrates[i];
            so[j] = i;
            j++;
        }
    }

    /* insertion sort: ascending by bitrate, keeping sb and so in sync */
    for (i = 1; i < n_valid; i++) {
        int64_t b = sb[i];
        int     o = so[i];
        k = i - 1;
        while (k >= 0 && sb[k] > b) {
            sb[k + 1] = sb[k];
            so[k + 1] = so[k];
            k--;
        }
        sb[k + 1] = b;
        so[k + 1] = o;
    }

    ctx = av_mallocz(sizeof(*ctx));
    if (!ctx)
        goto fail;

    ctx->priv_data = av_mallocz(alg->priv_data_size);
    if (!ctx->priv_data)
        goto fail;

    if (alg->init(ctx->priv_data, sb, n_valid) < 0)
        goto fail;

    ctx->algorithm       = alg;
    ctx->sorted_bitrates = sb;
    ctx->sorted_to_orig  = so;
    ctx->n_valid         = n_valid;
    ctx->current_idx     = so[0];   /* start at the lowest valid quality */
    return ctx;

fail:
    if (ctx)
        av_freep(&ctx->priv_data);
    av_freep(&ctx);
    av_freep(&sb);
    av_freep(&so);
    return NULL;
}

void abr_update(ABRContext *ctx, int64_t bytes, int64_t t1_us, int64_t t2_us)
{
    if (!ctx)
        return;
    ctx->algorithm->update(ctx->priv_data, bytes, t1_us, t2_us);
}

int abr_select(ABRContext *ctx)
{
    int sorted_idx;

    if (!ctx)
        return 0;

    sorted_idx = ctx->algorithm->select(ctx->priv_data,
                                        ctx->sorted_bitrates,
                                        ctx->n_valid);

    /* defensive clamp: guard against a buggy algorithm returning out-of-range */
    if (sorted_idx < 0)             sorted_idx = 0;
    if (sorted_idx >= ctx->n_valid) sorted_idx = ctx->n_valid - 1;

    return ctx->sorted_to_orig[sorted_idx];
}

void abr_free(ABRContext **ctx)
{
    if (!ctx || !*ctx)
        return;

    if ((*ctx)->algorithm->uninit)
        (*ctx)->algorithm->uninit((*ctx)->priv_data);

    av_freep(&(*ctx)->priv_data);
    av_freep(&(*ctx)->sorted_bitrates);
    av_freep(&(*ctx)->sorted_to_orig);
    av_freep(ctx);   /* frees the ABRContext and sets *ctx = NULL */
}
