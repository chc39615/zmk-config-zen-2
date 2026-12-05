/*
 * Corne-ish Zen dongle status screen ("Design A"), 128x64 SH1106 OLED.
 *
 *   +----------------------------------------------+
 *   | USB/BT status   [CAPS]        Win Alt Ctl Sft |  y 0..17
 *   |                                              |
 *   |                  NUMBER                      |  big layer name, no scroll
 *   |                                              |
 *   | D[] 100         L[] 87             R[] 64     |  y 55..63
 *   +----------------------------------------------+
 *
 * D = dongle (its own battery, outline icon while USB powered),
 * L / R = peripheral slots 0 / 1 (the half that connected first is slot 0).
 *
 * Output status and modifier widgets are taken unchanged from
 * englmaxi/zmk-dongle-display v0.3 (MIT).
 *
 * To spread OLED wear the whole layout is drawn 1 px inside the screen and
 * moved through a 3x3 grid of +-1 px offsets, one step every
 * CONFIG_CORNE_EPD_DONGLE_SHIFT_INTERVAL_MS. Brightness is set by
 * CONFIG_SSD1306_DEFAULT_CONTRAST in config/corne_epd_dongle.conf.
 *
 * The display is blanked by this file, not by ZMK's idle handling:
 * any key press wakes it, and it blanks after
 * CONFIG_CORNE_EPD_DONGLE_BLANK_USB_MS on USB power or
 * CONFIG_CORNE_EPD_DONGLE_BLANK_BATTERY_MS on battery.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <lvgl.h>

#include <zmk/display.h>
#include <zmk/event_manager.h>
#include <zmk/keymap.h>
#include <zmk/battery.h>
#include <zmk/usb.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/hid_indicators_changed.h>

#include "output_status.h"
#include "modifiers.h"

#define SCREEN_W 128
#define SCREEN_H 64
/* All content sits in a frame 1 px smaller on every side, which is moved
 * through a 3x3 grid of +-1 px offsets to spread OLED wear (pixel shift). */
#define SHIFT 1
#define CONTENT_W (SCREEN_W - 2 * SHIFT)
#define CONTENT_H (SCREEN_H - 2 * SHIFT)
#define PERIPHERALS 2
#define BATTERIES (PERIPHERALS + 1) /* 0 = dongle, 1 = left, 2 = right */

static lv_style_t global_style;
static lv_style_t tight_style;

/* ------------------------------------------------------------------ */
/* Layer name: Montserrat 26, centred, clipped (never scrolls)         */
/* ------------------------------------------------------------------ */

static lv_obj_t *layer_label;

struct layer_state {
    uint8_t index;
    const char *name;
};

static void layer_update_cb(struct layer_state st) {
    if (layer_label == NULL) {
        return;
    }
    if (st.name != NULL && st.name[0] != '\0') {
        lv_label_set_text(layer_label, st.name);
    } else {
        lv_label_set_text_fmt(layer_label, "%u", st.index);
    }
}

static struct layer_state layer_get_state(const zmk_event_t *eh) {
    uint8_t index = zmk_keymap_highest_layer_active();
    return (struct layer_state){.index = index, .name = zmk_keymap_layer_name(index)};
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_big_layer, struct layer_state, layer_update_cb, layer_get_state)
ZMK_SUBSCRIPTION(widget_big_layer, zmk_layer_state_changed);

/* ------------------------------------------------------------------ */
/* Batteries: "D[]100  L[]87  R[]64" along the bottom                  */
/* ------------------------------------------------------------------ */

struct battery_slot {
    lv_obj_t *box;
    lv_obj_t *canvas;
    lv_obj_t *number;
};

static struct battery_slot batteries[BATTERIES];
static lv_color_t battery_buf[BATTERIES][5 * 8];

struct battery_state {
    uint8_t source; /* index into batteries[] */
    uint8_t level;
    bool usb_present;
};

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

