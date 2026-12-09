// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * The part of the OpenMAX IL 1.1.2 client interface (Khronos, public) that the recorder's encoder uses, declared
 * here for the goggles' 64-bit OMX core (libOmxCore.so). Layouts are the specification's on LP64; the sizes are
 * the ones the goggles' core checks (112-byte buffer headers and port definitions). The rest is what was observed
 * on the goggles, firmware 01.00.1600 (docs: mods/analog/README.md, "H.264 recording").
 */
#ifndef ANALOG_OMX_H
#define ANALOG_OMX_H
#include <stdint.h>

typedef struct {
    uint32_t nSize, nVersion;
    uint8_t *pBuffer;
    uint32_t nAllocLen, nFilledLen, nOffset, pad0;
    void *pAppPrivate, *pPlatformPrivate, *pInputPortPrivate, *pOutputPortPrivate, *hMarkTargetComponent, *pMarkData;
    uint32_t nTickCount, pad1;
    int64_t nTimeStamp;
    uint32_t nFlags, nOutputPortIndex, nInputPortIndex, pad2;
} omx_buffer_t;

typedef struct {
    uint32_t nSize, nVersion, nPortIndex, eDir, nBufferCountActual, nBufferCountMin, nBufferSize, bEnabled, bPopulated,
             eDomain;
    const char *cMIMEType;
    void *pNativeRender;
    uint32_t nFrameWidth, nFrameHeight;
    int32_t nStride;
    uint32_t nSliceHeight, nBitrate, xFramerate, bFlagErrorConcealment, eCompressionFormat, eColorFormat, pad;
    void *pNativeWindow;
    uint32_t bBuffersContiguous, nBufferAlignment;
} omx_port_t;

typedef int (*omx_event_fn)(void *h, void *app, int event, uint32_t d1, uint32_t d2, void *data);
typedef int (*omx_buffer_fn)(void *h, void *app, omx_buffer_t *b);
typedef struct { omx_event_fn event; omx_buffer_fn empty_done, fill_done; } omx_callbacks_t;

typedef struct {
    uint32_t nSize, nVersion;
    void *pComponentPrivate, *pApplicationPrivate;
    void *GetComponentVersion;
    int (*SendCommand)(void *h, int cmd, uint32_t param, void *data);
    int (*GetParameter)(void *h, uint32_t index, void *param);
    int (*SetParameter)(void *h, uint32_t index, void *param);
    void *GetConfig, *SetConfig, *GetExtensionIndex;
    int (*GetState)(void *h, int *state);
    void *ComponentTunnelRequest, *UseBuffer;
    int (*AllocateBuffer)(void *h, omx_buffer_t **b, uint32_t port, void *app, uint32_t size);
    int (*FreeBuffer)(void *h, uint32_t port, omx_buffer_t *b);
    int (*EmptyThisBuffer)(void *h, omx_buffer_t *b);
    int (*FillThisBuffer)(void *h, omx_buffer_t *b);
    void *SetCallbacks, *ComponentDeInit, *UseEGLImage, *ComponentRoleEnum;
} omx_component_t;

_Static_assert(sizeof(omx_buffer_t) == 112, "OMX_BUFFERHEADERTYPE");
_Static_assert(sizeof(omx_port_t) == 112, "OMX_PARAM_PORTDEFINITIONTYPE");
_Static_assert(sizeof(omx_component_t) == 168, "OMX_COMPONENTTYPE");

enum {
    OMX_VERSION_GOGGLES = 1,                    /* the goggles' core checks this byte pattern, not 1.1.2 */
    OMX_INDEX_PORT_DEFINITION = 0x02000001,
    OMX_COMMAND_STATE_SET = 0,
    OMX_STATE_LOADED = 1, OMX_STATE_IDLE = 2, OMX_STATE_EXECUTING = 3,
    OMX_EVENT_COMMAND_DONE = 0, OMX_EVENT_ERROR = 1,
    OMX_CODING_AVC = 7,
    OMX_COLOR_NV12 = 21,                        /* OMX_COLOR_FormatYUV420SemiPlanar */
    OMX_FLAG_EOS = 0x1, OMX_FLAG_SYNC = 0x20, OMX_FLAG_EXTRADATA = 0x40,
    OMX_EXTRA_CODEC_CONFIG = 0x7f000001,        /* the encoder's SPS and PPS, Annex B, after the payload */
};
#endif
