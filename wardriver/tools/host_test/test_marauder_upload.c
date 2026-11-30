#include "sr_test.h"
#include "sr_marauder_upload.h"

#include <string.h>

static void feed(const char* text) {
    sr_mau_up_feed(text, strlen(text));
}

int test_marauder_upload_run(void) {
    char title[SR_MAU_COLS + 1u];
    char detail[SR_MAU_COLS + 1u];
    SrMauUpTally tally;
    uint32_t receipts = sr_mau_up_receipt_rev();
    sr_test_failures = 0;

    CHECK(strcmp(sr_map_upload_cmd(), "sigroam signalmap sync\n") == 0);
    CHECK(sr_mau_allow_go(0u, false));
    CHECK(sr_mau_allow_go(2u, false));
    CHECK(!sr_mau_allow_go(1u, false));
    CHECK(!sr_mau_allow_go(0u, true));
    CHECK(!sr_map_upload_config_missing(false, 1u, 0u, 100u, 100u));
    CHECK(!sr_map_upload_config_missing(true, 0u, 0u, 100u, 100u));
    CHECK(!sr_map_upload_config_missing(true, 1u, 1u, 100u, 100u));
    CHECK(sr_map_upload_config_missing(true, 1u, 0u, 100u, 200u));
    CHECK(!sr_map_upload_config_missing(true, 1u, 0u, 100u, 15200u));

    sr_mau_up_on_send(0u);
    feed("> SM: state=3 sent=7 stored=132 http=200");
    CHECK(sr_mau_up_in_flight());
    CHECK(sr_mau_up_receipt_rev() == receipts);
    feed("Connecting to WiFi.....> SM: state=1 sent=7 stored=132 http=0");
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "Connecting to WiFi") == 0);
    feed("SM: state=2 sent=7 stored=132 http=0 archived=7");
    feed("Upload OK");
    CHECK(sr_mau_up_in_flight());
    CHECK(!sr_mau_up_tally(&tally));
    CHECK(!sr_mau_up_confirmed());
    feed("SM: state=3 sent=8 stored=171 http=200 archived=8");
    CHECK(!sr_mau_up_in_flight());
    CHECK(sr_mau_up_tally(&tally) && tally.ok_n == 1u && tally.confirmed);
    CHECK(sr_mau_up_receipt_rev() == ++receipts);
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "Accepted by map") == 0);
    CHECK(strcmp(detail, "cum.dev/map") == 0);
    CHECK(sr_mau_up_confirmed());
    feed("SM: state=3 sent=8 stored=171 http=200 archived=8");
    CHECK(sr_mau_up_receipt_rev() == receipts);

    sr_mau_up_on_send(10u);
    feed("> SM: state=3 sent=8 stored=171 http=200");
    CHECK(sr_mau_up_in_flight());
    feed("SM: state=3 sent=8 stored=171 http=200 archived=8");
    CHECK(!sr_mau_up_in_flight());
    CHECK(!sr_mau_up_tally(&tally));
    CHECK(sr_mau_up_receipt_rev() == receipts);
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "No new logs") == 0);
    CHECK(!sr_mau_up_confirmed());

    sr_mau_up_on_send(20u);
    feed("SM: state=1 sent=8 stored=171 http=200");
    feed("SM: state=4 sent=8 stored=171 http=200");
    CHECK(!sr_mau_up_in_flight());
    CHECK(sr_mau_up_tally(&tally) && tally.fail_n == 1u && !tally.confirmed);
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "WiFi unavailable") == 0);
    CHECK(sr_mau_up_receipt_rev() == receipts);

    sr_mau_up_on_send(30u);
    feed("SM: state=2 sent=8 stored=171 http=200");
    feed("SM: state=5 sent=8 stored=171 http=403");
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "Upload failed") == 0);
    CHECK(!sr_mau_up_confirmed());
    CHECK(strcmp(detail, "HTTP 403") == 0);
    CHECK(sr_mau_up_receipt_rev() == receipts);

    sr_mau_up_on_send(UINT32_MAX - 150u);
    feed("SM: state=3 sent=9 stored=171 http=200 invalid");
    sr_mau_up_tick(25u);
    CHECK(sr_mau_up_in_flight());
    CHECK(sr_mau_up_receipt_rev() == receipts);
    sr_mau_up_tick(180000u);
    CHECK(!sr_mau_up_in_flight());
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "Scout timed out") == 0);
    CHECK(!sr_mau_up_confirmed());

    feed("SM: state=2 sent=8 stored=171 http=0 archived=8");
    CHECK(sr_mau_up_in_flight());
    feed("SM: state=3 sent=9 stored=171 http=200 archived=not-a-counter");
    CHECK(sr_mau_up_in_flight());
    CHECK(sr_mau_up_receipt_rev() == receipts);
    sr_mau_up_tick(2000000u);
    CHECK(sr_mau_up_in_flight());
    sr_mau_up_tick(2180000u);
    CHECK(!sr_mau_up_in_flight());

    feed("SM: state=2 sent=8 stored=171 http=0 archived=8");
    feed("SM: state=6 sent=9 stored=212 http=200 archived=8");
    CHECK(!sr_mau_up_in_flight());
    CHECK(sr_mau_up_tally(&tally) && tally.ok_n == 1u && tally.confirmed);
    CHECK(sr_mau_up_receipt_rev() == ++receipts);
    sr_mau_up_lines(0u, title, detail);
    CHECK(strcmp(title, "Accepted by map") == 0);
    CHECK(strcmp(detail, "Scout archive error") == 0);
    CHECK(sr_mau_up_confirmed());
    return sr_test_failures;
}
