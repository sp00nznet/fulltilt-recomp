/* An xinput1_4.dll with a controller that a program holds: for testing the pad
 * where there is none. Beside the tables, Windows loads it instead of its own,
 * and `cadet --pad` (or --latency-pad) writes the state it hands out.
 * Built by hand, never shipped: cmake --build build --target xinput1_4 */
#include <windows.h>
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } pad_t;
typedef struct { DWORD packet; pad_t pad; } state_t;
__declspec(dllexport) volatile pad_t fake_pad;
__declspec(dllexport) DWORD WINAPI XInputGetState(DWORD user, state_t* s) {
    if (user) return ERROR_DEVICE_NOT_CONNECTED;
    s->packet++;
    s->pad = fake_pad;
    return ERROR_SUCCESS;
}
#pragma comment(linker, "/export:XInputGetState=_XInputGetState@8")
