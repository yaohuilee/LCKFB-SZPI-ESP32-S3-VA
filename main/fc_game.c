#include "fc_game.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "nes.h"
#include "nes_pal.h"
#include "nesinput.h"
#include "osd.h"
#include "physical_keyboard.h"
#include "ui_layout.h"
#include "vid_drv.h"

LV_FONT_DECLARE(wifi_name_font);

enum {
    GAME_WIDTH = NES_SCREEN_WIDTH, GAME_HEIGHT = NES_VISIBLE_HEIGHT,
    GAME_BYTES = GAME_WIDTH * GAME_HEIGHT * sizeof(uint16_t),
    GAME_RATE = BOARD_AUDIO_VOICE_HZ, FRAME_SAMPLES = GAME_RATE / NES_REFRESH_RATE,
    FRAME_SLOTS = 3, ALL_SLOTS = (1U << FRAME_SLOTS) - 1,
    POOL_BYTES = 512 * 1024, REPORT_US = 2000000, SESSION_GAME_MASK = 1,
};
_Static_assert(GAME_RATE % NES_REFRESH_RATE == 0, "Audio frames must have a whole number of samples");
_Static_assert((int)PAD_JUMP == INP_PAD_A && (int)PAD_FIRE == INP_PAD_B &&
    (int)PAD_START == INP_PAD_START && (int)PAD_SELECT == INP_PAD_SELECT &&
    (int)PAD_UP == INP_PAD_UP && (int)PAD_DOWN == INP_PAD_DOWN &&
    (int)PAD_LEFT == INP_PAD_LEFT && (int)PAD_RIGHT == INP_PAD_RIGHT, "NES controller bit mapping mismatch");

extern const uint8_t contra_start[] asm("_binary_contra_mapper4_nes_start");
extern const uint8_t contra_end[] asm("_binary_contra_mapper4_nes_end");
extern const uint8_t mario_start[] asm("_binary_super_mario_bros_zh_tw_mapper3_nes_start");
extern const uint8_t mario_end[] asm("_binary_super_mario_bros_zh_tw_mapper3_nes_end");
extern void nes6502_release_memory(void);
extern void ppu_release_memory(void);
void fc_core_step(bool draw);
void fc_core_begin(void);
extern int32 *decay_lut;
extern int *vbl_lut, *trilength_lut;
extern mapintf_t map3_intf, map4_intf;
const mapintf_t *mappers[] = {&map3_intf, &map4_intf, NULL};
nes_t *nes_context;
bool forceConsoleReset;

typedef struct {
    const char *name;
    const uint8_t *start, *end;
    unsigned mapper, prg_banks, chr_banks;
} cartridge_t;

static const cartridge_t cartridges[] = {
    [FC_GAME_CONTRA] = {.name = "contra", .start = contra_start, .end = contra_end,
        .mapper = 4, .prg_banks = 8, .chr_banks = 32},
    [FC_GAME_MARIO] = {.name = "mario", .start = mario_start, .end = mario_end,
        .mapper = 3, .prg_banks = 2, .chr_banks = 4},
};
_Static_assert(FC_GAME_CONTRA == 0 && (int)FC_GAME_MARIO == SESSION_GAME_MASK, "Session game bit mismatch");

static const char *const TAG = "FC_GAME";
static TaskHandle_t worker, display_worker;
static atomic_uint request, volume_setting, lcd_count, lcd_us, lcd_errors, ready_slot, free_slots;
static unsigned generation;
static lv_obj_t *status;
static nes6502_context cpu_work;
static struct {
    uint8_t *pool, *rom;
    uint16_t *frames[FRAME_SLOTS];
    int writing_slot;
    size_t used;
    void (*apu)(void *, int);
    nesinput_t pad;
    uint16_t palette[256];
    int16_t pcm[FRAME_SAMPLES];
    unsigned session, rendered, queued, emulated, samples, nonzero, peak, errors, missed, chord;
    unsigned previous_pad, hit_mask, released;
    unsigned conversion_us, core_us, apu_us, audio_write_us;
    bool audio_open;
} game;

