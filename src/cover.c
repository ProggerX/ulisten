#include "cover.h"

#include <curl/curl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cairo.h>
#include <jpeglib.h>

#include "scrobble.h"

static char *xstrdup0(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} HttpBuf;

static size_t http_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    HttpBuf *buf = userdata;
    size_t n = size * nmemb;
    if (buf->len + n + 1 > buf->cap) {
        size_t cap = buf->cap ? buf->cap : 4096;
        while (cap < buf->len + n + 1)
            cap *= 2;
        unsigned char *p = realloc(buf->data, cap);
        if (!p)
            abort();
        buf->data = p;
        buf->cap = cap;
    }
    memcpy(buf->data + buf->len, ptr, n);
    buf->len += n;
    return n;
}

static int http_get_bytes(const char *url, unsigned char **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    CURL *curl = curl_easy_init();
    if (!curl)
        return -1;
    HttpBuf buf = { 0 };
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, http_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     "ulisten/0.1.0 (https://github.com/ProggerX/ulisten)");
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK || status != 200 || !buf.data) {
        free(buf.data);
        return -1;
    }
    *out = buf.data;
    *out_len = buf.len;
    return 0;
}

typedef struct {
    const unsigned char *data;
    size_t len;
    size_t pos;
} PngReader;

static cairo_status_t png_read_cb(void *closure, unsigned char *out,
                                  unsigned int len)
{
    PngReader *r = closure;
    if (r->pos + (size_t)len > r->len)
        return CAIRO_STATUS_READ_ERROR;
    memcpy(out, r->data + r->pos, len);
    r->pos += len;
    return CAIRO_STATUS_SUCCESS;
}

static int decode_png(const unsigned char *data, size_t len, CoverImage *out)
{
    PngReader r = { data, len, 0 };
    cairo_surface_t *src = cairo_image_surface_create_from_png_stream(
        png_read_cb, &r);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(src);
        return -1;
    }
    int w = cairo_image_surface_get_width(src);
    int h = cairo_image_surface_get_height(src);
    if (w <= 0 || h <= 0) {
        cairo_surface_destroy(src);
        return -1;
    }
    cairo_surface_t *dst =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(dst) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(dst);
        cairo_surface_destroy(src);
        return -1;
    }
    cairo_t *cr = cairo_create(dst);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    cairo_surface_flush(dst);

    unsigned char *pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels)
        abort();
    const unsigned char *src_data = cairo_image_surface_get_data(dst);
    int stride = cairo_image_surface_get_stride(dst);
    for (int y = 0; y < h; y++) {
        const unsigned char *row = src_data + (size_t)y * (size_t)stride;
        unsigned char *dst_row = pixels + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            dst_row[x * 4 + 0] = row[x * 4 + 0];
            dst_row[x * 4 + 1] = row[x * 4 + 1];
            dst_row[x * 4 + 2] = row[x * 4 + 2];
            dst_row[x * 4 + 3] = 0xFF;
        }
    }
    cairo_surface_destroy(dst);
    out->pixels = pixels;
    out->width = w;
    out->height = h;
    return 0;
}

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jump;
} JpegError;

static void jpeg_error_exit(j_common_ptr cinfo)
{
    JpegError *err = (JpegError *)cinfo->err;
    longjmp(err->jump, 1);
}

