#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "libfreenect.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#define SRC_W 640
#define SRC_H 480
#define OUT_W 320
#define OUT_H 240
#define DEFAULT_PORT 8018

static volatile sig_atomic_t g_running = 1;
static int g_listen_fd = -1;
static int g_port = DEFAULT_PORT;

static freenect_device *g_dev = NULL;
static pthread_mutex_t g_dev_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_tilt_deg = 0;
static volatile int g_last_luma = 0;

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
} jpeg_buf_t;

static void jpeg_cb(void *ctx, void *data, int size) {
    jpeg_buf_t *jb = (jpeg_buf_t *)ctx;
    if (size <= 0) return;
    if (jb->len + (size_t)size > jb->cap) {
        size_t ncap = jb->cap ? jb->cap * 2 : 32768;
        while (ncap < jb->len + (size_t)size) ncap *= 2;
        uint8_t *nb = realloc(jb->buf, ncap);
        if (!nb) return;
        jb->buf = nb;
        jb->cap = ncap;
    }
    memcpy(jb->buf + jb->len, data, (size_t)size);
    jb->len += (size_t)size;
}

static int send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t left = len;
    while (left > 0) {
        ssize_t n = send(fd, p, left, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += (size_t)n;
        left -= (size_t)n;
    }
    return 0;
}

/* Shared RGB JPEG cache */
static pthread_mutex_t g_rgb_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_rgb_jpg = NULL;
static size_t g_rgb_jpg_len = 0;
static size_t g_rgb_jpg_cap = 0;
static int g_rgb_seq = 0;
static uint8_t g_rgb_small[OUT_W * OUT_H * 3];
static jpeg_buf_t g_rgb_tmp = {0};

/* Shared 3D Depth (mm) JPEG + raw uint16 cache */
static pthread_mutex_t g_depth_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_depth_jpg = NULL;
static size_t g_depth_jpg_len = 0;
static size_t g_depth_jpg_cap = 0;
static int g_depth_seq = 0;
static uint16_t g_depth_mm[OUT_W * OUT_H];
static uint8_t g_depth_small[OUT_W * OUT_H * 3];
static jpeg_buf_t g_depth_tmp = {0};

static void store_jpg(uint8_t **dst, size_t *dlen, size_t *dcap, const jpeg_buf_t *src) {
    if (src->len == 0) return;
    if (src->len > *dcap) {
        size_t ncap = src->len + 16384;
        uint8_t *nb = realloc(*dst, ncap);
        if (!nb) return;
        *dst = nb;
        *dcap = ncap;
    }
    memcpy(*dst, src->buf, src->len);
    *dlen = src->len;
}

static void video_cb(freenect_device *dev, void *v_rgb, uint32_t ts) {
    (void)dev;
    (void)ts;
    const uint8_t *src = (const uint8_t *)v_rgb;
    long sum = 0;
    for (int y = 0; y < OUT_H; y++) {
        const uint8_t *row = src + (y * 2) * SRC_W * 3;
        uint8_t *out = g_rgb_small + y * OUT_W * 3;
        for (int x = 0; x < OUT_W; x++) {
            const uint8_t *p = row + (x * 2) * 3;
            sum += (p[0] + p[1] + p[2]) / 3;
            out[x * 3 + 0] = p[0];
            out[x * 3 + 1] = p[1];
            out[x * 3 + 2] = p[2];
        }
    }
    g_last_luma = (int)(sum / (OUT_W * OUT_H));
    g_rgb_tmp.len = 0;
    stbi_write_jpg_to_func(jpeg_cb, &g_rgb_tmp, OUT_W, OUT_H, 3, g_rgb_small, 65);
    pthread_mutex_lock(&g_rgb_mu);
    store_jpg(&g_rgb_jpg, &g_rgb_jpg_len, &g_rgb_jpg_cap, &g_rgb_tmp);
    g_rgb_seq++;
    pthread_mutex_unlock(&g_rgb_mu);
}

