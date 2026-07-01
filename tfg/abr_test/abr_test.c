/*
 * abr_test.c — prueba de integración del ABR nativo en libavformat
 *
 * Soporta HLS y DASH.  La URL determina el formato; el test detecta
 * automáticamente cuál es y usa la opción exportada correspondiente:
 *   - HLS:  abr_program_index  →  índice en s->programs[]
 *   - DASH: abr_stream_index   →  índice directo en s->streams[]
 *
 * Uso:  ./abr_test [-v] <url_hls_o_dash_multibitrate>
 *
 * Diseño de dos hilos:
 *   - Productor (main): abre el stream con `abr=1`, decodifica frames del
 *     stream de vídeo activo y los encola junto al estado ABR de ese instante.
 *   - Consumidor: imprime resolución y bitrate, marcando los cambios de calidad.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <pthread.h>

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/error.h>

/* ------------------------------------------------------------------ */
/* Tipo de formato detectado                                           */
/* ------------------------------------------------------------------ */
typedef enum { FMT_HLS, FMT_DASH, FMT_UNKNOWN } StreamFmt;

static StreamFmt detect_format(AVFormatContext *fctx)
{
    if (!fctx->iformat || !fctx->iformat->name)
        return FMT_UNKNOWN;
    if (strstr(fctx->iformat->name, "hls"))  return FMT_HLS;
    if (strstr(fctx->iformat->name, "dash")) return FMT_DASH;
    return FMT_UNKNOWN;
}

static const char *fmt_name(StreamFmt fmt)
{
    if (fmt == FMT_HLS)  return "HLS";
    if (fmt == FMT_DASH) return "DASH";
    return "desconocido";
}

/* ------------------------------------------------------------------ */
/* Cola FIFO thread-safe                                               */
/* ------------------------------------------------------------------ */
#define QUEUE_CAP 64

typedef struct {
    AVFrame *frame;
    int64_t  abr_bw;   /* abr_bitrate en el momento del push            */
    int      abr_idx;  /* abr_program_index (HLS) / abr_stream_index (DASH) */
} FrameItem;

typedef struct {
    FrameItem       items[QUEUE_CAP];
    int             head, tail, count, done;
    pthread_mutex_t mtx;
    pthread_cond_t  not_empty;
    pthread_cond_t  not_full;
} FrameQueue;

static void fq_init(FrameQueue *q)
{
    memset(q, 0, sizeof(*q));
    pthread_mutex_init(&q->mtx, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    pthread_cond_init(&q->not_full, NULL);
}

static void fq_push(FrameQueue *q, AVFrame *f, int64_t bw, int idx)
{
    pthread_mutex_lock(&q->mtx);
    while (q->count == QUEUE_CAP && !q->done)
        pthread_cond_wait(&q->not_full, &q->mtx);
    if (!q->done) {
        q->items[q->tail] = (FrameItem){ f, bw, idx };
        q->tail = (q->tail + 1) % QUEUE_CAP;
        q->count++;
        pthread_cond_signal(&q->not_empty);
    } else {
        av_frame_free(&f);
    }
    pthread_mutex_unlock(&q->mtx);
}

/* Devuelve 1 con frame válido; 0 cuando la cola está vacía y terminada. */
static int fq_pop(FrameQueue *q, FrameItem *out)
{
    pthread_mutex_lock(&q->mtx);
    while (q->count == 0 && !q->done)
        pthread_cond_wait(&q->not_empty, &q->mtx);
    if (q->count == 0) {
        pthread_mutex_unlock(&q->mtx);
        return 0;
    }
    *out = q->items[q->head];
    q->head = (q->head + 1) % QUEUE_CAP;
    q->count--;
    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->mtx);
    return 1;
}

static void fq_finish(FrameQueue *q)
{
    pthread_mutex_lock(&q->mtx);
    q->done = 1;
    pthread_cond_broadcast(&q->not_empty);
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mtx);
}

/* ------------------------------------------------------------------ */
/* Helpers para la API ABR exportada                                   */
/* ------------------------------------------------------------------ */

/*
 * Lee abr_bitrate y el índice de variante activa.
 * HLS:  abr_program_index → índice en s->programs[]
 * DASH: abr_stream_index  → índice directo en s->streams[]
 */
static void abr_read(AVFormatContext *fctx, StreamFmt fmt,
                     int64_t *bw, int *idx)
{
    int64_t idx64 = -1;
    const char *idx_opt = (fmt == FMT_HLS) ? "abr_program_index"
                                            : "abr_stream_index";
    av_opt_get_int(fctx->priv_data, "abr_bitrate", 0, bw);
    av_opt_get_int(fctx->priv_data, idx_opt,       0, &idx64);
    *idx = (int)idx64;
}

/*
 * Devuelve el stream_index del vídeo activo a partir del índice ABR.
 * HLS:  idx es un índice de programa → recorremos s->programs[idx]
 * DASH: idx ya es el stream_index del vídeo activo → lo devolvemos directo
 */
