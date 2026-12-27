/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room USB Audio Class 1.0 (UAC1) Isochronous Playback Driver for CE 6.0.
 *
 * Built strictly against:
 *   - Public USB Device Class Definition for Audio Devices, Release 1.0 (UAC1)
 *   - Public Windows Embedded CE 6.0 USBD (usbdi.h) & Wave driver (wavedev.h/mmddk.h)
 *
 * Concurrency & Lifetime Safety:
 *   - BRAIN_UAC_DEV is reference-counted (UacDevAddRef / UacDevRelease).
 *   - WAV_IOControl acquires a ref under g_uacGlobalCs before touching dev, and
 *     UacPlaybackThread holds its own ref until exit. UacDeviceNotify drops the
 *     attach ref only after aborting active transfers and signaling shutdown, so
 *     dev->cs and dev memory are NEVER freed while in use.
 *   - Control transfers (SET_INTERFACE / SET_CUR) use async notification events
 *     with a bounded 1000 ms timeout and lpAbortTransfer on timeout.
 *   - Completed WAVEHDR buffers use an unbounded singly-linked list (never drops
 *     WOM_DONE notifications).
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <mmddk.h>
#include <wavedev.h>
#include <usbdi.h>
#include <usb100.h>
#pragma warning(pop)

/* UAC 1.0 public class/descriptor/request constants */
#define UAC_CLASS_AUDIO             0x01U
#define UAC_SUBCLASS_AUDIOCONTROL   0x01U
#define UAC_SUBCLASS_AUDIOSTREAMING 0x02U

#define UAC_CS_INTERFACE            0x24U
#define UAC_CS_ENDPOINT             0x25U

#define UAC_AC_OUTPUT_TERMINAL      0x03U
#define UAC_AC_FEATURE_UNIT         0x06U
#define UAC_AS_GENERAL              0x01U
#define UAC_AS_FORMAT_TYPE          0x02U
#define UAC_EP_GENERAL              0x01U

#define UAC_FORMAT_TYPE_I           0x01U
#define UAC_FORMAT_TAG_PCM          0x0001U

#define UAC_REQ_SET_CUR             0x01U
#define UAC_FU_MUTE_CONTROL         0x01U
#define UAC_EP_SAMPLING_FREQ_CTRL   0x01U

#define UAC_WAV_REG_PATH            L"Drivers\\USB\\ClientDrivers\\BrainUsbAudio\\WavDev"

/* Isochronous streaming pipeline parameters (4 slots x 8 ms = 32 ms latency) */
#define UAC_NUM_XFER_SLOTS          4U
#define UAC_FRAMES_PER_XFER         8U
#define UAC_MAX_PKT_BYTES           256U /* >= 48 kHz * 2 ch * 2 B = 192 B + margin */
#define UAC_SLOT_BUF_BYTES          (UAC_FRAMES_PER_XFER * UAC_MAX_PKT_BYTES)
#define UAC_MAX_FU_UNITS            4U
#define UAC_CTRL_TIMEOUT_MS         1000U

typedef void (CALLBACK *PFN_WAV_CALLBACK)(HDRVR hdrvr, UINT uMsg,
                                          DWORD dwUser, DWORD dwParam1, DWORD dwParam2);

typedef struct _UAC_STREAM {
    BOOL            inUse;
    BOOL            paused;
    BOOL            resetting;
    HWAVE           hWave;
    DWORD           dwCallback;
    DWORD           dwInstance;
    DWORD           sampleRate;
    WORD            channels;
    WORD            bitsPerSample;
    WORD            blockAlign;
    DWORD           bytesPlayed;
    LPWAVEHDR       pHead;
    LPWAVEHDR       pTail;
    DWORD           curOffset;
    UINT32          resampleFrac;   /* 16.16 fixed-point sample-rate phase */
    INT16           prevL;
    INT16           prevR;
} UAC_STREAM;

typedef struct _BRAIN_UAC_DEV {
    LONG            refCount;
    USB_HANDLE      hUsbDev;
    LPCUSB_FUNCS    pUsbFuncs;
    volatile LONG   connected;

    /* Parsed UAC1 topology & streaming endpoint */
    UCHAR           acIfNum;
    UCHAR           fuUnitIds[UAC_MAX_FU_UNITS];
    UINT32          fuUnitCount;

    UCHAR           asIfNum;
    UCHAR           asAltSetting;
    USB_ENDPOINT_DESCRIPTOR epDesc;
    DWORD           epMaxPktBytes;
    BOOL            epSupportsFreqCtrl;
    DWORD           devSampleRate;
    WORD            devChannels;
    WORD            devFrameBytes;

    /* Active streaming resources */
    USB_PIPE        hIsoPipe;
    BOOL            pipeActive;
    DWORD           volumeLR;       /* LOWORD=L (0..0xFFFF), HIWORD=R (0..0xFFFF) */
    DWORD           rateAccum;      /* Bresenham accumulator for 44.1 kHz framing */

    /* Dynamic WAV stream driver handle & playback worker */
    HANDLE          hWavDev;
    HANDLE          hPlayThread;
    HANDLE          hPlayEvent;
    HANDLE          hStopEvent;
    HANDLE          hCtrlDoneEvent;
    CRITICAL_SECTION cs;
    UAC_STREAM      stream;

    /* Pipelined isochronous buffers */
    USB_TRANSFER    hXfer[UAC_NUM_XFER_SLOTS];
    HANDLE          hSlotDone[UAC_NUM_XFER_SLOTS];
    DWORD           frameLens[UAC_NUM_XFER_SLOTS][UAC_FRAMES_PER_XFER];
    BYTE            slotBuf[UAC_NUM_XFER_SLOTS][UAC_SLOT_BUF_BYTES];
} BRAIN_UAC_DEV;

static CRITICAL_SECTION g_uacGlobalCs;
static BOOL             g_uacGlobalCsInit = FALSE;
static BRAIN_UAC_DEV   *g_pActiveUac = NULL;

static void UacDevAddRef(BRAIN_UAC_DEV *dev)
{
    if (dev != NULL)
    {
        InterlockedIncrement(&dev->refCount);
    }
}

static void UacDevRelease(BRAIN_UAC_DEV *dev)
{
    UINT32 i;

    if (dev == NULL)
    {
        return;
    }
    if (InterlockedDecrement(&dev->refCount) > 0)
    {
        return;
    }

    for (i = 0U; i < UAC_NUM_XFER_SLOTS; i++)
    {
        if (dev->hSlotDone[i] != NULL)
        {
            CloseHandle(dev->hSlotDone[i]);
            dev->hSlotDone[i] = NULL;
        }
    }
    if (dev->hCtrlDoneEvent != NULL) CloseHandle(dev->hCtrlDoneEvent);
    if (dev->hPlayEvent != NULL) CloseHandle(dev->hPlayEvent);
    if (dev->hStopEvent != NULL) CloseHandle(dev->hStopEvent);
    DeleteCriticalSection(&dev->cs);
    LocalFree(dev);
}

static BRAIN_UAC_DEV *AcquireActiveUacRef(void)
{
    BRAIN_UAC_DEV *dev;
    EnterCriticalSection(&g_uacGlobalCs);
    dev = g_pActiveUac;
    if (dev != NULL)
    {
        UacDevAddRef(dev);
    }
    LeaveCriticalSection(&g_uacGlobalCs);
    return dev;
}

