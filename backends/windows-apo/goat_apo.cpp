/*
 * GOAT Equalizer — Native Windows Audio Processing Object (APO)
 *
 * Pure Win32 COM implementation (zero ATL/MFC dependencies) wrapping the
 * pure ISO C11 DSP core (goat_dsp) and wait-free Shared Memory IPC (goat_ipc).
 *
 * Zero-hook, anti-cheat safe (runs inside Windows Audio Graph / audiodg.exe),
 * ~0-2 ms system latency.
 */

#define WIN32_LEAN_AND_MEAN
#include <initguid.h>
#include <windows.h>
#include <unknwn.h>
#include <audioclient.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <mmdeviceapi.h>
#include <ks.h>
#include <ksmedia.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

extern "C" {
#include "goat_dsp.h"
#include "goat_ipc.h"
}

#include "goat_apo_guids.h"

static HMODULE g_hModule = nullptr;
static std::atomic<long> g_dllRefCount{0};

/* Static registration structure with 5 supported APO interfaces */
struct GoatApoRegProps {
    CLSID clsid;
    APO_FLAG Flags;
    WCHAR szFriendlyName[256];
    WCHAR szCopyrightInfo[256];
    UINT32 u32MajorVersion;
    UINT32 u32MinorVersion;
    UINT32 u32MinInputConnections;
    UINT32 u32MaxInputConnections;
    UINT32 u32MinOutputConnections;
    UINT32 u32MaxOutputConnections;
    UINT32 u32MaxInstances;
    UINT32 u32NumAPOInterfaces;
    IID iidAPOInterfaceList[5];
};

static void apo_diag_log(const char* msg) {
    FILE* f = fopen("C:\\ProgramData\\GoatEqualizer\\apo.log", "a");
    if (f) {
        fprintf(f, "[GOAT-APO] %s\n", msg);
        fclose(f);
    }
}

static void format_guid_a(REFIID id, char out[48]) {
    snprintf(
        out, 48,
        "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
        static_cast<unsigned long>(id.Data1), id.Data2, id.Data3,
        id.Data4[0], id.Data4[1], id.Data4[2], id.Data4[3],
        id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]
    );
}

static GoatApoRegProps make_reg_props() {
    GoatApoRegProps p{};
    p.clsid = CLSID_GoatEqualizerAPO;
    p.Flags = static_cast<APO_FLAG>(
        APO_FLAG_INPLACE |
        APO_FLAG_SAMPLESPERFRAME_MUST_MATCH |
        APO_FLAG_FRAMESPERSECOND_MUST_MATCH |
        APO_FLAG_BITSPERSAMPLE_MUST_MATCH
    );
    wcscpy_s(p.szFriendlyName, GOAT_APO_FRIENDLY_NAME);
    wcscpy_s(p.szCopyrightInfo, L"Copyright (c) GOAT Equalizer");
    p.u32MajorVersion = 1;
    p.u32MinorVersion = 0;
    p.u32MinInputConnections = 1;
    p.u32MaxInputConnections = 1;
    p.u32MinOutputConnections = 1;
    p.u32MaxOutputConnections = 1;
    p.u32MaxInstances = 0xFFFFFFFFu;
    p.u32NumAPOInterfaces = 1;
    p.iidAPOInterfaceList[0] = __uuidof(IAudioProcessingObject);
    return p;
}

static const GoatApoRegProps g_regProps = make_reg_props();

/* Minimal IAudioMediaType implementation for format negotiation (zero ATL) */
class GoatAudioMediaType final : public IAudioMediaType {
public:
    explicit GoatAudioMediaType(const UNCOMPRESSEDAUDIOFORMAT& fmt)
        : m_refCount(1)
        , m_uaf(fmt)
    {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        std::memset(&m_wfx, 0, sizeof(m_wfx));
        m_wfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        m_wfx.Format.nChannels = static_cast<WORD>(fmt.dwSamplesPerFrame);
        m_wfx.Format.nSamplesPerSec = static_cast<DWORD>(fmt.fFramesPerSecond + 0.5f);
        m_wfx.Format.wBitsPerSample = static_cast<WORD>(fmt.dwBytesPerSampleContainer * 8);
        m_wfx.Format.nBlockAlign = static_cast<WORD>(m_wfx.Format.nChannels * fmt.dwBytesPerSampleContainer);
        m_wfx.Format.nAvgBytesPerSec = m_wfx.Format.nSamplesPerSec * m_wfx.Format.nBlockAlign;
        m_wfx.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        m_wfx.Samples.wValidBitsPerSample = static_cast<WORD>(fmt.dwValidBitsPerSample);
        m_wfx.dwChannelMask = fmt.dwChannelMask ? fmt.dwChannelMask : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
        m_wfx.SubFormat = fmt.guidFormatType;
    }

