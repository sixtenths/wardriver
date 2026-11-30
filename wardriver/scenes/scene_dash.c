#include "../sigroam.h"
#include "../src/sr_dialect.h"
#include "../src/sr_marauder_join.h"
#include "../src/sr_marauder_upload.h"
#include "../src/sr_resync.h"
#include "../src/sr_sess_seed.h"
#include "../src/sr_uart_cap.h"
#include "../src/sr_view_fmt.h"

#include <furi_hal_power.h>
#include <string.h>

_Static_assert(
    (unsigned)SR_QUAL_REFRESH_PERIOD_TICKS == 5000u / (unsigned)SR_TICK_PERIOD_MS,
    "E-2: SR_QUAL_REFRESH_PERIOD_TICKS must equal 5000 ms / SR_TICK_PERIOD_MS");
_Static_assert(
    (unsigned)SR_SCAN_CTL_QUAL_STALE_MS == (unsigned)SR_QUAL_STALE_MS,
    "scan_ctl SD-dead window must match Qual stale");
_Static_assert(
    (unsigned)SR_SCAN_CTL_IDENT_MS == (unsigned)SR_HANDSHAKE_TIMEOUT_MS,
    "Dash ident wait must match Probe handshake window");
_Static_assert(
    (unsigned)SR_SCAN_CTL_IDENT_MAX_SENDS == (unsigned)SR_HANDSHAKE_MAX_SENDS,
    "Dash ident retry cap must match Probe info sends");

enum {
    SigRoamDashEventScroll = 0,
    SigRoamDashEventOk = 1,
    SigRoamDashEventPendingBack = 2,
};

/* Keep one recovery attempt per USB power loss. Fresh Scout status, not the
 * local timer or the command echo, decides whether a survey survived. */
static struct {
    uint32_t unplug_rev;
    uint32_t since_ms;
    uint32_t poll_ms;
    uint32_t sess_rev;
    uint32_t retry_ms;
    unsigned idle_replies;
    bool active;
    bool saw_observations;
    bool attempted;
    bool failed;
} s_handoff;

static bool dash_board_uploading(const SigRoamApp* app) {
    return sr_mau_up_in_flight() ||
           sr_scan_ctl_uploading(app->model.firmware.diag_seen, app->model.firmware.diag_state);
}

static SrSavePhase dash_reported_save(const SigRoamApp* app, uint32_t now_ms) {
    if(app->scan.cmd_is_start || app->model.save_rev == app->dash_stop_save_rev ||
       (app->model.session == SrSessionRunning && !app->scan.cmd_pending)) {
        return SrSaveNone;
    }
    return sr_scan_ctl_save_display(&app->model.save, now_ms - app->model.save_tick_ms);
}

