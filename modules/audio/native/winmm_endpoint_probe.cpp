/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "winmm_endpoint_probe.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <audioclient.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace modem_modules
{
namespace
{

using modem_app::terminal::AudioEncoding;
using modem_app::terminal::AudioFormat;

// Endpoint ID Strings (Microsoft Core Audio): a WinMM device maps to its
// MMDevice endpoint through these driver queries. The constants live in the
// driver kit's mmddk.h; their documented values are DRV_RESERVED (0x0800)
// plus 17 and 18.
constexpr UINT drv_query_function_instance_id = 0x0800U + 17U;
constexpr UINT drv_query_function_instance_id_size = 0x0800U + 18U;

constexpr GUID pcm_subformat{0x00000001UL, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID float_subformat{0x00000003UL, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

// Releases one COM pointer at scope end; nothing is shared across calls.
template <typename Interface> struct ComReleaser
{
    Interface* pointer{};

    ~ComReleaser() noexcept
    {
        if (pointer != nullptr)
        {
            pointer->Release();
        }
    }
};

[[nodiscard]] WAVEFORMATEXTENSIBLE make_extensible(const AudioFormat& format) noexcept
{
    WAVEFORMATEXTENSIBLE extensible{};
    extensible.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    extensible.Format.nChannels = format.channels;
    extensible.Format.nSamplesPerSec = format.sample_rate_hz;
    extensible.Format.wBitsPerSample = format.container_bits;
    extensible.Format.nBlockAlign = static_cast<WORD>(bytes_per_frame(format));
    extensible.Format.nAvgBytesPerSec = format.sample_rate_hz * extensible.Format.nBlockAlign;
    extensible.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    extensible.Samples.wValidBitsPerSample = format.valid_bits;
    extensible.dwChannelMask = format.channels == 1U ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    extensible.SubFormat = format.encoding == AudioEncoding::ieee_float ? float_subformat : pcm_subformat;
    return extensible;
}

// Some drivers answer the plain WAVEFORMATEX shape and refuse the extensible
// one for the same format, and vice versa (Device Formats doc): full-container
// mono/stereo tries both and accepts either.
[[nodiscard]] WAVEFORMATEX make_plain(const AudioFormat& format) noexcept
{
    WAVEFORMATEX plain{};
    plain.wFormatTag = format.encoding == AudioEncoding::ieee_float ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
    plain.nChannels = format.channels;
    plain.nSamplesPerSec = format.sample_rate_hz;
    plain.wBitsPerSample = format.container_bits;
    plain.nBlockAlign = static_cast<WORD>(bytes_per_frame(format));
    plain.nAvgBytesPerSec = format.sample_rate_hz * plain.nBlockAlign;
    return plain;
}

[[nodiscard]] bool explicitly_unsupported(HRESULT answer) noexcept
{
    return answer == S_FALSE || answer == AUDCLNT_E_UNSUPPORTED_FORMAT;
}

[[nodiscard]] capability::ProbeAnswer check_shared_device_format(IMMDevice& device, const AudioFormat& format) noexcept
{
    ComReleaser<IPropertyStore> properties{};
    if (FAILED(device.OpenPropertyStore(STGM_READ, &properties.pointer)))
    {
        return capability::ProbeAnswer::failed;
    }

    struct PropertyValue
    {
        PROPVARIANT value{};
        ~PropertyValue() noexcept { static_cast<void>(PropVariantClear(&value)); }
    } property;
    if (FAILED(properties.pointer->GetValue(PKEY_AudioEngine_DeviceFormat, &property.value)) || property.value.vt != VT_BLOB || property.value.blob.pBlobData == nullptr)
    {
        return capability::ProbeAnswer::failed;
    }

    const auto& blob = property.value.blob;
    return winmm_detail::match_configured_shared_format(std::as_bytes(std::span<const BYTE>{blob.pBlobData, blob.cbSize}), format);
}

} // namespace

namespace winmm_detail
{

capability::ProbeAnswer match_configured_shared_format(std::span<const std::byte> blob, const AudioFormat& format) noexcept
{
    using capability::ProbeAnswer;
    if (blob.size() < sizeof(PCMWAVEFORMAT))
    {
        return ProbeAnswer::failed;
    }

    // Property blobs need not be aligned for a Windows format structure.
    WAVEFORMATEXTENSIBLE shape{};
    std::memcpy(&shape, blob.data(), std::min(blob.size(), sizeof(shape)));
    const auto& wave = shape.Format;
    auto valid_bits = wave.wBitsPerSample;
    bool floating = wave.wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (wave.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        constexpr auto extension_bytes = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        if (blob.size() < sizeof(shape) || wave.cbSize < extension_bytes || wave.cbSize > blob.size() - sizeof(WAVEFORMATEX))
        {
            return ProbeAnswer::failed;
        }
        floating = IsEqualGUID(shape.SubFormat, float_subformat);
        if (!floating && !IsEqualGUID(shape.SubFormat, pcm_subformat))
        {
            return ProbeAnswer::unsupported;
        }
        valid_bits = shape.Samples.wValidBitsPerSample;
    }
    else if (wave.wFormatTag != WAVE_FORMAT_PCM && !floating)
    {
        return ProbeAnswer::unsupported;
    }
    else if ((blob.size() < sizeof(WAVEFORMATEX) && (floating || blob.size() != sizeof(PCMWAVEFORMAT))) || (blob.size() >= sizeof(WAVEFORMATEX) && wave.cbSize > blob.size() - sizeof(WAVEFORMATEX)))
    {
        return ProbeAnswer::failed;
    }

    const auto frame_bytes = static_cast<std::uint32_t>(wave.nChannels) * (wave.wBitsPerSample / 8U);
    if (wave.nSamplesPerSec == 0U || wave.nChannels == 0U || wave.wBitsPerSample == 0U || wave.wBitsPerSample % 8U != 0U || valid_bits == 0U || valid_bits > wave.wBitsPerSample ||
        (floating && valid_bits != wave.wBitsPerSample) || wave.nBlockAlign != frame_bytes || wave.nAvgBytesPerSec != static_cast<std::uint64_t>(wave.nSamplesPerSec) * frame_bytes)
    {
        return ProbeAnswer::failed;
    }

    // The WinMM provider can express only the canonical mono/stereo layouts.
    if (wave.nChannels > 2U || wave.wBitsPerSample > 64U)
    {
        return ProbeAnswer::unsupported;
    }
    if (wave.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        const DWORD mask = wave.nChannels == 1U ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
        if (shape.dwChannelMask != mask)
        {
            return ProbeAnswer::unsupported;
        }
    }

    const auto encoding = floating ? AudioEncoding::ieee_float : (wave.wBitsPerSample == 8U ? AudioEncoding::unsigned_pcm : AudioEncoding::signed_pcm);
    const auto configured =
        canonical_format(wave.nSamplesPerSec, encoding, static_cast<std::uint8_t>(wave.wBitsPerSample), static_cast<std::uint8_t>(valid_bits), static_cast<std::uint8_t>(wave.nChannels));
    return backend_expressible(configured) && configured == format ? ProbeAnswer::supported : ProbeAnswer::unsupported;
}

} // namespace winmm_detail

capability::ProbeAnswer WinmmEndpointProbe::supports(AudioDirection direction, bool default_device, std::uint32_t winmm_device_id, const AudioFormat& format) noexcept
{
    // Own only a successful initialization; a different existing apartment is
    // tolerated and left exactly as found.
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool own_init = initialized == S_OK || initialized == S_FALSE;

    if (!own_init && initialized != RPC_E_CHANGED_MODE)
    {
        return capability::ProbeAnswer::failed;
    }

    capability::ProbeAnswer answer = capability::ProbeAnswer::failed;

    {
        ComReleaser<IMMDeviceEnumerator> enumerator{};
        ComReleaser<IMMDevice> device{};
        ComReleaser<IAudioClient> client{};

        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator.pointer))))
        {
            if (default_device)
            {
                static_cast<void>(enumerator.pointer->GetDefaultAudioEndpoint(direction == AudioDirection::capture ? eCapture : eRender, eConsole, &device.pointer));
            }
            else
            {
                // The documented WinMM-to-endpoint bridge: the device ID is
                // passed in the handle position for these driver queries.
                std::array<wchar_t, 512U> endpoint_id{};
                std::size_t id_bytes = 0U;
                const auto handle_id = static_cast<UINT_PTR>(winmm_device_id);
                const MMRESULT size_result = direction == AudioDirection::capture
                                                 ? waveInMessage(reinterpret_cast<HWAVEIN>(handle_id), drv_query_function_instance_id_size, reinterpret_cast<DWORD_PTR>(&id_bytes), 0U)
                                                 : waveOutMessage(reinterpret_cast<HWAVEOUT>(handle_id), drv_query_function_instance_id_size, reinterpret_cast<DWORD_PTR>(&id_bytes), 0U);

                if (size_result == MMSYSERR_NOERROR && id_bytes != 0U && id_bytes <= endpoint_id.size() * sizeof(wchar_t))
                {
                    const MMRESULT id_result = direction == AudioDirection::capture
                                                   ? waveInMessage(reinterpret_cast<HWAVEIN>(handle_id), drv_query_function_instance_id, reinterpret_cast<DWORD_PTR>(endpoint_id.data()), id_bytes)
                                                   : waveOutMessage(reinterpret_cast<HWAVEOUT>(handle_id), drv_query_function_instance_id, reinterpret_cast<DWORD_PTR>(endpoint_id.data()), id_bytes);

                    if (id_result == MMSYSERR_NOERROR)
                    {
                        static_cast<void>(enumerator.pointer->GetDevice(endpoint_id.data(), &device.pointer));
                    }
                }
            }
        }

        if (device.pointer != nullptr && SUCCEEDED(device.pointer->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client.pointer))))
        {
            // Activate only: never Initialize, never Start.
            const auto extensible = make_extensible(format);
            HRESULT native_answer = client.pointer->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &extensible.Format, nullptr);
            if (explicitly_unsupported(native_answer) && format.channels <= 2U && format.valid_bits == format.container_bits)
            {
                const auto plain = make_plain(format);
                native_answer = client.pointer->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &plain, nullptr);
            }

            if (native_answer == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED)
            {
                // Windows policy can disable every exclusive query while the
                // device remains usable. Require the selected endpoint's
                // configured shared device format, plus the caller's direct
                // WinMM transport check. GetMixFormat describes engine PCM.
                answer = check_shared_device_format(*device.pointer, format);
            }
            else if (native_answer == S_OK)
            {
                answer = capability::ProbeAnswer::supported;
            }
            else if (explicitly_unsupported(native_answer))
            {
                answer = capability::ProbeAnswer::unsupported;
            }
        }
    }

    if (own_init)
    {
        CoUninitialize();
    }

    return answer;
}

} // namespace modem_modules