void *_my_malloc(int size)
{
    const size_t aligned = ((size_t)size + 15) & ~(size_t)15;
    if (size <= 0 || aligned > POOL_BYTES - game.used) return NULL;
    void *result = game.pool + game.used;
    game.used += aligned;
    return result;
}

uint8_t *osd_render_buffer(size_t size)
{
    return size <= INT_MAX ? _my_malloc((int)size) : NULL;
}

char *osd_getromdata(void)
{
    return (char *)game.rom;
}

void osd_getsoundinfo(sndinfo_t *info)
{
    info->sample_rate = GAME_RATE;
    info->bps = 16;
}

void osd_setsound(void (*process)(void *, int))
{
    game.apu = process;
}

void load_sram(char *filename, nes_t *machine)
{
    (void)filename;
    (void)machine;
}

void osd_getinput(void)
{
    // The worker snapshots held keys once for every emulated frame.
}

void vid_setpalette(rgb_t *colors)
{
    for (unsigned i = 0; i < 256; ++i) {
        game.palette[i] = lv_color_make(colors[i].r, colors[i].g, colors[i].b).full;
    }
}

void vid_blit(bitmap_t *bitmap, int x, int y, int dest_x, int dest_y, int width, int height)
{
    (void)dest_x;
    (void)dest_y;
    if (width != GAME_WIDTH || height != GAME_HEIGHT) return;
    ++game.rendered;
    unsigned available = atomic_load(&free_slots);
    unsigned bit;
    do {
        if (!available) return;
        bit = available & (0U - available);
    } while (!atomic_compare_exchange_weak(&free_slots, &available, available & ~bit));
    game.writing_slot = __builtin_ctz(bit);
    const int64_t start = esp_timer_get_time();
    uint16_t *frame = game.frames[game.writing_slot];
    for (int row = 0; row < height; ++row) {
        const uint8_t *source = bitmap->line[y + row] + x;
        uint16_t *target = frame + row * width;
        for (int col = 0; col < width; ++col) target[col] = game.palette[source[col]];
    }
    game.conversion_us += (unsigned)(esp_timer_get_time() - start);
}

void vid_flush(void)
{
    if (game.writing_slot < 0) return;
    const unsigned published = (unsigned)game.writing_slot;
    game.writing_slot = -1;
    const unsigned replaced = atomic_exchange(&ready_slot, published + 1);
    if (replaced) atomic_fetch_or(&free_slots, 1U << (replaced - 1));
    ++game.queued;
    xTaskNotifyGive(display_worker);
}

static void render_worker(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        unsigned pending;
        while ((pending = atomic_exchange(&ready_slot, 0))) {
            const unsigned slot = pending - 1;
            const unsigned session = game.session;
            if (atomic_load(&request) == session && lvgl_port_lock(20)) {
                if (atomic_load(&request) == session) {
                    if (status && !lv_obj_has_flag(status, LV_OBJ_FLAG_HIDDEN)) {
                        lv_obj_add_flag(status, LV_OBJ_FLAG_HIDDEN);
                        lv_refr_now(NULL);
                    }
                    const int64_t start = esp_timer_get_time();
                    const esp_err_t result = board_game_draw(game.frames[slot],
                        (BOARD_WIDTH - GAME_WIDTH) / 2, (BOARD_HEIGHT - GAME_HEIGHT) / 2, GAME_WIDTH, GAME_HEIGHT);
                    atomic_fetch_add(&lcd_us, (unsigned)(esp_timer_get_time() - start));
                    if (result == ESP_OK) atomic_fetch_add(&lcd_count, 1);
                    else if (atomic_fetch_add(&lcd_errors, 1) == 0) {
                        ESP_LOGW(TAG, "LCD frame failed: %s", esp_err_to_name(result));
                    }
                }
                lvgl_port_unlock();
            }
            atomic_fetch_or(&free_slots, 1U << slot);
        }
    }
}