static void dash_fill(SigRoamApp* app, SrDashModel* snap) {
    SrIoStats st;
    SrScanCtlCtx ctx;
    uint32_t now;
    uint8_t tab = (uint8_t)SR_VIEW_TAB_DASH;
    uint16_t top = 0;
    uint16_t count;
    uint8_t n = 0;
    uint8_t i;
    size_t rc;
    View* v;
    const SrSourceCodec* codec;
    bool link_ok;

    memset(snap, 0, sizeof(*snap));

    v = sr_view_dash_get_view(app->dash);
    if(v != NULL) {
        with_view_model(
            v,
            SrDashModel* cur,
            {
                if(cur != NULL) {
                    tab = cur->tab;
                    top = cur->stream_top;
                }
            },
            false);
    }
    snap->tab = tab;

    snap->serial_open = (app->io != NULL && sr_io_is_open(app->io));
    snap->io_status = (uint8_t)app->io_status;
    snap->session = (uint8_t)app->model.session;
    snap->battery_pct = furi_hal_power_get_pct();
    snap->battery_charging =
        furi_hal_power_is_charging() || furi_hal_power_is_charging_done();

    /* Read-only on app->scan: copy to the stack before eval, leaving the Drive page's exclusive fields untouched. */
    ctx = app->scan;
    ctx.session_rev_now = app->model.session_rev;
    ctx.session_now = app->model.session;
    now = furi_get_tick();
    snap->scan_ui = app->dash_prestart ? (uint8_t)SrScanUiStarting : (uint8_t)sr_scan_ctl_eval(&ctx, now);

    snap->ap_wifi = app->model.ap_wifi;
    snap->ap_ble = app->model.ap_ble;
    snap->sess_seen = app->model.sess_rev != 0u;
    /* Lite Dash shows the board's Sess: counts, not this FAP's row counters. */
    if(sr_dialect_lite_status(&app->model.firmware) && snap->sess_seen) {
        snap->ap_wifi = app->model.sess.ap;
        snap->ap_ble = app->model.sess.ble;
    }
    /* 0/0 hides the band row. A Band: line is the board's own split.
     * Without it, a partial local split would not add up to AP. */
    if(app->model.band_rev != 0u) {
        snap->ap_24 = app->model.band.w24;
        snap->ap_5 = app->model.band.w5;
    } else {
        snap->ap_24 = app->model.band_partial ? 0u : app->model.ap_24;
        snap->ap_5 = app->model.band_partial ? 0u : app->model.ap_5;
    }
    snap->unique_est = app->model.unique_est;
    snap->with_gps_fix = app->model.with_gps_fix;

    memset(&st, 0, sizeof(st));
    if(app->io != NULL) {
        sr_io_get_stats(app->io, &st);
    }
    snap->rx_bytes = st.rx_bytes;
    snap->rx_dropped = st.rx_dropped;
    snap->rx_max_fill = st.rx_max_fill;

    if(sr_scan_ctl_ident_hold(app->dash_ident_pending,
                              app->model.firmware.version[0] != '\0',
                              app->dash_ident_tick_ms, now, SR_SCAN_CTL_IDENT_MS)) {
        snap->wait_stage = (uint8_t)SrWaitStageLink;
    }
    snap->board_sealing = sr_scan_ctl_sealing_ex(
        app->model.firmware.diag_seen,
        app->model.firmware.diag_state,
        app->model.busy_rev,
        app->busy_rev_at_stop,
        app->model.busy.state,
        app->stop_seal_latched);
    snap->board_uploading = dash_board_uploading(app);
    snap->save_phase = (uint8_t)dash_reported_save(app, now);
    snap->save_percent = sr_scan_ctl_save_percent(&app->model.save);

    if(app->model.session == SrSessionRunning) {
        /* Unsigned subtraction: the furi tick wraps. See sr_scan_ctl.h:39-40. */
        snap->elapsed_ms = now - app->model.started_tick_ms;
    } else {
        snap->elapsed_ms = 0;
    }
    snap->last_elapsed_ms = app->model.last_elapsed_ms;

    /* app->settings is GUI-thread exclusive (sigroam.h:90-96); we are on the GUI thread here, so read it directly. */
    snap->debug_rows = app->settings.debug_rows;

    snap->heap_free = (uint32_t)memmgr_get_free_heap();
    snap->heap_min = (uint32_t)memmgr_get_minimum_free_heap();
    snap->heap_max_blk = (uint32_t)memmgr_heap_get_max_free_block();

    snap->gps_blocks = app->model.gps_blocks;
    if(app->model.session == SrSessionRunning && app->model.gps_csv_rev > 0) {
        snap->gps.fix = app->model.gps_csv.fix;
        sr_strlcpy(snap->gps.lat, sizeof(snap->gps.lat), app->model.gps_csv.lat);
        sr_strlcpy(snap->gps.lon, sizeof(snap->gps.lon), app->model.gps_csv.lon);
        sr_strlcpy(snap->gps.alt, sizeof(snap->gps.alt), app->model.gps_csv.alt);
        sr_strlcpy(snap->gps.acc, sizeof(snap->gps.acc), app->model.gps_csv.acc);
        sr_strlcpy(snap->gps.datetime, sizeof(snap->gps.datetime), app->model.gps_csv.datetime);
        snap->gps.sats[0] = '\0';
        snap->gps.text[0] = '\0';
        snap->gps_src = 2;
    } else if(app->model.gps_blocks > 0) {
        snap->gps = app->model.gps;
        snap->gps_src = 1;
    } else {
        snap->gps_src = 0;
    }
    codec = sigroam_codec(app);
    link_ok = snap->serial_open && codec != NULL && codec->build_gps_cmd != NULL;
    snap->gps_phase = app->gps_sample.phase;
    snap->gps_gate = (uint8_t)sr_gps_gate(
        link_ok, (uint8_t)app->model.session, snap->scan_ui, app->gps_sample.phase);
    /* During an active wardrive the GPS-sample fields are unused (sampling is
     * gated off). Reuse them for POI phase/gate so the existing GPS-tab hint
     * line can show POI copy without growing SrDashModel (pinned at 644). */
    if(app->model.session == SrSessionRunning &&
       snap->scan_ui == (uint8_t)SrScanUiRunning) {
        bool poi_link = snap->serial_open && codec != NULL && codec->build_poi_cmd != NULL;
        snap->gps_phase = app->poi.phase;
        snap->gps_gate = (uint8_t)sr_poi_gate(
            poi_link,
            (uint8_t)app->model.session,
            snap->scan_ui,
            snap->gps.fix);
    }
    snap->unknown_lines = app->model.unknown_lines;
    snap->malformed_lines = app->model.malformed_lines;
    snap->illegal_trans = app->model.illegal_trans;
    snap->session_rev = app->model.session_rev;
    snap->firmware = app->model.firmware;
    snap->firmware_rev = app->model.firmware_rev;

    rc = sr_model_recent_count(&app->model);
    if(rc > 0xFFFFu) {
        count = 0xFFFFu;
    } else {
        count = (uint16_t)rc;
    }
    top = sr_stream_clamp_top(top, count, (uint8_t)SR_STREAM_ROWS);
    for(i = 0; i < (uint8_t)SR_STREAM_ROWS; i++) {
        const SrApBrief* b = sr_model_recent(&app->model, (size_t)top + (size_t)i);
        if(b == NULL) {
            break;
        }
        snap->stream_rows[i] = *b;
        n++;
    }
    snap->stream_top = top;
    snap->stream_count = count;
    snap->stream_n = n;

    snap->qual = app->model.qual;
    snap->qual_rev = app->model.qual_rev;
    snap->qual_tick_ms = app->model.qual_tick_ms;
    snap->qual_prev_gga = app->model.qual_prev_gga;
    snap->qual_prev_ggafix = app->model.qual_prev_ggafix;
    snap->qual_prev_seen = app->model.qual_prev_seen;

    snap->sess_ms = app->model.sess.ms;
    snap->radio = app->model.radio;
    snap->radio_rev = app->model.radio_rev;
    snap->up_q = app->model.up.q;
    snap->up_known = app->model.up_rev != 0u;
    snap->cfg_home = app->model.cfg.home;
    snap->cfg_known = app->model.cfg_rev != 0u;
    /* Upload is on the Upload page. OK on the Dashboard must stay the scan
     * control; a pending survey or missing home Wi-Fi must not hijack it. */
    if(!dash_board_uploading(app)) {
        if(s_handoff.failed) {
            snap->wait_stage = (uint8_t)SR_RESYNC_HINT_LOST;
        } else if(s_handoff.active && s_handoff.attempted) {
            snap->wait_stage = (uint8_t)SR_RESYNC_HINT_BUSY;
        }
    }
    snap->pending_prompt = false;
}

void sigroam_dash_refresh(SigRoamApp* app) {
    SrDashModel snap;

    if(app == NULL || app->dash == NULL) {
        return;
    }
    dash_fill(app, &snap);
    sr_view_dash_set(sr_view_dash_get_view(app->dash), &snap);
}

static void dash_view_scroll_cb(void* context) {
    SigRoamApp* app = context;
    view_dispatcher_send_custom_event(app->view_dispatcher, SigRoamDashEventScroll);
}

static void dash_view_ok_cb(void* context) {
    SigRoamApp* app = context;
    view_dispatcher_send_custom_event(app->view_dispatcher, SigRoamDashEventOk);
}

static void dash_view_back_cb(void* context) {
    SigRoamApp* app = context;
    view_dispatcher_send_custom_event(app->view_dispatcher, SigRoamDashEventPendingBack);
}