static int decode_jpeg(const unsigned char *data, size_t len, CoverImage *out)
{
    struct jpeg_decompress_struct cinfo;
    JpegError jerr;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_error_exit;
    if (setjmp(jerr.jump)) {
        jpeg_destroy_decompress(&cinfo);
        return -1;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, (unsigned long)len);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    int w = (int)cinfo.output_width;
    int h = (int)cinfo.output_height;
    if (w <= 0 || h <= 0 || cinfo.output_components != 3) {
        jpeg_destroy_decompress(&cinfo);
        return -1;
    }
    unsigned char *pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels)
        abort();
    while (cinfo.output_scanline < (JDIMENSION)h) {
        unsigned char *row = pixels + (size_t)cinfo.output_scanline *
                                         (size_t)w * 4;
        JSAMPROW rowptr = row;
        if (jpeg_read_scanlines(&cinfo, &rowptr, 1) != 1) {
            free(pixels);
            jpeg_destroy_decompress(&cinfo);
            return -1;
        }
        for (int x = w - 1; x >= 0; x--) {
            unsigned char r = row[x * 3 + 0];
            unsigned char g = row[x * 3 + 1];
            unsigned char b = row[x * 3 + 2];
            unsigned char *d = row + x * 4;
            d[0] = b;
            d[1] = g;
            d[2] = r;
            d[3] = 0xFF;
        }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    out->pixels = pixels;
    out->width = w;
    out->height = h;
    return 0;
}

typedef struct {
    uint64_t id;
    char *stream_url;
} CoverJob;

typedef struct ResultNode {
    uint64_t id;
    CoverImage image;
    struct ResultNode *next;
} ResultNode;

static pthread_mutex_t result_mutex = PTHREAD_MUTEX_INITIALIZER;
static ResultNode *result_head;
static ResultNode *result_tail;
static uint64_t next_request_id = 1;

static void result_push(uint64_t id, CoverImage *image)
{
    ResultNode *node = calloc(1, sizeof(*node));
    if (!node)
        abort();
    node->id = id;
    node->image = *image;
    memset(image, 0, sizeof(*image));
    pthread_mutex_lock(&result_mutex);
    if (result_tail)
        result_tail->next = node;
    else
        result_head = node;
    result_tail = node;
    pthread_mutex_unlock(&result_mutex);
}

static void *cover_worker(void *arg)
{
    CoverJob *job = arg;
    CoverImage image = { 0 };
    PlaybackReport report;
    if (playback_report_parse(job->stream_url, &report)) {
        char *url = playback_report_subsonic_url(&report, "getCoverArt", NULL);
        if (url) {
            unsigned char *data = NULL;
            size_t len = 0;
            if (http_get_bytes(url, &data, &len) == 0) {
                if (len >= 8 && data[0] == 0x89 && data[1] == 'P' &&
                    data[2] == 'N' && data[3] == 'G') {
                    decode_png(data, len, &image);
                } else if (len >= 2 && data[0] == 0xFF && data[1] == 0xD8) {
                    decode_jpeg(data, len, &image);
                }
                free(data);
            }
            free(url);
        }
        playback_report_free(&report);
    }
    result_push(job->id, &image);
    cover_image_free(&image);
    free(job->stream_url);
    free(job);
    return NULL;
}

uint64_t cover_fetch_start(const char *stream_url)
{
    if (!stream_url || !stream_url[0])
        return 0;
    PlaybackReport report;
    if (!playback_report_parse(stream_url, &report))
        return 0;
    playback_report_free(&report);
    CoverJob *job = calloc(1, sizeof(*job));
    if (!job)
        abort();
    pthread_mutex_lock(&result_mutex);
    job->id = next_request_id++;
    pthread_mutex_unlock(&result_mutex);
    job->stream_url = xstrdup0(stream_url);
    uint64_t id = job->id;
    pthread_t thread;
    if (pthread_create(&thread, NULL, cover_worker, job) != 0) {
        free(job->stream_url);
        free(job);
        return 0;
    }
    pthread_detach(thread);
    return id;
}

int cover_fetch_poll(uint64_t *request_id, CoverImage *out)
{
    if (!request_id || !out)
        return 0;
    pthread_mutex_lock(&result_mutex);
    ResultNode *node = result_head;
    if (node) {
        result_head = node->next;
        if (!result_head)
            result_tail = NULL;
    }
    pthread_mutex_unlock(&result_mutex);
    if (!node)
        return 0;
    *request_id = node->id;
    *out = node->image;
    memset(&node->image, 0, sizeof(node->image));
    free(node);
    return 1;
}

void cover_image_free(CoverImage *img)
{
    if (!img)
        return;
    free(img->pixels);
    memset(img, 0, sizeof(*img));
}