static void NotifyWaveCallback(const UAC_STREAM *s, UINT uMsg, DWORD p1, DWORD p2)
{
    if (s != NULL && s->dwCallback != 0U)
    {
        PFN_WAV_CALLBACK pfn = (PFN_WAV_CALLBACK)s->dwCallback;
        __try
        {
            pfn((HDRVR)s->hWave, uMsg, s->dwInstance, p1, p2);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            RETAILMSG(1, (L"[USBAUDIO] WARN: callback exception (msg=%u)\r\n", uMsg));
        }
    }
}

static void NotifyCompletedList(const UAC_STREAM *snap, LPWAVEHDR compHead)
{
    while (compHead != NULL)
    {
        LPWAVEHDR next = compHead->lpNext;
        compHead->lpNext = NULL;
        NotifyWaveCallback(snap, WOM_DONE, (DWORD)compHead, 0U);
        compHead = next;
    }
}

static DWORD WINAPI UacTransferNotifyCallback(LPVOID lpvContext)
{
    HANDLE hEvt = (HANDLE)lpvContext;
    if (hEvt != NULL)
    {
        SetEvent(hEvt);
    }
    return 0;
}

static BOOL WaitAndCloseControlTransfer(BRAIN_UAC_DEV *dev, USB_TRANSFER hT)
{
    HANDLE waits[2];
    DWORD wr;
    DWORD cb = 0U, err = USB_NO_ERROR;
    BOOL ok = FALSE;

    if (hT == NULL)
    {
        return FALSE;
    }

    waits[0] = dev->hStopEvent;
    waits[1] = dev->hCtrlDoneEvent;
    wr = WaitForMultipleObjects(2, waits, FALSE, UAC_CTRL_TIMEOUT_MS);
    if (wr == (WAIT_OBJECT_0 + 1))
    {
        if (dev->pUsbFuncs->lpGetTransferStatus(hT, &cb, &err) && err == USB_NO_ERROR)
        {
            ok = TRUE;
        }
    }
    else
    {
        dev->pUsbFuncs->lpAbortTransfer(hT, 0);
    }

    dev->pUsbFuncs->lpCloseTransfer(hT);
    return ok;
}

static BOOL SendUacControlOut(BRAIN_UAC_DEV *dev, BYTE bmReqType, BYTE bRequest,
                              WORD wValue, WORD wIndex, void *data, WORD wLen)
{
    USB_DEVICE_REQUEST req;
    USB_TRANSFER hT;

    if (dev == NULL || dev->connected == 0 || dev->pUsbFuncs == NULL)
    {
        return FALSE;
    }

    req.bmRequestType = bmReqType;
    req.bRequest      = bRequest;
    req.wValue        = wValue;
    req.wIndex        = wIndex;
    req.wLength       = wLen;

    ResetEvent(dev->hCtrlDoneEvent);
    hT = dev->pUsbFuncs->lpIssueVendorTransfer(
        dev->hUsbDev,
        UacTransferNotifyCallback,
        (LPVOID)dev->hCtrlDoneEvent,
        USB_OUT_TRANSFER,
        &req, data, 0);
    return WaitAndCloseControlTransfer(dev, hT);
}

static BOOL SelectStreamingInterface(BRAIN_UAC_DEV *dev, BOOL enable)
{
    USB_TRANSFER hT;
    UCHAR alt = enable ? dev->asAltSetting : 0U;
    UINT32 u;

    if (dev == NULL || dev->connected == 0 || dev->pUsbFuncs == NULL)
    {
        return FALSE;
    }

    ResetEvent(dev->hCtrlDoneEvent);
    hT = dev->pUsbFuncs->lpSetInterface(dev->hUsbDev,
                                        UacTransferNotifyCallback,
                                        (LPVOID)dev->hCtrlDoneEvent,
                                        0, dev->asIfNum, alt);
    if (!WaitAndCloseControlTransfer(dev, hT))
    {
        if (enable)
        {
            RETAILMSG(1, (L"[USBAUDIO] ERROR: SET_INTERFACE(IF=%u Alt=%u) failed\r\n",
                          dev->asIfNum, alt));
            return FALSE;
        }
        return FALSE;
    }

    if (!enable)
    {
        return TRUE;
    }

    /* Set endpoint sampling frequency if device supports SAMPLING_FREQ_CONTROL */
    if (dev->epSupportsFreqCtrl)
    {
        BYTE freq3[3];
        freq3[0] = (BYTE)(dev->devSampleRate & 0xFFU);
        freq3[1] = (BYTE)((dev->devSampleRate >> 8) & 0xFFU);
        freq3[2] = (BYTE)((dev->devSampleRate >> 16) & 0xFFU);
        (void)SendUacControlOut(dev,
                                0x22U, /* Class | Endpoint | Host-to-Device */
                                UAC_REQ_SET_CUR,
                                (WORD)(UAC_EP_SAMPLING_FREQ_CTRL << 8),
                                (WORD)dev->epDesc.bEndpointAddress,
                                freq3, 3U);
    }

    /* Best-effort unmute playback-path Feature Units so DACs that boot muted play */
    for (u = 0U; u < dev->fuUnitCount; u++)
    {
        BYTE unmute = 0U;
        WORD wIndex = (WORD)(((WORD)dev->fuUnitIds[u] << 8) | (WORD)dev->acIfNum);
        (void)SendUacControlOut(dev,
                                0x21U, /* Class | Interface | Host-to-Device */
                                UAC_REQ_SET_CUR,
                                (WORD)(UAC_FU_MUTE_CONTROL << 8),
                                wIndex,
                                &unmute, 1U);
    }

    return TRUE;
}

static BOOL OpenAudioPipe(BRAIN_UAC_DEV *dev)
{
    if (dev->pipeActive && dev->hIsoPipe != NULL)
    {
        return TRUE;
    }
    if (dev->connected == 0)
    {
        return FALSE;
    }
    if (!SelectStreamingInterface(dev, TRUE))
    {
        return FALSE;
    }
    dev->hIsoPipe = dev->pUsbFuncs->lpOpenPipe(dev->hUsbDev, &dev->epDesc);
    if (dev->hIsoPipe == NULL)
    {
        RETAILMSG(1, (L"[USBAUDIO] ERROR: lpOpenPipe(EP=0x%02X) failed\r\n",
                      dev->epDesc.bEndpointAddress));
        (void)SelectStreamingInterface(dev, FALSE);
        return FALSE;
    }
    dev->pipeActive = TRUE;
    dev->rateAccum = 0U;
    return TRUE;
}

static void CloseAudioPipe(BRAIN_UAC_DEV *dev)
{
    UINT32 i;

    for (i = 0U; i < UAC_NUM_XFER_SLOTS; i++)
    {
        if (dev->hXfer[i] != NULL)
        {
            dev->pUsbFuncs->lpAbortTransfer(dev->hXfer[i], 0);
            dev->pUsbFuncs->lpCloseTransfer(dev->hXfer[i]);
            dev->hXfer[i] = NULL;
        }
    }
    if (dev->hIsoPipe != NULL)
    {
        dev->pUsbFuncs->lpAbortPipeTransfers(dev->hIsoPipe, 0);
        dev->pUsbFuncs->lpClosePipe(dev->hIsoPipe);
        dev->hIsoPipe = NULL;
    }
    if (dev->pipeActive)
    {
        dev->pipeActive = FALSE;
        if (dev->connected != 0)
        {
            (void)SelectStreamingInterface(dev, FALSE);
        }
    }
}

