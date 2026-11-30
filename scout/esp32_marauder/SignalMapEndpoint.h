#pragma once

#if __has_include("SignalMapEndpoint.config.h")
#include "SignalMapEndpoint.config.h"
#endif

#ifndef SIGNALMAP_SERVER
#define SIGNALMAP_SERVER ""
#endif

#ifndef SIGNALMAP_UPLOAD_TOKEN
#define SIGNALMAP_UPLOAD_TOKEN ""
#endif

#ifndef SIGNALMAP_ROOT_CA
#define SIGNALMAP_ROOT_CA ""
#endif

namespace signalmapEndpoint {
constexpr bool startsWith(const char* value, const char* prefix) {
    return !*prefix || (*value == *prefix && startsWith(value + 1, prefix + 1));
}

constexpr bool hasServer = SIGNALMAP_SERVER[0] != '\0';
constexpr bool hasToken = SIGNALMAP_UPLOAD_TOKEN[0] != '\0' &&
                          !startsWith(SIGNALMAP_UPLOAD_TOKEN, "replace-with-");
constexpr bool configured = hasServer && hasToken;

static_assert(hasServer == hasToken, "Configure both the SignalMap URL and device token.");
static_assert(!configured || startsWith(SIGNALMAP_SERVER, "https://"),
              "SignalMap requires an HTTPS upload URL.");
static_assert(!configured || SIGNALMAP_ROOT_CA[0] != '\0',
              "Configure the trusted SignalMap TLS root certificate.");
}