/* The Back path does not hold app->mtx, so it must not read any field of app->model. */
static void dash_gps_abort(SigRoamApp* app) {
    const SrSourceCodec* codec;
    char cmd[SR_WORKER_CMD_STACK];
    size_t n;
    uint8_t phase;

    if(app == NULL) {
        return;
    }
    phase = app->gps_sample.phase;
    if(phase != (uint8_t)SrGpsPhaseWaitBlock && phase != (uint8_t)SrGpsPhaseWaitSlow &&
       phase != (uint8_t)SrGpsPhaseWaitStop) {
        return;
    }
    codec = sigroam_codec(app);
    if(codec != NULL && codec->build_stop_cmd != NULL) {
        n = codec->build_stop_cmd(cmd, sizeof(cmd));
        if(n == 0 || !sr_worker_send_cmd(app->worker, cmd)) {
            FURI_LOG_W(SR_TAG, "gps abort: stop cmd not queued");
        }
    } else {
        FURI_LOG_W(SR_TAG, "gps abort: no stop codec");
    }
    memset(&app->gps_sample, 0, sizeof(app->gps_sample));
}

static void dash_gps_start(SigRoamApp* app) {
    const SrSourceCodec* codec;
    char cmd[SR_WORKER_CMD_STACK];
    size_t n;
    SrScanCtlCtx ctx;
    uint8_t scan_ui;
    bool link_ok;
    bool serial_open;
    SrGpsGate g;

    serial_open = (app->io != NULL && sr_io_is_open(app->io));
    codec = sigroam_codec(app);
    link_ok = serial_open && codec != NULL && codec->build_gps_cmd != NULL;

    ctx = app->scan;
    ctx.session_rev_now = app->model.session_rev;
    ctx.session_now = app->model.session;
    scan_ui = (uint8_t)sr_scan_ctl_eval(&ctx, furi_get_tick());

    g = sr_gps_gate(link_ok, (uint8_t)app->model.session, scan_ui, app->gps_sample.phase);
    if(g != SrGpsGateOk) {
        return;
    }

    memset(&app->gps_sample, 0, sizeof(app->gps_sample));
    app->gps_sample.blocks_at_send = app->model.gps_blocks;
    app->gps_sample.sent_tick_ms = furi_get_tick();

    n = codec->build_gps_cmd(cmd, sizeof(cmd));
    if(n > 0 && sr_worker_send_cmd(app->worker, cmd)) {
        app->gps_sample.phase = (uint8_t)SrGpsPhaseWaitBlock;
    } else {
        app->gps_sample.phase = (uint8_t)SrGpsPhaseRejected;
    }
}

/* Card D15-POI B3. Snapshot the wrapping cmdack counter BEFORE send ( != , never > ). */
static void dash_poi_send(SigRoamApp* app) {
    const SrSourceCodec* codec;
    char cmd[SR_WORKER_CMD_STACK];
    size_t n;

    codec = sigroam_codec(app);
    if(codec == NULL || codec->build_poi_cmd == NULL) {
        return;
    }
    app->poi.ack_at_send = sr_worker_cmdack_count(app->worker, SrCmdAckPoi);
    app->poi.sent_tick_ms = furi_get_tick();
    n = codec->build_poi_cmd(cmd, sizeof(cmd));
    if(n > 0 && sr_worker_send_cmd(app->worker, cmd)) {
        app->poi.phase = (uint8_t)SrPoiPhaseWaitAck;
    }
}

static bool dash_poi_tick(SigRoamApp* app) {
    uint8_t before;
    uint32_t ack;

    before = app->poi.phase;
    ack = sr_worker_cmdack_count(app->worker, SrCmdAckPoi);
    (void)sr_poi_step(&app->poi, ack, furi_get_tick());
    return app->poi.phase != before;
}

/* Returns true when the phase changed, so the caller refreshes the snapshot again. */
static bool dash_gps_tick(SigRoamApp* app) {
    SrGpsStep step;
    uint8_t before;
    const SrSourceCodec* codec;
    char cmd[SR_WORKER_CMD_STACK];
    size_t n;

    /* Appended to the end of the allow list; all four phases are required */
    if(app->gps_sample.phase != (uint8_t)SrGpsPhaseWaitBlock &&
       app->gps_sample.phase != (uint8_t)SrGpsPhaseWaitSlow &&
       app->gps_sample.phase != (uint8_t)SrGpsPhaseWaitStop &&
       app->gps_sample.phase != (uint8_t)SrGpsPhaseNoReply) {
        return false;
    }

    before = app->gps_sample.phase;
    step = sr_gps_step(
        &app->gps_sample, app->model.gps_blocks, app->model.gps_stop_rev, furi_get_tick());

    if(step.act == (uint8_t)SrGpsActSendStop) {
        /* Record the confirmation snapshot first, then queue the close-out command. */
        app->gps_sample.stop_rev_at_send = app->model.gps_stop_rev;
        app->gps_sample.stop_tick_ms = furi_get_tick();
        codec = sigroam_codec(app);
        n = 0;
        if(codec != NULL && codec->build_stop_cmd != NULL) {
            n = codec->build_stop_cmd(cmd, sizeof(cmd));
        }
        if(n == 0 || !sr_worker_send_cmd(app->worker, cmd)) {
            app->gps_sample.phase = (uint8_t)SrGpsPhaseStopUnsure;
            app->gps_sample.got_block = step.got_block;
            return true;
        }
        app->gps_sample.phase = step.phase;
        app->gps_sample.got_block = step.got_block;
        return app->gps_sample.phase != before;
    }

    if(step.phase == (uint8_t)SrGpsPhaseIdle) {
        /* Invariant: phase == Idle <=> ctx all zeros (D0-4). Assigning phase alone would leave a stale blocks_at_send. */
        memset(&app->gps_sample, 0, sizeof(app->gps_sample));
        return before != (uint8_t)SrGpsPhaseIdle;
    }

    app->gps_sample.phase = step.phase;
    app->gps_sample.got_block = step.got_block;
    return app->gps_sample.phase != before;
}

/* Moved from scene_drive.c:201-231 (drive_queue_cmd). Three changes:
 *   (1) drive_serial_ready() inlined here (that file was deleted);
 *   (2) added the L2 baseline snapshot app->scan_cmdack_at_send;
 *   (3) renamed drive_ to dash_. Everything else is verbatim. */
static void dash_log_cmd(SigRoamApp* app, const char* cmd) {
    char line[48];
    size_t n;

    if(app == NULL || cmd == NULL) {
        return;
    }
    n = strlen(cmd);
    while(n > 0u && (cmd[n - 1u] == '\n' || cmd[n - 1u] == '\r')) {
        n--;
    }
    snprintf(line, sizeof(line), "> %.*s", (int)n, cmd);
    sr_rawlog_push(&app->rawlog, line, strlen(line));
}

