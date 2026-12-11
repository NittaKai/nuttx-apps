#include <stdio.h>
#include <lvgl/lvgl.h>
#include "./hal/graphic/graphics.h"
#include "unistd.h"

static uint8_t *g_fbmem;
static int g_fbd = -1;

uint32_t time_define_millis(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(
        ts.tv_sec * 1000 +
        ts.tv_nsec / 1000000
    );
}

static int initialize_proc(void)
{
    printf("initialize...\n");
    lv_init();
    lv_tick_set_cb(time_define_millis);
    if (graphics_init()<0) {
        printf("system failed!\n");
        return -1;
    }
    if (graphics_set()<0) {
        printf("system failed!\n");
    }
    return 0;
}

int revival_featurephone_main(int argc, char **argv)
{
    printf("System started...\n");
    initialize_proc();
    lv_obj_t * label = lv_label_create(lv_screen_active());
    lv_label_set_text(label, "Hello.somebody");
    while(1) {
        /* 更新対象のウィジェットや状態はlv_timer_handlerの呼び出しで処理される。 */
        lv_timer_handler();
        usleep(5000);  /* 次の処理まで5ミリ秒待って、CPU負荷を抑える。 */
    }
    printf("System stop...\n");
    return 0;
}