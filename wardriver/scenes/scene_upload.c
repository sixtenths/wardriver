#include "../sigroam.h"
#include "../src/sr_dialect.h"
#include "../src/sr_last_upload.h"
#include "../src/sr_marauder_upload.h"
#include "../src/sr_view_fmt.h"

#include <input/input.h>
#include <stdio.h>
#include <storage/storage.h>
#include <string.h>

enum {
    UploadEventGo = 1,
    UploadEventWifi,
    UploadEventHelp,
};

#define SR_LAST_UPLOAD_PATH APP_DATA_PATH("map_last_upload.txt")

static SrLastUpload last_upload;
static unsigned last_status;
static uint32_t saved_outcome;
static uint32_t status_request_ms;
static bool help_open;
static bool command_busy;

static void upload_load_last(void) {
    Storage* storage;
    File* file;
    char buf[96];
    uint64_t size;
    size_t nread;
    SrLastUpload parsed;

    last_status = (unsigned)SrLastNone;
    memset(&last_upload, 0, sizeof(last_upload));
    storage = furi_record_open(RECORD_STORAGE);
    file = storage_file_alloc(storage);
    if(!storage_file_open(file, SR_LAST_UPLOAD_PATH, FSAM_READ, FSOM_OPEN_EXISTING)) {
        storage_file_close(file);
        storage_file_free(file);
        furi_record_close(RECORD_STORAGE);
        return;
    }
    size = storage_file_size(file);
    last_status = (unsigned)SrLastBad;
    if(size > 0u && size < sizeof(buf)) {
        nread = storage_file_read(file, buf, (size_t)size);
        if(nread == (size_t)size &&
           sr_last_upload_parse(buf, nread, &parsed) == SrLastOk) {
            last_upload = parsed;
            last_status = (unsigned)SrLastOk;
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

static void upload_store_last(const SrMauUpTally* tally) {
    Storage* storage;
    File* file;
    char buf[96];
    size_t n;
    SrLastUpload u;
    DateTime dt;
    bool opened;

    furi_hal_rtc_get_datetime(&dt);
    memset(&u, 0, sizeof(u));
    u.month = dt.month;
    u.day = dt.day;
    u.hour = dt.hour;
    u.minute = dt.minute;
    u.ok_n = tally->ok_n;
    u.fail_n = tally->fail_n;
    u.confirmed = tally->confirmed;
    n = sr_last_upload_format(&u, buf, sizeof(buf));
    last_status = (unsigned)SrLastBad;
    if(n == 0u) {
        return;
    }
    storage = furi_record_open(RECORD_STORAGE);
    file = storage_file_alloc(storage);
    opened = storage_file_open(file, SR_LAST_UPLOAD_PATH, FSAM_WRITE, FSOM_CREATE_ALWAYS);
    if(opened && storage_file_write(file, buf, n) == n) {
        last_upload = u;
        last_status = (unsigned)SrLastOk;
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

static bool upload_supported(const SigRoamApp* app) {
    return sr_dialect_lite_status(&app->model.firmware);
}

static bool upload_needs_wifi(const SigRoamApp* app) {
    return app->model.cfg_rev != 0u && app->model.cfg.home == 0u;
}

static bool upload_config_missing(const SigRoamApp* app) {
    return sr_map_upload_config_missing(
        app->model.save_supported,
        app->model.cfg_rev,
        app->model.cfg.key,
        app->model.cfg_tick_ms,
        furi_get_tick());
}

static void upload_button(GuiButtonType button, InputType type, void* context) {
    SigRoamApp* app = context;
    if(type != InputTypeShort) {
        return;
    }
    unsigned event;
    if(button == GuiButtonTypeLeft) {
        event = UploadEventWifi;
    } else if(button == GuiButtonTypeRight) {
        event = UploadEventHelp;
    } else {
        event = upload_needs_wifi(app) ? UploadEventWifi : UploadEventGo;
    }
    view_dispatcher_send_custom_event(app->view_dispatcher, event);
}

static void upload_draw(SigRoamApp* app, bool force) {
    char last[40];
    char pending[32];
    char line1[SR_MAU_COLS + 1u];
    char line2[SR_MAU_COLS + 1u];
    const bool supported = upload_supported(app);
    const bool busy = sr_mau_up_in_flight();
    const bool can_send = supported && sr_mau_allow_go((unsigned)app->model.session, busy);
    const bool needs_wifi = upload_needs_wifi(app);
    const bool config_missing = upload_config_missing(app);
    const bool confirmed = sr_mau_up_confirmed();
    const bool show_bar = supported && !help_open && (busy || confirmed);
    enum { BarX = 5, BarY = 40, BarWidth = 118, BarHeight = 9, MarkerWidth = 19 };
    const unsigned bar_fill = show_bar ? (confirmed ? BarWidth - 4u : MarkerWidth) : 0u;
    const unsigned bar_offset = show_bar && !confirmed ?
                                    sr_view_progress_offset(furi_get_tick() / 180u * 9u,
                                                            BarWidth - 4u - MarkerWidth) :
                                    0u;
    unsigned button_mask = 0u;

    if(help_open) {
        snprintf(
            app->upload_text,
            sizeof(app->upload_text),
            "Upload to your map\n"
            "1. Stop scanning\n"
            "2. Set Scout WiFi\n"
            "3. Select Upload\n"
            "Logs stay on the SD\n"
            "See cum.dev/map");
    } else if(!supported) {
        snprintf(
            app->upload_text,
            sizeof(app->upload_text),
            "Map upload\n"
            "Connect a Scout\n"
            "with map firmware");
    } else {
        sr_last_upload_line(last_status, &last_upload, last, sizeof(last));
        sr_last_upload_pending(app->model.up_rev != 0u, app->model.up.q, pending, sizeof(pending));
        sr_mau_up_lines((unsigned)app->model.session, line1, line2);
        if(config_missing && !show_bar) {
            snprintf(line1, sizeof(line1), "Map not set up");
            snprintf(line2, sizeof(line2), "Ask the map owner");
        } else if(command_busy && !show_bar) {
            snprintf(line1, sizeof(line1), "Scout busy");
            snprintf(line2, sizeof(line2), "Try again");
        }
        const char* wifi = app->model.cfg_rev == 0u ? "checking" :
                           needs_wifi ? "not set" :
                                        app->model.cfg.ssid;
        if(busy) {
            snprintf(
                app->upload_text,
                sizeof(app->upload_text),
                "Map upload\n%s\n%s",
                line1,
                app->model.up_rev != 0u && app->model.up.q != 0u ? pending : line2);
        } else if(confirmed) {
            snprintf(
                app->upload_text,
                sizeof(app->upload_text),
                "Map upload\n%s\n%s\n%s\nWiFi: %.20s\n%s",
                line1,
                line2,
                last,
                wifi,
                pending);
        } else {
            snprintf(
                app->upload_text,
                sizeof(app->upload_text),
                "Map upload\nWiFi: %.20s\n%s\n%s\n%s\n%s",
                wifi,
                pending,
                last,
                line1,
                line2);
        }
        if(can_send) {
            button_mask = needs_wifi ? 1u : config_missing ? 4u : 2u;
        }
    }

    uint32_t hash = 2166136261u ^ button_mask ^ (bar_fill << 8) ^ (bar_offset << 16);
    for(const char* p = app->upload_text; *p != '\0'; p++) {
        hash = (hash ^ (uint8_t)*p) * 16777619u;
    }
    if(!force && hash == app->upload_text_hash) {
        return;
    }
    app->upload_text_hash = hash;
    widget_reset(app->widget);
    widget_add_text_scroll_element(
        app->widget, 0, 0, SR_CANVAS_W, show_bar ? BarY - 2u : SR_CANVAS_H - 14u, app->upload_text);
    if(show_bar) {
        widget_add_rect_element(app->widget, BarX, BarY, BarWidth, BarHeight, 1, false);
        widget_add_rect_element(
            app->widget, BarX + 2u + bar_offset, BarY + 2, bar_fill, BarHeight - 4, 0, true);
    }
    if(can_send && !help_open) {
        if(needs_wifi || !config_missing) {
            widget_add_button_element(
                app->widget, GuiButtonTypeCenter, needs_wifi ? "Set WiFi" : "Upload", upload_button, app);
        }
        if(!needs_wifi) {
            widget_add_button_element(app->widget, GuiButtonTypeLeft, "WiFi", upload_button, app);
        }
    }
    if(!help_open) {
        widget_add_button_element(app->widget, GuiButtonTypeRight, "Help", upload_button, app);
    }
}

static void upload_refresh(const SigRoamApp* app) {
    if(app->worker != NULL && !sr_mau_up_in_flight() && app->model.session != SrSessionRunning &&
       sr_worker_send_cmd(app->worker, "sigroam\n")) {
        status_request_ms = furi_get_tick();
    }
}

void sigroam_scene_upload_on_enter(void* context) {
    SigRoamApp* app = context;
    help_open = false;
    command_busy = false;
    upload_load_last();
    status_request_ms = furi_get_tick();
    upload_refresh(app);
    upload_draw(app, true);
    view_dispatcher_switch_to_view(app->view_dispatcher, SigRoamViewWidget);
}

bool sigroam_scene_upload_on_event(void* context, SceneManagerEvent event) {
    SigRoamApp* app = context;
    if(event.type == SceneManagerEventTypeBack && help_open) {
        help_open = false;
        upload_draw(app, true);
        return true;
    }
    if(event.type == SceneManagerEventTypeCustom) {
        if(event.event == UploadEventHelp) {
            help_open = true;
        } else if(!help_open && upload_supported(app) &&
                  sr_mau_allow_go((unsigned)app->model.session, sr_mau_up_in_flight())) {
            if(event.event == UploadEventWifi) {
                scene_manager_next_scene(app->scene_manager, SigRoamSceneJoin);
                return true;
            }
            if(event.event == UploadEventGo && !upload_needs_wifi(app) &&
               !upload_config_missing(app) && app->worker != NULL) {
                command_busy = !sr_worker_send_cmd(app->worker, sr_map_upload_cmd());
                if(!command_busy) {
                    sr_mau_up_on_send(furi_get_tick());
                }
            }
        }
        upload_draw(app, false);
        return true;
    }
    if(event.type == SceneManagerEventTypeTick) {
        SrMauUpTally tally;
        if(sr_mau_up_tally(&tally) && tally.rev != saved_outcome) {
            upload_store_last(&tally);
            saved_outcome = tally.rev;
            upload_refresh(app);
        } else if((uint32_t)(furi_get_tick() - status_request_ms) >= 5000u) {
            upload_refresh(app);
        }
        upload_draw(app, false);
        return true;
    }
    return false;
}

void sigroam_scene_upload_on_exit(void* context) {
    SigRoamApp* app = context;
    widget_reset(app->widget);
}