static void depth_cb(freenect_device *dev, void *v_depth, uint32_t ts) {
    (void)dev;
    (void)ts;
    const uint16_t *d = (const uint16_t *)v_depth;
    /* FREENECT_DEPTH_MM: exact distance in millimeters (0 = invalid, 450..4500 = room range) */
    pthread_mutex_lock(&g_depth_mu);
    for (int y = 0; y < OUT_H; y++) {
        const uint16_t *row = d + (y * 2) * SRC_W;
        uint16_t *mm_out = g_depth_mm + y * OUT_W;
        uint8_t *out = g_depth_small + y * OUT_W * 3;
        for (int x = 0; x < OUT_W; x++) {
            uint16_t mm = row[x * 2];
            mm_out[x] = mm;
            uint8_t v = 0;
            if (mm >= 450 && mm <= 4500) {
                int mapped = 255 - (int)((mm - 450) * 237 / 4050);
                if (mapped < 18) mapped = 18;
                if (mapped > 255) mapped = 255;
                v = (uint8_t)mapped;
            }
            out[x * 3 + 0] = v;
            out[x * 3 + 1] = v;
            out[x * 3 + 2] = v;
        }
    }
    pthread_mutex_unlock(&g_depth_mu);

    g_depth_tmp.len = 0;
    stbi_write_jpg_to_func(jpeg_cb, &g_depth_tmp, OUT_W, OUT_H, 3, g_depth_small, 65);
    pthread_mutex_lock(&g_depth_mu);
    store_jpg(&g_depth_jpg, &g_depth_jpg_len, &g_depth_jpg_cap, &g_depth_tmp);
    g_depth_seq++;
    pthread_mutex_unlock(&g_depth_mu);
}

static void set_tilt_clamped(int deg) {
    if (deg < -30) deg = -30;
    if (deg > 30) deg = 30;
    pthread_mutex_lock(&g_dev_mu);
    if (g_dev) {
        g_tilt_deg = deg;
        freenect_set_tilt_degs(g_dev, (double)deg);
    }
    pthread_mutex_unlock(&g_dev_mu);
}

static int parse_query_int(const char *query, const char *key, int *out_val) {
    if (!query) return 0;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            *out_val = atoi(p + klen + 1);
            return 1;
        }
        const char *amp = strchr(p, '&');
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
}

static void send_simple(int fd, int code, const char *status, const char *ctype, const void *body, size_t blen) {
    char hdr[320];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Cache-Control: no-store\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n\r\n",
        code, status, ctype, blen);
    if (hlen > 0) {
        send_all(fd, hdr, (size_t)hlen);
        if (body && blen > 0) send_all(fd, body, blen);
    }
}

