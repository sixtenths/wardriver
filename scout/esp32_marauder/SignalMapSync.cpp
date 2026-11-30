#include "configs.h"
#include "SignalMapSync.h"
#if defined(MARAUDER_C5) && defined(HAS_SD)
#include "SignalMapEndpoint.h"
#include "WiFiScan.h"
#include "SDInterface.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <StreamString.h>
#include <ArduinoJson.h>
#include <mbedtls/sha256.h>
#include <time.h>
extern WiFiScan wifi_scan_obj;
extern SDInterface sd_obj;

static uint32_t lastAttempt=0, idleSince=0, sent=0, stored=0;
static uint32_t archived=0;
static int state=0, httpCode=0;
static bool requested=false;

static const char* const archiveRoot="/Uploaded";

static String readMarker(const String& path, size_t maxSize) {
    File file=SD.open(path,FILE_READ);
    if(!file) return String();
    String content;
    uint8_t buffer[256];
    size_t size=file.size();
    if(size<=maxSize && size<sizeof(buffer) && file.read(buffer,size)==size) {
        buffer[size]=0;
        content=reinterpret_cast<const char*>(buffer);
    }
    file.close();
    return content;
}

static bool writeMarker(const String& path, const String& content) {
    File file=SD.open(path,FILE_WRITE);
    if(!file) return false;
    size_t written=file.print(content);
    file.flush();
    file.close();
    return written==content.length() && readMarker(path,content.length())==content;
}

// The receipt lives in the archive before any source files move. Keep the
// original log in the root until its sidecars move so its name isn't reused.
static String findArchive(const String& path, const String& digest, bool create) {
    if(!SD.exists(archiveRoot) && (!create || !SD.mkdir(archiveRoot))) return String();
    const String prefix=String(archiveRoot)+"/"+digest;
    const String receipt=digest+"\n"+path.substring(1)+"\n";
    for(unsigned int slot=0;slot<100;slot++) {
        const String directory=slot?prefix+"-"+slot:prefix;
        if(!SD.exists(directory)) {
            if(!create || !SD.mkdir(directory)) return String();
        }
        if(SD.exists(directory+path)) continue;
        const String marker=directory+"/.accepted";
        if(SD.exists(marker)) {
            if(readMarker(marker,receipt.length())==receipt) return directory;
            continue;
        }
        if(!create) continue;
        const String temporary=marker+".tmp";
        if(!writeMarker(temporary,receipt) || !SD.rename(temporary,marker)) return String();
        return directory;
    }
    return String();
}

static bool archiveLog(const String& path, const String& directory) {
    if(directory.isEmpty()) return false;
    const String destination=directory+path;
    if(SD.exists(destination)) return false;
    for(const char* extension : {".wigle", ".wdg", ".signalmap"}) {
        const String sidecar=path+extension;
        if(SD.exists(sidecar) &&
            (SD.exists(directory+sidecar) || !SD.rename(sidecar,directory+sidecar))) return false;
    }
    if(!SD.rename(path,destination)) return false;
    archived++;
    Serial.printf("SM archived: %s\n",destination.c_str());
    return true;
}

static String digestFile(File& file) {
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    mbedtls_sha256_starts(&context,0);
    uint8_t block[1024], digest[32];
    const size_t size=file.size();
    size_t remaining=size;
    while(remaining) {
        size_t wanted=remaining<sizeof(block)?remaining:sizeof(block);
        size_t count=file.read(block,wanted);
        if(!count || count>wanted) break;
        mbedtls_sha256_update(&context,block,count);
        remaining-=count;
        delay(0);
    }
    mbedtls_sha256_finish(&context,digest);
    mbedtls_sha256_free(&context);
    if(remaining || !file.seek(0)) return String();
    char hex[65];
    for(size_t i=0;i<32;i++) sprintf(hex+2*i,"%02x",digest[i]);
    hex[64]=0;
    return String(hex);
}

void signalmapSyncStatus() {
    Serial.printf("SM: state=%d sent=%lu stored=%lu http=%d archived=%lu\n",state,(unsigned long)sent,
                  (unsigned long)stored,httpCode,(unsigned long)archived);
}

static bool signalmapClockReady(uint32_t now) {
    if(time(nullptr) > 1700000000) return true;
    static uint32_t syncStarted = 0;
    if(!syncStarted) {
        configTime(0, 0, "pool.ntp.org", "time.google.com");
        syncStarted = now;
    }
    if(now - syncStarted < 15000) {
        // Report idle while waiting for SNTP, and retry the saved log in three seconds.
        lastAttempt = now - 57000;
        state = 0;
        signalmapSyncStatus();
    } else {
        state = 5;
        Serial.println(F("SM: clock unavailable for HTTPS"));
        signalmapSyncStatus();
    }
    return false;
}

class UploadReceipt : public StreamString {
public:
    static constexpr size_t Limit = 2048;

    size_t write(const uint8_t* data, size_t size) override {
        if(size > Limit - length()) return 0;
        return StreamString::write(data, size);
    }

    size_t write(uint8_t byte) override {
        return write(&byte, 1);
    }
};

void signalmapSyncRequest() { requested=signalmapEndpoint::configured; signalmapSyncStatus(); }

