# Makefile.abr_test — construye abr_test enlazando con las estáticas del árbol
#
# Uso:
#   make -f Makefile.abr_test          # compilar
#   make -f Makefile.abr_test clean    # limpiar
#   ./abr_test <url_hls>               # ejecutar

ROOT    := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
FFMPEG_ROOT := $(abspath $(ROOT)/../../)

CC      := gcc
CFLAGS  := -O2 -Wall -Wextra -I$(FFMPEG_ROOT)

LIBS    := $(FFMPEG_ROOT)/libavformat/libavformat.a   \
           $(FFMPEG_ROOT)/libavcodec/libavcodec.a     \
           $(FFMPEG_ROOT)/libswresample/libswresample.a \
           $(FFMPEG_ROOT)/libavutil/libavutil.a

LDFLAGS := -pthread -lm -latomic -lz -lssl -lcrypto \
           -lxml2 \
           -lva -lva-drm -lva-x11 -lvdpau -lX11 -ldrm

abr_test: abr_test.c $(LIBS)
	$(CC) $(CFLAGS) -o $@ $< $(LIBS) $(LDFLAGS)

clean:
	rm -f abr_test

.PHONY: clean
