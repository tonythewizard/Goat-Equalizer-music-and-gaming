#ifndef GOAT_APO_GUIDS_H
#define GOAT_APO_GUIDS_H

#include <guiddef.h>

/* {7A41E0A1-9C3B-4B7F-9A61-6F6174455131} — GOAT Equalizer System Effects APO */
static const CLSID CLSID_GoatEqualizerAPO = {
    0x7a41e0a1, 0x9c3b, 0x4b7f,
    { 0x9a, 0x61, 0x6f, 0x61, 0x74, 0x45, 0x51, 0x31 }
};

#define GOAT_APO_CLSID_WSTR L"{7A41E0A1-9C3B-4B7F-9A61-6F6174455131}"
#define GOAT_APO_FRIENDLY_NAME L"GOAT Equalizer System Effects APO"

/* Standard Windows Audio Endpoint FxProperties PKEY names */
#define GOAT_PKEY_FX_ASSOCIATION    L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},0"
#define GOAT_PKEY_FX_PREMIX_CLSID   L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1"
#define GOAT_PKEY_FX_POSTMIX_CLSID  L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},2"
#define GOAT_PKEY_FX_STREAM_CLSID   L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5"
#define GOAT_PKEY_FX_MODE_CLSID     L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},6"
#define GOAT_PKEY_FX_ENDPOINT_CLSID L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7"
#define GOAT_PKEY_FX_SFX_LIST       L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},13"
#define GOAT_PKEY_FX_MFX_LIST       L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},14"
#define GOAT_PKEY_FX_EFX_LIST       L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},15"
#define GOAT_PKEY_MFX_MODES         L"{d3993a3f-99c2-4402-b5ec-a92a0367664b},6"
#define GOAT_MODE_DEFAULT_GUID_WSTR L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}"
#define GOAT_GUID_NULL_WSTR         L"{00000000-0000-0000-0000-000000000000}"

#endif /* GOAT_APO_GUIDS_H */