static void dash_queue_cmd(SigRoamApp* app, bool is_start) {
    const SrSourceCodec* codec;
    char cmd[SR_WORKER_CMD_STACK];
    size_t n;

    if(app->io == NULL || !sr_io_is_open(app->io) || app->worker == NULL) {
        return;
    }
    codec = sigroam_codec(app);
    if(codec == NULL) {
        return;
    }

    if(is_start) {
        SrScanCfg cfg = {.mirror_to_serial = false};
        n = codec->build_start_cmd(&cfg, cmd, sizeof(cmd));
    } else if(app->model.save_supported) {
        static const char save_stop[] = SR_SCOUT_SAVE_STOP_CMD;
        _Static_assert(sizeof(save_stop) <= SR_WORKER_CMD_STACK, "Scout stop command fits");
        memcpy(cmd, save_stop, sizeof(save_stop));
        n = sizeof(save_stop) - 1u;
    } else {
        n = codec->build_stop_cmd(cmd, sizeof(cmd));
    }

    app->scan.session_rev_at_send = app->model.session_rev;
    app->scan.cmd_tick_ms = furi_get_tick();
    app->scan.cmd_is_start = is_start;
    /* NOTE: the L2 baseline must be taken **before** send. Taking it afterwards folds this
     * command's own acknowledgement into the baseline, so
     * cmdack_now == cmdack_at_send would hold forever -> stuck in SrWaitStageCmd forever. */
    app->scan_cmdack_at_send =
        sr_worker_cmdack_count(app->worker, is_start ? SrCmdAckStart : SrCmdAckStop);
    app->scan_busy_rev_at_send = app->model.busy_rev;
    if(n > 0 && sr_worker_send_cmd(app->worker, cmd)) {
        if(!is_start) {
            app->dash_stop_save_rev = app->model.save_rev;
        }
        FURI_LOG_I(SR_TAG, "tx %s", cmd);
        dash_log_cmd(app, cmd);
        app->scan.cmd_pending = true;
        app->scan.cmd_rejected = false;
        app->scan.timeout_ms = 8000u;
        app->dash_control_sess_rev = app->model.sess_rev;
        app->dash_control_poll_ms = app->scan.cmd_tick_ms;
    } else {
        app->scan.cmd_rejected = true;
    }
}

/* Clear any scan left by a previous menu before starting a survey. The
 * plain command also works while the board is streaming GPS NMEA. */
static bool dash_prestart_tick(SigRoamApp* app) {
    if(!app->dash_prestart) return false;
    const bool stopped = app->model.wifi_stop_rev != app->clear_stop_rev ||
                         app->model.gps_stop_rev != app->dash_prestart_gps_rev;
    if(!stopped && (uint32_t)(furi_get_tick() - app->dash_prestart_tick_ms) < 8000u) {
        return false;
    }
    app->dash_prestart = false;
    if(stopped) {
        dash_queue_cmd(app, true);
    } else {
        app->scan.cmd_is_start = true;
        app->scan.cmd_pending = true;
        app->scan.cmd_tick_ms = app->dash_prestart_tick_ms;
        app->scan.timeout_ms = 8000u;
        app->dash_control_poll_ms = 0u;
        app->scan.session_rev_at_send = app->model.session_rev;
        app->scan_busy_rev_at_send = app->model.busy_rev;
    }
    return true;
}

/* Finish the survey before sending it to the map.
 * A busy command slot keeps the popup so the next OK can retry.
 * The popup is drawn from last tick's snapshot; the board may have been
 * adopted as Running since, and firmware answers upload with STOP then. */
static void dash_pending_dismiss(SigRoamApp* app, bool upload) {
    if(!upload || app->worker == NULL ||
       !sr_dialect_lite_status(&app->model.firmware) ||
       !sr_mau_allow_go((unsigned)app->model.session, sr_mau_up_in_flight()) ||
       sr_map_upload_config_missing(
           app->model.save_supported,
           app->model.cfg_rev,
           app->model.cfg.key,
           app->model.cfg_tick_ms,
           furi_get_tick()) ||
       (app->model.cfg_rev != 0u && app->model.cfg.home == 0u)) {
        app->pending_prompt_dismissed = true;
        return;
    }
    if(sr_worker_send_cmd(app->worker, sr_map_upload_cmd())) {
        sr_mau_up_on_send(furi_get_tick());
        app->pending_prompt_dismissed = true;
    }
}

static bool dash_is_scout_lite(const SigRoamApp* app);
static SrEvent s_dash_ev;
static bool s_start_cap_on;
static uint32_t s_start_cap_ms;

/* OK-key dispatch via sr_scan_ctl_on_ok (D12 A1). State is eval'd over a
 * stack copy, same convention as dash_fill. */
static void dash_scan_toggle(SigRoamApp* app) {
    SrScanCtlCtx ctx;
    SrScanUiState st;
    SrScanAct act;

    if(dash_board_uploading(app) ||
       sr_scan_ctl_save_active(dash_reported_save(app, furi_get_tick()))) {
        return;
    }
    /* An explicit OK takes over from automatic recovery. */
    s_handoff.active = false;
    s_handoff.failed = false;
    app->scan.cmd_rejected = false;
    ctx = app->scan;
    ctx.session_rev_now = app->model.session_rev;
    ctx.session_now = app->model.session;
    st = sr_scan_ctl_eval(&ctx, furi_get_tick());
    act = sr_scan_ctl_on_ok_ex(
        st,
        sr_scan_ctl_sd_dead(
            app->model.qual_rev,
            app->model.qual.sd,
            app->model.qual_tick_ms,
            furi_get_tick()),
        sr_scan_ctl_sealing_ex(
            app->model.firmware.diag_seen,
            app->model.firmware.diag_state,
            app->model.busy_rev,
            app->busy_rev_at_stop,
            app->model.busy.state,
            app->stop_seal_latched),
        sr_scan_ctl_ident_hold(
            app->dash_ident_pending,
            app->model.firmware.version[0] != '\0',
            app->dash_ident_tick_ms,
            furi_get_tick(),
            (uint32_t)SR_SCAN_CTL_IDENT_MS));
    act = sr_scan_ctl_retry_unconfirmed(
        act,
        st,
        app->model.session == SrSessionRunning,
        app->scan.cmd_is_start);
    if(act == SrScanActSendStart) {
        if(app->dash_prestart) return;
        // The first attempt clears a previous board mode. An explicit retry
        // may start directly if the idle board did not echo the stop command.
        if(st == SrScanUiStartFailed && app->dash_control_poll_ms == 0u) {
            dash_queue_cmd(app, true);
            return;
        }
        if(app->io != NULL && sr_io_is_open(app->io)) {
            sr_uart_cap_arm(false);
            sr_uart_cap_mark("dash-start");
            s_start_cap_on = true;
            s_start_cap_ms = furi_get_tick();
        }
        if(!sr_worker_send_cmd(app->worker, "stopscan\n")) {
            app->scan.cmd_rejected = true;
            return;
        }
        app->dash_prestart = true;
        app->dash_prestart_tick_ms = furi_get_tick();
        app->clear_stop_rev = app->model.wifi_stop_rev;
        app->dash_prestart_gps_rev = app->model.gps_stop_rev;
        dash_log_cmd(app, "stopscan\n");
    } else if(act == SrScanActSendStop) {
        app->dash_prestart = false;
        dash_queue_cmd(app, false);
    }
}