void do_audio_frame(void)
{
    if (!game.apu) return;
    const int64_t synth = esp_timer_get_time();
    game.apu(game.pcm, FRAME_SAMPLES);
    game.apu_us += (unsigned)(esp_timer_get_time() - synth);
    unsigned peak = 0, nonzero = 0;
    for (unsigned i = 0; i < FRAME_SAMPLES; ++i) {
        const unsigned level = abs(game.pcm[i]);
        if (level > peak) peak = level;
        nonzero += level != 0;
    }
    if (game.audio_open && atomic_load(&request) == game.session) {
        const int64_t write = esp_timer_get_time();
        const esp_err_t result = audio_output_write_mono(game.pcm, FRAME_SAMPLES);
        game.audio_write_us += (unsigned)(esp_timer_get_time() - write);
        if (result != ESP_OK) {
            if (++game.errors == 1) ESP_LOGW(TAG, "PCM write failed: %s", esp_err_to_name(result));
            return;
        }
        game.samples += FRAME_SAMPLES;
        game.nonzero += nonzero;
        if (peak > game.peak) game.peak = peak;
    }
}

static void sample_input(void)
{
    const unsigned held = physical_keyboard_pad_state();
    game.pad.data = held;
    game.hit_mask |= held;
    game.released |= game.previous_pad & ~held;
    const unsigned directions = PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT;
    const unsigned actions = PAD_JUMP | PAD_FIRE;
    if ((held & directions) && (held & actions)) game.chord |= held;
    game.previous_pad = held;
}

static void tick(void *task)
{
    xTaskNotifyGive(task);
}

static bool prepare(unsigned session, const cartridge_t *cartridge)
{
    const uint8_t *header = cartridge->start;
    const size_t bytes = (uintptr_t)cartridge->end - (uintptr_t)header;
    const size_t expected = 16 + 16384U * cartridge->prg_banks + 8192U * cartridge->chr_banks;
    if (bytes != expected || memcmp(header, "NES\x1a", 4) != 0 ||
            header[4] != cartridge->prg_banks || header[5] != cartridge->chr_banks ||
            (header[6] >> 4) != cartridge->mapper || (header[6] & 0x0e) || (header[7] & 0xfc)) {
        ESP_LOGE(TAG, "ROM header rejected game=%s expected_mapper=%u size=%u",
            cartridge->name, cartridge->mapper, (unsigned)bytes);
        return false;
    }
    game.pool = heap_caps_calloc(1, POOL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    game.rom = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!game.pool || !game.rom) return false;
    memcpy(game.rom, header, bytes);
    for (unsigned i = 0; i < FRAME_SLOTS; ++i) {
        game.frames[i] = _my_malloc(GAME_BYTES);
        if (!game.frames[i]) return false;
    }
    nes_palette = _my_malloc(256 * sizeof(*nes_palette));
    decay_lut = _my_malloc(16 * sizeof(*decay_lut));
    vbl_lut = _my_malloc(32 * sizeof(*vbl_lut));
    trilength_lut = _my_malloc(128 * sizeof(*trilength_lut));
    memset(&cpu_work, 0, sizeof(cpu_work));
    nes_cpu = &cpu_work;
    if (!nes_palette || !decay_lut || !vbl_lut || !trilength_lut) return false;
    game.pad = (nesinput_t){.type = INP_JOYPAD0};
    input_register(&game.pad);
    nes_context = nes_create();
    // The upstream loader copies a full PATH_MAX-sized slot from the caller.
    static const char title[PATH_MAX + 1] = "game.nes";
    if (!nes_context || nes_insertcart(title, nes_context) != 0) return false;

    esp_err_t audio = ESP_ERR_TIMEOUT;
    for (unsigned attempt = 0; attempt < 8 && atomic_load(&request) == session; ++attempt) {
        audio = audio_game_begin(atomic_load(&volume_setting));
        if (audio != ESP_ERR_TIMEOUT) break;
    }
    game.audio_open = audio == ESP_OK;
    ESP_LOGI(TAG, "start game=%s mapper=%u rom=%u viewport=%ux%u sample_hz=%u volume=%u audio=%s pool=%u",
        cartridge->name, cartridge->mapper, (unsigned)bytes, GAME_WIDTH, GAME_HEIGHT, GAME_RATE, atomic_load(&volume_setting),
        esp_err_to_name(audio), (unsigned)game.used);
    fc_core_begin();
    return true;
}

