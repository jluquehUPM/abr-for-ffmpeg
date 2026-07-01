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

#ifndef AVFORMAT_ABR_H
#define AVFORMAT_ABR_H

#include <stddef.h>
#include <stdint.h>

/*
 * ABRAlgorithm — descriptor of an ABR algorithm.
 *
 * There is exactly one static instance of this struct per algorithm
 * (e.g. abr_ewma below).  It acts as the "class" definition: it holds
 * the algorithm name, the size of its private state, and pointers to
 * the four operations any algorithm must implement.
 *
 * This follows the same URLProtocol / URLContext pattern used throughout
 * libavformat: one descriptor singleton, many live instances.
 */
typedef struct ABRAlgorithm {
    const char *name;           /* algorithm identifier, e.g. "ewma"          */
    size_t      priv_data_size; /* bytes needed for the algorithm's private state */

    /*
     * init — called once when a session is created.
     *
     * @param priv     private state block (priv_data_size bytes, zeroed)
     * @param bitrates sorted ascending array of valid (non-zero) bitrates, bps
     * @param n        number of entries in bitrates[]
     * @return 0 on success, negative AVERROR on failure
     */
    int  (*init)  (void *priv, const int64_t *bitrates, int n);

    /*
     * update — feed a completed-segment measurement to the estimator.
     *
     * @param bytes   bytes of media content transferred (cur_seg_offset)
     * @param t1_us   timestamp at segment open  (av_gettime_relative, µs)
     * @param t2_us   timestamp at segment close (av_gettime_relative, µs)
     */
    void (*update)(void *priv, int64_t bytes, int64_t t1_us, int64_t t2_us);

    /*
     * select — return the index of the optimal variant for the next segment.
     *
     * @param bitrates  sorted ascending bitrate array (same as passed to init())
     * @param n         number of entries in bitrates[]
     *
     * The returned value is an index into bitrates[].  abr_select() translates
     * it to the original demuxer index before returning to the caller.
     */
    int  (*select)(void *priv, const int64_t *bitrates, int n);

    /*
     * uninit — release any resources allocated by init().
     * May be NULL if the algorithm has nothing to clean up.
     */
    void (*uninit)(void *priv);
} ABRAlgorithm;

/*
 * ABRContext — one active ABR session per open HLS/DASH context.
 *
 * abr_alloc() receives the raw bitrate array from the demuxer (unsorted,
 * may contain zeros) and builds the sorted representation internally.
 * All subsequent calls work through the four public functions below.
 */
typedef struct ABRContext {
    const ABRAlgorithm *algorithm;
    void               *priv_data;

    /*
     * Sorted view of the valid variants built by abr_alloc().
     * The algorithm always works with these two arrays.
     *
     * sorted_bitrates[i]  — i-th lowest valid bitrate, in bps
     * sorted_to_orig[i]   — index of that variant in the demuxer's
     *                        original array (variants[] or videos[])
     */
    int64_t *sorted_bitrates;
    int     *sorted_to_orig;
    int      n_valid;       /* number of valid (non-zero) variants          */

    /*
     * Index of the currently active variant in the demuxer's original array.
     * Updated by the demuxer after each successful variant switch.
     * Initialised to sorted_to_orig[0] (lowest valid quality) by abr_alloc().
     */
    int current_idx;
} ABRContext;

/*
 * abr_alloc — allocate and initialise an ABR session.
 *
 * Filters zero-bandwidth entries from bitrates[], sorts the remainder in
 * ascending order, builds the sorted→original index mapping, allocates
 * priv_data, and calls algorithm->init() with the cleaned bitrate array.
 *
 * Returns NULL if there are no valid variants or on allocation failure.
 *
 * @param alg        algorithm descriptor to use (e.g. &abr_ewma)
 * @param bitrates   raw array from the demuxer (any order, may contain zeros)
 * @param n_variants total number of entries in bitrates[]
 */
ABRContext *abr_alloc(const ABRAlgorithm *alg,
                      const int64_t *bitrates, int n_variants);

/*
 * abr_update — feed a completed-segment sample to the estimator.
 * No-op if ctx is NULL or the sample is invalid (bytes <= 0 or t2 <= t1).
 */
void abr_update(ABRContext *ctx, int64_t bytes, int64_t t1_us, int64_t t2_us);

/*
 * abr_select — return the original-array index of the optimal next variant.
 *
 * Calls algorithm->select(), translates the returned sorted index to the
 * original demuxer index via sorted_to_orig[], and returns it.
 * Returns sorted_to_orig[0] (lowest valid quality) on cold start.
 */
int abr_select(ABRContext *ctx);

/*
 * abr_free — destroy an ABR session and set *ctx to NULL.
 */
void abr_free(ABRContext **ctx);

/* EWMA-based algorithm — pass &abr_ewma to abr_alloc(). */
extern const ABRAlgorithm abr_ewma;

#endif /* AVFORMAT_ABR_H */