/* Moved from scene_drive.c:191-197. Command fulfilled -> clear pending, and the UI returns
 * from "command in progress" to its normal state.
 * A timeout does **not** clear pending -- this is the core fix of this task card:
 *    sr_scan_ctl_eval returns StartFailed after the timeout, but cmd_pending stays true,
 *    so the UI keeps showing what it is waiting for instead of declaring failure, until
 *    session_rev actually increments.
 *    V-061 (3) measured the device entering running by itself after 40 s -- the code was
 *    always going to recover on its own.
 * Returns true when the pending state changed, so the caller refreshes the snapshot again. */
/* The Scout Lite's `sigroam` status is long and can still be printing when OK
 * queues a scan command; the board then drops the command. The stock `info`
 * path is short and is what regular Marauder uses. Keep `sigroam` status on
 * the Upload page, not on the scan Dashboard. */
static bool dash_is_scout_lite(const SigRoamApp* app) {
    return app != NULL &&
           (sr_dialect_lite_status(&app->model.firmware) || sr_fmt_hw_is_scout_lite(
               app->model.firmware.hardware, sizeof(app->model.firmware.hardware)));
}

/* info on -sigroam- firmware; sigroam on a capable generic peer; else none.
 * Scout Lite: no status before the start (the long reply can swallow the
 * command); poll once the board is Running so Qual/fix stay live. */
static const char* dash_status_cmd(const SigRoamApp* app) {
    if(app == NULL) {
        return NULL;
    }
    if(dash_is_scout_lite(app)) {
        return app->model.session == SrSessionRunning ? "sigroam\n" : NULL;
    }
    return sr_dialect_dash_refresh_cmd(&app->model.firmware);
}

/* Some Scout firmware reports a session only in its status response. */
static void dash_control_status(SigRoamApp* app) {
    if(!app->scan.cmd_pending || app->dash_prestart || !app->worker ||
       app->dash_control_poll_ms == 0u) return;
    const uint32_t now = furi_get_tick();
    const SrScoutSessionChange result = sr_scan_ctl_scout_session(
        app->scan.cmd_is_start,
        app->model.session,
        app->dash_control_sess_rev,
        app->model.sess_rev,
        app->model.sess.ms);
    app->dash_control_sess_rev = app->model.sess_rev;
    if(result == SrScoutSessionStarted) {
        if(sr_model_adopt_running(&app->model, now)) {
            sr_model_seed_from_sess(&app->model, now);
        }
    } else if(result == SrScoutSessionStopped) {
        memset(&s_dash_ev, 0, sizeof(s_dash_ev));
        s_dash_ev.kind = SrEventScanStopped;
        s_dash_ev.u.stop = SrStopWifiTranRecv;
        (void)sr_model_apply(&app->model, &s_dash_ev, now);
    }
    if((uint32_t)(now - app->scan.cmd_tick_ms) < app->scan.timeout_ms &&
       (uint32_t)(now - app->dash_control_poll_ms) >= 1200u &&
       sr_worker_send_cmd(app->worker, "sigroam\n")) {
        app->dash_control_poll_ms = now;
    }
}

static bool dash_scan_tick(SigRoamApp* app) {
    SrScanCtlCtx ctx;
    SrScanUiState st;

    if(!app->scan.cmd_pending) {
        return false;
    }
    /* An explicit refusal is not a timeout, and only the refusal may clear pending here.
     * The board echoes the command (so cmdack advances and the L2 line goes away) and
     * then answers "Busy: st=.. seal=..", meaning it will not act. Waiting on that
     * forever would strand the UI on a question that has already been answered, while
     * the timeout rule above must stay exactly as it is.
     * != , not > : busy_rev wraps, same as cmdack and the furi tick.
     * A lite status Busy does not move busy_rev (sr_dialect_busy_is_refusal). */
    if(app->model.busy_rev != app->scan_busy_rev_at_send) {
        app->scan.cmd_pending = false;
        app->scan.cmd_rejected = false;
        return true;
    }
    ctx = app->scan;
    ctx.session_rev_now = app->model.session_rev;
    ctx.session_now = app->model.session;
    st = sr_scan_ctl_eval(&ctx, furi_get_tick());
    if((st == SrScanUiRunning && app->scan.cmd_is_start) ||
       (st == SrScanUiIdle && !app->scan.cmd_is_start)) {
        app->scan.cmd_pending = false;
        app->scan.cmd_rejected = false; /* D12 A4: reject latched while pending is stale */
        if(app->scan.cmd_is_start) {
            app->stop_seal_latched = false;
            app->dash_post_stop_info = false;
        } else if(sr_scan_ctl_post_stop_refresh(
                      sr_scan_ctl_should_latch_stop(
                          sr_dialect_is_sigroam(&app->model.firmware),
                          app->model.firmware.diag_seen),
                      app->dash_prestart)) {
            app->stop_seal_latched = true;
            app->busy_rev_at_stop = app->model.busy_rev;
            app->dash_stop_ms = furi_get_tick();
            app->dash_stop_poll_ms = app->dash_stop_ms -
                (SR_SCAN_CTL_SCOUT_STOP_POLL_MS - SR_SCAN_CTL_SCOUT_STOP_FIRST_POLL_MS);
            app->dash_stop_qual_rev = app->model.qual_rev;
            app->dash_stop_receipt_rev = sr_mau_up_receipt_rev();
            app->dash_post_stop_info =
                dash_is_scout_lite(app) || dash_status_cmd(app) != NULL;
        }
        return true;
    }
    return false;
}

