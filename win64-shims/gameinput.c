#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "xmtl_win_client.h"

typedef struct XXINPUT_GAMEPAD {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
} XXINPUT_GAMEPAD;

typedef struct XXINPUT_STATE {
    DWORD           dwPacketNumber;
    XXINPUT_GAMEPAD Gamepad;
} XXINPUT_STATE;

static DWORD g_pkt_num = 1;

__declspec(dllexport) DWORD WINAPI XInputGetState(DWORD dwUserIndex, XXINPUT_STATE* pState) {
    if (!pState) return ERROR_BAD_ARGUMENTS;
    if (dwUserIndex > 0) return ERROR_DEVICE_NOT_CONNECTED;

    XmtlGameInputState st;
    memset(&st, 0, sizeof(st));
    if (xmtl_rpc_call(OP_POLL_GAMEINPUT, NULL, 0, &st, sizeof(st), NULL) != XMTL_OK ||
        st.connected_count == 0) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }

    memset(pState, 0, sizeof(*pState));
    pState->dwPacketNumber = g_pkt_num++;
    pState->Gamepad.bLeftTrigger = (BYTE)(st.left_trigger * 255.0f);
    pState->Gamepad.bRightTrigger = (BYTE)(st.right_trigger * 255.0f);
    pState->Gamepad.sThumbLX = (SHORT)(st.left_stick_x * 32767.0f);
    pState->Gamepad.sThumbLY = (SHORT)(st.left_stick_y * 32767.0f);
    pState->Gamepad.sThumbRX = (SHORT)(st.right_stick_x * 32767.0f);
    pState->Gamepad.sThumbRY = (SHORT)(st.right_stick_y * 32767.0f);
    if (st.buttons_mask & (1u << 0)) pState->Gamepad.wButtons |= 0x1000; /* A */
    if (st.buttons_mask & (1u << 1)) pState->Gamepad.wButtons |= 0x2000; /* B */
    if (st.buttons_mask & (1u << 2)) pState->Gamepad.wButtons |= 0x4000; /* X */
    if (st.buttons_mask & (1u << 3)) pState->Gamepad.wButtons |= 0x8000; /* Y */
    return ERROR_SUCCESS;
}

__declspec(dllexport) HRESULT WINAPI GameInputCreate(void** gameInput) {
    if (!gameInput) return E_POINTER;
    *gameInput = (void*)0x1;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}