/* Append retired WAVEHDR to unbounded singly-linked completion list */
static void PushCompletedHdr(LPWAVEHDR *pHead, LPWAVEHDR *pTail, LPWAVEHDR pwh)
{
    pwh->lpNext = NULL;
    pwh->dwFlags &= ~WHDR_INQUEUE;
    pwh->dwFlags |= WHDR_DONE;
    if (*pTail != NULL)
    {
        (*pTail)->lpNext = pwh;
    }
    else
    {
        *pHead = pwh;
    }
    *pTail = pwh;
}

/* Pull one PCM stereo sample pair (L, R) from current stream queue; caller holds dev->cs */
static BOOL PullInputSample(UAC_STREAM *s, INT16 *outL, INT16 *outR,
                            LPWAVEHDR *compHead, LPWAVEHDR *compTail)
{
    while (s->pHead != NULL)
    {
        LPWAVEHDR pwh = s->pHead;
        DWORD avail = (s->curOffset < pwh->dwBufferLength)
                      ? (pwh->dwBufferLength - s->curOffset) : 0U;

        if (avail >= s->blockAlign && pwh->lpData != NULL)
        {
            const BYTE *p = (const BYTE *)pwh->lpData + s->curOffset;
            INT16 l = 0, r = 0;

            if (s->bitsPerSample == 16U)
            {
                l = (INT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
                if (s->channels >= 2U)
                {
                    r = (INT16)((UINT16)p[2] | ((UINT16)p[3] << 8));
                }
                else
                {
                    r = l;
                }
            }
            else /* 8-bit unsigned PCM */
            {
                l = (INT16)(((INT32)p[0] - 128) << 8);
                if (s->channels >= 2U)
                {
                    r = (INT16)(((INT32)p[1] - 128) << 8);
                }
                else
                {
                    r = l;
                }
            }

            s->curOffset   += s->blockAlign;
            s->bytesPlayed += s->blockAlign;
            *outL = l;
            *outR = r;

            if (s->curOffset >= pwh->dwBufferLength)
            {
                s->pHead = pwh->lpNext;
                if (s->pHead == NULL)
                {
                    s->pTail = NULL;
                }
                s->curOffset = 0U;
                PushCompletedHdr(compHead, compTail, pwh);
            }
            return TRUE;
        }

        /* Empty or truncated header: retire cleanly */
        s->pHead = pwh->lpNext;
        if (s->pHead == NULL)
        {
            s->pTail = NULL;
        }
        s->curOffset = 0U;
        PushCompletedHdr(compHead, compTail, pwh);
    }
    return FALSE;
}

/* Fill one 8-ms isochronous transfer slot with resampled + volume-scaled PCM */
static BOOL FillIsochSlot(BRAIN_UAC_DEV *dev, UINT32 slotIdx,
                          LPWAVEHDR *compHead, LPWAVEHDR *compTail)
{
    UINT32 f, i;
    BYTE *dst = dev->slotBuf[slotIdx];
    DWORD gainL = (dev->volumeLR & 0xFFFFU);
    DWORD gainR = ((dev->volumeLR >> 16) & 0xFFFFU);
    DWORD maxBytes = (dev->epMaxPktBytes < UAC_MAX_PKT_BYTES)
                     ? dev->epMaxPktBytes : UAC_MAX_PKT_BYTES;
    BOOL anyAudio = FALSE;
    UAC_STREAM *s = &dev->stream;
    UINT32 step16 = 65536U;

    if (s->inUse && !s->paused && !s->resetting &&
        s->sampleRate > 0U && dev->devSampleRate > 0U)
    {
        step16 = (UINT32)(((ULONGLONG)s->sampleRate << 16) / (ULONGLONG)dev->devSampleRate);
        if (step16 == 0U)
        {
            step16 = 1U;
        }
    }

    for (f = 0U; f < UAC_FRAMES_PER_XFER; f++)
    {
        /* Exact average sample count per 1 ms USB frame (handles 44.1 kHz cleanly) */
        DWORD samplesThisFrame = dev->devSampleRate / 1000U;
        dev->rateAccum += (dev->devSampleRate % 1000U);
        if (dev->rateAccum >= 1000U)
        {
            dev->rateAccum -= 1000U;
            samplesThisFrame++;
        }

        dev->frameLens[slotIdx][f] = samplesThisFrame * (DWORD)dev->devFrameBytes;
        if (dev->frameLens[slotIdx][f] > maxBytes)
        {
            samplesThisFrame = maxBytes / dev->devFrameBytes;
            dev->frameLens[slotIdx][f] = samplesThisFrame * (DWORD)dev->devFrameBytes;
        }

        for (i = 0U; i < samplesThisFrame; i++)
        {
            INT16 outL = 0, outR = 0;

            if (s->inUse && !s->paused && !s->resetting && s->pHead != NULL)
            {
                if (step16 == 65536U)
                {
                    if (PullInputSample(s, &outL, &outR, compHead, compTail))
                    {
                        anyAudio = TRUE;
                    }
                }
                else
                {
                    /* Zero-order hold 16.16 fixed-point sample-rate conversion */
                    BOOL dry = FALSE;
                    while (s->resampleFrac >= 65536U)
                    {
                        INT16 nl = 0, nr = 0;
                        if (!PullInputSample(s, &nl, &nr, compHead, compTail))
                        {
                            s->prevL = 0;
                            s->prevR = 0;
                            s->resampleFrac = 0U;
                            dry = TRUE;
                            break;
                        }
                        s->prevL = nl;
                        s->prevR = nr;
                        s->resampleFrac -= 65536U;
                    }
                    if (!dry)
                    {
                        outL = s->prevL;
                        outR = s->prevR;
                        s->resampleFrac += step16;
                        anyAudio = TRUE;
                    }
                }
            }

            /* Apply software L/R volume gain */
            outL = (INT16)(((INT32)outL * (INT32)gainL) >> 16);
            outR = (INT16)(((INT32)outR * (INT32)gainR) >> 16);

            if (dev->devChannels >= 2U)
            {
                *dst++ = (BYTE)(outL & 0xFF);
                *dst++ = (BYTE)((outL >> 8) & 0xFF);
                *dst++ = (BYTE)(outR & 0xFF);
                *dst++ = (BYTE)((outR >> 8) & 0xFF);
            }
            else
            {
                INT16 mono = (INT16)(((INT32)outL + (INT32)outR) >> 1);
                *dst++ = (BYTE)(mono & 0xFF);
                *dst++ = (BYTE)((mono >> 8) & 0xFF);
            }
        }
    }

    return anyAudio;
}

static DWORD WINAPI UacPlaybackThread(LPVOID lpParam)
{
    BRAIN_UAC_DEV *dev = (BRAIN_UAC_DEV *)lpParam;
    HANDLE waitIdle[2];
    UINT32 slot;

    if (dev == NULL)
    {
        return 0;
    }

    CeSetThreadPriority(GetCurrentThread(), 105);
    waitIdle[0] = dev->hStopEvent;
    waitIdle[1] = dev->hPlayEvent;

    for (;;)
    {
        DWORD wr = WaitForMultipleObjects(2, waitIdle, FALSE, INFINITE);
        if (wr == WAIT_OBJECT_0 || dev->connected == 0)
        {
            break;
        }

        EnterCriticalSection(&dev->cs);
        if (!dev->stream.inUse || dev->stream.paused ||
            dev->stream.resetting || dev->stream.pHead == NULL)
        {
            LeaveCriticalSection(&dev->cs);
            continue;
        }
        LeaveCriticalSection(&dev->cs);

        if (!OpenAudioPipe(dev))
        {
            Sleep(50);
            continue;
        }

        /* Prime all isochronous pipeline slots */
        for (slot = 0U; slot < UAC_NUM_XFER_SLOTS; slot++)
        {
            LPWAVEHDR compHead = NULL, compTail = NULL;
            UAC_STREAM snap;

            ResetEvent(dev->hSlotDone[slot]);
            EnterCriticalSection(&dev->cs);
            (void)FillIsochSlot(dev, slot, &compHead, &compTail);
            snap = dev->stream;
            LeaveCriticalSection(&dev->cs);

            NotifyCompletedList(&snap, compHead);

            if (dev->connected != 0)
            {
                dev->hXfer[slot] = dev->pUsbFuncs->lpIssueIsochTransfer(
                    dev->hIsoPipe,
                    UacTransferNotifyCallback,
                    (LPVOID)dev->hSlotDone[slot],
                    USB_OUT_TRANSFER | USB_START_ISOCH_ASAP,
                    0,
                    UAC_FRAMES_PER_XFER,
                    dev->frameLens[slot],
                    dev->slotBuf[slot],
                    0);
            }
        }

        /* Steady-state streaming loop until queue drains or stop/reset */
        slot = 0U;
        for (;;)
        {
            HANDLE waitSlot[2];
            LPWAVEHDR compHead = NULL, compTail = NULL;
            BOOL hasMore = FALSE;
            UAC_STREAM snap;

            waitSlot[0] = dev->hStopEvent;
            waitSlot[1] = dev->hSlotDone[slot];

            if (dev->hXfer[slot] != NULL)
            {
                DWORD sw = WaitForMultipleObjects(2, waitSlot, FALSE, 500U);
                if (sw != (WAIT_OBJECT_0 + 1))
                {
                    dev->pUsbFuncs->lpAbortTransfer(dev->hXfer[slot], 0);
                }
                dev->pUsbFuncs->lpCloseTransfer(dev->hXfer[slot]);
                dev->hXfer[slot] = NULL;
                if (sw == WAIT_OBJECT_0 || dev->connected == 0)
                {
                    break;
                }
            }

            EnterCriticalSection(&dev->cs);
            if (dev->stream.inUse && !dev->stream.paused &&
                !dev->stream.resetting && dev->stream.pHead != NULL)
            {
                hasMore = TRUE;
                ResetEvent(dev->hSlotDone[slot]);
                (void)FillIsochSlot(dev, slot, &compHead, &compTail);
            }
            snap = dev->stream;
            LeaveCriticalSection(&dev->cs);

            NotifyCompletedList(&snap, compHead);

            if (hasMore && dev->connected != 0)
            {
                dev->hXfer[slot] = dev->pUsbFuncs->lpIssueIsochTransfer(
                    dev->hIsoPipe,
                    UacTransferNotifyCallback,
                    (LPVOID)dev->hSlotDone[slot],
                    USB_OUT_TRANSFER | USB_START_ISOCH_ASAP,
                    0,
                    UAC_FRAMES_PER_XFER,
                    dev->frameLens[slot],
                    dev->slotBuf[slot],
                    0);
            }
            else
            {
                /* Drain remaining in-flight slots cleanly */
                UINT32 j;
                for (j = 0U; j < UAC_NUM_XFER_SLOTS; j++)
                {
                    if (dev->hXfer[j] != NULL)
                    {
                        DWORD dw = WaitForSingleObject(dev->hSlotDone[j], 200U);
                        if (dw != WAIT_OBJECT_0)
                        {
                            dev->pUsbFuncs->lpAbortTransfer(dev->hXfer[j], 0);
                        }
                        dev->pUsbFuncs->lpCloseTransfer(dev->hXfer[j]);
                        dev->hXfer[j] = NULL;
                    }
                }
                break;
            }

            slot = (slot + 1U) % UAC_NUM_XFER_SLOTS;
        }

        CloseAudioPipe(dev);
    }

    CloseAudioPipe(dev);
    UacDevRelease(dev);
    return 0;
}

/* Parse UAC 1.0 AudioControl & AudioStreaming descriptors */
static BOOL ParseUac1Config(BRAIN_UAC_DEV *dev, LPCUSB_DEVICE pUsbDev)
{
    LPCUSB_CONFIGURATION pCfg;
    DWORD i, e;
    BOOL foundStream = FALSE;
    DWORD bestScore = 0U;
    UCHAR playbackSrcIds[UAC_MAX_FU_UNITS];
    UINT32 playbackSrcCount = 0U;

    if (dev == NULL || pUsbDev == NULL || pUsbDev->lpActiveConfig == NULL)
    {
        return FALSE;
    }

    pCfg = pUsbDev->lpActiveConfig;

    /* Pass 1: AudioControl interface (find Output Terminals + playback Feature Units) */
    for (i = 0U; i < pCfg->dwNumInterfaces; i++)
    {
        LPCUSB_INTERFACE pIf = &pCfg->lpInterfaces[i];
        if (pIf->Descriptor.bInterfaceClass == UAC_CLASS_AUDIO &&
            pIf->Descriptor.bInterfaceSubClass == UAC_SUBCLASS_AUDIOCONTROL)
        {
            const BYTE *p = (const BYTE *)pIf->lpvExtended;
            DWORD rem = pIf->dwExtendedSize;
            dev->acIfNum = pIf->Descriptor.bInterfaceNumber;

            /* First scan Output Terminals (Speaker/Headphones 0x0301..0x0307) for bSourceID */
            while (p != NULL && rem >= 3U)
            {
                BYTE bLen = p[0];
                if (bLen < 3U || bLen > rem) break;
                if (p[1] == UAC_CS_INTERFACE && p[2] == UAC_AC_OUTPUT_TERMINAL && bLen >= 8U)
                {
                    WORD termType = (WORD)p[4] | ((WORD)p[5] << 8);
                    if (termType >= 0x0301U && termType <= 0x0307U &&
                        playbackSrcCount < UAC_MAX_FU_UNITS)
                    {
                        playbackSrcIds[playbackSrcCount++] = p[7]; /* bSourceID */
                    }
                }
                p   += bLen;
                rem -= bLen;
            }

            /* Then scan Feature Units matching playback path (validate bControlSize >= 1) */
            p   = (const BYTE *)pIf->lpvExtended;
            rem = pIf->dwExtendedSize;
            while (p != NULL && rem >= 3U)
            {
                BYTE bLen = p[0];
                if (bLen < 3U || bLen > rem) break;
                if (p[1] == UAC_CS_INTERFACE && p[2] == UAC_AC_FEATURE_UNIT && bLen >= 7U)
                {
                    BYTE unitId = p[3];
                    BYTE ctrlSz = p[5];
                    if (ctrlSz >= 1U && bLen >= (BYTE)(6U + ctrlSz) && (p[6] & 0x01U) != 0U)
                    {
                        BOOL isPlayback = (playbackSrcCount == 0U);
                        UINT32 k;
                        for (k = 0U; k < playbackSrcCount; k++)
                        {
                            if (playbackSrcIds[k] == unitId)
                            {
                                isPlayback = TRUE;
                                break;
                            }
                        }
                        if (isPlayback && dev->fuUnitCount < UAC_MAX_FU_UNITS)
                        {
                            dev->fuUnitIds[dev->fuUnitCount++] = unitId;
                        }
                    }
                }
                p   += bLen;
                rem -= bLen;
            }
        }
    }

    /* Pass 2: AudioStreaming interfaces (pick best 16-bit PCM Isoch OUT altsetting) */
    for (i = 0U; i < pCfg->dwNumInterfaces; i++)
    {
        LPCUSB_INTERFACE pIf = &pCfg->lpInterfaces[i];
        const BYTE *p;
        DWORD rem;
        BOOL isPcm = FALSE;
        BOOL isType1_16 = FALSE;
        WORD nrCh = 0U;
        DWORD chosenRate = 0U;

        if (pIf->Descriptor.bInterfaceClass != UAC_CLASS_AUDIO ||
            pIf->Descriptor.bInterfaceSubClass != UAC_SUBCLASS_AUDIOSTREAMING ||
            pIf->Descriptor.bAlternateSetting == 0U ||
            pIf->Descriptor.bNumEndpoints == 0U)
        {
            continue;
        }

        p   = (const BYTE *)pIf->lpvExtended;
        rem = pIf->dwExtendedSize;
        while (p != NULL && rem >= 3U)
        {
            BYTE bLen = p[0];
            if (bLen < 3U || bLen > rem) break;
            if (p[1] == UAC_CS_INTERFACE && p[2] == UAC_AS_GENERAL && bLen >= 7U)
            {
                WORD fmtTag = (WORD)p[5] | ((WORD)p[6] << 8);
                if (fmtTag == UAC_FORMAT_TAG_PCM)
                {
                    isPcm = TRUE;
                }
            }
            else if (p[1] == UAC_CS_INTERFACE && p[2] == UAC_AS_FORMAT_TYPE && bLen >= 11U)
            {
                BYTE fmtType = p[3];
                BYTE ch      = p[4];
                BYTE subSz   = p[5];
                BYTE bitRes  = p[6];
                BYTE freqCnt = p[7];

                if (fmtType == UAC_FORMAT_TYPE_I && (ch == 1U || ch == 2U) &&
                    subSz == 2U && bitRes == 16U)
                {
                    isType1_16 = TRUE;
                    nrCh = ch;

                    if (freqCnt == 0U && bLen >= 14U)
                    {
                        DWORD fMin = (DWORD)p[8] | ((DWORD)p[9] << 8) | ((DWORD)p[10] << 16);
                        DWORD fMax = (DWORD)p[11] | ((DWORD)p[12] << 8) | ((DWORD)p[13] << 16);
                        if (48000U >= fMin && 48000U <= fMax) chosenRate = 48000U;
                        else if (44100U >= fMin && 44100U <= fMax) chosenRate = 44100U;
                        else if (fMax >= 8000U && fMax <= 48000U) chosenRate = fMax;
                        else chosenRate = fMin;
                    }
                    else
                    {
                        BYTE k;
                        for (k = 0U; k < freqCnt && (DWORD)(8U + (k + 1U) * 3U) <= bLen; k++)
                        {
                            DWORD off = 8U + (DWORD)k * 3U;
                            DWORD fr = (DWORD)p[off] | ((DWORD)p[off + 1U] << 8) |
                                       ((DWORD)p[off + 2U] << 16);
                            if (fr == 48000U)
                            {
                                chosenRate = 48000U;
                                break;
                            }
                            if (fr == 44100U)
                            {
                                chosenRate = 44100U;
                            }
                            else if (chosenRate == 0U && fr >= 8000U && fr <= 48000U)
                            {
                                chosenRate = fr;
                            }
                        }
                    }
                }
            }
            p   += bLen;
            rem -= bLen;
        }

        if (!isPcm || !isType1_16 || chosenRate == 0U)
        {
            continue;
        }

        /* Find Isochronous OUT endpoint */
        for (e = 0U; e < pIf->Descriptor.bNumEndpoints; e++)
        {
            LPCUSB_ENDPOINT pEp = &pIf->lpEndpoints[e];
            if ((pEp->Descriptor.bmAttributes & USB_ENDPOINT_TYPE_MASK) == USB_ENDPOINT_TYPE_ISOCHRONOUS &&
                (pEp->Descriptor.bEndpointAddress & USB_ENDPOINT_DIRECTION_MASK) == 0U)
            {
                DWORD frameBytes = (DWORD)nrCh * 2U;
                DWORD needPkt = ((chosenRate / 1000U) + 1U) * frameBytes;
                DWORD epMaxPkt = (DWORD)(pEp->Descriptor.wMaxPacketSize & 0x07FFU);
                DWORD score;
                BOOL epFreqCtrl = FALSE;
                const BYTE *epExt = (const BYTE *)pEp->lpvExtended;
                DWORD epRem = pEp->dwExtendedSize;

                /* Allow DACs with wMaxPacketSize > 256 as long as our needed 1 ms packet fits */
                if (needPkt > UAC_MAX_PKT_BYTES || epMaxPkt < needPkt)
                {
                    continue;
                }

                while (epExt != NULL && epRem >= 4U)
                {
                    BYTE bl = epExt[0];
                    if (bl < 4U || bl > epRem) break;
                    if (epExt[1] == UAC_CS_ENDPOINT && epExt[2] == UAC_EP_GENERAL)
                    {
                        epFreqCtrl = ((epExt[3] & 0x01U) != 0U) ? TRUE : FALSE;
                    }
                    epExt += bl;
                    epRem -= bl;
                }

                score = ((DWORD)nrCh * 100000U) + chosenRate;
                if (!foundStream || score > bestScore)
                {
                    foundStream = TRUE;
                    bestScore = score;
                    dev->asIfNum            = pIf->Descriptor.bInterfaceNumber;
                    dev->asAltSetting       = pIf->Descriptor.bAlternateSetting;
                    dev->epDesc             = pEp->Descriptor;
                    dev->epMaxPktBytes      = epMaxPkt;
                    dev->epSupportsFreqCtrl = epFreqCtrl;
                    dev->devSampleRate      = chosenRate;
                    dev->devChannels        = nrCh;
                    dev->devFrameBytes      = (WORD)frameBytes;
                }
            }
        }
    }

    return foundStream;
}

static BOOL WINAPI UacDeviceNotify(LPVOID lpvNotifyParameter, DWORD dwCode,
                                   LPDWORD *dwInfo1, LPDWORD *dwInfo2,
                                   LPDWORD *dwInfo3, LPDWORD *dwInfo4)
{
    BRAIN_UAC_DEV *dev = (BRAIN_UAC_DEV *)lpvNotifyParameter;
    HANDLE hWav = NULL;
    HANDLE hThread = NULL;
    LPWAVEHDR pwh;
    UAC_STREAM snap;

    UNREFERENCED_PARAMETER(dwInfo1);
    UNREFERENCED_PARAMETER(dwInfo2);
    UNREFERENCED_PARAMETER(dwInfo3);
    UNREFERENCED_PARAMETER(dwInfo4);

    if (dwCode != USB_CLOSE_DEVICE || dev == NULL)
    {
        return FALSE;
    }

    RETAILMSG(1, (L"[USBAUDIO] USB Audio device disconnected\r\n"));
    InterlockedExchange(&dev->connected, 0);

    if (dev->hStopEvent != NULL)
    {
        SetEvent(dev->hStopEvent);
    }

    EnterCriticalSection(&g_uacGlobalCs);
    if (g_pActiveUac == dev)
    {
        g_pActiveUac = NULL;
    }
    hWav = dev->hWavDev;
    dev->hWavDev = NULL;
    hThread = dev->hPlayThread;
    dev->hPlayThread = NULL;
    LeaveCriticalSection(&g_uacGlobalCs);

    /* Wait for playback thread (bounded control/isoch timeouts ensure prompt exit) */
    if (hThread != NULL)
    {
        WaitForSingleObject(hThread, 3000U);
        CloseHandle(hThread);
    }

    /* Retire any pending wave buffers so user apps unblock cleanly */
    EnterCriticalSection(&dev->cs);
    snap = dev->stream;
    pwh = dev->stream.pHead;
    dev->stream.pHead = NULL;
    dev->stream.pTail = NULL;
    dev->stream.inUse = FALSE;
    LeaveCriticalSection(&dev->cs);

    while (pwh != NULL)
    {
        LPWAVEHDR next = pwh->lpNext;
        pwh->lpNext = NULL;
        pwh->dwFlags &= ~WHDR_INQUEUE;
        pwh->dwFlags |= WHDR_DONE;
        NotifyWaveCallback(&snap, WOM_DONE, (DWORD)pwh, 0U);
        pwh = next;
    }

    if (hWav != NULL)
    {
        DeactivateDevice(hWav);
    }

    /* Drop the attach reference; dev is freed only after all refs (thread + IOCTLs) drop */
    UacDevRelease(dev);
    return TRUE;
}

/* ========================== USBD Client Exports ========================== */

BOOL WINAPI USBDeviceAttach(USB_HANDLE hDevice, LPCUSB_FUNCS lpUsbFuncs,
                            LPCUSB_INTERFACE lpInterface, LPCWSTR szUniqueDriverId,
                            LPBOOL fAcceptControl, LPCUSB_DRIVER_SETTINGS lpDriverSettings,
                            DWORD dwUnused)
{
    LPCUSB_DEVICE pUsbDev;
    BRAIN_UAC_DEV *dev;
    UINT32 i;
    BOOL eventsOk = TRUE;

    UNREFERENCED_PARAMETER(lpInterface);
    UNREFERENCED_PARAMETER(szUniqueDriverId);
    UNREFERENCED_PARAMETER(lpDriverSettings);
    UNREFERENCED_PARAMETER(dwUnused);

    if (fAcceptControl == NULL)
    {
        return FALSE;
    }
    *fAcceptControl = FALSE;

    if (lpUsbFuncs == NULL)
    {
        return FALSE;
    }

    pUsbDev = lpUsbFuncs->lpGetDeviceInfo(hDevice);
    if (pUsbDev == NULL)
    {
        return FALSE;
    }

    dev = (BRAIN_UAC_DEV *)LocalAlloc(LPTR, sizeof(BRAIN_UAC_DEV));
    if (dev == NULL)
    {
        return FALSE;
    }

    dev->refCount  = 1; /* Owned by attach -> released in UacDeviceNotify */
    dev->hUsbDev   = hDevice;
    dev->pUsbFuncs = lpUsbFuncs;
    dev->connected = 1;
    dev->volumeLR  = 0xFFFFFFFFUL;
    InitializeCriticalSection(&dev->cs);

    if (!ParseUac1Config(dev, pUsbDev))
    {
        RETAILMSG(1, (L"[USBAUDIO] No compatible UAC1 16-bit PCM OUT stream found\r\n"));
        UacDevRelease(dev);
        return FALSE;
    }

    dev->hPlayEvent     = CreateEventW(NULL, FALSE, FALSE, NULL);
    dev->hStopEvent     = CreateEventW(NULL, TRUE, FALSE, NULL);
    dev->hCtrlDoneEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (dev->hPlayEvent == NULL || dev->hStopEvent == NULL || dev->hCtrlDoneEvent == NULL)
    {
        eventsOk = FALSE;
    }
    for (i = 0U; i < UAC_NUM_XFER_SLOTS; i++)
    {
        dev->hSlotDone[i] = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (dev->hSlotDone[i] == NULL)
        {
            eventsOk = FALSE;
        }
    }
    if (!eventsOk)
    {
        UacDevRelease(dev);
        return FALSE;
    }

    /* Atomically claim single active USB Audio slot BEFORE starting worker or notify */
    EnterCriticalSection(&g_uacGlobalCs);
    if (g_pActiveUac != NULL)
    {
        LeaveCriticalSection(&g_uacGlobalCs);
        RETAILMSG(1, (L"[USBAUDIO] Already managing an active USB Audio device\r\n"));
        UacDevRelease(dev);
        return FALSE;
    }
    g_pActiveUac = dev;
    LeaveCriticalSection(&g_uacGlobalCs);

    /* Playback thread holds its own reference until exit */
    UacDevAddRef(dev);
    dev->hPlayThread = CreateThread(NULL, 0, UacPlaybackThread, dev, 0, NULL);
    if (dev->hPlayThread == NULL)
    {
        UacDevRelease(dev);
        goto FailCleanup;
    }

    dev->hWavDev = ActivateDeviceEx(UAC_WAV_REG_PATH, NULL, 0, NULL);
    if (dev->hWavDev == NULL)
    {
        RETAILMSG(1, (L"[USBAUDIO] WARN: ActivateDeviceEx(WAV) failed (err=%lu)\r\n",
                      GetLastError()));
    }

    if (!lpUsbFuncs->lpRegisterNotificationRoutine(hDevice, UacDeviceNotify, dev))
    {
        goto FailCleanup;
    }

    RETAILMSG(1, (L"[USBAUDIO] Attached UAC1 DAC: IF=%u Alt=%u EP=0x%02X(max=%lu) %luHz %uch 16-bit (FUs=%lu)\r\n",
                  dev->asIfNum, dev->asAltSetting, dev->epDesc.bEndpointAddress,
                  dev->epMaxPktBytes, dev->devSampleRate, dev->devChannels, dev->fuUnitCount));

    *fAcceptControl = TRUE;
    return TRUE;

FailCleanup:
    InterlockedExchange(&dev->connected, 0);
    if (dev->hStopEvent != NULL) SetEvent(dev->hStopEvent);
    EnterCriticalSection(&g_uacGlobalCs);
    if (g_pActiveUac == dev) g_pActiveUac = NULL;
    LeaveCriticalSection(&g_uacGlobalCs);
    if (dev->hPlayThread != NULL)
    {
        WaitForSingleObject(dev->hPlayThread, 2000U);
        CloseHandle(dev->hPlayThread);
        dev->hPlayThread = NULL;
    }
    if (dev->hWavDev != NULL)
    {
        DeactivateDevice(dev->hWavDev);
        dev->hWavDev = NULL;
    }
    UacDevRelease(dev);
    return FALSE;
}

BOOL WINAPI USBInstallDriver(LPCWSTR szDriverLibFile)
{
    UNREFERENCED_PARAMETER(szDriverLibFile);
    return TRUE;
}

BOOL WINAPI USBUnInstallDriver(void)
{
    return TRUE;
}

/* ========================== CE 6.0 WAV Exports ========================== */

DWORD WINAPI WAV_Init(DWORD dwContext)
{
    UNREFERENCED_PARAMETER(dwContext);
    return 1U;
}

BOOL WINAPI WAV_Deinit(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
    return TRUE;
}

DWORD WINAPI WAV_Open(DWORD hDeviceContext, DWORD AccessCode, DWORD ShareMode)
{
    UNREFERENCED_PARAMETER(AccessCode);
    UNREFERENCED_PARAMETER(ShareMode);
    return hDeviceContext;
}

BOOL WINAPI WAV_Close(DWORD hOpenContext)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    return TRUE;
}