static bool dash_post_stop_info_tick(SigRoamApp* app) {
    bool sealing;

    if(!app->dash_post_stop_info) {
        return false;
    }
    sealing = sr_scan_ctl_sealing_ex(
        app->model.firmware.diag_seen,
        app->model.firmware.diag_state,
        app->model.busy_rev,
        app->busy_rev_at_stop,
        app->model.busy.state,
        app->stop_seal_latched);
    const bool scout = dash_is_scout_lite(app);
    const uint32_t now_ms = furi_get_tick();
    if(scout) {
        const bool idle_status = !sealing && app->model.qual_rev != app->dash_stop_qual_rev;
        const bool accepted = sr_mau_up_receipt_rev() != app->dash_stop_receipt_rev;
        const SrSavePhase save = dash_reported_save(app, now_ms);
        const bool finished = save == SrSaveDone || save == SrSaveError;
        if(sr_scan_ctl_scout_stop_ready(idle_status || finished, accepted, now_ms, app->dash_stop_ms)) {
            app->stop_seal_latched = false;
            app->dash_post_stop_info = false;
            return true;
        }
        if(sr_mau_up_in_flight() ||
           (uint32_t)(now_ms - app->dash_stop_poll_ms) < SR_SCAN_CTL_SCOUT_STOP_POLL_MS) {
            return false;
        }
    } else if(!sealing) {
        app->dash_post_stop_info = false;
        return false;
    }

    if(app->io == NULL || !sr_io_is_open(app->io) || app->worker == NULL) {
        return false;
    }
    const char* cmd = scout ? "sigroam\n" : dash_status_cmd(app);
    if(cmd == NULL) {
        app->dash_post_stop_info = false;
    } else if(sr_worker_send_cmd(app->worker, cmd)) {
        app->dash_stop_poll_ms = now_ms;
        app->dash_post_stop_info = scout;
    }
    return false;
}

static bool dash_ident_tick(SigRoamApp* app) {
    uint32_t now;

    if(!app->dash_ident_pending) {
        return false;
    }
    if(app->model.firmware.version[0] != '\0') {
        app->dash_ident_pending = false;
        return true;
    }
    now = furi_get_tick();
    if(!sr_scan_ctl_ident_retry_due(
           true,
           false,
           app->dash_ident_sends,
           app->dash_ident_tick_ms,
           now,
           (uint32_t)SR_SCAN_CTL_IDENT_MS)) {
        return false;
    }
    if(app->io == NULL || !sr_io_is_open(app->io) || app->worker == NULL) {
        app->dash_ident_sends = (uint8_t)SR_SCAN_CTL_IDENT_MAX_SENDS;
        return false;
    }
    if(sr_worker_send_cmd(app->worker, "info\n")) {
        app->dash_ident_info_sent = true;
        if(app->dash_ident_sends < 255u) {
            app->dash_ident_sends++;
        }
        app->dash_ident_tick_ms = now;
        if(!app->peer_sync_pending) {
            app->peer_sync_fw_rev = app->model.firmware_rev;
            app->peer_sync_pending = true;
        }
    } else {
        app->dash_ident_sends = (uint8_t)SR_SCAN_CTL_IDENT_MAX_SENDS;
    }
    return true;
}

/* Card N1. The board keeps scanning after the app exits (scene_start.c:13-16), so a
 * fresh launch can disagree with it; on_enter asks with `info` and this consumes the
 * answer. Returns true when the model changed, so the caller refreshes the snapshot.
 * Eval guards live in sr_peer_sync_eval(); disarm policy in sr_peer_sync_on_tick. */
static bool dash_peer_sync_tick(SigRoamApp* app) {
    SrPeerSyncTick t;

    /* Disarm policy is entirely in sr_peer_sync_on_tick. Do not write
     * peer_sync_pending = false on any other path in this function. */
    t = sr_peer_sync_on_tick(
        app->peer_sync_pending,
        app->model.firmware_rev,
        app->peer_sync_fw_rev,
        app->model.firmware.diag_seen,
        app->model.firmware.diag_state,
        app->model.session,
        app->scan.cmd_pending);
    app->peer_sync_pending = t.keep_pending;
    if(t.act != SrPeerSyncAdoptRunning) {
        return false;
    }
    if(!sr_model_adopt_running(&app->model, furi_get_tick())) {
        return false;
    }
    /* Seed is a second, idempotent step. Sess: is the last line of #info
     * (n6-fap-sess-consume.md §2) so it may not have arrived yet; leave
     * pending set and let dash_sess_seed_tick retry every tick. */
    app->sess_seed_pending = true;
    return true;
}

/* Card N6. Overlay the board's Sess: totals onto an adopted session.
 * Every guard lives in sr_sess_seed_eval(); this function only moves data.
 * Re-enter Dash snapshots sess_rev before the new info; seed waits for
 * sess_rev != that snapshot, so a Probe leftover cannot stick (C3/C4). */
static bool dash_sess_seed_tick(SigRoamApp* app) {
    if(sr_sess_seed_eval(
           app->model.sess_rev,
           app->sess_seed_rev_at_send,
           app->model.sess.ms,
           app->model.session,
           app->sess_seed_pending) != SrSessSeedApply) {
        return false;
    }
    sr_model_seed_from_sess(&app->model, furi_get_tick());
    app->sess_seed_pending = false;
    return true;
}

