/* Windows WIC-backed implementation of the image codec shim for crucible-server.
 * Uses Windows Imaging Component (windowscodecs.lib + ole32.lib) for JPEG and WebP decoding.
 * zlib/crc32 are handled in pure Rust via flate2 on Windows. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <objbase.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int wic_probe_info(const unsigned char *bytes, size_t size,
                          unsigned *out_w, unsigned *out_h, int *has_alpha) {
    HRESULT hr;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    UINT w = 0, h = 0;
    WICPixelFormatGUID src_fmt;
    int ok = 0;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory) goto done;

    hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (FAILED(hr) || !stream) goto done;

    hr = IWICStream_InitializeFromMemory(stream, (BYTE *)bytes, (DWORD)size);
    if (FAILED(hr)) goto done;

    hr = IWICImagingFactory_CreateDecoderFromStream(
        factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder) goto done;

    hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame) goto done;

    hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (FAILED(hr) || w == 0 || h == 0) goto done;

    if (has_alpha) {
        *has_alpha = 1;
        if (SUCCEEDED(IWICBitmapFrameDecode_GetPixelFormat(frame, &src_fmt))) {
            if (IsEqualGUID(&src_fmt, &GUID_WICPixelFormat24bppRGB) ||
                IsEqualGUID(&src_fmt, &GUID_WICPixelFormat24bppBGR) ||
                IsEqualGUID(&src_fmt, &GUID_WICPixelFormat8bppGray)) {
                *has_alpha = 0;
            }
        }
    }

    *out_w = w;
    *out_h = h;
    ok = 1;

done:
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return ok;
}

static int wic_decode_rgba(const unsigned char *bytes, size_t size, uint64_t max_pixels,
                           unsigned *out_w, unsigned *out_h,
                           unsigned char **out_rgba, int *has_alpha) {
    HRESULT hr;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    UINT w = 0, h = 0;
    WICPixelFormatGUID src_fmt;
    unsigned char *buf = NULL;
    int ok = 0;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory) goto done;

    hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (FAILED(hr) || !stream) goto done;

    hr = IWICStream_InitializeFromMemory(stream, (BYTE *)bytes, (DWORD)size);
    if (FAILED(hr)) goto done;

    hr = IWICImagingFactory_CreateDecoderFromStream(
        factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || !decoder) goto done;

    hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame) goto done;

    hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (FAILED(hr) || w == 0 || h == 0) goto done;
    if (max_pixels > 0 && (uint64_t)w * (uint64_t)h > max_pixels) goto done;

    if (has_alpha) {
        *has_alpha = 1;
        if (SUCCEEDED(IWICBitmapFrameDecode_GetPixelFormat(frame, &src_fmt))) {
            if (IsEqualGUID(&src_fmt, &GUID_WICPixelFormat24bppRGB) ||
                IsEqualGUID(&src_fmt, &GUID_WICPixelFormat24bppBGR) ||
                IsEqualGUID(&src_fmt, &GUID_WICPixelFormat8bppGray)) {
                *has_alpha = 0;
            }
        }
    }

    hr = IWICImagingFactory_CreateFormatConverter(factory, &conv);
    if (FAILED(hr) || !conv) goto done;

    hr = IWICFormatConverter_Initialize(
        conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) goto done;

    {
        size_t stride = (size_t)w * 4;
        size_t total = stride * (size_t)h;
        buf = (unsigned char *)malloc(total);
        if (!buf) goto done;
        hr = IWICFormatConverter_CopyPixels(conv, NULL, (UINT)stride, (UINT)total, buf);
        if (FAILED(hr)) {
            free(buf);
            buf = NULL;
            goto done;
        }
    }

    *out_w = w;
    *out_h = h;
    *out_rgba = buf;
    ok = 1;

done:
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return ok;
}

/* ---------------------------------------------------------------- JPEG */
typedef struct {
    int out_kind;
    int xsize, ysize;
    size_t row_bytes;
    unsigned char *rows;
} pil_jpeg;

pil_jpeg *pil_jpeg_new(int out_kind, int xsize, int ysize, unsigned char *rows, size_t row_bytes) {
    pil_jpeg *ctx = (pil_jpeg *)calloc(1, sizeof(pil_jpeg));
    if (!ctx) return NULL;
    ctx->out_kind = out_kind;
    ctx->xsize = xsize;
    ctx->ysize = ysize;
    ctx->rows = rows;
    ctx->row_bytes = row_bytes;
    return ctx;
}

long pil_jpeg_decode(pil_jpeg *ctx, const unsigned char *buf, size_t bytes, int *errcode) {
    unsigned w = 0, h = 0;
    unsigned char *rgba = NULL;
    *errcode = 0;
    if (!ctx || !buf || bytes == 0) {
        *errcode = -2;
        return -1;
    }
    if (!wic_decode_rgba(buf, bytes, 0, &w, &h, &rgba, NULL)) {
        *errcode = -2;
        return -1;
    }
    if ((int)w != ctx->xsize || (int)h != ctx->ysize) {
        free(rgba);
        *errcode = -2;
        return -1;
    }
    for (int y = 0; y < ctx->ysize; ++y) {
        const unsigned char *src = rgba + (size_t)y * (size_t)w * 4;
        unsigned char *dst = ctx->rows + (size_t)y * ctx->row_bytes;
        if (ctx->out_kind == 0) {
            /* Grayscale L */
            for (int x = 0; x < ctx->xsize; ++x) dst[x] = src[x * 4];
        } else {
            /* RGBX (4 bytes per pixel; alpha byte ignored by unpacker) */
            size_t n = (size_t)ctx->xsize * 4;
            if (n > ctx->row_bytes) n = ctx->row_bytes;
            memcpy(dst, src, n);
        }
    }
    free(rgba);
    return -1;
}

void pil_jpeg_free(pil_jpeg *ctx) { free(ctx); }

/* ---------------------------------------------------------------- WebP */
typedef struct {
    unsigned width, height;
    int rgba;
    unsigned char *pixels;
} pil_webp;

int pil_webp_probe(const unsigned char *bytes, size_t size,
                   unsigned *width, unsigned *height, int *rgba) {
    if (!bytes || size == 0 || !width || !height || !rgba) return 0;
    return wic_probe_info(bytes, size, width, height, rgba);
}

pil_webp *pil_webp_new(const unsigned char *bytes, size_t size, uint64_t max_pixels) {
    pil_webp *webp = (pil_webp *)calloc(1, sizeof(pil_webp));
    if (!webp) return NULL;
    if (!wic_decode_rgba(bytes, size, max_pixels, &webp->width, &webp->height, &webp->pixels, &webp->rgba)) {
        free(webp);
        return NULL;
    }
    return webp;
}

void pil_webp_info(const pil_webp *webp, unsigned *width, unsigned *height, int *rgba) {
    *width = webp->width;
    *height = webp->height;
    *rgba = webp->rgba;
}

const unsigned char *pil_webp_next(pil_webp *webp) {
    return webp ? webp->pixels : NULL;
}

void pil_webp_free(pil_webp *webp) {
    if (!webp) return;
    free(webp->pixels);
    free(webp);
}