DWORD WINAPI WAV_Read(DWORD hOpenContext, LPVOID pBuffer, DWORD Count)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(pBuffer);
    UNREFERENCED_PARAMETER(Count);
    return 0U;
}

DWORD WINAPI WAV_Write(DWORD hOpenContext, LPCVOID pBuffer, DWORD Count)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(pBuffer);
    UNREFERENCED_PARAMETER(Count);
    return 0U;
}

DWORD WINAPI WAV_Seek(DWORD hOpenContext, long Amount, DWORD Type)
{
    UNREFERENCED_PARAMETER(hOpenContext);
    UNREFERENCED_PARAMETER(Amount);
    UNREFERENCED_PARAMETER(Type);
    return (DWORD)-1;
}

void WINAPI WAV_PowerUp(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

void WINAPI WAV_PowerDown(DWORD hDeviceContext)
{
    UNREFERENCED_PARAMETER(hDeviceContext);
}

static DWORD HandleWaveMessage(BRAIN_UAC_DEV *dev, PMMDRV_MESSAGE_PARAMS pMsg)
{
    switch (pMsg->uMsg)
    {
        case WODM_GETNUMDEVS:
            return (dev != NULL && dev->connected != 0) ? 1U : 0U;

        case WIDM_GETNUMDEVS:
            return 0U;

        case WODM_GETDEVCAPS:
        {
            LPWAVEOUTCAPS pCaps = (LPWAVEOUTCAPS)pMsg->dwParam1;
            WAVEOUTCAPS caps;
            DWORD cb = pMsg->dwParam2;

            if (pCaps == NULL || cb == 0U)
            {
                return MMSYSERR_INVALPARAM;
            }
            memset(&caps, 0, sizeof(caps));
            caps.wMid = MM_MICROSOFT;
            caps.wPid = MM_MSFT_WSS_WAVEOUT;
            caps.vDriverVersion = 0x0100;
            wcsncpy(caps.szPname, L"USB Audio (UAC1)", MAXPNAMELEN - 1);
            caps.dwFormats = WAVE_FORMAT_1M08 | WAVE_FORMAT_1S08 |
                             WAVE_FORMAT_1M16 | WAVE_FORMAT_1S16 |
                             WAVE_FORMAT_2M08 | WAVE_FORMAT_2S08 |
                             WAVE_FORMAT_2M16 | WAVE_FORMAT_2S16 |
                             WAVE_FORMAT_4M08 | WAVE_FORMAT_4S08 |
                             WAVE_FORMAT_4M16 | WAVE_FORMAT_4S16;
            caps.wChannels = 2U;
            caps.dwSupport = WAVECAPS_VOLUME | WAVECAPS_LRVOLUME;
            if (cb > sizeof(caps)) cb = sizeof(caps);
            memcpy(pCaps, &caps, cb);
            return MMSYSERR_NOERROR;
        }

        case WODM_GETEXTDEVCAPS:
        {
            PWAVEOUTEXTCAPS pExt = (PWAVEOUTEXTCAPS)pMsg->dwParam1;
            if (pExt == NULL || pMsg->dwParam2 < sizeof(WAVEOUTEXTCAPS))
            {
                return MMSYSERR_INVALPARAM;
            }
            memset(pExt, 0, sizeof(WAVEOUTEXTCAPS));
            pExt->dwMaxHwStreams       = 1U;
            pExt->dwFreeHwStreams      = (dev != NULL && !dev->stream.inUse) ? 1U : 0U;
            pExt->dwSwMixerSampleRate  = (dev != NULL) ? dev->devSampleRate : 44100U;
            pExt->dwSwMixerBufferSize  = 2048U;
            pExt->dwSwMixerBufferCount = 4U;
            pExt->dwMinSampleRate      = 8000U;
            pExt->dwMaxSampleRate      = 48000U;
            return MMSYSERR_NOERROR;
        }

        case WODM_OPEN:
        {
            LPWAVEOPENDESC pDesc = (LPWAVEOPENDESC)pMsg->dwParam1;
            DWORD flags = pMsg->dwParam2;
            LPWAVEFORMATEX pFmt;
            UAC_STREAM snap;

            if (dev == NULL || dev->connected == 0)
            {
                return MMSYSERR_NODRIVER;
            }
            if (pDesc == NULL || pDesc->lpFormat == NULL)
            {
                return MMSYSERR_INVALPARAM;
            }
            pFmt = pDesc->lpFormat;
            if (pFmt->wFormatTag != WAVE_FORMAT_PCM ||
                (pFmt->nChannels != 1U && pFmt->nChannels != 2U) ||
                (pFmt->wBitsPerSample != 8U && pFmt->wBitsPerSample != 16U) ||
                pFmt->nSamplesPerSec < 8000U || pFmt->nSamplesPerSec > 48000U)
            {
                return WAVERR_BADFORMAT;
            }
            if ((flags & WAVE_FORMAT_QUERY) != 0U)
            {
                return MMSYSERR_NOERROR;
            }

            EnterCriticalSection(&dev->cs);
            if (dev->stream.inUse)
            {
                LeaveCriticalSection(&dev->cs);
                return MMSYSERR_ALLOCATED;
            }
            memset(&dev->stream, 0, sizeof(dev->stream));
            dev->stream.inUse         = TRUE;
            dev->stream.hWave         = pDesc->hWave;
            dev->stream.dwCallback    = pDesc->dwCallback;
            dev->stream.dwInstance    = pDesc->dwInstance;
            dev->stream.sampleRate    = pFmt->nSamplesPerSec;
            dev->stream.channels      = pFmt->nChannels;
            dev->stream.bitsPerSample = pFmt->wBitsPerSample;
            dev->stream.blockAlign    = (WORD)(pFmt->nChannels * (pFmt->wBitsPerSample / 8U));
            snap = dev->stream;
            LeaveCriticalSection(&dev->cs);

            if (pMsg->dwUser != 0U)
            {
                *(DWORD *)pMsg->dwUser = (DWORD)&dev->stream;
            }
            NotifyWaveCallback(&snap, WOM_OPEN, 0U, 0U);
            return MMSYSERR_NOERROR;
        }

        case WODM_CLOSE:
        {
            UAC_STREAM snap;
            if (dev == NULL)
            {
                return MMSYSERR_NODRIVER;
            }
            EnterCriticalSection(&dev->cs);
            if (dev->stream.pHead != NULL)
            {
                LeaveCriticalSection(&dev->cs);
                return WAVERR_STILLPLAYING;
            }
            snap = dev->stream;
            dev->stream.inUse = FALSE;
            LeaveCriticalSection(&dev->cs);

            NotifyWaveCallback(&snap, WOM_CLOSE, 0U, 0U);
            return MMSYSERR_NOERROR;
        }

        case WODM_PREPARE:
        case WODM_UNPREPARE:
            return MMSYSERR_NOTSUPPORTED;

        case WODM_WRITE:
        {
            LPWAVEHDR pwh = (LPWAVEHDR)pMsg->dwParam1;
            if (dev == NULL || dev->connected == 0)
            {
                return MMSYSERR_NODRIVER;
            }
            if (pwh == NULL)
            {
                return MMSYSERR_INVALPARAM;
            }

            EnterCriticalSection(&dev->cs);
            if (!dev->stream.inUse)
            {
                LeaveCriticalSection(&dev->cs);
                return MMSYSERR_INVALHANDLE;
            }
            pwh->lpNext = NULL;
            pwh->dwFlags &= ~WHDR_DONE;
            pwh->dwFlags |= WHDR_INQUEUE;
            if (dev->stream.pTail != NULL)
            {
                dev->stream.pTail->lpNext = pwh;
            }
            else
            {
                dev->stream.pHead = pwh;
                dev->stream.curOffset = 0U;
            }
            dev->stream.pTail = pwh;
            LeaveCriticalSection(&dev->cs);

            SetEvent(dev->hPlayEvent);
            return MMSYSERR_NOERROR;
        }

        case WODM_PAUSE:
            if (dev == NULL) return MMSYSERR_NODRIVER;
            EnterCriticalSection(&dev->cs);
            dev->stream.paused = TRUE;
            LeaveCriticalSection(&dev->cs);
            return MMSYSERR_NOERROR;

        case WODM_RESTART:
            if (dev == NULL) return MMSYSERR_NODRIVER;
            EnterCriticalSection(&dev->cs);
            dev->stream.paused = FALSE;
            LeaveCriticalSection(&dev->cs);
            SetEvent(dev->hPlayEvent);
            return MMSYSERR_NOERROR;

        case WODM_RESET:
        {
            LPWAVEHDR pwh;
            UAC_STREAM snap;
            if (dev == NULL) return MMSYSERR_NODRIVER;

            EnterCriticalSection(&dev->cs);
            dev->stream.resetting    = TRUE;
            dev->stream.paused       = FALSE;
            dev->stream.resampleFrac = 0U;
            dev->stream.prevL        = 0;
            dev->stream.prevR        = 0;
            pwh = dev->stream.pHead;
            dev->stream.pHead = NULL;
            dev->stream.pTail = NULL;
            dev->stream.curOffset = 0U;
            dev->stream.bytesPlayed = 0U;
            snap = dev->stream;
            dev->stream.resetting = FALSE;
            LeaveCriticalSection(&dev->cs);

            while (pwh != NULL)
            {
                LPWAVEHDR next = pwh->lpNext;
                pwh->lpNext = NULL;
                pwh->dwFlags &= ~WHDR_INQUEUE;
                pwh->dwFlags |= WHDR_DONE;
                NotifyWaveCallback(&snap, WOM_DONE, (DWORD)pwh, 0U);
                pwh = next;
            }
            return MMSYSERR_NOERROR;
        }

        case WODM_GETPOS:
        {
            LPMMTIME pmmt = (LPMMTIME)pMsg->dwParam1;
            DWORD bytes;
            WORD align;
            if (dev == NULL || pmmt == NULL || pMsg->dwParam2 < sizeof(MMTIME))
            {
                return MMSYSERR_INVALPARAM;
            }
            EnterCriticalSection(&dev->cs);
            bytes = dev->stream.bytesPlayed;
            align = (dev->stream.blockAlign > 0U) ? dev->stream.blockAlign : 4U;
            LeaveCriticalSection(&dev->cs);

            if (pmmt->wType == TIME_SAMPLES)
            {
                pmmt->u.sample = bytes / align;
            }
            else
            {
                pmmt->wType = TIME_BYTES;
                pmmt->u.cb  = bytes;
            }
            return MMSYSERR_NOERROR;
        }

        case WODM_GETVOLUME:
            if (dev == NULL || pMsg->dwParam1 == 0U) return MMSYSERR_INVALPARAM;
            *(DWORD *)pMsg->dwParam1 = dev->volumeLR;
            return MMSYSERR_NOERROR;

        case WODM_SETVOLUME:
            if (dev == NULL) return MMSYSERR_NODRIVER;
            dev->volumeLR = pMsg->dwParam1;
            return MMSYSERR_NOERROR;

        case WODM_BUSY:
            if (dev == NULL || pMsg->dwParam1 == 0U) return MMSYSERR_INVALPARAM;
            EnterCriticalSection(&dev->cs);
            *(DWORD *)pMsg->dwParam1 = (dev->stream.pHead != NULL) ? 1U : 0U;
            LeaveCriticalSection(&dev->cs);
            return MMSYSERR_NOERROR;

        default:
            return MMSYSERR_NOTSUPPORTED;
    }
}

BOOL WINAPI WAV_IOControl(DWORD hOpenContext, DWORD dwCode,
                          PBYTE pBufIn, DWORD dwLenIn,
                          PBYTE pBufOut, DWORD dwLenOut, PDWORD pdwActualOut)
{
    UNREFERENCED_PARAMETER(hOpenContext);

    if (dwCode == IOCTL_WAV_MESSAGE)
    {
        BRAIN_UAC_DEV *dev;
        DWORD mmRes;

        if (pBufIn == NULL || dwLenIn < sizeof(MMDRV_MESSAGE_PARAMS) ||
            pBufOut == NULL || dwLenOut < sizeof(DWORD))
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }

        dev = AcquireActiveUacRef();
        mmRes = HandleWaveMessage(dev, (PMMDRV_MESSAGE_PARAMS)pBufIn);
        UacDevRelease(dev);

        *(DWORD *)pBufOut = mmRes;
        if (pdwActualOut != NULL)
        {
            *pdwActualOut = sizeof(DWORD);
        }
        return TRUE;
    }

    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL WINAPI DllMain(HANDLE hInstDll, DWORD dwReason, LPVOID lpvReserved)
{
    UNREFERENCED_PARAMETER(lpvReserved);

    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls((HMODULE)hInstDll);
        if (!g_uacGlobalCsInit)
        {
            InitializeCriticalSection(&g_uacGlobalCs);
            g_uacGlobalCsInit = TRUE;
        }
    }
    else if (dwReason == DLL_PROCESS_DETACH)
    {
        if (g_uacGlobalCsInit)
        {
            DeleteCriticalSection(&g_uacGlobalCs);
            g_uacGlobalCsInit = FALSE;
        }
    }
    return TRUE;
}
