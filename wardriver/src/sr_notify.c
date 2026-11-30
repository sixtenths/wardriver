#include "sr_notify.h"
#include <furi.h>
#include <furi_hal_speaker.h>
#include <notification/notification_messages.h> /* N9. N7: notes header is not in the Header table. */

/* N8: upstream values for c5 / g5, so notes.h (unregistered in the Header table) is not needed. */
static const NotificationMessage sr_msg_note_c5 = {
    .type = NotificationMessageTypeSoundOn,
    .data.sound = {.frequency = 523.25f, .volume = 1.0f},
};
static const NotificationMessage sr_msg_note_g5 = {
    .type = NotificationMessageTypeSoundOn,
    .data.sound = {.frequency = 783.99f, .volume = 1.0f},
};
/* C7, two octaves above the C5 already used above. ~15 ms click. */
static const NotificationMessage sr_msg_note_c7 = {
    .type = NotificationMessageTypeSoundOn,
    .data.sound = {.frequency = 2093.00f, .volume = 1.0f},
};
static const NotificationMessage sr_msg_delay_15 = {
    .type = NotificationMessageTypeDelay,
    .data.delay = {.length = 15},
};
/* N4: the stock success/error sequences mix sound+vibro+backlight+LED and cannot be
   gated per switch, so these three are built here. All are single-purpose. */
static const NotificationSequence sr_seq_vibro = {
    &message_vibro_on,
    &message_delay_100,
    &message_vibro_off,
    NULL,
};
static const NotificationSequence sr_seq_beep_lost = {
    /* falling: g5 -> c5 */
    &sr_msg_note_g5,
    &message_delay_100,
    &sr_msg_note_c5,
    &message_delay_100,
    &message_sound_off,
    NULL,
};
static const NotificationSequence sr_seq_beep_acquired = {
    /* rising: c5 -> g5 */
    &sr_msg_note_c5,
    &message_delay_100,
    &sr_msg_note_g5,
    &message_delay_100,
    &message_sound_off,
    NULL,
};
static const NotificationSequence sr_seq_newnet_click = {
    &sr_msg_note_c7,
    &sr_msg_delay_15,
    &message_sound_off,
    NULL,
};
void sr_notify_startup(const SrSettings* settings) {
    static const struct {
        float frequency;
        uint32_t duration_ms;
    } notes[] = {{523.25f, 45u}, {659.25f, 45u}, {783.99f, 75u}};

    if(!sr_settings_effective_sound(settings) ||
       !furi_hal_speaker_acquire(furi_ms_to_ticks(30u))) {
        return;
    }

    for(size_t i = 0; i < COUNT_OF(notes); i++) {
        if(i > 0) {
            furi_delay_ms(12u);
        }
        furi_hal_speaker_start(notes[i].frequency, 0.45f);
        furi_delay_ms(notes[i].duration_ms);
        furi_hal_speaker_stop();
    }
    furi_hal_speaker_release();
}

void sr_notify_alert(NotificationApp* n, SrAlertKind kind, const SrSettings* s) {
    if(n == NULL || kind == SrAlertNone || s == NULL) {
        return;
    }

    /* Order is fixed: vibro, then beep, then LED. */
    if(sr_settings_effective_vibro(s)) {
        notification_message(n, &sr_seq_vibro);
    }
    if(sr_settings_effective_sound(s)) {
        if(kind == SrAlertGpsFixLost) {
            notification_message(n, &sr_seq_beep_lost);
        } else if(kind == SrAlertGpsFixAcquired) {
            notification_message(n, &sr_seq_beep_acquired);
        }
    }
    if(!s->stealth) {
        if(kind == SrAlertGpsFixLost) {
            notification_message(n, &sequence_blink_red_100);
        } else if(kind == SrAlertGpsFixAcquired) {
            notification_message(n, &sequence_blink_green_100);
        }
    }
}

/* Confirmation that cum.dev accepted the upload: rising two-note beep plus
 * the same short vibro used by alerts. Both follow the Sound/Vibro settings. */
void sr_notify_upload_ok(NotificationApp* n, const SrSettings* s) {
    if(n == NULL || s == NULL) {
        return;
    }
    if(sr_settings_effective_vibro(s)) {
        notification_message(n, &sr_seq_vibro);
    }
    if(sr_settings_effective_sound(s)) {
        notification_message(n, &sr_seq_beep_acquired);
    }
}

/* Sound only: at ~1 tick per 2 s in dense areas, vibro would run all drive. */
void sr_notify_newnet(NotificationApp* n, const SrSettings* s) {
    if(n == NULL || s == NULL) {
        return;
    }
    if(sr_settings_effective_sound(s)) {
        notification_message(n, &sr_seq_newnet_click);
    }
}

void sr_notify_backlight_enforce(NotificationApp* n, bool on) {
    if(n == NULL) {
        return;
    }
    notification_message(
        n, on ? &sequence_display_backlight_enforce_on : &sequence_display_backlight_enforce_auto);
}
