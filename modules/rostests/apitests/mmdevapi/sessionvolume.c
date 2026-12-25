/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     What the volumes of a session, a channel and a stream do to the sound
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#define COBJMACROS
#include <apitest.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <math.h>

#define BUFFER_DURATION 2000000

/* Not the same session: Windows applies the volume of its session to a loopback recording too */
static const GUID PlayerSession = {0x5f0e5cb1, 0x3b0e, 0x4d5b, {0x9a, 0x51, 0x2f, 0x7a, 0x60, 0x1c, 0x44, 0x01}};
static const GUID RecorderSession = {0x5f0e5cb1, 0x3b0e, 0x4d5b, {0x9a, 0x51, 0x2f, 0x7a, 0x60, 0x1c, 0x44, 0x02}};

static IAudioClient *Player, *Recorder;
static IAudioRenderClient *Render;
static IAudioCaptureClient *Capture;
static WAVEFORMATEX *Format;
static UINT32 BufferFrames;

static void Fill(void)
{
    UINT32 Padding, Frames, i;
    float *Samples;

    if (FAILED(IAudioClient_GetCurrentPadding(Player, &Padding)))
        return;
    Frames = BufferFrames - Padding;
    if (!Frames || FAILED(IAudioRenderClient_GetBuffer(Render, Frames, (BYTE **)&Samples)))
        return;
    /* A square wave of 1000 Hz or less has its peak in every period */
    for (i = 0; i < Frames * Format->nChannels; ++i)
        Samples[i] = (i / Format->nChannels / 24) % 2 ? 0.5f : -0.5f;
    IAudioRenderClient_ReleaseBuffer(Render, Frames, 0);
}

/* The mean level of the first two channels, half a second after a change */
static void Listen(float Level[2])
{
    DWORD Start = GetTickCount(), Flags;
    double Sum[2] = {0.0, 0.0};
    UINT32 Frames, i, Count = 0;
    float *Samples;

    while (GetTickCount() - Start < 800)
    {
        Fill();
        Sleep(5);
        while (IAudioCaptureClient_GetBuffer(Capture, (BYTE **)&Samples, &Frames, &Flags, NULL, NULL) == S_OK)
        {
            for (i = 0; i < Frames && GetTickCount() - Start >= 500; ++i, ++Count)
            {
                Sum[0] += fabs(Samples[i * Format->nChannels]);
                Sum[1] += fabs(Samples[i * Format->nChannels + 1]);
            }
            IAudioCaptureClient_ReleaseBuffer(Capture, Frames);
        }
    }
    Level[0] = Count ? (float)(Sum[0] / Count) : -1.0f;
    Level[1] = Count ? (float)(Sum[1] / Count) : -1.0f;
}

static void Expect(const char *What, float Left, float Right)
{
    float Level[2];

    Listen(Level);
    ok(fabs(Level[0] - Left) < 0.02 && fabs(Level[1] - Right) < 0.02,
       "%s: heard %.3f %.3f, expected %.3f %.3f\n", What, Level[0], Level[1], Left, Right);
}