static void battery_update_cb(struct battery_state st) {
    if (st.source >= BATTERIES || batteries[st.source].box == NULL) {
        return;
    }
    struct battery_slot *slot = &batteries[st.source];

    if (st.level == 0 && !st.usb_present) {
        /* not connected yet / unknown */
        lv_obj_add_flag(slot->box, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    draw_battery(slot->canvas, st.level, st.usb_present);
    lv_label_set_text_fmt(slot->number, "%u", st.level);
    lv_obj_clear_flag(slot->box, LV_OBJ_FLAG_HIDDEN);
}

static struct battery_state battery_get_state(const zmk_event_t *eh) {
    const struct zmk_peripheral_battery_state_changed *pev =
        (eh != NULL) ? as_zmk_peripheral_battery_state_changed(eh) : NULL;
    if (pev != NULL) {
        return (struct battery_state){
            .source = pev->source + 1,
            .level = pev->state_of_charge,
        };
    }

    const struct zmk_battery_state_changed *ev =
        (eh != NULL) ? as_zmk_battery_state_changed(eh) : NULL;
    return (struct battery_state){
        .source = 0,
        .level = (ev != NULL) ? ev->state_of_charge : zmk_battery_state_of_charge(),
        .usb_present = zmk_usb_is_powered(),
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_batteries, struct battery_state, battery_update_cb,
                            battery_get_state)
ZMK_SUBSCRIPTION(widget_batteries, zmk_peripheral_battery_state_changed);
ZMK_SUBSCRIPTION(widget_batteries, zmk_battery_state_changed);
ZMK_SUBSCRIPTION(widget_batteries, zmk_usb_conn_state_changed);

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
/* Caps Lock: inverted "CAPS" tag between output status and modifiers  */
/* ------------------------------------------------------------------ */

#define HID_LED_CAPS 0x02

static lv_obj_t *caps_tag;

struct caps_state {
    bool on;
};

static void caps_update_cb(struct caps_state st) {
    if (caps_tag == NULL) {
        return;
    }
    if (st.on) {
        lv_obj_clear_flag(caps_tag, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(caps_tag, LV_OBJ_FLAG_HIDDEN);
    }
}

static struct caps_state caps_get_state(const zmk_event_t *eh) {
    const struct zmk_hid_indicators_changed *ev =
        (eh != NULL) ? as_zmk_hid_indicators_changed(eh) : NULL;
    return (struct caps_state){.on = (ev != NULL) && (ev->indicators & HID_LED_CAPS)};
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_caps, struct caps_state, caps_update_cb, caps_get_state)
ZMK_SUBSCRIPTION(widget_caps, zmk_hid_indicators_changed);

/* ------------------------------------------------------------------ */
/* Screen                                                             */
/* ------------------------------------------------------------------ */

static struct zmk_widget_output_status output_status_widget;
static struct zmk_widget_modifiers modifiers_widget;
static lv_obj_t *content;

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

    /* top right: modifiers */
    zmk_widget_modifiers_init(&modifiers_widget, content);
    lv_obj_align(zmk_widget_modifiers_obj(&modifiers_widget), LV_ALIGN_TOP_RIGHT, 0, 0);

    /* top middle: CAPS tag */
    caps_tag = lv_obj_create(content);
    lv_obj_set_size(caps_tag, 32, 11);
    lv_obj_set_style_bg_color(caps_tag, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(caps_tag, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(caps_tag, 2, LV_PART_MAIN);
    lv_obj_set_pos(caps_tag, 33, 4);
    lv_obj_t *caps_text = lv_label_create(caps_tag);
    lv_obj_set_style_text_letter_space(caps_text, 0, LV_PART_MAIN);
    lv_obj_set_style_text_color(caps_text, lv_color_white(), LV_PART_MAIN);
    lv_label_set_text(caps_text, "CAPS");
    lv_obj_align(caps_text, LV_ALIGN_CENTER, 1, 1);
    lv_obj_add_flag(caps_tag, LV_OBJ_FLAG_HIDDEN);
    widget_caps_init();

    /* middle: big layer name */
    layer_label = lv_label_create(content);
    lv_obj_set_width(layer_label, CONTENT_W);
    lv_label_set_long_mode(layer_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(layer_label, &lv_font_montserrat_26, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(layer_label, 0, LV_PART_MAIN);
    lv_obj_set_style_text_align(layer_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(layer_label, LV_ALIGN_TOP_MID, 0, 20);
    widget_big_layer_init();

    /* bottom: batteries */
    battery_slot_create(content, 0, "D");
    battery_slot_create(content, 1, "L");
    battery_slot_create(content, 2, "R");
    lv_obj_align(batteries[0].box, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_align(batteries[1].box, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_align(batteries[2].box, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    widget_batteries_init();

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
    k_timeout_t timeout = zmk_usb_is_powered() ? K_MSEC(CONFIG_CORNE_EPD_DONGLE_BLANK_USB_MS)
                                               : K_MSEC(CONFIG_CORNE_EPD_DONGLE_BLANK_BATTERY_MS);
    k_work_submit_to_queue(zmk_display_work_q(), &unblank_work);
    k_work_reschedule_for_queue(zmk_display_work_q(), &blank_work, timeout);
}

static int dongle_blank_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
    if (pos != NULL && !pos->state) {
        return ZMK_EV_EVENT_BUBBLE; /* only key presses wake the screen */
    }
    restart_blank_timer();
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dongle_blank, dongle_blank_listener);
ZMK_SUBSCRIPTION(dongle_blank, zmk_position_state_changed);
ZMK_SUBSCRIPTION(dongle_blank, zmk_usb_conn_state_changed);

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
                                K_MSEC(CONFIG_CORNE_EPD_DONGLE_SHIFT_INTERVAL_MS));
}

/* ZMK starts the display from main(), after SYS_INIT; start the timers once it is up */
static void blank_kick_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(blank_kick, blank_kick_cb);

static void blank_kick_cb(struct k_work *work) {
    if (zmk_display_is_initialized()) {
        restart_blank_timer();
        k_work_reschedule_for_queue(zmk_display_work_q(), &shift_work,
                                    K_MSEC(CONFIG_CORNE_EPD_DONGLE_SHIFT_INTERVAL_MS));
    } else {
        k_work_reschedule(&blank_kick, K_MSEC(500));
    }
}

static int dongle_blank_init(void) {
    k_work_reschedule(&blank_kick, K_MSEC(500));
    return 0;
}

SYS_INIT(dongle_blank_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