static int get_video_idx(AVFormatContext *fctx, StreamFmt fmt, int idx)
{
    if (fmt == FMT_DASH)
        return idx;  /* abr_stream_index apunta directo al stream de vídeo */

    /* HLS: buscar el stream de vídeo dentro del programa indicado */
    if (idx < 0 || idx >= (int)fctx->nb_programs)
        return -1;
    AVProgram *p = fctx->programs[idx];
    for (unsigned i = 0; i < p->nb_stream_indexes; i++) {
        int sidx = p->stream_index[i];
        if (fctx->streams[sidx]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
            return sidx;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Gestión del decodificador                                           */
/* ------------------------------------------------------------------ */
static AVCodecContext *open_decoder(AVFormatContext *fctx, int stream_idx)
{
    const AVCodec *codec = avcodec_find_decoder(
        fctx->streams[stream_idx]->codecpar->codec_id);
    if (!codec) {
        fprintf(stderr, "Decodificador no disponible (codec_id=%d)\n",
                fctx->streams[stream_idx]->codecpar->codec_id);
        return NULL;
    }
    AVCodecContext *dec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(dec, fctx->streams[stream_idx]->codecpar);
    dec->thread_count = 2;
    if (avcodec_open2(dec, codec, NULL) < 0) {
        fprintf(stderr, "avcodec_open2 falló para stream %d\n", stream_idx);
        avcodec_free_context(&dec);
        return NULL;
    }
    return dec;
}

/* ------------------------------------------------------------------ */
/* Hilo consumidor                                                     */
/* ------------------------------------------------------------------ */
typedef struct {
    FrameQueue *queue;
    StreamFmt   fmt;
} ConsumerArg;

static void *consumer(void *arg)
{
    ConsumerArg *ca     = arg;
    FrameQueue  *q      = ca->queue;
    StreamFmt    fmt    = ca->fmt;
    const char  *label  = (fmt == FMT_DASH) ? "stream" : "programa";

    FrameItem it;
    int       n       = 0;
    int64_t   last_bw = -2;
    int       last_w  = -1, last_h = -1;

    while (fq_pop(q, &it)) {
        int res_changed = (it.frame->width  != last_w)
                       || (it.frame->height != last_h);
        int bw_changed  = (it.abr_bw != last_bw);

        if (res_changed || bw_changed || n % 30 == 0) {
            printf("[frame %5d]  %4dx%-4d  pts=%-12" PRId64
                   "  abr_bitrate=%" PRId64 " bps  %s=%d\n",
                   n, it.frame->width, it.frame->height,
                   it.frame->pts, it.abr_bw, label, it.abr_idx);
            fflush(stdout);
            last_bw = it.abr_bw;
            last_w  = it.frame->width;
            last_h  = it.frame->height;
        }
        n++;
        av_frame_free(&it.frame);
    }
    printf("\nConsumidor terminado: %d frames procesados\n", n);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* main — hilo productor                                               */
/* ------------------------------------------------------------------ */
int main(int argc, char *argv[])
{
    int verbose = 0;
    int noabr   = 0;
    int url_arg = 1;

    while (url_arg < argc && argv[url_arg][0] == '-') {
        if      (strcmp(argv[url_arg], "-v")     == 0) verbose = 1;
        else if (strcmp(argv[url_arg], "-noabr") == 0) noabr   = 1;
        else break;
        url_arg++;
    }

    if (argc <= url_arg) {
        fprintf(stderr,
                "Uso: %s [-v] [-noabr] <url_hls_o_dash_multibitrate>\n"
                "  -v      activar log interno de FFmpeg\n"
                "  -noabr  abrir sin ABR activo (pruebas de no regresion CP-R1/R2)\n"
                "\nFormatos soportados: HLS (.m3u8) y DASH (.mpd)\n",
                argv[0]);
        return 1;
    }

    av_log_set_level(verbose ? AV_LOG_VERBOSE : AV_LOG_QUIET);

    AVDictionary    *opts    = NULL;
    AVFormatContext *fmt_ctx = NULL;

    av_dict_set(&opts, "abr",             noabr ? "0" : "1", 0);
    av_dict_set(&opts, "probesize",       "32768",            0); /* 32 KB: suficiente para SPS/PPS H.264 */
    av_dict_set(&opts, "analyzeduration", "100000",           0); /* 0,1 s: evita consumir segmentos completos */
    int ret = avformat_open_input(&fmt_ctx, argv[url_arg], NULL, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        char err[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, err, sizeof(err));
        fprintf(stderr, "avformat_open_input: %s\n", err);
        return 1;
    }

    StreamFmt fmt = detect_format(fmt_ctx);

    if ((ret = avformat_find_stream_info(fmt_ctx, NULL)) < 0) {
        fprintf(stderr, "avformat_find_stream_info falló (%d)\n", ret);
        avformat_close_input(&fmt_ctx);
        return 1;
    }

    int64_t init_bw  = -1;
    int     init_idx = -1;
    abr_read(fmt_ctx, fmt, &init_bw, &init_idx);

    printf("Formato     : %s (%s)\n", fmt_ctx->iformat->name, fmt_name(fmt));
    printf("Programas   : %d\n", fmt_ctx->nb_programs);
    printf("Streams     : %d\n", fmt_ctx->nb_streams);

    int video_idx = get_video_idx(fmt_ctx, fmt, init_idx);

    if (video_idx < 0) {
        const char *label = (fmt == FMT_DASH) ? "abr_stream_index"
                                               : "abr_program_index";
        fprintf(stderr,
                "AVISO: ABR no activo (%s=%d).\n"
                "       Comprueba que la URL es un stream multibitrate\n"
                "       con atributos de bandwidth declarados.\n",
                label, init_idx);
        /* Fallback: primer stream de vídeo disponible */
        for (int i = 0; i < (int)fmt_ctx->nb_streams; i++) {
            if (fmt_ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                video_idx = i;
                break;
            }
        }
    }

    if (video_idx < 0) {
        fprintf(stderr, "No se encontró ningún stream de vídeo\n");
        avformat_close_input(&fmt_ctx);
        return 1;
    }

    AVCodecContext *dec_ctx = open_decoder(fmt_ctx, video_idx);
    if (!dec_ctx) {
        avformat_close_input(&fmt_ctx);
        return 1;
    }

    const char *idx_label = (fmt == FMT_DASH) ? "stream" : "programa";
    printf("=== ABR Test ===\n");
    printf("URL         : %s\n", argv[url_arg]);
    printf("Codec       : %s\n", avcodec_get_name(dec_ctx->codec_id));
    printf("Resolución  : %dx%d\n", dec_ctx->width, dec_ctx->height);
    printf("ABR bitrate : %" PRId64 " bps\n", init_bw);
    printf("ABR %s  : %d\n", idx_label, init_idx);
    printf("================\n\n");

    FrameQueue   q;
    ConsumerArg  ca = { &q, fmt };
    pthread_t    tid;
    fq_init(&q);
    pthread_create(&tid, NULL, consumer, &ca);

    AVPacket *pkt   = av_packet_alloc();
    AVFrame  *frame = av_frame_alloc();

    while ((ret = av_read_frame(fmt_ctx, pkt)) >= 0) {
        if (fmt_ctx->streams[pkt->stream_index]->codecpar->codec_type
                != AVMEDIA_TYPE_VIDEO) {
            av_packet_unref(pkt);
            continue;
        }

        /*
         * Cuando el ABR conmuta de variante, los paquetes llegan con un
         * stream_index diferente al que teníamos como activo.
         * Usamos abr_program_index (HLS) / abr_stream_index (DASH) para
         * distinguir un switch legítimo de un paquete residual de una
         * representación ya descartada.
         */
        if (pkt->stream_index != video_idx) {
            int64_t new_bw  = -1;
            int     new_idx = -1;
            abr_read(fmt_ctx, fmt, &new_bw, &new_idx);
            int expected_video = get_video_idx(fmt_ctx, fmt, new_idx);

            if (pkt->stream_index != expected_video) {
                /* Paquete residual de representación descartada — ignorar */
                av_packet_unref(pkt);
                continue;
            }

            /* Switch legítimo */
            avcodec_free_context(&dec_ctx);
            video_idx = pkt->stream_index;
            dec_ctx   = open_decoder(fmt_ctx, video_idx);
            if (!dec_ctx) {
                av_packet_unref(pkt);
                break;
            }
            printf("[switch] %s=%d  stream=%d  bitrate=%" PRId64 " bps\n",
                   idx_label, new_idx, video_idx, new_bw);
            fflush(stdout);
        }

        if (avcodec_send_packet(dec_ctx, pkt) == 0) {
            while (avcodec_receive_frame(dec_ctx, frame) == 0) {
                int64_t bw  = -1;
                int     idx = -1;
                abr_read(fmt_ctx, fmt, &bw, &idx);

                AVFrame *copy = av_frame_clone(frame);
                if (copy)
                    fq_push(&q, copy, bw, idx);
                av_frame_unref(frame);
            }
        }
        av_packet_unref(pkt);
    }

    /* Vaciar decodificador */
    if (dec_ctx) {
        avcodec_send_packet(dec_ctx, NULL);
        while (avcodec_receive_frame(dec_ctx, frame) == 0) {
            int64_t bw  = -1;
            int     idx = -1;
            abr_read(fmt_ctx, fmt, &bw, &idx);
            AVFrame *copy = av_frame_clone(frame);
            if (copy)
                fq_push(&q, copy, bw, idx);
            av_frame_unref(frame);
        }
    }

    fq_finish(&q);
    pthread_join(tid, NULL);

    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec_ctx);
    avformat_close_input(&fmt_ctx);
    return 0;
}
