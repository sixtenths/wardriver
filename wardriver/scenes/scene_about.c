#include "../sigroam.h"

#include <sigroam_icons.h>

/* AlignBottom places each string at its requested baseline. */
static void sigroam_scene_about_line(SigRoamApp* app, int32_t baseline, const char* text) {
    widget_add_string_element(
        app->widget, 0, baseline, AlignLeft, AlignBottom, FontSecondary, text);
}

/* Keep the Log Device instructions scrollable when the serial port is occupied. */
static void sigroam_scene_about_fill_conflict(SigRoamApp* app) {
    snprintf(
        app->about_text,
        sizeof(app->about_text),
        "\e#Wardriver v" SR_FAP_VERSION "\n"
        SR_BRAND_LINE "\n"
        "\n"
        "CONFLICT: set\n"
        "Settings > System >\n"
        "Log Device to Off\n"
        "\n"
        "Wi-Fi + BLE survey.\n"
        "2.4/5G + GPS.\n"
        "Needs Scout Lite.\n"
        "\n" SR_BRAND_URL "\n");
}

void sigroam_scene_about_on_enter(void* context) {
    SigRoamApp* app = context;

    widget_reset(app->widget);

    if(sigroam_log_device_conflicts()) {
        sigroam_scene_about_fill_conflict(app);
        /* Do not take the return of widget_add_text_box_element: Official is
         * void, Momentum is WidgetElement*. text_scroll is void on both. */
        widget_add_text_scroll_element(
            app->widget, 0, 0, SR_CANVAS_W, SR_CANVAS_H, app->about_text);
    } else {
        sigroam_scene_about_line(app, 10, "Wardriver v" SR_FAP_VERSION);
        sigroam_scene_about_line(app, 20, SR_BRAND_LINE);
        sigroam_scene_about_line(app, 30, "Wi-Fi + BLE");
        sigroam_scene_about_line(app, 40, "2.4/5G + GPS");
        sigroam_scene_about_line(app, 50, "Scout Lite survey");
        sigroam_scene_about_line(app, 60, SR_BRAND_URL);

        widget_add_icon_element(app->widget, SR_ABOUT_QR_X, SR_ABOUT_QR_Y, &I_signalmap_qr);
    }

    view_dispatcher_switch_to_view(app->view_dispatcher, SigRoamViewWidget);
}

bool sigroam_scene_about_on_event(void* context, SceneManagerEvent event) {
    UNUSED(context);
    UNUSED(event);
    /* Back not consumed → scene_manager pops to Start. */
    return false;
}

void sigroam_scene_about_on_exit(void* context) {
    SigRoamApp* app = context;
    widget_reset(app->widget);
}