/*
 * F2 rev2 §1A. On SigRoam firmware, Dash on_enter sends `info` once; without a
 * repeat, the F2 headline freezes at whatever Qual: it read on entry --
 * elapsed_ms keeps climbing underneath a stale verdict (false-WARN /
 * false-OK, docs/exec-plans/f2-capture-health-rev2.md §1). This resends
 * `info` every SR_QUAL_REFRESH_PERIOD_TICKS ticks while Dash is active.
 *
 * `info` is read-only on SigRoam firmware only. Stock Marauder info
 * sets SHOW_INFO and makes scanning() true, which swallows wardrive.
 * sr_dialect_dash_refresh_cmd returns info for that firmware, sigroam
 * for a capable generic peer, and NULL otherwise. Never info on C5.
 *
 * HARD CONSTRAINT (card §1A): this function must NEVER write
 * app->peer_sync_pending or app->sess_seed_pending. sr_peer_sync_on_tick
 * returns SrPeerSyncNone whenever cur == SrSessionRunning (sr_peer_sync.h
 * :111-115) and sr_sess_seed_eval returns SrSessSeedNone whenever
 * seed_pending is false (sr_sess_seed.h:42-46) -- as long as this function
 * never arms either flag, the reply this triggers can only refresh
 * model.qual / model.qual_tick_ms, never re-adopt or re-seed. tools/
 * host_test/test_f2_health2.c locks this invariant at the pure-function
 * level; the Makefile's qual_refresh_guard locks it at the source level.
 *
 * sr_worker_send_cmd returning false (queue full / link busy) is not
 * retried or counted; the next period tries again (card §1A).
 */
static void dash_qual_refresh_tick(SigRoamApp* app) {
    const char* cmd;

    /* The unplug recovery has its own status poll while it is active. */
    if(s_handoff.active || app->dash_prestart || app->scan.cmd_pending) {
        return;
    }
    if(!sr_qual_refresh_due(app->tick_n, (uint32_t)SR_QUAL_REFRESH_PERIOD_TICKS)) {
        return;
    }
    cmd = dash_status_cmd(app);
    if(cmd == NULL) {
        return;
    }
    if(app->io == NULL || !sr_io_is_open(app->io) || app->worker == NULL) {
        return;
    }
    (void)sr_worker_send_cmd(app->worker, cmd);
}

static void dash_handoff_tick(SigRoamApp* app) {
    if(!dash_is_scout_lite(app) || app->worker == NULL) return;
    const uint32_t now = furi_get_tick();
    const uint32_t unplug_rev = sr_worker_usb_unplugs(app->worker);
    if(s_handoff.unplug_rev != unplug_rev) {
        s_handoff.unplug_rev = unplug_rev;
        if(app->model.session == SrSessionRunning &&
           !(app->scan.cmd_pending && !app->scan.cmd_is_start)) {
            s_handoff.since_ms = now;
            s_handoff.poll_ms = now - 1200u;
            s_handoff.sess_rev = app->model.sess_rev;
            s_handoff.idle_replies = 0u;
            s_handoff.active = true;
            s_handoff.saw_observations = app->model.ap_wifi != 0u || app->model.ap_ble != 0u;
            s_handoff.attempted = false;
            s_handoff.failed = false;
            FURI_LOG_I(SR_TAG, "USB unplug: checking Scout session");
        }
    }
    if(!s_handoff.active) return;
    if((uint32_t)(now - s_handoff.since_ms) >= 180000u ||
       (s_handoff.attempted && (uint32_t)(now - s_handoff.retry_ms) >= 35000u)) {
        s_handoff.active = false;
        s_handoff.failed = true;
        FURI_LOG_W(SR_TAG, "USB unplug: Scout did not confirm scan recovery");
        return;
    }
    if(app->scan.cmd_pending || app->dash_prestart || dash_board_uploading(app)) return;
    if(app->model.sess_rev == s_handoff.sess_rev || !app->model.firmware.diag_seen) {
        if((uint32_t)(now - s_handoff.poll_ms) >= 1200u &&
           sr_worker_send_cmd(app->worker, "sigroam\n")) {
            s_handoff.poll_ms = now;
        }
        return;
    }
    s_handoff.sess_rev = app->model.sess_rev;
    const uint8_t state = app->model.firmware.diag_state;
    const bool running = state == 1u && app->model.sess.ms != 0u;
    const bool has_samples = app->model.sess.ap != 0u || app->model.sess.ble != 0u;
    if(running && (has_samples || !s_handoff.saw_observations)) {
        if(app->model.session != SrSessionRunning && sr_model_adopt_running(&app->model, now)) {
            sr_model_seed_from_sess(&app->model, now);
        }
        s_handoff.active = false;
        FURI_LOG_I(SR_TAG, "USB unplug: Scout scanning");
        return;
    }
    if(s_handoff.attempted) return;
    const bool idle = sr_scan_ctl_board_idle_or_sealed(state) && app->model.sess.ms == 0u;
    s_handoff.idle_replies = idle ? s_handoff.idle_replies + 1u : 0u;
    /* The board can say Running before the radio has actually started. Give
     * it time to produce a sample, especially right after powering back up. */
    const bool stalled = running && (uint32_t)(now - s_handoff.since_ms) >= 15000u;
    if((s_handoff.idle_replies >= 3u || stalled) &&
       sr_worker_send_cmd(app->worker, "stopscan -f\n")) {
        /* After uploading, STA can still own the radio. Wait for the normal
         * stop acknowledgement before placing the new survey command. */
        app->dash_prestart = true;
        app->dash_prestart_tick_ms = now;
        app->clear_stop_rev = app->model.wifi_stop_rev;
        app->dash_prestart_gps_rev = app->model.gps_stop_rev;
        s_handoff.attempted = true;
        s_handoff.retry_ms = now;
        dash_log_cmd(app, "stopscan -f\n");
        FURI_LOG_I(SR_TAG, "USB unplug: recovering Scout scan");
    }
}

/* One sigroam probe per Dash visit until the peer answers. Not periodic. */
static bool dash_sigroam_probe_tick(SigRoamApp* app) {
    if(app->dash_sigroam_probed || dash_is_scout_lite(app)) {
        return false;
    }
    if(app->dash_prestart || app->scan.cmd_pending) {
        return false;
    }
    if(!sr_dialect_should_probe_sigroam(&app->model.firmware)) {
        return false;
    }
    if(app->io == NULL || !sr_io_is_open(app->io) || app->worker == NULL) {
        return false;
    }
    if(!sr_worker_send_cmd(app->worker, "sigroam\n")) {
        return false;
    }
    app->dash_sigroam_probed = true;
    return true;
}

