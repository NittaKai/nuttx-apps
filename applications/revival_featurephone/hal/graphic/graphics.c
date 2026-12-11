#include "graphics.h"
#include "fcntl.h"
#include <lvgl/lvgl.h>
#include "nuttx/video/fb.h"
#include "sys/ioctl.h"
#include "sys/mman.h"
#include "unistd.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
static uint8_t *g_fbmem;
static int g_fbd = -1;
static struct fb_videoinfo_s g_videoinfo;
static struct fb_planeinfo_s g_planeinfo;

static void display_update(const lv_area_t *area, uint8_t *px_buf)
{
    int32_t x;
    int32_t y;
    int32_t x1;
    int32_t y1;
    int32_t x2;
    int32_t y2;
    int32_t width;
    int32_t height;
    uint32_t fb_bytes_per_pixel = g_planeinfo.bpp / 8;
    uint32_t lv_bytes_per_pixel = LV_COLOR_DEPTH / 8;
    uint8_t *dst_row;

    /* 描画領域が画面外にはみ出している場合がある。
     * 画面内で交差する部分だけを更新し、画面外へのメモリ書き込みを防ぐ。 */
    if (g_fbmem == NULL)
    {
        return;
    }

    /* x1/y1は更新矩形の左上、x2/y2は右下。画面より小さい側へ丸め込む。 */
    x1 = area->x1 > 0 ? area->x1 : 0;
    y1 = area->y1 > 0 ? area->y1 : 0;
    x2 = area->x2 < (int32_t)g_videoinfo.xres - 1 ?
         area->x2 : (int32_t)g_videoinfo.xres - 1;
    y2 = area->y2 < (int32_t)g_videoinfo.yres - 1 ?
         area->y2 : (int32_t)g_videoinfo.yres - 1;

    /* 交差部分が存在しなければ、何もせず処理を終了する。 */
    if (x1 > x2 || y1 > y2)
    {
        return;
    }

    width = x2 - x1 + 1;
    height = y2 - y1 + 1;

    for (y = 0; y < height; y++)
    {
        /* フレームバッファでは「y * 1行のバイト数 + x * 1ピクセルのバイト数」
         * で指定した座標のメモリアドレスを計算する。 */
        dst_row = g_fbmem +
                  ((y1 + y) * g_planeinfo.stride) +
                  (x1 * fb_bytes_per_pixel);

        /* px_bufはLVGLが描画した矩形全体のピクセル配列。
         * 画面外を切り落としている場合でも、元のLVGL領域から
         * 正しいピクセルを参照するように座標を計算する。 */
        for (x = 0; x < width; x++)
        {
            uint8_t *src =
                px_buf +
                (((y1 + y - area->y1) * (area->x2 - area->x1 + 1)) +
                 (x1 + x - area->x1)) * lv_bytes_per_pixel;

            if (LV_COLOR_DEPTH == g_planeinfo.bpp)
            {
                /* LVGLとフレームバッファの色深度が同じなら、
                 * ピクセルを1個分そのままコピーする。 */
                memcpy(dst_row + x * fb_bytes_per_pixel, src,
                       lv_bytes_per_pixel);
            }
            else if (LV_COLOR_DEPTH == 32 && g_planeinfo.bpp == 16)
            {
                /* LVGLの32bppを表示装置のRGB565へ変換する。
                 * 赤と青は上位5ビット、緑は上位6ビットを使用する。 */
                lv_color32_t c = *((lv_color32_t *)src);
                uint16_t c565 =
                    ((uint16_t)(c.red >> 3) << 11) |
                    ((uint16_t)(c.green >> 2) << 5) |
                    (uint16_t)(c.blue >> 3);
                *((uint16_t *)(dst_row + x * 2)) = c565;
            }
            else if (LV_COLOR_DEPTH == 32 && g_planeinfo.bpp == 24)
            {
                /* 32bppのRGB/XRGBを、フレームバッファのBGR888へ変換する。
                 * 一般的なメモリ配置では、青→緑→赤の順に格納する。 */
                lv_color32_t c = *((lv_color32_t *)src);
                dst_row[x * 3] = c.blue;
                dst_row[x * 3 + 1] = c.green;
                dst_row[x * 3 + 2] = c.red;
            }
            else if (LV_COLOR_DEPTH == 16 && g_planeinfo.bpp == 32)
            {
                /* LVGLのRGB565を32bppのXRGB8888へ変換する。
                 * 5ビット/6ビットの値を、各色の8ビット値へ戻す。 */
                uint16_t c565 = *((uint16_t *)src);
                uint32_t r = (c565 >> 11) & 0x1f;
                uint32_t g = (c565 >> 5) & 0x3f;
                uint32_t b = c565 & 0x1f;

                r = (r * 255 + 15) / 31;
                g = (g * 255 + 31) / 63;
                b = (b * 255 + 15) / 31;

                *((uint32_t *)(dst_row + x * 4)) =
                    0xff000000 | (r << 16) | (g << 8) | b;
            }
            else if (LV_COLOR_DEPTH == 16 && g_planeinfo.bpp == 24)
            {
                /* LVGLのRGB565を、フレームバッファのRGB888へ変換する。
                 * 最上位の赤を右シフトして元の色値へ戻してから格納する。 */
                uint16_t c565 = *((uint16_t *)src);
                uint32_t r = (c565 >> 11) & 0x1f;
                uint32_t g = (c565 >> 5) & 0x3f;
                uint32_t b = c565 & 0x1f;

                r = (r * 255 + 15) / 31;
                g = (g * 255 + 31) / 63;
                b = (b * 255 + 15) / 31;

                dst_row[x * 3] = (uint8_t)b;
                dst_row[x * 3 + 1] = (uint8_t)g;
                dst_row[x * 3 + 2] = (uint8_t)r;
            }
        }
    }

#ifdef CONFIG_FB_UPDATE
    {
        struct fb_area_s fb_area;

        /* CONFIG_FB_UPDATEが有効な表示装置では、この領域が更新されたことを
         * LCDコントローラへ通知する。更新領域通知が不要な装置では無視される。
         */
        fb_area.x = x1;
        fb_area.y = y1;
        fb_area.w = width;
        fb_area.h = height;
        ioctl(g_fb_fd, FBIO_UPDATE,
              (unsigned long)(uintptr_t)&fb_area);
    }
#endif
}

