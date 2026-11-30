#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SR_MAU_COLS = 20 };

static inline const char* sr_map_upload_cmd(void) {
    return "sigroam signalmap sync\n";
}

/* SrSessionIdle and SrSessionStopped, respectively. */
static inline bool sr_mau_allow_go(unsigned session, bool in_flight) {
    return !in_flight && (session == 0u || session == 2u);
}

/* The current Scout reports whether its map token is configured.
 * Earlier board builds used Cfg.key for other purposes. */
static inline bool sr_map_upload_config_missing(
    bool current_scout, uint32_t cfg_rev, uint8_t key, uint32_t cfg_tick_ms, uint32_t now_ms) {
    return current_scout && cfg_rev != 0u && key == 0u &&
           (uint32_t)(now_ms - cfg_tick_ms) <= 15000u;
}

void sr_mau_up_on_send(uint32_t now_ms);
void sr_mau_up_feed(const char* line, size_t len);
void sr_mau_up_tick(uint32_t now_ms);
bool sr_mau_up_in_flight(void);
bool sr_mau_up_confirmed(void);
uint32_t sr_mau_up_receipt_rev(void);
void sr_mau_up_lines(unsigned session, char* line1, char* line2);

typedef struct {
    uint32_t rev;
    uint32_t ok_n;
    uint32_t fail_n;
    bool confirmed;
} SrMauUpTally;

bool sr_mau_up_tally(SrMauUpTally* out);
