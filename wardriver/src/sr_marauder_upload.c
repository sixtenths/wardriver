#include "sr_marauder_upload.h"

#include <stdio.h>
#include <string.h>

enum {
    MapWaiting = -2,
    MapNoResponse = -1,
    MapIdle = 0,
    MapJoining,
    MapSending,
    MapAccepted,
    MapNoWifi,
    MapRejected,
    MapCardError,
    MapInvalid,
    MapNothingPending,
    MapArchiveError,
};

static struct {
    int state;
    int http;
    bool in_flight;
    bool requested;
    bool request_echo_seen;
    bool saw_activity;
    bool start_clock_on_tick;
    bool count_known;
    uint32_t sent;
    uint32_t started_ms;
    uint32_t receipt_rev;
    uint32_t outcome_rev;
    SrMauUpTally tally;
} map_upload;

void sr_mau_up_on_send(uint32_t now_ms) {
    map_upload.requested = true;
    map_upload.request_echo_seen = false;
    map_upload.saw_activity = false;
    map_upload.in_flight = true;
    map_upload.started_ms = now_ms;
    map_upload.start_clock_on_tick = false;
    map_upload.state = MapWaiting;
    map_upload.tally = (SrMauUpTally){0};
}

void sr_mau_up_feed(const char* line, size_t len) {
    char status[96];
    int state;
    unsigned long sent;
    unsigned long stored;
    int http;
    char extra;
    size_t prefix = 0;

    if(line == NULL) {
        return;
    }
    /* A command prompt can precede the status on the same UART line. */
    while(prefix + sizeof("SM: ") - 1u <= len &&
          memcmp(line + prefix, "SM: ", sizeof("SM: ") - 1u) != 0) {
        prefix++;
    }
    if(prefix + sizeof("SM: ") - 1u > len || len - prefix >= sizeof(status) ||
       (prefix != 0 && (prefix < 2 || memcmp(line + prefix - 2, "> ", 2) != 0))) {
        return;
    }
    memcpy(status, line + prefix, len - prefix);
    status[len - prefix] = '\0';
    char* archive_field = strstr(status, " archived=");
    if(archive_field != NULL) {
        unsigned long archived;
        if(sscanf(archive_field, " archived=%lu %c", &archived, &extra) != 1 ||
           (uint32_t)archived != archived) {
            return;
        }
        *archive_field = '\0';
    }
    if(sscanf(status, "SM: state=%d sent=%lu stored=%lu http=%d %c", &state, &sent, &stored, &http, &extra) !=
           4 ||
       state < MapIdle || state > MapInvalid || (uint32_t)sent != sent) {
        return;
    }

    bool receipt = (state == MapAccepted || state == MapCardError) && http == 200 && sent != 0u &&
                   ((map_upload.count_known && sent > map_upload.sent) ||
                    (map_upload.saw_activity && sent != map_upload.sent));
    uint32_t accepted = map_upload.count_known && sent > map_upload.sent ?
                            (uint32_t)sent - map_upload.sent :
                            1u;
    map_upload.count_known = true;
    map_upload.sent = (uint32_t)sent;

    if(state == MapJoining || state == MapSending) {
        if(!map_upload.in_flight) {
            map_upload.start_clock_on_tick = true;
            map_upload.tally = (SrMauUpTally){0};
        }
        map_upload.in_flight = true;
        map_upload.saw_activity = true;
    } else {
        if(map_upload.requested && !map_upload.request_echo_seen && !map_upload.saw_activity &&
           !receipt) {
            /* The sync command first prints the previous status, then runs. */
            map_upload.request_echo_seen = true;
            return;
        }
        if(receipt) {
            map_upload.tally = (SrMauUpTally){
                .rev = ++map_upload.outcome_rev, .ok_n = accepted, .confirmed = true};
            map_upload.receipt_rev++;
            if(state == MapCardError) {
                state = MapArchiveError;
            }
        } else if(map_upload.in_flight && (state == MapIdle || state == MapAccepted)) {
            state = MapNothingPending;
        } else if(map_upload.in_flight && state >= MapNoWifi) {
            map_upload.tally =
                (SrMauUpTally){.rev = ++map_upload.outcome_rev, .fail_n = 1u};
        } else if(state == MapAccepted) {
            return;
        }
        map_upload.in_flight = false;
        map_upload.start_clock_on_tick = false;
        map_upload.requested = false;
        map_upload.saw_activity = false;
    }
    map_upload.state = state;
    map_upload.http = http;
}

void sr_mau_up_tick(uint32_t now_ms) {
    if(map_upload.start_clock_on_tick) {
        map_upload.started_ms = now_ms;
        map_upload.start_clock_on_tick = false;
    }
    if(map_upload.in_flight && (uint32_t)(now_ms - map_upload.started_ms) >= 180000u) {
        map_upload.requested = false;
        map_upload.in_flight = false;
        map_upload.saw_activity = false;
        map_upload.state = MapNoResponse;
    }
}

bool sr_mau_up_in_flight(void) {
    return map_upload.in_flight;
}

bool sr_mau_up_confirmed(void) {
    return map_upload.tally.confirmed &&
           (map_upload.state == MapAccepted || map_upload.state == MapArchiveError);
}

uint32_t sr_mau_up_receipt_rev(void) {
    return map_upload.receipt_rev;
}

bool sr_mau_up_tally(SrMauUpTally* out) {
    if(out == NULL || map_upload.in_flight ||
       (!map_upload.tally.confirmed && map_upload.tally.fail_n == 0u)) {
        return false;
    }
    *out = map_upload.tally;
    return true;
}

void sr_mau_up_lines(unsigned session, char* line1, char* line2) {
    const char* title = "";
    const char* secondary = "";

    switch(map_upload.state) {
    case MapWaiting:
        title = "Waiting for Scout";
        break;
    case MapJoining:
        title = "Connecting to WiFi";
        break;
    case MapSending:
        title = "Sending to map";
        break;
    case MapAccepted:
        title = "Accepted by map";
        secondary = "cum.dev/map";
        break;
    case MapArchiveError:
        title = "Accepted by map";
        secondary = "Scout archive error";
        break;
    case MapNothingPending:
        title = "No new logs";
        break;
    case MapNoWifi:
        title = "WiFi unavailable";
        secondary = "Check saved WiFi";
        break;
    case MapRejected:
        title = "Upload failed";
        snprintf(line2, SR_MAU_COLS + 1u, "HTTP %d", map_upload.http);
        secondary = line2;
        break;
    case MapCardError:
        title = "Scout SD error";
        secondary = "Check card or log";
        break;
    case MapInvalid:
        title = "Invalid log";
        break;
    case MapNoResponse:
        title = "Scout timed out";
        secondary = "Check connection";
        break;
    default:
        if(session == 1u) {
            title = "Stop scan to upload";
        }
        break;
    }
    snprintf(line1, SR_MAU_COLS + 1u, "%s", title);
    if(secondary != line2) {
        snprintf(line2, SR_MAU_COLS + 1u, "%s", secondary);
    }
}