static void release_game(void)
{
    const unsigned waiting = atomic_exchange(&ready_slot, 0);
    if (waiting) atomic_fetch_or(&free_slots, 1U << (waiting - 1));
    while (atomic_load(&free_slots) != ALL_SLOTS) vTaskDelay(1);
    if (game.audio_open) audio_output_end();
    nes6502_release_memory();
    ppu_release_memory();
    nes_context = NULL;
    nes_cpu = NULL;
    heap_caps_free(game.rom);
    heap_caps_free(game.pool);
}

static void status_error(unsigned session)
{
    ESP_LOGE(TAG, "could not initialize local emulator");
    if (!lvgl_port_lock(100)) return;
    if (atomic_load(&request) == session && status) lv_label_set_text(status, "游戏启动失败");
    lvgl_port_unlock();
}

static void log_session_memory(const cartridge_t *cartridge, const char *stage)
{
    multi_heap_info_t dma;
    heap_caps_get_info(&dma, MALLOC_CAP_DMA);
    ESP_LOGI(TAG, "memory game=%s stage=%s dma_free=%u dma_largest=%u psram_free=%u",
        cartridge->name, stage, (unsigned)dma.total_free_bytes, (unsigned)dma.largest_free_block,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void run_game(unsigned session)
{
    const cartridge_t *cartridge = &cartridges[session & SESSION_GAME_MASK];
    game = (__typeof__(game)){.session = session, .writing_slot = -1};
    atomic_store(&ready_slot, 0);
    atomic_store(&free_slots, ALL_SLOTS);
    atomic_store(&lcd_count, 0);
    atomic_store(&lcd_us, 0);
    atomic_store(&lcd_errors, 0);
    log_session_memory(cartridge, "before");
    esp_timer_handle_t clock = NULL;
    const esp_timer_create_args_t config = {
        .callback = tick, .arg = xTaskGetCurrentTaskHandle(), .name = "fc_frame", .skip_unhandled_events = true,
    };
    if (atomic_load(&request) != session || !prepare(session, cartridge) ||
            esp_timer_create(&config, &clock) != ESP_OK ||
            esp_timer_start_periodic(clock, (1000000 + NES_REFRESH_RATE / 2) / NES_REFRESH_RATE) != ESP_OK) {
        if (atomic_load(&request) == session) status_error(session);
        if (clock) esp_timer_delete(clock);
        release_game();
        log_session_memory(cartridge, "after");
        return;
    }
    int64_t last = esp_timer_get_time();
    unsigned last_rendered = game.rendered, last_queued = game.queued;
    unsigned last_lcd = atomic_load(&lcd_count), last_emulated = 0, last_samples = game.samples, last_nonzero = game.nonzero;
    unsigned last_lcd_us = 0, last_core = 0, last_conversion = 0, last_apu = 0, last_audio_write = 0;
    while (atomic_load(&request) == session) {
        const unsigned periods = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        if (atomic_load(&request) != session) break;
        if (!periods) continue;
        const unsigned due = periods > 3 ? 3 : periods;
        game.missed += periods - due;
        for (unsigned i = 0; i < due && atomic_load(&request) == session; ++i) {
            sample_input();
            const bool draw = i + 1 == due && ((game.emulated & 1U) == 0 || periods > 1);
            const int64_t start = esp_timer_get_time();
            const unsigned conversion_before = game.conversion_us;
            fc_core_step(draw);
            game.core_us += (unsigned)(esp_timer_get_time() - start) - (game.conversion_us - conversion_before);
            do_audio_frame();
            ++game.emulated;
        }
        const int64_t now = esp_timer_get_time();
        const int64_t interval = now - last;
        if (interval < REPORT_US) continue;
        const unsigned lcd = atomic_load(&lcd_count);
        const unsigned lcd_time = atomic_load(&lcd_us);
        const unsigned frames = game.emulated - last_emulated;
        const unsigned rendered = game.rendered - last_rendered;
        const unsigned shown = lcd - last_lcd;
        ESP_LOGI(TAG, "health game=%s emu_fps=%.1f render_fps=%.1f lcd_fps=%.1f queued=%u pcm=%u nonzero=%u peak=%u "
            "write_errors=%u missed=%u held=0x%02x seen=0x%02x released=0x%02x chord=0x%02x",
            cartridge->name, frames * 1000000.0 / interval, rendered * 1000000.0 / interval,
            shown * 1000000.0 / interval, game.queued - last_queued,
            game.samples - last_samples, game.nonzero - last_nonzero, game.peak,
            game.errors, game.missed, game.previous_pad, game.hit_mask, game.released, game.chord);
        ESP_LOGI(TAG, "timing game=%s core_us=%u convert_us=%u apu_us=%u i2s_us=%u lcd_us=%u lcd_errors=%u",
            cartridge->name,
            (game.core_us - last_core) / (frames ? frames : 1),
            (game.conversion_us - last_conversion) / (rendered ? rendered : 1),
            (game.apu_us - last_apu) / (frames ? frames : 1),
            (game.audio_write_us - last_audio_write) / (frames ? frames : 1),
            (lcd_time - last_lcd_us) / (shown ? shown : 1), atomic_load(&lcd_errors));
        last = now;
        last_emulated = game.emulated;
        last_rendered = game.rendered;
        last_queued = game.queued;
        last_lcd = lcd;
        last_samples = game.samples;
        last_nonzero = game.nonzero;
        last_lcd_us = lcd_time;
        last_core = game.core_us;
        last_conversion = game.conversion_us;
        last_apu = game.apu_us;
        last_audio_write = game.audio_write_us;
        game.peak = 0;
    }
    esp_timer_stop(clock);
    esp_timer_delete(clock);
    release_game();
    log_session_memory(cartridge, "after");
    ESP_LOGI(TAG, "stop game=%s frames=%u rendered=%u audio_samples=%u errors=%u seen=0x%02x released=0x%02x chord=0x%02x",
        cartridge->name, game.emulated, game.rendered, game.samples, game.errors, game.hit_mask, game.released, game.chord);
}

static void game_worker(void *arg)
{
    (void)arg;
    unsigned last = 0;
    for (;;) {
        const unsigned next = atomic_load(&request);
        if (next && next != last) {
            last = next;
            run_game(next);
        } else {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}

static void close_page(lv_event_t *event)
{
    (void)event;
    atomic_store(&request, 0);
    status = NULL;
}

void fc_game_open(lv_obj_t *screen, fc_game_t cartridge, lv_event_cb_t back, unsigned volume)
{
    lv_obj_t *panel = lv_obj_create(screen);
    lv_obj_remove_style_all(panel);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(panel, BOARD_WIDTH, BOARD_HEIGHT);
    lv_obj_set_style_bg_color(panel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(panel, close_page, LV_EVENT_DELETE, NULL);
    status = lv_label_create(panel);
    lv_obj_set_style_text_font(status, &wifi_name_font, 0);
    lv_obj_set_style_text_color(status, lv_color_white(), 0);
    lv_label_set_text(status, "启动中　方向键 / Z / X / Enter");
    lv_obj_center(status);
    lv_obj_t *button = lv_btn_create(panel);
    lv_obj_set_size(button, 27, 34);
    lv_obj_set_pos(button, 2, 8);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_add_event_cb(button, back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, LV_SYMBOL_LEFT);
    lv_obj_center(label);
    ui_gesture_bar(panel);

    if ((!display_worker && xTaskCreatePinnedToCoreWithCaps(render_worker, "fc_lcd", 4096, NULL, 4,
            &display_worker, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) ||
        (!worker && xTaskCreatePinnedToCoreWithCaps(game_worker, "fc_game", 9216, NULL, 4, &worker,
            1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)) {
        lv_label_set_text(status, "内存不足");
        return;
    }
    atomic_store(&volume_setting, volume);
    if (++generation > UINT_MAX / 2) generation = 1;
    atomic_store(&request, (generation << 1) | (unsigned)cartridge);
    xTaskNotifyGive(worker);
}