static BOOL OpenBoth(IMMDevice *Device)
{
    WAVEFORMATEXTENSIBLE *Extended;
    HRESULT hr;

    hr = IMMDevice_Activate(Device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&Player);
    ok_hr(hr, S_OK);
    hr = IMMDevice_Activate(Device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&Recorder);
    ok_hr(hr, S_OK);
    if (!Player || !Recorder || FAILED(IAudioClient_GetMixFormat(Player, &Format)))
        return FALSE;

    Extended = (WAVEFORMATEXTENSIBLE *)Format;
    if (Format->nChannels < 2 || Format->wBitsPerSample != 32 ||
        Format->wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
        !IsEqualGUID(&Extended->SubFormat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
    {
        skip("The mix format is not float with two channels or more\n");
        return FALSE;
    }

    hr = IAudioClient_Initialize(Player, AUDCLNT_SHAREMODE_SHARED, 0, BUFFER_DURATION, 0, Format, &PlayerSession);
    ok_hr(hr, S_OK);
    if (FAILED(hr))
        return FALSE;
    hr = IAudioClient_Initialize(Recorder, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                                 BUFFER_DURATION, 0, Format, &RecorderSession);
    ok_hr(hr, S_OK);
    if (FAILED(hr))
        return FALSE;

    ok_hr(IAudioClient_GetBufferSize(Player, &BufferFrames), S_OK);
    ok_hr(IAudioClient_GetService(Player, &IID_IAudioRenderClient, (void **)&Render), S_OK);
    ok_hr(IAudioClient_GetService(Recorder, &IID_IAudioCaptureClient, (void **)&Capture), S_OK);
    return Render && Capture;
}

static void TestVolumes(void)
{
    ISimpleAudioVolume *Session = NULL;
    IChannelAudioVolume *Channel = NULL;
    IAudioStreamVolume *Stream = NULL;

    ok_hr(IAudioClient_GetService(Player, &IID_ISimpleAudioVolume, (void **)&Session), S_OK);
    ok_hr(IAudioClient_GetService(Player, &IID_IChannelAudioVolume, (void **)&Channel), S_OK);
    ok_hr(IAudioClient_GetService(Player, &IID_IAudioStreamVolume, (void **)&Stream), S_OK);
    if (Session && Channel && Stream)
    {
        /* The system may have kept a volume of an earlier run */
        ISimpleAudioVolume_SetMute(Session, FALSE, NULL);
        ISimpleAudioVolume_SetMasterVolume(Session, 1.0f, NULL);
        Fill();
        ok_hr(IAudioClient_Start(Recorder), S_OK);
        ok_hr(IAudioClient_Start(Player), S_OK);
        Expect("full volume", 0.5f, 0.5f);

        ok_hr(ISimpleAudioVolume_SetMasterVolume(Session, 0.5f, NULL), S_OK);
        Expect("session at 0.5", 0.25f, 0.25f);
        ok_hr(ISimpleAudioVolume_SetMasterVolume(Session, 0.2f, NULL), S_OK);
        Expect("session at 0.2", 0.1f, 0.1f);
        ok_hr(ISimpleAudioVolume_SetMasterVolume(Session, 1.0f, NULL), S_OK);

        ok_hr(IChannelAudioVolume_SetChannelVolume(Channel, 0, 0.5f, NULL), S_OK);
        Expect("channel 0 at 0.5", 0.25f, 0.5f);
        ok_hr(IAudioStreamVolume_SetChannelVolume(Stream, 1, 0.5f), S_OK);
        Expect("channel 0 and channel 1 of the stream at 0.5", 0.25f, 0.25f);
        ok_hr(ISimpleAudioVolume_SetMasterVolume(Session, 0.5f, NULL), S_OK);
        Expect("all three", 0.125f, 0.125f);

        ok_hr(ISimpleAudioVolume_SetMute(Session, TRUE, NULL), S_OK);
        Expect("mute", 0.0f, 0.0f);

        ISimpleAudioVolume_SetMute(Session, FALSE, NULL);
        ISimpleAudioVolume_SetMasterVolume(Session, 1.0f, NULL);
        IChannelAudioVolume_SetChannelVolume(Channel, 0, 1.0f, NULL);
        IAudioClient_Stop(Player);
        IAudioClient_Stop(Recorder);
    }
    if (Session) ISimpleAudioVolume_Release(Session);
    if (Channel) IChannelAudioVolume_Release(Channel);
    if (Stream) IAudioStreamVolume_Release(Stream);
}

START_TEST(sessionvolume)
{
    IMMDeviceEnumerator *Enumerator = NULL;
    IMMDevice *Device = NULL;
    HRESULT hr;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    ok(SUCCEEDED(hr), "CoInitializeEx: 0x%08lx\n", hr);
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER, &IID_IMMDeviceEnumerator,
                          (void **)&Enumerator);
    if (SUCCEEDED(hr))
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(Enumerator, eRender, eConsole, &Device);
    if (FAILED(hr))
        skip("No playback device: 0x%08lx\n", hr);
    else if (OpenBoth(Device))
        TestVolumes();

    if (Render) IAudioRenderClient_Release(Render);
    if (Capture) IAudioCaptureClient_Release(Capture);
    if (Player) IAudioClient_Release(Player);
    if (Recorder) IAudioClient_Release(Recorder);
    CoTaskMemFree(Format);
    if (Device) IMMDevice_Release(Device);
    if (Enumerator) IMMDeviceEnumerator_Release(Enumerator);
    CoUninitialize();
}
