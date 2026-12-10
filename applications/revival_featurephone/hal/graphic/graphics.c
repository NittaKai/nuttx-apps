#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <nuttx/video/fb.h>
#include <lvgl/lvgl.h>

static int g_fb_fd = -1;
static uint8_t *g_fbmem;
static struct fb_planeinfo_s g_planeinfo;
static struct fb_videoinfo_s g_videoinfo;

/*
 * /dev/fb0 を開き、実際の画面解像度と1ピクセルあたりの情報を取得する。
 *
 * 取得する情報:
 * - g_videoinfo.xres/yres: 画面の幅・高さ
 * - g_planeinfo.stride: 1行を格納するために必要なバイト数
 * - g_planeinfo.bpp: 1ピクセルのビット数（例: 16, 24, 32）
 * - g_planeinfo.fblen: フレームバッファ全体のバイト数
 */
static int my_display_init(void)
{
    int ret;

    /* Linux/NuttXのフレームバッファデバイスを読み書き可能で開く。
     * ここでは画面解像度を固定値でなく、接続された表示装置から取得する。 */
    g_fb_fd = open("/dev/fb0", O_RDWR);
    if (g_fb_fd < 0)
    {
        fprintf(stderr, "failed to open /dev/fb0: %d\n", errno);
        return -1;
    }

    /* 画面全体の解像度（幅・高さ）を取得する。 */
    ret = ioctl(g_fb_fd, FBIOGET_VIDEOINFO,
                (unsigned long)(uintptr_t)&g_videoinfo);
    if (ret < 0)
    {
        fprintf(stderr, "FBIOGET_VIDEOINFO failed: %d\n", errno);
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }

    memset(&g_planeinfo, 0, sizeof(g_planeinfo));
    /* フレームバッファの行幅や色深度、実メモリアドレスを取得する。 */
    ret = ioctl(g_fb_fd, FBIOGET_PLANEINFO,
                (unsigned long)(uintptr_t)&g_planeinfo);
    if (ret < 0)
    {
        fprintf(stderr, "FBIOGET_PLANEINFO failed: %d\n", errno);
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }

    /* このアプリは16, 24, 32bppに対応する。
     * それ以外の色深度は、無理に表示せずエラーとして処理を止める。 */
    if (g_planeinfo.bpp != 16 && g_planeinfo.bpp != 24 &&
        g_planeinfo.bpp != 32)
    {
        fprintf(stderr, "unsupported framebuffer bpp: %u\n",
                g_planeinfo.bpp);
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }

    /* フレームバッファをアプリのメモリアドレス空間へ対応付けする。
     * mmapに成功すると、配列のようにg_fbmemへ直接書き込める。 */
    g_fbmem = mmap(NULL, g_planeinfo.fblen, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_FILE, g_fb_fd, 0);
    if (g_fbmem == MAP_FAILED)
    {
        /* カーネル空間のアドレスを直接使える構成では、
         * ドライバが返したfbmemを代わりに使用する。 */
        g_fbmem = g_planeinfo.fbmem;
    }

    if (g_fbmem == NULL)
    {
        fprintf(stderr, "failed to map /dev/fb0\n");
        close(g_fb_fd);
        g_fb_fd = -1;
        return -1;
    }

    return 0;
}

/*
 * LVGLが描画した矩形領域を、物理フレームバッファへ書き込む。
 *
 * LVGL側の色形式と表示装置側の色形式が一致しないことがあるため、
 * 必要に応じてXRGB8888やRGB565へ変換する。
 */
static void my_display_update(const lv_area_t *area, uint8_t *px_buf)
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

/* LVGLは内部タイマーの経過時間をミリ秒で要求する。
 * clock_gettimeの値をアプリ起動からではなく、単調な時刻として返す。 */
uint32_t time_define_millis(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (uint32_t)(
        ts.tv_sec * 1000 +
        ts.tv_nsec / 1000000
    );
}

/*
 * LVGLから呼ばれるフラッシュコールバック。
 *
 * 1回の呼び出しで更新されるのは画面全体ではなく、描画した矩形だけ。
 * my_display_updateで矩形を実画面へ転送したあと、
 * lv_display_flush_readyで「この描画バッファはもう使ってよい」とLVGLへ返す。
 */
void my_flush_cb(lv_display_t * disp, const lv_area_t * area, uint8_t * px_buf)
{
    my_display_update(area, px_buf);
    lv_display_flush_ready(disp);
}