static void *client_thread(void *arg) {
    int fd = *(int *)arg;
    free(arg);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    char req[1024];
    ssize_t n = recv(fd, req, sizeof(req) - 1, 0);
    if (n <= 0) {
        close(fd);
        return NULL;
    }
    req[n] = '\0';

    /* Parse HTTP request line: METHOD TARGET ... */
    char method[16] = {0};
    char target[256] = {0};
    if (sscanf(req, "%15s %255s", method, target) != 2 || strcmp(method, "GET") != 0) {
        const char *msg = "Method Not Allowed\n";
        send_simple(fd, 405, "Method Not Allowed", "text/plain", msg, strlen(msg));
        close(fd);
        return NULL;
    }

    char *query = strchr(target, '?');
    if (query) {
        *query = '\0';
        query++;
    }

    char body[256];

    if (strcmp(target, "/tilt") == 0) {
        int val = 0;
        if (parse_query_int(query, "deg", &val)) {
            set_tilt_clamped(val);
        } else if (parse_query_int(query, "delta", &val)) {
            set_tilt_clamped(g_tilt_deg + val);
        }
        int blen = snprintf(body, sizeof(body), "{\"ok\":true,\"tilt_deg\":%d}\n", g_tilt_deg);
        send_simple(fd, 200, "OK", "application/json", body, (size_t)blen);
        close(fd);
        return NULL;
    }

    if (strcmp(target, "/led") == 0) {
        freenect_led_options mode = LED_GREEN;
        if (query) {
            if (strstr(query, "mode=red")) mode = LED_RED;
            else if (strstr(query, "mode=yellow")) mode = LED_YELLOW;
            else if (strstr(query, "mode=off")) mode = LED_OFF;
            else if (strstr(query, "mode=blink")) mode = LED_BLINK_GREEN;
        }
        pthread_mutex_lock(&g_dev_mu);
        if (g_dev) freenect_set_led(g_dev, mode);
        pthread_mutex_unlock(&g_dev_mu);
        const char *ok = "{\"ok\":true}\n";
        send_simple(fd, 200, "OK", "application/json", ok, strlen(ok));
        close(fd);
        return NULL;
    }

    if (strcmp(target, "/health") == 0) {
        int rgb_frames, depth_frames;
        pthread_mutex_lock(&g_rgb_mu);
        rgb_frames = g_rgb_seq;
        pthread_mutex_unlock(&g_rgb_mu);
        pthread_mutex_lock(&g_depth_mu);
        depth_frames = g_depth_seq;
        pthread_mutex_unlock(&g_depth_mu);
        int blen = snprintf(body, sizeof(body),
            "{\"status\":\"ok\",\"device\":\"kinect-v1\",\"width\":%d,\"height\":%d,"
            "\"depth_unit\":\"mm\",\"luma\":%d,\"tilt_deg\":%d,"
            "\"rgb_frames\":%d,\"depth_frames\":%d}\n",
            OUT_W, OUT_H, g_last_luma, g_tilt_deg, rgb_frames, depth_frames);
        send_simple(fd, 200, "OK", "application/json", body, (size_t)blen);
        close(fd);
        return NULL;
    }

    if (strcmp(target, "/depth.raw") == 0) {
        size_t sz = sizeof(g_depth_mm);
        uint16_t *copy = malloc(sz);
        if (copy) {
            pthread_mutex_lock(&g_depth_mu);
            memcpy(copy, g_depth_mm, sz);
            pthread_mutex_unlock(&g_depth_mu);
            send_simple(fd, 200, "OK", "application/octet-stream", copy, sz);
            free(copy);
        } else {
            const char *err = "Out of memory\n";
            send_simple(fd, 500, "Internal Server Error", "text/plain", err, strlen(err));
        }
        close(fd);
        return NULL;
    }

    if (strcmp(target, "/snapshot.jpg") == 0 || strcmp(target, "/snapshot") == 0) {
        int is_depth = (query && strstr(query, "depth=1") != NULL);
        pthread_mutex_t *mu = is_depth ? &g_depth_mu : &g_rgb_mu;
        uint8_t **buf = is_depth ? &g_depth_jpg : &g_rgb_jpg;
        size_t *len = is_depth ? &g_depth_jpg_len : &g_rgb_jpg_len;

        uint8_t *copy = NULL;
        size_t clen = 0;
        pthread_mutex_lock(mu);
        if (*buf && *len > 0) {
            copy = malloc(*len);
            if (copy) {
                memcpy(copy, *buf, *len);
                clen = *len;
            }
        }
        pthread_mutex_unlock(mu);

        if (copy && clen > 0) {
            send_simple(fd, 200, "OK", "image/jpeg", copy, clen);
        } else {
            const char *wait_msg = "Camera warming up\n";
            send_simple(fd, 503, "Service Unavailable", "text/plain", wait_msg, strlen(wait_msg));
        }
        free(copy);
        close(fd);
        return NULL;
    }

    if (strcmp(target, "/") == 0 || strcmp(target, "/index.html") == 0) {
        const char *html =
            "<!doctype html><html><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<title>Kinect v1 Live Streams</title>"
            "<style>"
            "body{margin:0;padding:16px;background:#0a0d14;color:#e2e8f0;font-family:system-ui,sans-serif;text-align:center}"
            "h1{font-size:16px;font-weight:600;margin:0 0 14px;color:#cbd5e1}"
            ".grid{display:flex;gap:14px;justify-content:center;flex-wrap:wrap}"
            ".pane{display:flex;flex-direction:column;gap:6px}"
            ".pane span{font-size:12px;color:#94a3b8}"
            "img{width:360px;max-width:94vw;border-radius:8px;background:#000;border:1px solid #1e293b}"
            ".links{margin-top:14px;font-size:12px;color:#64748b;display:flex;gap:14px;justify-content:center;flex-wrap:wrap}"
            "a{color:#7dd3fc;text-decoration:none}a:hover{text-decoration:underline}"
            "</style></head><body>"
            "<h1>Kinect v1 (Xbox 360) — RGB &amp; Depth</h1>"
            "<div class='grid'>"
            "<div class='pane'><span>RGB (/stream)</span><img src='/stream' alt='RGB stream'></div>"
            "<div class='pane'><span>Depth 3D (/depth)</span><img src='/depth' alt='Depth stream'></div>"
            "</div>"
            "<div class='links'>"
            "<a href='/snapshot.jpg'>snapshot.jpg</a>"
            "<a href='/snapshot.jpg?depth=1'>depth snapshot</a>"
            "<a href='/depth.raw'>depth.raw (uint16 mm)</a>"
            "<a href='/health'>health</a>"
            "</div></body></html>";
        send_simple(fd, 200, "OK", "text/html; charset=utf-8", html, strlen(html));
        close(fd);
        return NULL;
    }

    int is_depth_stream = (strcmp(target, "/depth") == 0);
    int is_rgb_stream = (strcmp(target, "/stream") == 0);
    if (!is_depth_stream && !is_rgb_stream) {
        const char *nf = "Not Found\n";
        send_simple(fd, 404, "Not Found", "text/plain", nf, strlen(nf));
        close(fd);
        return NULL;
    }

    const char *shdr =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-cache, no-store, must-revalidate\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n\r\n";
    if (send_all(fd, shdr, strlen(shdr)) < 0) {
        close(fd);
        return NULL;
    }

    pthread_mutex_t *mu = is_depth_stream ? &g_depth_mu : &g_rgb_mu;
    uint8_t **src_buf = is_depth_stream ? &g_depth_jpg : &g_rgb_jpg;
    size_t *src_len = is_depth_stream ? &g_depth_jpg_len : &g_rgb_jpg_len;
    int *src_seq = is_depth_stream ? &g_depth_seq : &g_rgb_seq;

    int last_seq = -1;
    uint8_t *local = NULL;
    size_t local_cap = 0;

    while (g_running) {
        size_t len = 0;
        pthread_mutex_lock(mu);
        if (*src_seq != last_seq && *src_buf && *src_len > 0) {
            last_seq = *src_seq;
            len = *src_len;
            if (len > local_cap) {
                uint8_t *nb = realloc(local, len + 8192);
                if (nb) {
                    local = nb;
                    local_cap = len + 8192;
                } else {
                    len = 0;
                }
            }
            if (len > 0) memcpy(local, *src_buf, len);
        }
        pthread_mutex_unlock(mu);

        if (len == 0) {
            usleep(15000);
            continue;
        }
        char part[160];
        int plen = snprintf(part, sizeof(part),
            "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n\r\n", len);
        if (send_all(fd, part, (size_t)plen) < 0) break;
        if (send_all(fd, local, len) < 0) break;
        if (send_all(fd, "\r\n", 2) < 0) break;
    }

    free(local);
    close(fd);
    return NULL;
}

