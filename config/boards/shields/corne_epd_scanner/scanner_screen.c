/*
 * Corne-ish Zen scanner status screen ("Design A"), 128x64 SH1106 OLED.
 *
 *   +----------------------------------------------+
 *   | USB/BT status                 Win Alt Ctl Sft |  y 0..17
 *   |                                              |
 *   |                  NUMBER                      |  big layer name, no scroll
 *   |                                              |
 *   | S[] 100         L[] 87             R[] 64     |  y 55..63
 *   +----------------------------------------------+
 *
 * The scanner is not connected to the keyboard: everything except S (its own
 * battery, outline icon while USB powered) comes from the status
 * advertisements of the keyboard's central (left) half, received by
 * t-ogura/prospector-zmk-module. Only the keyboard named
 * CONFIG_CORNE_EPD_SCANNER_KEYBOARD_NAME is shown.
 * Caps Lock is not in the advertisement, so it is not shown.
 *
 * Output status and modifier widgets are adapted from
 * englmaxi/zmk-dongle-display v0.3 (MIT).
 *
 * To spread OLED wear the whole layout is drawn 1 px inside the screen and
 * moved through a 3x3 grid of +-1 px offsets, one step every
 * CONFIG_CORNE_EPD_SCANNER_SHIFT_INTERVAL_MS. Brightness is set by
 * CONFIG_SSD1306_DEFAULT_CONTRAST in corne_epd_scanner.conf.
 *
 * The display is blanked by this file: keyboard activity (typing, layer,
 * modifier or output changes) wakes it, and it blanks after
 * CONFIG_CORNE_EPD_SCANNER_BLANK_USB_MS on USB power or
 * CONFIG_CORNE_EPD_SCANNER_BLANK_BATTERY_MS on battery.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <lvgl.h>

#include <string.h>

#include <zmk/display.h>
#include <zmk/battery.h>
#include <zmk/usb.h>
#include <zmk/scanner_core.h>

#include "output_status.h"
#include "modifiers.h"

#define SCREEN_W 128
#define SCREEN_H 64
/* All content sits in a frame 1 px smaller on every side, which is moved
 * through a 3x3 grid of +-1 px offsets to spread OLED wear (pixel shift). */
#define SHIFT 1
#define CONTENT_W (SCREEN_W - 2 * SHIFT)
#define CONTENT_H (SCREEN_H - 2 * SHIFT)
#define BATTERIES 3 /* 0 = scanner, 1 = left, 2 = right */
#define POLL_MS 100

static lv_style_t global_style;
static lv_style_t tight_style;

/* ------------------------------------------------------------------ */
/* Layer name: Montserrat 26, centred, clipped (never scrolls)         */
/* ------------------------------------------------------------------ */

static lv_obj_t *layer_label;

/* The advertisement carries only the first 4 characters of a layer's
 * display-name; expand them back (keep in step with corne_epd.keymap).
 * An unknown or mismatching name is shown as received. */
static const char *const layer_names[] = {"COLMAK", "GAME", "NUMBER", "SYMBOL", "FUNC"};

static void show_layer(uint8_t index, const char adv_name[4]) {
    char text[16];
    snprintf(text, sizeof(text), "%.4s", adv_name);
    if (index < ARRAY_SIZE(layer_names) && strncmp(layer_names[index], adv_name, 4) == 0) {
        strncpy(text, layer_names[index], sizeof(text) - 1);
    }
    lv_label_set_text(layer_label, text);
}

/* ------------------------------------------------------------------ */
/* Batteries: "S[]100  L[]87  R[]64" along the bottom                  */
/* ------------------------------------------------------------------ */

struct battery_slot {
    lv_obj_t *box;
    lv_obj_t *canvas;
    lv_obj_t *number;
};

static struct battery_slot batteries[BATTERIES];
static lv_color_t battery_buf[BATTERIES][5 * 8];

static void draw_battery(lv_obj_t *canvas, uint8_t level, bool usb_present) {
    lv_canvas_fill_bg(canvas, lv_color_black(), LV_OPA_COVER);

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    if (usb_present) {
        dsc.bg_opa = LV_OPA_TRANSP;
        dsc.border_color = lv_color_white();
        dsc.border_width = 1;
    }

    lv_canvas_set_px(canvas, 0, 0, lv_color_white());
    lv_canvas_set_px(canvas, 4, 0, lv_color_white());

    if (level <= 10 || usb_present) {
        lv_canvas_draw_rect(canvas, 1, 2, 3, 5, &dsc);
    } else if (level <= 30) {
        lv_canvas_draw_rect(canvas, 1, 2, 3, 4, &dsc);
    } else if (level <= 50) {
        lv_canvas_draw_rect(canvas, 1, 2, 3, 3, &dsc);
    } else if (level <= 70) {
        lv_canvas_draw_rect(canvas, 1, 2, 3, 2, &dsc);
    } else if (level <= 90) {
        lv_canvas_draw_rect(canvas, 1, 2, 3, 1, &dsc);
    }
}