    ~GoatAudioMediaType() {
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHOD(QueryInterface)(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IAudioMediaType)) {
            *ppv = static_cast<IAudioMediaType*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHOD_(ULONG, AddRef)() override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    STDMETHOD_(ULONG, Release)() override {
        long r = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }

    STDMETHOD(IsCompressedFormat)(BOOL* pfCompressed) override {
        if (!pfCompressed) return E_POINTER;
        *pfCompressed = FALSE;
        return S_OK;
    }

    STDMETHOD(IsEqual)(IAudioMediaType* pIAudioType, DWORD* pdwFlags) override {
        if (!pIAudioType || !pdwFlags) return E_POINTER;
        UNCOMPRESSEDAUDIOFORMAT other{};
        HRESULT hr = pIAudioType->GetUncompressedAudioFormat(&other);
        if (FAILED(hr)) return hr;
        DWORD f = 0;
        if (other.guidFormatType == m_uaf.guidFormatType) f |= AUDIOMEDIATYPE_EQUAL_FORMAT_TYPES;
        if (other.dwSamplesPerFrame == m_uaf.dwSamplesPerFrame &&
            other.dwBytesPerSampleContainer == m_uaf.dwBytesPerSampleContainer &&
            other.dwValidBitsPerSample == m_uaf.dwValidBitsPerSample &&
            other.fFramesPerSecond == m_uaf.fFramesPerSecond) {
            f |= AUDIOMEDIATYPE_EQUAL_FORMAT_DATA;
        }
        *pdwFlags = f;
        return S_OK;
    }

    STDMETHOD_(const WAVEFORMATEX*, GetAudioFormat)() override {
        return reinterpret_cast<const WAVEFORMATEX*>(&m_wfx);
    }

    STDMETHOD(GetUncompressedAudioFormat)(UNCOMPRESSEDAUDIOFORMAT* pUncompressedAudioFormat) override {
        if (!pUncompressedAudioFormat) return E_POINTER;
        *pUncompressedAudioFormat = m_uaf;
        return S_OK;
    }

private:
    std::atomic<long> m_refCount;
    UNCOMPRESSEDAUDIOFORMAT m_uaf;
    WAVEFORMATEXTENSIBLE m_wfx;
};

class GoatEqualizerAPO final
    : public IAudioProcessingObject
    , public IAudioProcessingObjectRT
    , public IAudioProcessingObjectConfiguration
    , public IAudioSystemEffects2
{
public:
    /* Non-delegating IUnknown to support COM aggregation (required by Windows Audio Engine!) */
    struct NonDelegatingUnknown final : public IUnknown {
        GoatEqualizerAPO* owner;
        STDMETHOD(QueryInterface)(REFIID riid, void** ppv) override {
            return owner->NonDelegatingQueryInterface(riid, ppv);
        }
        STDMETHOD_(ULONG, AddRef)() override {
            return owner->NonDelegatingAddRef();
        }
        STDMETHOD_(ULONG, Release)() override {
            return owner->NonDelegatingRelease();
        }
    };

    explicit GoatEqualizerAPO(IUnknown* pUnkOuter = nullptr)
        : m_refCount(1)
        , m_locked(false)
        , m_channels(2)
        , m_sampleRate(48000.0)
        , m_shmOpen(false)
        , m_lastSeq(0)
        , m_ftm(nullptr)
    {
        m_nonDelegating.owner = this;
        m_outer = pUnkOuter ? pUnkOuter : static_cast<IUnknown*>(&m_nonDelegating);
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        std::memset(&m_dsp, 0, sizeof(m_dsp));
        std::memset(&m_shm, 0, sizeof(m_shm));
        std::memset(m_endpointGuid, 0, sizeof(m_endpointGuid));
        std::memset(m_targetGuid, 0, sizeof(m_targetGuid));
        goat_chain_init(&m_dsp, 48000.0);
        CoCreateFreeThreadedMarshaler(m_outer, &m_ftm);
    }

    ~GoatEqualizerAPO() {
        if (m_ftm) {
            m_ftm->Release();
            m_ftm = nullptr;
        }
        if (m_shmOpen) {
            goat_ipc_close(&m_shm);
            m_shmOpen = false;
        }
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    IUnknown* GetNonDelegatingUnknown() { return &m_nonDelegating; }

    HRESULT NonDelegatingQueryInterface(REFIID riid, void** ppvObject) {
        if (!ppvObject) return E_POINTER;
        *ppvObject = nullptr;

        if (riid == IID_IUnknown) {
            *ppvObject = static_cast<IUnknown*>(&m_nonDelegating);
        } else if (riid == __uuidof(IAudioProcessingObject)) {
            *ppvObject = static_cast<IAudioProcessingObject*>(this);
        } else if (riid == __uuidof(IAudioProcessingObjectRT)) {
            *ppvObject = static_cast<IAudioProcessingObjectRT*>(this);
        } else if (riid == __uuidof(IAudioProcessingObjectConfiguration)) {
            *ppvObject = static_cast<IAudioProcessingObjectConfiguration*>(this);
        } else if (riid == __uuidof(IAudioSystemEffects)) {
            *ppvObject = static_cast<IAudioSystemEffects*>(this);
        } else if (riid == __uuidof(IAudioSystemEffects2)) {
            *ppvObject = static_cast<IAudioSystemEffects2*>(this);
        } else if (riid == IID_IMarshal && m_ftm) {
            return m_ftm->QueryInterface(riid, ppvObject);
        } else {
            return E_NOINTERFACE;
        }

        reinterpret_cast<IUnknown*>(*ppvObject)->AddRef();
        return S_OK;
    }

    ULONG NonDelegatingAddRef() {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG NonDelegatingRelease() {
        long r = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (r == 0) {
            delete this;
        }
        return static_cast<ULONG>(r);
    }

    /* ---- Delegating IUnknown ---- */
    STDMETHOD(QueryInterface)(REFIID riid, void** ppvObject) override {
        return m_outer->QueryInterface(riid, ppvObject);
    }

    STDMETHOD_(ULONG, AddRef)() override {
        return m_outer->AddRef();
    }

    STDMETHOD_(ULONG, Release)() override {
        return m_outer->Release();
    }

    /* ---- IAudioProcessingObject ---- */
    STDMETHOD(Reset)() override {
        goat_chain_reset(&m_dsp);
        return S_OK;
    }

    STDMETHOD(GetLatency)(HNSTIME* pTime) override {
        if (!pTime) return E_POINTER;
        uint32_t lat_samples = goat_chain_latency_samples(&m_dsp);
        if (lat_samples == 0 || m_sampleRate <= 0.0) {
            *pTime = 0;
        } else {
            *pTime = static_cast<HNSTIME>(
                (static_cast<double>(lat_samples) / m_sampleRate) * 10000000.0
            );
        }
        return S_OK;
    }

    STDMETHOD(GetRegistrationProperties)(APO_REG_PROPERTIES** ppRegProps) override {
        if (!ppRegProps) return E_POINTER;
        auto* props = static_cast<GoatApoRegProps*>(CoTaskMemAlloc(sizeof(GoatApoRegProps)));
        if (!props) return E_OUTOFMEMORY;
        *props = g_regProps;
        *ppRegProps = reinterpret_cast<APO_REG_PROPERTIES*>(props);
        return S_OK;
    }

    STDMETHOD(Initialize)(UINT32 cbDataSize, BYTE* pbyData) override {
        /*
         * Note: APOInitBaseStruct::clsid identifies the init struct type
         * (APOInitSystemEffects / APOInitSystemEffects2 / APOInitSystemEffects3),
         * NOT CLSID_GoatEqualizerAPO! Never reject it against our own CLSID.
         */
        if (pbyData && cbDataSize >= sizeof(APOInitSystemEffects)) {
            const auto* sysFx = reinterpret_cast<const APOInitSystemEffects*>(pbyData);

            /* 1. Prefer PKEY_AudioEndpoint_GUID directly from pAPOEndpointProperties */
            if (sysFx->pAPOEndpointProperties) {
                static const PROPERTYKEY PKEY_EP_GUID = {
                    { 0x1da5d803, 0xd492, 0x4edd, { 0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e } },
                    4
                };
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(sysFx->pAPOEndpointProperties->GetValue(PKEY_EP_GUID, &pv)) &&
                    pv.vt == VT_LPWSTR && pv.pwszVal) {
                    WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, m_endpointGuid,
                                        sizeof(m_endpointGuid), nullptr, nullptr);
                    m_endpointGuid[sizeof(m_endpointGuid) - 1] = '\0';
                }
                PropVariantClear(&pv);
            }

            /* 2. Fallback: scan pDeviceCollection for the Render endpoint "{0.0.0.00000000}.{GUID}" */
            if (m_endpointGuid[0] == '\0' && sysFx->pDeviceCollection) {
                UINT count = 0;
                if (SUCCEEDED(sysFx->pDeviceCollection->GetCount(&count))) {
                    for (UINT i = 0; i < count; ++i) {
                        IMMDevice* dev = nullptr;
                        if (FAILED(sysFx->pDeviceCollection->Item(i, &dev)) || !dev) continue;
                        LPWSTR wid = nullptr;
                        if (SUCCEEDED(dev->GetId(&wid)) && wid) {
                            const WCHAR* dotBrace = wcsstr(wid, L".{");
                            if (dotBrace && wcsstr(wid, L"{0.0.0.") != nullptr) {
                                WideCharToMultiByte(CP_UTF8, 0, dotBrace + 1, -1, m_endpointGuid,
                                                    sizeof(m_endpointGuid), nullptr, nullptr);
                                m_endpointGuid[sizeof(m_endpointGuid) - 1] = '\0';
                                CoTaskMemFree(wid);
                                dev->Release();
                                break;
                            }
                            CoTaskMemFree(wid);
                        }
                        dev->Release();
                    }
                }
            }
        }
        if (!m_shmOpen) {
            if (goat_ipc_open(&m_shm, nullptr, 1) == 0) {
                m_shmOpen = true;
            }
        }
        char buf[160];
        snprintf(buf, sizeof(buf), "Initialize OK cb=%u endpoint=%s shm=%d",
                 cbDataSize, m_endpointGuid[0] ? m_endpointGuid : "(unknown)", m_shmOpen ? 1 : 0);
        apo_diag_log(buf);
        return S_OK;
    }

    STDMETHOD(IsInputFormatSupported)(
        IAudioMediaType* pOppositeFormat,
        IAudioMediaType* pRequestedInputFormat,
        IAudioMediaType** ppSupportedInputFormat
    ) override {
        if (!pRequestedInputFormat) return E_POINTER;
        if (ppSupportedInputFormat) *ppSupportedInputFormat = nullptr;

        UNCOMPRESSEDAUDIOFORMAT fmt{};
        HRESULT hr = pRequestedInputFormat->GetUncompressedAudioFormat(&fmt);
        if (FAILED(hr)) return hr;

        bool formatOk = (fmt.guidFormatType == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) &&
                        (fmt.dwBytesPerSampleContainer == 4) &&
                        (fmt.dwValidBitsPerSample == 32) &&
                        (fmt.dwSamplesPerFrame >= 1 && fmt.dwSamplesPerFrame <= 8) &&
                        (fmt.fFramesPerSecond >= 8000.0f && fmt.fFramesPerSecond <= 384000.0f);

        UNCOMPRESSEDAUDIOFORMAT suggested = fmt;
        suggested.guidFormatType = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        suggested.dwBytesPerSampleContainer = 4;
        suggested.dwValidBitsPerSample = 32;

        if (pOppositeFormat) {
            UNCOMPRESSEDAUDIOFORMAT opp{};
            if (SUCCEEDED(pOppositeFormat->GetUncompressedAudioFormat(&opp))) {
                if (opp.dwSamplesPerFrame != fmt.dwSamplesPerFrame ||
                    opp.fFramesPerSecond != fmt.fFramesPerSecond) {
                    formatOk = false;
                    suggested.dwSamplesPerFrame = opp.dwSamplesPerFrame;
                    suggested.fFramesPerSecond = opp.fFramesPerSecond;
                    suggested.dwChannelMask = opp.dwChannelMask;
                }
            }
        }

        if (formatOk) {
            if (ppSupportedInputFormat) {
                *ppSupportedInputFormat = pRequestedInputFormat;
                pRequestedInputFormat->AddRef();
            }
            return S_OK;
        }

        if (suggested.dwSamplesPerFrame < 1 || suggested.dwSamplesPerFrame > 8) {
            suggested.dwSamplesPerFrame = 2;
        }
        if (suggested.fFramesPerSecond < 8000.0f || suggested.fFramesPerSecond > 384000.0f) {
            suggested.fFramesPerSecond = 48000.0f;
        }

        if (ppSupportedInputFormat) {
            auto* mt = new (std::nothrow) GoatAudioMediaType(suggested);
            if (!mt) return E_OUTOFMEMORY;
            *ppSupportedInputFormat = mt;
        }
        return S_FALSE;
    }

    STDMETHOD(IsOutputFormatSupported)(
        IAudioMediaType* pOppositeFormat,
        IAudioMediaType* pRequestedOutputFormat,
        IAudioMediaType** ppSupportedOutputFormat
    ) override {
        return IsInputFormatSupported(pOppositeFormat, pRequestedOutputFormat, ppSupportedOutputFormat);
    }

    STDMETHOD(GetInputChannelCount)(UINT32* pu32ChannelCount) override {
        if (!pu32ChannelCount) return E_POINTER;
        if (!m_locked) return APOERR_ALREADY_UNLOCKED;
        *pu32ChannelCount = m_channels;
        return S_OK;
    }

    /* ---- IAudioProcessingObjectConfiguration ---- */
    STDMETHOD(LockForProcess)(
        UINT32 u32NumInputConnections,
        APO_CONNECTION_DESCRIPTOR** ppInputConnections,
        UINT32 u32NumOutputConnections,
        APO_CONNECTION_DESCRIPTOR** ppOutputConnections
    ) override {
        if (m_locked) return APOERR_APO_LOCKED;
        if (u32NumInputConnections != 1 || u32NumOutputConnections != 1 ||
            !ppInputConnections || !ppOutputConnections ||
            !ppInputConnections[0] || !ppOutputConnections[0] ||
            !ppInputConnections[0]->pFormat || !ppOutputConnections[0]->pFormat) {
            return E_INVALIDARG;
        }

        UNCOMPRESSEDAUDIOFORMAT inFmt{};
        UNCOMPRESSEDAUDIOFORMAT outFmt{};
        HRESULT hr = ppInputConnections[0]->pFormat->GetUncompressedAudioFormat(&inFmt);
        if (FAILED(hr)) return hr;
        hr = ppOutputConnections[0]->pFormat->GetUncompressedAudioFormat(&outFmt);
        if (FAILED(hr)) return hr;

        if (inFmt.guidFormatType != KSDATAFORMAT_SUBTYPE_IEEE_FLOAT ||
            outFmt.guidFormatType != KSDATAFORMAT_SUBTYPE_IEEE_FLOAT ||
            inFmt.dwSamplesPerFrame != outFmt.dwSamplesPerFrame ||
            inFmt.fFramesPerSecond != outFmt.fFramesPerSecond) {
            return APOERR_FORMAT_NOT_SUPPORTED;
        }

        m_channels = inFmt.dwSamplesPerFrame;
        m_sampleRate = static_cast<double>(inFmt.fFramesPerSecond);
        if (m_sampleRate < 8000.0) m_sampleRate = 48000.0;

        goat_chain_init(&m_dsp, m_sampleRate);
        m_lastSeq = 0;

        if (!m_shmOpen) {
            if (goat_ipc_open(&m_shm, nullptr, 1) == 0) {
                m_shmOpen = true;
            }
        }
        if (m_shmOpen) {
            goat_chain_config_t cfg{};
            if (goat_ipc_read_config_if_changed(&m_shm, &m_lastSeq, &cfg)) {
                goat_chain_set_config(&m_dsp, &cfg);
                goat_chain_reset(&m_dsp);
            }
            goat_ipc_read_target_device(&m_shm, m_targetGuid, sizeof(m_targetGuid));
        }

        char buf[160];
        snprintf(buf, sizeof(buf), "LockForProcess OK ch=%u sr=%.0f ep=%s target=%s",
                 m_channels, m_sampleRate,
                 m_endpointGuid[0] ? m_endpointGuid : "(none)",
                 m_targetGuid[0] ? m_targetGuid : "(all)");
        apo_diag_log(buf);

        m_locked = true;
        return S_OK;
    }

    STDMETHOD(UnlockForProcess)() override {
        if (!m_locked) return APOERR_ALREADY_UNLOCKED;
        m_locked = false;
        return S_OK;
    }

    /* ---- IAudioProcessingObjectRT (Real-Time Audio Thread: ZERO allocations, ZERO locks) ---- */
    STDMETHOD_(UINT32, CalcInputFrames)(UINT32 u32OutputFrameCount) override {
        return u32OutputFrameCount;
    }

    STDMETHOD_(UINT32, CalcOutputFrames)(UINT32 u32InputFrameCount) override {
        return u32InputFrameCount;
    }

    STDMETHOD_(void, APOProcess)(
        UINT32 u32NumInputConnections,
        APO_CONNECTION_PROPERTY** ppInputConnections,
        UINT32 u32NumOutputConnections,
        APO_CONNECTION_PROPERTY** ppOutputConnections
    ) override {
        if (!m_locked || u32NumInputConnections == 0 || u32NumOutputConnections == 0 ||
            !ppInputConnections || !ppOutputConnections ||
            !ppInputConnections[0] || !ppOutputConnections[0]) {
            return;
        }

        auto* inConn = ppInputConnections[0];
        auto* outConn = ppOutputConnections[0];
        const UINT32 frames = inConn->u32ValidFrameCount;
        outConn->u32ValidFrameCount = frames;

        if (frames == 0) {
            outConn->u32BufferFlags = inConn->u32BufferFlags;
            return;
        }

        /* Wait-free config & target device poll from Shared Memory */
        if (m_shmOpen) {
            goat_chain_config_t newCfg{};
            if (goat_ipc_read_config_if_changed(&m_shm, &m_lastSeq, &newCfg)) {
                goat_chain_set_config(&m_dsp, &newCfg);
                goat_ipc_read_target_device(&m_shm, m_targetGuid, sizeof(m_targetGuid));
            }
        }

        auto* inBuf = reinterpret_cast<float*>(inConn->pBuffer);
        auto* outBuf = reinterpret_cast<float*>(outConn->pBuffer);

        if (inConn->u32BufferFlags == BUFFER_SILENT) {
            std::memset(outBuf, 0, static_cast<size_t>(frames) * m_channels * sizeof(float));
            outConn->u32BufferFlags = BUFFER_SILENT;
            return;
        }

        if (inBuf != outBuf) {
            std::memcpy(outBuf, inBuf, static_cast<size_t>(frames) * m_channels * sizeof(float));
        }

        /* If user explicitly selected a different output device, pass-through transparently */
        if (m_targetGuid[0] != '\0' && m_endpointGuid[0] != '\0' &&
            _stricmp(m_targetGuid, m_endpointGuid) != 0) {
            outConn->u32BufferFlags = BUFFER_VALID;
            return;
        }

        if (m_channels == 2) {
            goat_chain_process_interleaved_f32(&m_dsp, outBuf, frames);
            if (m_shmOpen) {
                goat_ipc_push_scope_interleaved(&m_shm, outBuf, frames);
                goat_ipc_write_telemetry(&m_shm, &m_dsp.telemetry, GOAT_BACKEND_WINDOWS_APO);
            }
        } else if (m_channels == 1) {
            float tmp[256 * 2];
            UINT32 pos = 0;
            while (pos < frames) {
                UINT32 n = frames - pos;
                if (n > 256) n = 256;
                for (UINT32 i = 0; i < n; ++i) {
                    tmp[2 * i] = outBuf[pos + i];
                    tmp[2 * i + 1] = outBuf[pos + i];
                }
                goat_chain_process_interleaved_f32(&m_dsp, tmp, n);
                for (UINT32 i = 0; i < n; ++i) {
                    outBuf[pos + i] = tmp[2 * i];
                }
                if (m_shmOpen) {
                    goat_ipc_push_scope_interleaved(&m_shm, tmp, n);
                }
                pos += n;
            }
            if (m_shmOpen) {
                goat_ipc_write_telemetry(&m_shm, &m_dsp.telemetry, GOAT_BACKEND_WINDOWS_APO);
            }
        } else if (m_channels > 2) {
            float tmp[256 * 2];
            UINT32 pos = 0;
            while (pos < frames) {
                UINT32 n = frames - pos;
                if (n > 256) n = 256;
                for (UINT32 i = 0; i < n; ++i) {
                    size_t base = static_cast<size_t>(pos + i) * m_channels;
                    tmp[2 * i] = outBuf[base];
                    tmp[2 * i + 1] = outBuf[base + 1];
                }
                goat_chain_process_interleaved_f32(&m_dsp, tmp, n);
                for (UINT32 i = 0; i < n; ++i) {
                    size_t base = static_cast<size_t>(pos + i) * m_channels;
                    outBuf[base] = tmp[2 * i];
                    outBuf[base + 1] = tmp[2 * i + 1];
                }
                if (m_shmOpen) {
                    goat_ipc_push_scope_interleaved(&m_shm, tmp, n);
                }
                pos += n;
            }
            if (m_shmOpen) {
                goat_ipc_write_telemetry(&m_shm, &m_dsp.telemetry, GOAT_BACKEND_WINDOWS_APO);
            }
        }

        outConn->u32BufferFlags = BUFFER_VALID;
    }

    /* ---- IAudioSystemEffects2 ---- */
    STDMETHOD(GetEffectsList)(LPGUID* ppEffectsIds, UINT* pcEffects, HANDLE /*Event*/) override {
        if (!ppEffectsIds || !pcEffects) return E_POINTER;
        *ppEffectsIds = nullptr;
        *pcEffects = 0;

        auto* list = static_cast<GUID*>(CoTaskMemAlloc(sizeof(GUID)));
        if (!list) return E_OUTOFMEMORY;
        list[0] = AUDIO_EFFECT_TYPE_EQUALIZER;
        *ppEffectsIds = list;
        *pcEffects = 1;
        return S_OK;
    }

private:
    std::atomic<long> m_refCount;
    bool m_locked;
    UINT32 m_channels;
    double m_sampleRate;
    goat_chain_state_t m_dsp;
    goat_ipc_handle_t m_shm;
    bool m_shmOpen;
    uint32_t m_lastSeq;
    IUnknown* m_ftm;
    NonDelegatingUnknown m_nonDelegating;
    IUnknown* m_outer;
    char m_endpointGuid[GOAT_IPC_DEVICE_ID_MAX];
    char m_targetGuid[GOAT_IPC_DEVICE_ID_MAX];
};

/* ---- COM Class Factory ---- */
class GoatApoClassFactory final : public IClassFactory {
public:
    GoatApoClassFactory() : m_refCount(1) {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
    }
    ~GoatApoClassFactory() {
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHOD(QueryInterface)(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHOD_(ULONG, AddRef)() override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    STDMETHOD_(ULONG, Release)() override {
        long r = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }

    STDMETHOD(CreateInstance)(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;

        char g[48], msg[128];
        format_guid_a(riid, g);
        snprintf(msg, sizeof(msg), "CreateInstance outer=%p riid=%s", static_cast<void*>(pUnkOuter), g);
        apo_diag_log(msg);

        if (pUnkOuter && riid != IID_IUnknown) {
            return CLASS_E_NOAGGREGATION;
        }

        auto* apo = new (std::nothrow) GoatEqualizerAPO(pUnkOuter);
        if (!apo) return E_OUTOFMEMORY;
        HRESULT hr = apo->NonDelegatingQueryInterface(riid, ppv);
        apo->NonDelegatingRelease();
        return hr;
    }

    STDMETHOD(LockServer)(BOOL fLock) override {
        if (fLock) {
            g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        } else {
            g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
        }
        return S_OK;
    }

private:
    std::atomic<long> m_refCount;
};

/* ---- Standard COM DLL Entry Points ---- */

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID /*lpvReserved*/) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return (g_dllRefCount.load(std::memory_order_acquire) == 0) ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != CLSID_GoatEqualizerAPO) return CLASS_E_CLASSNOTAVAILABLE;