void sigroam_scene_dash_on_enter(void* context) {
    SigRoamApp* app = context;

    /* Entered via the custom callback, so app->mtx is already held. Do not acquire again. No blocking IO. */
    sr_view_dash_set_callback(app->dash, dash_view_scroll_cb, app);
    sr_view_dash_set_ok_callback(app->dash, dash_view_ok_cb, app);
    sr_view_dash_set_back_callback(app->dash, dash_view_back_cb, app);
    /* The Dashboard is a scan remote, not an identity page. Do not send
     * `info` on entry: stock INFO_CMD parks the board in SHOW_INFO, which
     * swallows the first wardrive. Probe/Upload own identity and status. */
    app->peer_sync_fw_rev = app->model.firmware_rev;
    app->sess_seed_rev_at_send = app->model.sess_rev;
    app->peer_sync_pending = false;
    app->dash_prestart = false;
    app->dash_ident_pending = false;
    app->dash_ident_info_sent = false;
    app->dash_ident_sends = 0;
    app->dash_sigroam_probed = false;
    memset(&s_handoff, 0, sizeof(s_handoff));
    s_handoff.unplug_rev = sr_worker_usb_unplugs(app->worker);
    sigroam_dash_refresh(app);
    sr_notify_backlight_enforce(app->notify, sr_settings_effective_backlight(&app->settings));
    view_dispatcher_switch_to_view(app->view_dispatcher, SigRoamViewDash);
}

bool sigroam_scene_dash_on_event(void* context, SceneManagerEvent event) {
    SigRoamApp* app = context;

    /* app->mtx is already held (control only reaches here when the sigroam.c custom callback took it with zero wait). Do not acquire again. */
    if(event.type == SceneManagerEventTypeCustom) {
        if(event.event == SigRoamDashEventScroll) {
            sigroam_dash_refresh(app);
            return true;
        }
        if(event.event == SigRoamDashEventPendingBack) {
            dash_pending_dismiss(app, false);
            sigroam_dash_refresh(app);
            return true;
        }
        if(event.event == SigRoamDashEventOk) {
            uint8_t tab = (uint8_t)SR_VIEW_TAB_DASH;
            bool pending = false;
            View* v = sr_view_dash_get_view(app->dash);
            if(v != NULL) {
                with_view_model(
                    v,
                    SrDashModel* cur,
                    {
                        if(cur != NULL) {
                            tab = cur->tab;
                            pending = cur->pending_prompt;
                        }
                    },
                    false);
            }
            if(tab == (uint8_t)SR_VIEW_TAB_GPS) {
                const SrSourceCodec* codec;
                SrScanCtlCtx ctx;
                uint8_t scan_ui;
                bool serial_open;
                bool poi_link;
                bool fix;
                SrPoiGate g;

                serial_open = (app->io != NULL && sr_io_is_open(app->io));
                codec = sigroam_codec(app);
                poi_link = serial_open && codec != NULL && codec->build_poi_cmd != NULL;
                ctx = app->scan;
                ctx.session_rev_now = app->model.session_rev;
                ctx.session_now = app->model.session;
                scan_ui = (uint8_t)sr_scan_ctl_eval(&ctx, furi_get_tick());
                fix = false;
                if(app->model.session == SrSessionRunning && app->model.gps_csv_rev > 0) {
                    fix = app->model.gps_csv.fix;
                } else if(app->model.gps_blocks > 0) {
                    fix = app->model.gps.fix;
                }
                g = sr_poi_gate(
                    poi_link, (uint8_t)app->model.session, scan_ui, fix);
                if(g == SrPoiGateNotScanning) {
                    dash_gps_start(app);
                } else if(g == SrPoiGateOk) {
                    dash_poi_send(app);
                }
            } else if(tab == (uint8_t)SR_VIEW_TAB_DASH) {
                if(pending) {
                    dash_pending_dismiss(app, true);
                } else {
                    dash_scan_toggle(app);
                }
            }
            sigroam_dash_refresh(app);
            return true;
        }
        return false;
    }

    if(event.type == SceneManagerEventTypeTick) {
        if(s_start_cap_on && (uint32_t)(furi_get_tick() - s_start_cap_ms) >= 5000u) {
            sr_uart_cap_mark("dash-end");
            sr_uart_cap_disarm();
            s_start_cap_on = false;
        }
        /* Adoption runs first: dash_scan_tick and dash_gps_tick both read
         * model.session, and they must see the adopted value in the same tick.
         * Seeding runs next so those ticks also see the board's ap/ble/elapsed. */
        bool need = dash_peer_sync_tick(app);
        if(dash_ident_tick(app)) {
            need = true;
        }
        if(dash_sess_seed_tick(app)) {
            need = true;
        }
        if(dash_gps_tick(app)) {
            need = true;
        }
        dash_control_status(app);
        if(dash_scan_tick(app)) {
            need = true;
        }
        if(dash_post_stop_info_tick(app)) {
            need = true;
        }
        if(dash_prestart_tick(app)) {
            need = true;
        }
        if(dash_poi_tick(app)) {
            need = true;
        }
        if(dash_sigroam_probe_tick(app)) {
            need = true;
        }
        dash_handoff_tick(app);
        dash_qual_refresh_tick(app);
        {
            uint32_t now_ms = furi_get_tick();
            SrAlertKind ak = sr_alert_eval(
                &app->alert, app->model.gps_csv_rev, app->model.gps_csv.fix, now_ms);
            if(ak != SrAlertNone) {
                sr_notify_alert(app->notify, ak, &app->settings);
            } else {
                bool net = sr_newnet_eval(
                    &app->newnet,
                    app->model.unique_est,
                    app->model.session == SrSessionRunning,
                    now_ms);
                if(net && app->settings.newnet) {
                    sr_notify_newnet(app->notify, &app->settings);
                }
            }
        }
        if(need) {
            sigroam_dash_refresh(app);
        }
        return true;
    }

    return false;
}

void sigroam_scene_dash_on_exit(void* context) {
    SigRoamApp* app = context;

    /* If one is in flight, send the close-out command immediately (ADR-020 decision 3), then unregister the callback. */
    dash_gps_abort(app);
    sr_notify_backlight_enforce(app->notify, false); /* Decision 7: always restore */
    if(app != NULL && app->dash != NULL) {
        sr_view_dash_set_callback(app->dash, NULL, NULL);
        sr_view_dash_set_ok_callback(app->dash, NULL, NULL);
        sr_view_dash_set_back_callback(app->dash, NULL, NULL);
    }
}
