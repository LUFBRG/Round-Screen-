/*
 * Firmware de TESTE de hardware - ESP32-P4-WIFI6-Touch-LCD-3.4C
 *
 * Testa tres coisas e mostra o resultado no ecra:
 *   1. Cartao microSD   (monta, escreve 1 MB, le, compara, mede velocidade)
 *   2. Porta USB-A      (mostra o dispositivo ligado: VID:PID, nome, tipo)
 *   3. Altifalante      (toca dois sinais: grave e agudo)
 *
 * Os textos no ecra nao tem acentos de proposito (a fonte nao os tem).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_chip_info.h"
#include "lvgl.h"
#include "bsp/esp32_p4_wifi6_touch_lcd_xc.h"
#include "esp_codec_dev.h"
#include "sdmmc_cmd.h"
#include "usb/usb_host.h"

static const char *TAG = "hwtest";

/* ------------------------------------------------------------------ */
/* Interface                                                           */
/* ------------------------------------------------------------------ */
enum { ROW_SD = 0, ROW_USB = 1, ROW_SPK = 2, ROW_COUNT = 3 };
enum { CMD_SD = 1, CMD_TONE = 2 };

static lv_obj_t *s_row[ROW_COUNT];
static QueueHandle_t s_cmd_q;

#define COL_OK    0x00D26A
#define COL_FAIL  0xFF5252
#define COL_WAIT  0xFFC107

static void set_row(int idx, int state, const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "[%d] %s", idx, buf);

    uint32_t col = state > 0 ? COL_OK : (state < 0 ? COL_FAIL : COL_WAIT);
    bsp_display_lock(-1);
    lv_label_set_text(s_row[idx], buf);
    lv_obj_set_style_text_color(s_row[idx], lv_color_hex(col), 0);
    bsp_display_unlock();
}

static void btn_cb(lv_event_t *e)
{
    int cmd = (int)(intptr_t)lv_event_get_user_data(e);
    xQueueSend(s_cmd_q, &cmd, 0);
}

static lv_obj_t *make_button(const char *text, int x, int y, int cmd)
{
    lv_obj_t *b = lv_button_create(lv_screen_active());
    lv_obj_set_size(b, 230, 70);
    lv_obj_align(b, LV_ALIGN_CENTER, x, y);
    lv_obj_add_event_cb(b, btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)cmd);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_22, 0);
    lv_obj_center(l);
    return b;
}