void signalmapSyncTick() {
    if(!signalmapEndpoint::configured) return;
    uint32_t moment=millis();
    static const uint32_t firstTick = moment;
    static bool surveyedSinceBoot = false;
    const auto mode = wifi_scan_obj.currentScanMode;
    if(mode==WIFI_SCAN_WAR_DRIVE) surveyedSinceBoot=true;
    bool idle=mode==WIFI_SCAN_OFF || mode==WIFI_CONNECTED;
    if(!idle) { idleSince=0; return; }
    if(!idleSince) idleSince=moment;
    // Give the Flipper time to resume a survey after a Scout reset before using the radio.
    if(!requested && !surveyedSinceBoot && moment-firstTick<10000u) return;
    if(moment-idleSince<3000 || (!requested && lastAttempt && moment-lastAttempt<60000)) return;
    requested=false;lastAttempt=moment;
    if(!sd_obj.supported) { state=6; signalmapSyncStatus(); return; }
    File root=SD.open("/");
    if(!root) { state=6; signalmapSyncStatus(); return; }
    String path,digest,archive;
    bool invalidLog=false;
    File entry=root.openNextFile();
    while(entry) {
        String name=entry.name();
        if(!entry.isDirectory() && (name.startsWith("wardrive_") || name.startsWith("wigle-")) &&
           (name.endsWith(".log") || name.endsWith(".csv")) && entry.size()>200 && entry.size()<8*1024*1024) {
            entry.seek(entry.size()-1);
            bool complete=entry.read()=='\n';
            entry.seek(0);
            if(!complete) { invalidLog=true;entry.close();entry=root.openNextFile();continue; }
            String candidate=String("/")+name;
            String hash=digestFile(entry);
            if(hash.isEmpty()) { invalidLog=true;entry.close();entry=root.openNextFile();continue; }
            archive=findArchive(candidate,hash,false);
            String previous=readMarker(candidate+".signalmap",64);
            if(!archive.isEmpty() || hash!=previous) { path=candidate;digest=hash;entry.close();break; }
        }
        entry.close();entry=root.openNextFile();
    }
    root.close();
    if(!path.length()) { state=invalidLog?6:(sent || archived?3:0);signalmapSyncStatus();return; }
    if(!archive.isEmpty()) {
        bool moved=archiveLog(path,archive);
        state=moved?3:6;
        if(moved) lastAttempt=millis()-59000;
        signalmapSyncStatus();
        return;
    }
    httpCode=0;
    if(WiFi.status()!=WL_CONNECTED) {
        const auto previousMode = wifi_scan_obj.currentScanMode;
        state=1;signalmapSyncStatus();
        const bool connected = wifi_scan_obj.joinSavedWiFi(false);
        // The automatic join needs the network, not the manual CLI's connected mode.
        if(previousMode==WIFI_SCAN_OFF && wifi_scan_obj.currentScanMode==WIFI_CONNECTED)
            wifi_scan_obj.currentScanMode=WIFI_SCAN_OFF;
        if(!connected) { state=4;signalmapSyncStatus();return; }
    }
    if(!signalmapClockReady(millis())) return;
    File log=SD.open(path,FILE_READ);
    if(!log) { state=6;signalmapSyncStatus();return; }
    log.seek(log.size()-1);
    if(log.read()!='\n') { log.close();state=6;signalmapSyncStatus();return; }
    log.seek(0);
    state=2;signalmapSyncStatus();
    WiFiClientSecure tlsClient;
    tlsClient.setCACert(SIGNALMAP_ROOT_CA);
    tlsClient.setHandshakeTimeout(12);
    HTTPClient http;
    http.setConnectTimeout(10000);
    http.setTimeout(60000);
    http.setReuse(false);
    http.setUserAgent("SignalMap-Scout/1.0");
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    UploadReceipt response;
    bool receiptRead = false;
    if(http.begin(tlsClient, SIGNALMAP_SERVER)) {
        http.addHeader("Content-Type","text/csv");
        http.addHeader("Accept", "application/json");
        http.addHeader("Authorization",String("Bearer ")+SIGNALMAP_UPLOAD_TOKEN);
        http.addHeader("X-Filename",path.substring(1));
        http.addHeader("X-Device-ID",String("Scout-")+WiFi.macAddress());
        httpCode=http.sendRequest("POST",&log,log.size());
        const int size = http.getSize();
        if(httpCode == 200 && size <= static_cast<int>(UploadReceipt::Limit)) {
            receiptRead = http.writeToStream(&response) > 0;
        }
    }
    http.end();
    log.close();
    DynamicJsonDocument result(2048);
    const String filename=path.substring(1);
    bool complete=receiptRead && !deserializeJson(result,response.c_str(),response.length()) &&
                  result["ok"]==true && result["status"]=="complete" &&
                  filename==(result["file"]|"");
    int readings=result["readings"]|0;
    const char* id=result["id"]|"";
    if(complete && *id && readings>0 && result["skipped"].isNull()) {
        sent++;stored+=readings;
        archive=findArchive(path,digest,true);
        bool moved=archiveLog(path,archive);
        state=moved?3:6;
        signalmapSyncStatus();
        // Drain completed logs one per second. Repeated posts are server-idempotent.
        if(moved) lastAttempt=millis()-59000;
    } else {
        if(complete && result["skipped"]=="invalid log") {
            // Skip this rejected content on later polls but retain the original.
            if(writeMarker(path+".signalmap",digest)) lastAttempt=millis()-59000;
        }
        state=5;
        signalmapSyncStatus();
    }
}
#else
void signalmapSyncTick() {}
void signalmapSyncRequest() {}
void signalmapSyncStatus() {}
#endif
