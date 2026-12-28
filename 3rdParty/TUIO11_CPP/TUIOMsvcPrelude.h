/*
 MSVC prelude for TUIO11 client build (force-included via /FI).
 Order matters: winsock2.h must precede any bare windows.h to avoid the
 deprecated winsock1 conflict; WIN32_LEAN_AND_MEAN (set project-side) keeps
 windows.h from auto-including winsock.h at all.
 Provides DWORD/WINAPI/LPVOID/HANDLE for UdpReceiver/TcpReceiver thread code.
*/
#include <winsock2.h>
#include <windows.h>