static void ui_init(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "TESTE DE HARDWARE");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -300);

    const int ys[ROW_COUNT] = {-170, -30, 110};
    for (int i = 0; i < ROW_COUNT; i++) {
        s_row[i] = lv_label_create(scr);
        lv_obj_set_width(s_row[i], 600);
        lv_label_set_long_mode(s_row[i], LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(s_row[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(s_row[i], &lv_font_montserrat_26, 0);
        lv_obj_set_style_text_color(s_row[i], lv_color_hex(COL_WAIT), 0);
        lv_label_set_text(s_row[i], "...");
        lv_obj_align(s_row[i], LV_ALIGN_CENTER, 0, ys[i]);
    }

    make_button("Testar SD", -135, 255, CMD_SD);
    make_button("Tocar som", 135, 255, CMD_TONE);
}

/* ------------------------------------------------------------------ */
/* Teste do cartao SD                                                  */
/* ------------------------------------------------------------------ */
static bool s_sd_mounted;

static void sd_test(void)
{
    set_row(ROW_SD, 0, "SD: a testar...");

    if (!s_sd_mounted) {
        esp_err_t r = bsp_sdcard_mount();
        if (r != ESP_OK) {
            set_row(ROW_SD, -1,
                    "SD: nao montou (%s). Cartao inserido? Formato FAT32?",
                    esp_err_to_name(r));
            return;
        }
        s_sd_mounted = true;
    }

    uint64_t mb = 0;
    char name[16] = "?";
    if (bsp_sdcard) {
        mb = ((uint64_t)bsp_sdcard->csd.capacity * bsp_sdcard->csd.sector_size) / (1024 * 1024);
        strncpy(name, bsp_sdcard->cid.name, sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
    }

    const size_t CHUNK = 32 * 1024;
    const int CHUNKS = 32; /* 1 MB */
    uint8_t *buf = malloc(CHUNK);
    if (!buf) {
        set_row(ROW_SD, -1, "SD: sem memoria para o teste");
        return;
    }
    for (size_t i = 0; i < CHUNK; i++) {
        buf[i] = (uint8_t)(i * 7 + 13);
    }

    const char *path = BSP_SD_MOUNT_POINT "/teste.bin";
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(buf);
        set_row(ROW_SD, -1, "SD: montou (%llu MB) mas nao deixa escrever", (unsigned long long)mb);
        return;
    }
    int64_t t0 = esp_timer_get_time();
    bool ok = true;
    for (int i = 0; i < CHUNKS && ok; i++) {
        ok = (fwrite(buf, 1, CHUNK, f) == CHUNK);
    }
    fclose(f);
    int64_t t1 = esp_timer_get_time();

    long wr_kbs = ok ? (long)((CHUNK * CHUNKS / 1024.0) / ((t1 - t0) / 1e6)) : 0;

    long rd_kbs = 0;
    bool same = false;
    if (ok) {
        f = fopen(path, "rb");
        if (f) {
            uint8_t *rb = malloc(CHUNK);
            if (rb) {
                same = true;
                int64_t t2 = esp_timer_get_time();
                for (int i = 0; i < CHUNKS && same; i++) {
                    same = (fread(rb, 1, CHUNK, f) == CHUNK) && (memcmp(rb, buf, CHUNK) == 0);
                }
                int64_t t3 = esp_timer_get_time();
                rd_kbs = (long)((CHUNK * CHUNKS / 1024.0) / ((t3 - t2) / 1e6));
                free(rb);
            }
            fclose(f);
        }
    }
    remove(path);
    free(buf);

    if (ok && same) {
        set_row(ROW_SD, 1, "SD OK: %s, %llu MB\nescrita %ld kB/s, leitura %ld kB/s",
                name, (unsigned long long)mb, wr_kbs, rd_kbs);
    } else {
        set_row(ROW_SD, -1, "SD: montou (%llu MB) mas a escrita/leitura falhou",
                (unsigned long long)mb);
    }
}

/* ------------------------------------------------------------------ */
/* Teste do altifalante                                                */
/* ------------------------------------------------------------------ */
static esp_codec_dev_handle_t s_spk;

#define TONE_RATE 22050

static void fill_tone(int16_t *out, int n, float freq, float amp)
{
    for (int i = 0; i < n; i++) {
        float env = 1.0f;
        int edge = TONE_RATE / 50; /* 20 ms de rampa para nao estalar */
        if (i < edge) env = (float)i / edge;
        if (i > n - edge) env = (float)(n - i) / edge;
        out[i] = (int16_t)(amp * env * sinf(2.0f * (float)M_PI * freq * i / TONE_RATE));
    }
}

static void tone_test(void)
{
    set_row(ROW_SPK, 0, "Altifalante: a tocar...");

    if (!s_spk) {
        s_spk = bsp_audio_codec_speaker_init();
        if (!s_spk) {
            set_row(ROW_SPK, -1, "Altifalante: o codec nao iniciou");
            return;
        }
    }

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = TONE_RATE,
        .channel = 1,
        .bits_per_sample = 16,
    };
    esp_codec_dev_set_out_vol(s_spk, 55);
    int r = esp_codec_dev_open(s_spk, &fs);
    if (r != ESP_CODEC_DEV_OK) {
        set_row(ROW_SPK, -1, "Altifalante: nao abriu (erro %d)", r);
        return;
    }

    const int N = TONE_RATE / 2; /* 0,5 s por sinal */
    int16_t *pcm = malloc(N * sizeof(int16_t));
    if (!pcm) {
        esp_codec_dev_close(s_spk);
        set_row(ROW_SPK, -1, "Altifalante: sem memoria");
        return;
    }
    int werr = ESP_CODEC_DEV_OK;
    fill_tone(pcm, N, 440.0f, 9000.0f);
    werr |= esp_codec_dev_write(s_spk, pcm, N * sizeof(int16_t));
    fill_tone(pcm, N, 880.0f, 9000.0f);
    werr |= esp_codec_dev_write(s_spk, pcm, N * sizeof(int16_t));
    free(pcm);
    vTaskDelay(pdMS_TO_TICKS(150));
    esp_codec_dev_close(s_spk);

    if (werr == ESP_CODEC_DEV_OK) {
        set_row(ROW_SPK, 1, "Altifalante: enviado (ouviu 2 sinais?)");
    } else {
        set_row(ROW_SPK, -1, "Altifalante: erro ao escrever audio");
    }
}

/* ------------------------------------------------------------------ */
/* Teste USB (host)                                                    */
/* ------------------------------------------------------------------ */
static usb_host_client_handle_t s_usb_client;
static volatile int s_usb_new_addr = -1;
static volatile bool s_usb_gone;

static const char *class_name(uint8_t c)
{
    switch (c) {
    case 0x01: return "audio";
    case 0x02: return "CDC";
    case 0x03: return "HID";
    case 0x08: return "armazenamento";
    case 0x0A: return "CDC-dados";
    case 0x0E: return "VIDEO (UVC)";
    case 0xFF: return "especifico do fabricante";
    default:   return "outro";
    }
}

static void str_desc_to_ascii(const usb_str_desc_t *d, char *out, size_t out_sz)
{
    out[0] = 0;
    if (!d || d->bLength < 4) return;
    size_t n = (d->bLength - 2) / 2;
    if (n >= out_sz) n = out_sz - 1;
    for (size_t i = 0; i < n; i++) {
        uint16_t c = d->wData[i];
        out[i] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    out[n] = 0;
}

static void usb_describe(uint8_t addr)
{
    usb_device_handle_t dev;
    if (usb_host_device_open(s_usb_client, addr, &dev) != ESP_OK) {
        set_row(ROW_USB, -1, "USB: dispositivo detetado mas nao abriu");
        return;
    }
    const usb_device_desc_t *dd = NULL;
    const usb_config_desc_t *cd = NULL;
    usb_device_info_t info;
    char prod[48] = "";
    char classes[96] = "";

    usb_host_get_device_descriptor(dev, &dd);
    if (usb_host_device_info(dev, &info) == ESP_OK) {
        str_desc_to_ascii(info.str_desc_product, prod, sizeof(prod));
    }
    if (usb_host_get_active_config_descriptor(dev, &cd) == ESP_OK && cd) {
        const usb_standard_desc_t *cur = (const usb_standard_desc_t *)cd;
        int off = 0;
        uint8_t seen[8];
        int nseen = 0;
        while ((cur = usb_parse_next_descriptor_of_type(cur, cd->wTotalLength,
                                                        USB_B_DESCRIPTOR_TYPE_INTERFACE, &off)) != NULL) {
            const usb_intf_desc_t *itf = (const usb_intf_desc_t *)cur;
            bool dup = false;
            for (int i = 0; i < nseen; i++) {
                if (seen[i] == itf->bInterfaceClass) dup = true;
            }
            if (!dup && nseen < 8) {
                seen[nseen++] = itf->bInterfaceClass;
                size_t l = strlen(classes);
                snprintf(classes + l, sizeof(classes) - l, "%s%s", l ? ", " : "",
                         class_name(itf->bInterfaceClass));
            }
        }
    }
    int uvc = strstr(classes, "UVC") != NULL;
    set_row(ROW_USB, 1, "USB: %04x:%04x %s\n%s%s",
            dd ? dd->idVendor : 0, dd ? dd->idProduct : 0, prod,
            classes[0] ? classes : "sem interfaces",
            uvc ? "  <- serve para camara" : "");
    usb_host_device_close(s_usb_client, dev);
}

static void usb_client_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        s_usb_new_addr = msg->new_dev.address;
    } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        s_usb_gone = true;
    }
}

