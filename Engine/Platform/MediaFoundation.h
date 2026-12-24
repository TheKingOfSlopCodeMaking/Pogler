#pragma once

#include <Windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include "Core/Types.h"

namespace nova {

// Windows' media library, used by AudioFile and VideoFile on the thread that owns this. Private to
// the platform module.
class MediaSession {
public:
    MediaSession() {
        // RPC_E_CHANGED_MODE: the thread already uses COM in another way, which is fine too.
        m_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        m_com = SUCCEEDED(m_result);
        if (m_com || m_result == RPC_E_CHANGED_MODE) {
            m_result = MFStartup(MF_VERSION, MFSTARTUP_LITE);
            m_started = SUCCEEDED(m_result);
        }
    }
    ~MediaSession() {
        if (m_started) {
            MFShutdown();
        }
        if (m_com) {
            CoUninitialize();
        }
    }
    MediaSession(const MediaSession&) = delete;
    MediaSession& operator=(const MediaSession&) = delete;

    [[nodiscard]] HRESULT Status() const { return m_result; }

private:
    HRESULT m_result = S_OK;
    bool m_com = false;
    bool m_started = false;
};

inline HRESULT SeekTo(IMFSourceReader& reader, f64 seconds) {
    PROPVARIANT position;
    HRESULT hr = InitPropVariantFromInt64(static_cast<LONGLONG>(seconds * 1e7), &position);
    if (SUCCEEDED(hr)) {
        hr = reader.SetCurrentPosition(GUID_NULL, position);
        PropVariantClear(&position);
    }
    return hr;
}

} // namespace nova