void flush_cb(lv_display_t * disp, const lv_area_t * area, uint8_t * px_buf)
{
    /* LVGLが描画したピクセルを実フレームバッファへコピーする。 */
    display_update(area, px_buf);

    /* DMAを使わず同期転送なので、ここでバッファ再利用可能を通知する。
     * DMA転送を使う場合は、転送完了割込みの中でこの関数を呼ぶ。 */
    lv_display_flush_ready(disp);
}

int graphics_init(void) {
    int ret;
    g_fbd = open("dev/fb0", O_RDWR);
    if (g_fbd < 0) {
        printf(":SORRY!:\n  FB open failed!: %d\n", errno);
        return -1;
    }
    printf("==CONFIG==\n");
    printf("fb_videoinfo: %p\n", (void *)&g_videoinfo);
    printf("fb_planeinfo: %p\n", (void *)&g_planeinfo);
    ret = ioctl(g_fbd, FBIOGET_VIDEOINFO, (uintptr_t)&g_videoinfo);
    printf("ret: %d\n", ret);
    if (ret < 0) {
        printf(":SORRY!:\n  FBIOGET_VIDEOINFO failed!: %d\n", errno);
        close(g_fbd);
        g_fbd = -1;
        return -1;
    }
    memset(&g_planeinfo, 0, sizeof(g_planeinfo));
    ret = ioctl(g_fbd, FBIOGET_PLANEINFO, (uintptr_t)&g_planeinfo);
    if (ret < 0) {
        printf(":SORRY!:\n  FBIOGET_PLANEINFO failed!: %d\n", errno);
        close(g_fbd);
        g_fbd = -1;
        return -1;
    }
    g_fbmem = mmap(NULL, g_planeinfo.fblen, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FILE, g_fbd, 0);
    if (g_fbmem == MAP_FAILED) {
        g_fbmem = g_planeinfo.fbmem;
    }
    if (g_fbmem == NULL) {
        printf(":SORRY!:\n  fbmem failed!: %d\n", errno);
        close(g_fbd);
        g_fbd = -1;
        return -1;
    }
    printf("graphic initialize success\n");
    return 0;
}
int graphics_set(void) {
    lv_display_t * display =
        lv_display_create(g_videoinfo.xres, g_videoinfo.yres);

    /* 部分描画用バッファを作る。
     * 全画面分のメモリを確保せず、画面の約10分の1ずつLVGLへ描画させる。
     * バッファの大きさは実画面の解像度とLVGLの色深度から計算する。 */
    uint32_t lv_bytes_per_pixel = LV_COLOR_DEPTH / 8;
    uint32_t buffer_pixels =
        g_videoinfo.xres * g_videoinfo.yres / 10;
    if (buffer_pixels < g_videoinfo.xres)
    {
        buffer_pixels = g_videoinfo.xres;
    }

    /* 1ピクセルのバイト数と描画ピクセル数から、
     * LVGLへ渡すバッファの総バイト数を求める。 */
    uint32_t buffer_size = buffer_pixels * lv_bytes_per_pixel;
    uint8_t * render_buf = lv_malloc(buffer_size);
    if (render_buf == NULL)
    {
        fprintf(stderr,
                "could not allocate LVGL render buffer (%" PRIu32 " bytes)\n",
                buffer_size);
        lv_display_delete(display);
        close(g_fbd);
        g_fbd = -1;
        return -1;
    }
    lv_display_set_buffers(display, render_buf, NULL, buffer_size,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush_cb);
    return 0;
}