static void *http_thread(void *arg) {
    (void)arg;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        perror("socket");
        g_running = 0;
        return NULL;
    }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)g_port);

    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(s, 16) < 0) {
        perror("bind/listen");
        close(s);
        g_running = 0;
        return NULL;
    }
    g_listen_fd = s;
    fprintf(stderr, "[kinect-mjpeg] Listening on http://0.0.0.0:%d (%dx%d RGB + Depth mm)\n",
            g_port, OUT_W, OUT_H);

    while (g_running) {
        int cfd_val = accept(s, NULL, NULL);
        if (cfd_val < 0) {
            if (!g_running) break;
            if (errno == EINTR) continue;
            usleep(10000);
            continue;
        }
        int *cfd = malloc(sizeof(int));
        if (!cfd) {
            close(cfd_val);
            continue;
        }
        *cfd = cfd_val;
        pthread_t th;
        if (pthread_create(&th, NULL, client_thread, cfd) != 0) {
            free(cfd);
            close(cfd_val);
            continue;
        }
        pthread_detach(th);
    }

    close(s);
    g_listen_fd = -1;
    return NULL;
}

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
    if (g_listen_fd >= 0) {
        shutdown(g_listen_fd, SHUT_RDWR);
    }
}

int main(void) {
    const char *env_port = getenv("KINECT_PORT");
    if (env_port && *env_port) {
        int p = atoi(env_port);
        if (p > 0 && p < 65536) g_port = p;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    freenect_context *ctx = NULL;
    if (freenect_init(&ctx, NULL) < 0) {
        fprintf(stderr, "[kinect-mjpeg] freenect_init failed\n");
        return 1;
    }
    freenect_set_log_level(ctx, FREENECT_LOG_FATAL);
    freenect_select_subdevices(ctx, (freenect_device_flags)(FREENECT_DEVICE_CAMERA | FREENECT_DEVICE_MOTOR));

    if (freenect_num_devices(ctx) < 1) {
        fprintf(stderr, "[kinect-mjpeg] No Kinect v1 detected on USB\n");
        freenect_shutdown(ctx);
        return 1;
    }
    if (freenect_open_device(ctx, &g_dev, 0) < 0) {
        fprintf(stderr, "[kinect-mjpeg] Failed to open Kinect v1\n");
        freenect_shutdown(ctx);
        return 1;
    }

    freenect_set_led(g_dev, LED_GREEN);
    freenect_set_tilt_degs(g_dev, 0);
    freenect_set_video_callback(g_dev, video_cb);
    freenect_set_depth_callback(g_dev, depth_cb);
    freenect_set_video_mode(g_dev, freenect_find_video_mode(FREENECT_RESOLUTION_MEDIUM, FREENECT_VIDEO_RGB));
    freenect_set_depth_mode(g_dev, freenect_find_depth_mode(FREENECT_RESOLUTION_MEDIUM, FREENECT_DEPTH_MM));

    if (freenect_start_video(g_dev) < 0 || freenect_start_depth(g_dev) < 0) {
        fprintf(stderr, "[kinect-mjpeg] Failed to start video/depth streams\n");
        freenect_close_device(g_dev);
        freenect_shutdown(ctx);
        return 1;
    }

    pthread_t hth;
    pthread_create(&hth, NULL, http_thread, NULL);

    struct timeval tv;
    while (g_running) {
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        if (freenect_process_events_timeout(ctx, &tv) < 0) break;
    }

    if (g_listen_fd >= 0) shutdown(g_listen_fd, SHUT_RDWR);
    pthread_join(hth, NULL);

    freenect_stop_video(g_dev);
    freenect_stop_depth(g_dev);
    freenect_set_led(g_dev, LED_OFF);
    freenect_close_device(g_dev);
    freenect_shutdown(ctx);

    free(g_rgb_jpg);
    free(g_rgb_tmp.buf);
    free(g_depth_jpg);
    free(g_depth_tmp.buf);
    return 0;
}