static void usb_client_task(void *arg)
{
    const usb_host_client_config_t cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 5,
        .async = {.client_event_callback = usb_client_cb, .callback_arg = NULL},
    };
    if (usb_host_client_register(&cfg, &s_usb_client) != ESP_OK) {
        set_row(ROW_USB, -1, "USB: falhou o registo do cliente");
        vTaskDelete(NULL);
    }

    /* Dispositivos que ja estivessem ligados antes do registo */
    uint8_t list[4];
    int num = 0;
    if (usb_host_device_addr_list_fill(sizeof(list), list, &num) == ESP_OK && num > 0) {
        usb_describe(list[0]);
    }

    while (1) {
        usb_host_client_handle_events(s_usb_client, pdMS_TO_TICKS(500));
        if (s_usb_new_addr >= 0) {
            int a = s_usb_new_addr;
            s_usb_new_addr = -1;
            usb_describe((uint8_t)a);
        }
        if (s_usb_gone) {
            s_usb_gone = false;
            set_row(ROW_USB, 0, "USB: dispositivo removido.\nLiga outro.");
        }
    }
}

static void usb_start(void)
{
    set_row(ROW_USB, 0, "USB: a iniciar...");
    esp_err_t r = bsp_usb_host_start(BSP_USB_HOST_POWER_MODE_USB_DEV, false);
    if (r != ESP_OK) {
        set_row(ROW_USB, -1, "USB: nao iniciou (%s)", esp_err_to_name(r));
        return;
    }
    set_row(ROW_USB, 0, "USB: liga um dispositivo na porta USB-A");
    xTaskCreate(usb_client_task, "usb_client", 6144, NULL, 5, NULL);
}

/* ------------------------------------------------------------------ */
/* Tarefa de trabalho + app_main                                       */
/* ------------------------------------------------------------------ */
static void worker_task(void *arg)
{
    /* Arranque automatico: SD, USB e som */
    sd_test();
    usb_start();
    tone_test();

    int cmd;
    while (1) {
        if (xQueueReceive(s_cmd_q, &cmd, portMAX_DELAY) == pdTRUE) {
            if (cmd == CMD_SD) sd_test();
            if (cmd == CMD_TONE) tone_test();
        }
    }
}

void app_main(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    ESP_LOGI(TAG, "ESP32-P4 revisao %d.%d", ci.revision / 100, ci.revision % 100);

    bsp_display_cfg_t cfg = {
        .lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation = ESP_LV_ADAPTER_ROTATE_0,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL,
        .touch_flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    bsp_display_start_with_config(&cfg);
    bsp_display_backlight_on();

    s_cmd_q = xQueueCreate(4, sizeof(int));

    bsp_display_lock(-1);
    ui_init();
    bsp_display_unlock();

    xTaskCreate(worker_task, "worker", 8192, NULL, 4, NULL);
}