    apo_diag_log("DllGetClassObject called by Audio Engine!");
    auto* factory = new (std::nothrow) GoatApoClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

static void write_reg_sz(HKEY hKey, const WCHAR* name, const WCHAR* val) {
    RegSetValueExW(
        hKey, name, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(val),
        static_cast<DWORD>((wcslen(val) + 1) * sizeof(WCHAR))
    );
}

static void write_reg_dword(HKEY hKey, const WCHAR* name, DWORD val) {
    RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
}

STDAPI DllRegisterServer() {
    WCHAR modulePath[MAX_PATH]{};
    if (GetModuleFileNameW(g_hModule, modulePath, MAX_PATH) == 0) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    /* 1. Register COM InprocServer32 */
    WCHAR clsidKeyPath[256]{};
    swprintf_s(clsidKeyPath, L"CLSID\\%s", GOAT_APO_CLSID_WSTR);

    HKEY hKey = nullptr;
    LSTATUS st = RegCreateKeyExW(HKEY_CLASSES_ROOT, clsidKeyPath, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr);
    if (st != ERROR_SUCCESS) return HRESULT_FROM_WIN32(st);

    write_reg_sz(hKey, nullptr, GOAT_APO_FRIENDLY_NAME);

    HKEY hInproc = nullptr;
    st = RegCreateKeyExW(hKey, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &hInproc, nullptr);
    if (st == ERROR_SUCCESS) {
        write_reg_sz(hInproc, nullptr, modulePath);
        write_reg_sz(hInproc, L"ThreadingModel", L"Both");
        RegCloseKey(hInproc);
    }
    RegCloseKey(hKey);

    /* 2. Register Windows AudioEngine APO properties directly (zero ATL dependency) */
    WCHAR apoKeyPath[256]{};
    swprintf_s(
        apoKeyPath,
        L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\%s",
        GOAT_APO_CLSID_WSTR
    );
    HKEY hApo = nullptr;
    st = RegCreateKeyExW(HKEY_LOCAL_MACHINE, apoKeyPath, 0, nullptr, 0, KEY_WRITE, nullptr, &hApo, nullptr);
    if (st != ERROR_SUCCESS) return HRESULT_FROM_WIN32(st);

    write_reg_sz(hApo, L"FriendlyName", g_regProps.szFriendlyName);
    write_reg_sz(hApo, L"Copyright", g_regProps.szCopyrightInfo);
    write_reg_dword(hApo, L"MajorVersion", g_regProps.u32MajorVersion);
    write_reg_dword(hApo, L"MinorVersion", g_regProps.u32MinorVersion);
    write_reg_dword(hApo, L"Flags", static_cast<DWORD>(g_regProps.Flags));
    write_reg_dword(hApo, L"MinInputConnections", g_regProps.u32MinInputConnections);
    write_reg_dword(hApo, L"MaxInputConnections", g_regProps.u32MaxInputConnections);
    write_reg_dword(hApo, L"MinOutputConnections", g_regProps.u32MinOutputConnections);
    write_reg_dword(hApo, L"MaxOutputConnections", g_regProps.u32MaxOutputConnections);
    write_reg_dword(hApo, L"MaxInstances", g_regProps.u32MaxInstances);
    write_reg_dword(hApo, L"NumAPOInterfaces", g_regProps.u32NumAPOInterfaces);

    for (UINT32 i = 0; i < g_regProps.u32NumAPOInterfaces; ++i) {
        WCHAR valName[32]{};
        WCHAR iidStr[64]{};
        swprintf_s(valName, L"APOInterface%u", i);
        StringFromGUID2(g_regProps.iidAPOInterfaceList[i], iidStr, 64);
        write_reg_sz(hApo, valName, iidStr);
    }
    RegCloseKey(hApo);

    return S_OK;
}

STDAPI DllUnregisterServer() {
    WCHAR keyPath[256]{};
    swprintf_s(keyPath, L"CLSID\\%s", GOAT_APO_CLSID_WSTR);
    RegDeleteTreeW(HKEY_CLASSES_ROOT, keyPath);

    swprintf_s(
        keyPath,
        L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\%s",
        GOAT_APO_CLSID_WSTR
    );
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, keyPath);
    return S_OK;
}
