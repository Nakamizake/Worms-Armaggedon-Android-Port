/*
 * WININET: WA uses it for one thing only, uploading a crash dump to the
 * developers (an HTTP POST after a crash). The port never sends one: it has
 * its own crash handling, and a dump of the port would mean nothing to them.
 * InternetOpenA fails, so the game shows its own "Unable to initialize
 * WinInet" message if it ever gets there. WormNET does not go through here
 * (it uses WSOCK32 directly).
 */
#include "w32.h"

#define ERROR_INTERNET_INTERNAL_ERROR 12004

W32(InternetOpenA)
{
    port_log("[INET] InternetOpenA refused: the port sends no crash reports\n");
    set_last_error(ERROR_INTERNET_INTERNAL_ERROR);
    RET(5, 0);
}
W32(InternetConnectA) { set_last_error(ERROR_INVALID_HANDLE); RET(8, 0); }
W32(HttpOpenRequestA) { set_last_error(ERROR_INVALID_HANDLE); RET(8, 0); }
W32(HttpSendRequestA) { set_last_error(ERROR_INVALID_HANDLE); RET(5, 0); }
W32(HttpQueryInfoA) { set_last_error(ERROR_INVALID_HANDLE); RET(5, 0); }
W32(InternetReadFile) { if (ARG(3)) MEM32(ARG(3)) = 0; set_last_error(ERROR_INVALID_HANDLE); RET(4, 0); }
W32(InternetCloseHandle) { RET(1, 1); }

const W32Export w32_wininet_exports[] = {
    X(InternetOpenA, 5), X(InternetConnectA, 8), X(HttpOpenRequestA, 8), X(HttpSendRequestA, 5),
    X(HttpQueryInfoA, 5), X(InternetReadFile, 4), X(InternetCloseHandle, 1),
    XEND
};