static void battery_set(int i, uint8_t level, bool usb_present) {
    struct battery_slot *slot = &batteries[i];

    if (level == 0 && !usb_present) {
        /* not connected yet / unknown */
        lv_obj_add_flag(slot->box, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    draw_battery(slot->canvas, level, usb_present);
    lv_label_set_text_fmt(slot->number, "%u", level);
    lv_obj_clear_flag(slot->box, LV_OBJ_FLAG_HIDDEN);
}

static void battery_slot_create(lv_obj_t *parent, int i, const char *tag) {
    struct battery_slot *slot = &batteries[i];

    slot->box = lv_obj_create(parent);
    lv_obj_set_size(slot->box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_add_style(slot->box, &tight_style, LV_PART_MAIN);

    lv_obj_t *letter = lv_label_create(slot->box);
    lv_label_set_text(letter, tag);

    slot->canvas = lv_canvas_create(slot->box);
    lv_canvas_set_buffer(slot->canvas, battery_buf[i], 5, 8, LV_IMG_CF_TRUE_COLOR);
    lv_obj_align_to(slot->canvas, letter, LV_ALIGN_OUT_RIGHT_TOP, 1, 0);

    slot->number = lv_label_create(slot->box);
    lv_label_set_text(slot->number, "");
    lv_obj_align_to(slot->number, slot->canvas, LV_ALIGN_OUT_RIGHT_TOP, 2, 0);

    lv_obj_add_flag(slot->box, LV_OBJ_FLAG_HIDDEN);
}

/* ------------------------------------------------------------------ */
/* Screen                                                             */
/* ------------------------------------------------------------------ */

static struct zmk_widget_output_status output_status_widget;
static struct zmk_widget_modifiers modifiers_widget;
static lv_obj_t *content;

static void poll_keyboard(lv_timer_t *timer);

lv_obj_t *zmk_display_status_screen() {
    lv_obj_t *screen = lv_obj_create(NULL);

    lv_style_init(&global_style);
    lv_style_set_text_font(&global_style, &lv_font_unscii_8);
    lv_style_set_text_letter_space(&global_style, 1);
    lv_style_set_text_line_space(&global_style, 1);
    lv_obj_add_style(screen, &global_style, LV_PART_MAIN);

    lv_style_init(&tight_style);
    lv_style_set_text_letter_space(&tight_style, 0);

    /* frame that carries everything; moved by the pixel-shift work */
    content = lv_obj_create(screen);
    lv_obj_set_size(content, CONTENT_W, CONTENT_H);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(content, SHIFT, SHIFT);

    /* top left: USB / BT */
    zmk_widget_output_status_init(&output_status_widget, content);
    lv_obj_align(zmk_widget_output_status_obj(&output_status_widget), LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(zmk_widget_output_status_obj(&output_status_widget), LV_OBJ_FLAG_HIDDEN);

    /* top right: modifiers */
    zmk_widget_modifiers_init(&modifiers_widget, content);
    lv_obj_align(zmk_widget_modifiers_obj(&modifiers_widget), LV_ALIGN_TOP_RIGHT, 0, 0);

    /* middle: big layer name */
    layer_label = lv_label_create(content);
    lv_obj_set_width(layer_label, CONTENT_W);
    lv_label_set_long_mode(layer_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(layer_label, &lv_font_montserrat_26, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(layer_label, 0, LV_PART_MAIN);
    lv_obj_set_style_text_align(layer_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(layer_label, LV_ALIGN_TOP_MID, 0, 20);
    lv_label_set_text(layer_label, "SCAN...");

    /* bottom: batteries */
    battery_slot_create(content, 0, "S");
    battery_slot_create(content, 1, "L");
    battery_slot_create(content, 2, "R");
    lv_obj_align(batteries[0].box, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_align(batteries[1].box, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_align(batteries[2].box, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_timer_create(poll_keyboard, POLL_MS, NULL);

    return screen;
}

/* ------------------------------------------------------------------ */
/* Screen blanking: longer on USB power, short on battery              */
/* ------------------------------------------------------------------ */

static const struct device *oled = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
static bool blanked;

static void blank_work_cb(struct k_work *work) {
    if (!blanked) {
        display_blanking_on(oled);
        blanked = true;
    }
}
static K_WORK_DELAYABLE_DEFINE(blank_work, blank_work_cb);

static void unblank_work_cb(struct k_work *work) {
    if (blanked) {
        display_blanking_off(oled);
        blanked = false;
    }
}
static K_WORK_DEFINE(unblank_work, unblank_work_cb);

static void restart_blank_timer(void) {
    if (!zmk_display_is_initialized()) {
        return;
    }
    k_timeout_t timeout = zmk_usb_is_powered() ? K_MSEC(CONFIG_CORNE_EPD_SCANNER_BLANK_USB_MS)
                                               : K_MSEC(CONFIG_CORNE_EPD_SCANNER_BLANK_BATTERY_MS);
    k_work_submit_to_queue(zmk_display_work_q(), &unblank_work);
    k_work_reschedule_for_queue(zmk_display_work_q(), &blank_work, timeout);
}

/* ------------------------------------------------------------------ */
/* Keyboard status: polled from the scanner core on the display thread */
/* ------------------------------------------------------------------ */

static bool find_keyboard(struct zmk_keyboard_status *out) {
    for (int i = 0; i < ZMK_STATUS_SCANNER_MAX_KEYBOARDS; i++) {
        if (scanner_copy_keyboard_status(i, out) &&
            strcmp(out->ble_name, CONFIG_CORNE_EPD_SCANNER_KEYBOARD_NAME) == 0) {
            return true;
        }
    }
    return false;
}

static void poll_keyboard(lv_timer_t *timer) {
    static struct zmk_status_adv_data last;
    static bool present;
    static int own_level = -1;
    static bool own_usb;

    uint8_t level = zmk_battery_state_of_charge();
    bool usb = zmk_usb_is_powered();
    if (level != own_level || usb != own_usb) {
        if (usb != own_usb) {
            restart_blank_timer();
        }
        own_level = level;
        own_usb = usb;
        battery_set(0, level, usb);
    }

    static struct zmk_keyboard_status kb;
    if (!find_keyboard(&kb)) {
        if (present) {
            present = false;
            lv_label_set_text(layer_label, "SCAN...");
            lv_obj_add_flag(zmk_widget_output_status_obj(&output_status_widget),
                            LV_OBJ_FLAG_HIDDEN);
            zmk_widget_modifiers_set(0);
            battery_set(1, 0, false);
            battery_set(2, 0, false);
        }
        return;
    }

    const struct zmk_status_adv_data *d = &kb.data;
    /* wpm > 0 covers plain typing; the rest covers single non-typing changes */
    bool changed = !present || d->active_layer != last.active_layer ||
                   d->modifier_flags != last.modifier_flags ||
                   d->status_flags != last.status_flags || d->profile_slot != last.profile_slot;
    static uint32_t last_seen;
    bool typing = kb.last_seen != last_seen && d->wpm_value > 0;
    last_seen = kb.last_seen;

    if (changed) {
        show_layer(d->active_layer, d->layer_name);
        zmk_widget_modifiers_set(d->modifier_flags);
        zmk_widget_output_status_set((struct output_status_state){
            .active_profile_index = PROSPECTOR_DECODE_PROFILE(d->profile_slot),
            .active_profile_connected = d->status_flags & ZMK_STATUS_FLAG_BLE_CONNECTED,
            .active_profile_bonded = d->status_flags & ZMK_STATUS_FLAG_BLE_BONDED,
            .usb_is_hid_ready = d->status_flags & ZMK_STATUS_FLAG_USB_HID_READY,
        });
        lv_obj_clear_flag(zmk_widget_output_status_obj(&output_status_widget), LV_OBJ_FLAG_HIDDEN);
    }
    if (!present || d->battery_level != last.battery_level ||
        d->peripheral_battery[0] != last.peripheral_battery[0]) {
        battery_set(1, d->battery_level, false);
        battery_set(2, d->peripheral_battery[0], false);
    }

    present = true;
    last = *d;
    if (changed || typing) {
        restart_blank_timer();
    }
}

/* ------------------------------------------------------------------ */
/* Pixel shift: step the content frame through 9 positions (+-1 px)    */
/* ------------------------------------------------------------------ */

static const int8_t shift_steps[][2] = {
    /* spiral, so every step moves by one pixel */
    {0, 0}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1},
};
static uint8_t shift_index;

static void shift_work_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(shift_work, shift_work_cb);

static void shift_work_cb(struct k_work *work) {
    if (content != NULL) {
        shift_index = (shift_index + 1) % ARRAY_SIZE(shift_steps);
        lv_obj_set_pos(content, SHIFT + shift_steps[shift_index][0],
                       SHIFT + shift_steps[shift_index][1]);
    }
    k_work_reschedule_for_queue(zmk_display_work_q(), &shift_work,
                                K_MSEC(CONFIG_CORNE_EPD_SCANNER_SHIFT_INTERVAL_MS));
}

/* ZMK starts the display from main(), after SYS_INIT; start the timers once it is up */
static void blank_kick_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(blank_kick, blank_kick_cb);

static void blank_kick_cb(struct k_work *work) {
    if (zmk_display_is_initialized()) {
        restart_blank_timer();
        k_work_reschedule_for_queue(zmk_display_work_q(), &shift_work,
                                    K_MSEC(CONFIG_CORNE_EPD_SCANNER_SHIFT_INTERVAL_MS));
    } else {
        k_work_reschedule(&blank_kick, K_MSEC(500));
    }
}

static int scanner_blank_init(void) {
    k_work_reschedule(&blank_kick, K_MSEC(500));
    return 0;
}

SYS_INIT(scanner_blank_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
