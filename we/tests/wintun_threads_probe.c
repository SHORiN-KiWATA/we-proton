/*
 * Stress the packet functions of wintun.dll from several threads. The API
 * declares WintunReceivePacket, WintunReleaseReceivePacket,
 * WintunAllocateSendPacket and WintunSendPacket thread-safe, and says that the
 * order of the WintunAllocateSendPacket calls is the order of sending.
 *
 * Usage: wintun_threads_probe.exe --isolated [seconds per stress test]
 *
 * It creates an adapter and floods it, so run it in a network namespace of
 * its own: we/tests/wintun_threads.sh does that and configures the adapter
 * (10.9.9.1/24) when the probe asks for it with a "probe-ready" file.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#define CAPACITY 0x20000
#define PACKET_SIZE 1400
#define QUEUE_LEN 64

static void *(WINAPI *pCreateAdapter)( const WCHAR *, const WCHAR *, const GUID * );
static void (WINAPI *pCloseAdapter)( void * );
static void *(WINAPI *pStartSession)( void *, DWORD );
static void (WINAPI *pEndSession)( void * );
static HANDLE (WINAPI *pGetReadWaitEvent)( void * );
static BYTE *(WINAPI *pReceivePacket)( void *, DWORD * );
static void (WINAPI *pReleaseReceivePacket)( void *, const BYTE * );
static BYTE *(WINAPI *pAllocateSendPacket)( void *, DWORD );
static void (WINAPI *pSendPacket)( void *, const BYTE * );

static void *session;
static HANDLE read_event;
static volatile LONG stop, received, released, sent, stalls, bad_data;
static BYTE *volatile queue[QUEUE_LEN];
static int seconds = 8;

static SOCKET udp_socket( const char *ip, unsigned short port )
{
    SOCKET s = socket( AF_INET, SOCK_DGRAM, 0 );
    struct sockaddr_in addr = {0};
    int size = 1 << 20;

    addr.sin_family = AF_INET;
    addr.sin_port = htons( port );
    addr.sin_addr.s_addr = inet_addr( ip );
    if (bind( s, (struct sockaddr *)&addr, sizeof(addr) )) printf( "bind failed %d\n", WSAGetLastError() );
    setsockopt( s, SOL_SOCKET, SO_RCVBUF, (char *)&size, sizeof(size) );
    return s;
}

/* a datagram for 10.9.9.2 leaves through the adapter, so the probe receives it */
static void send_out( SOCKET s, int size )
{
    static const char data[PACKET_SIZE];
    struct sockaddr_in addr = {0};

    addr.sin_family = AF_INET;
    addr.sin_port = htons( 4000 );
    addr.sin_addr.s_addr = inet_addr( "10.9.9.2" );
    sendto( s, data, size, 0, (struct sockaddr *)&addr, sizeof(addr) );
}

static WORD checksum( const BYTE *data, int len )
{
    DWORD sum = 0;
    int i;

    for (i = 0; i < len; i += 2) sum += (data[i] << 8) | data[i + 1];
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return ~sum;
}

/* a datagram from 10.9.9.2 to 10.9.9.1:port with a number in it */
static void fill_packet( BYTE *p, int size, unsigned short port, DWORD number )
{
    WORD sum;

    memset( p, 0, size );
    p[0] = 0x45; p[2] = size >> 8; p[3] = size;
    p[8] = 64; p[9] = 17;
    p[12] = 10; p[13] = 9; p[14] = 9; p[15] = 2;
    p[16] = 10; p[17] = 9; p[18] = 9; p[19] = 1;
    sum = checksum( p, 20 );
    p[10] = sum >> 8; p[11] = sum;
    p[20] = 4000 >> 8; p[21] = (BYTE)4000;
    p[22] = port >> 8; p[23] = port;
    p[24] = (size - 20) >> 8; p[25] = size - 20;   /* UDP checksum 0: not used */
    memcpy( p + 28, &number, sizeof(number) );
}

/* how many packets fit before WintunAllocateSendPacket says the ring is full */
static int count_free_packets(void)
{
    BYTE *packets[256];
    int i, count;

    for (count = 0; count < 256; count++)
        if (!(packets[count] = pAllocateSendPacket( session, PACKET_SIZE ))) break;
    for (i = 0; i < count; i++)
    {
        fill_packet( packets[i], PACKET_SIZE, 4999, 0 );
        pSendPacket( session, packets[i] );
    }
    return count;
}

/* can the session still receive? */
static int receives( SOCKET s )
{
    DWORD size, start = GetTickCount();
    BYTE *p;

    while (GetTickCount() - start < 2000)
    {
        send_out( s, 100 );
        if ((p = pReceivePacket( session, &size ))) { pReleaseReceivePacket( session, p ); return 1; }
        Sleep( 10 );
    }
    return 0;
}

static DWORD WINAPI generator( void *arg )
{
    SOCKET s = *(SOCKET *)arg;

    while (!stop) send_out( s, PACKET_SIZE - 28 );
    return 0;
}

static DWORD WINAPI release_thread( void *arg )
{
    int i;
    BYTE *p;

    for (;;)
    {
        LONG found = 0, ending = stop;

        for (i = 0; i < QUEUE_LEN; i++)
        {
            if (!(p = InterlockedExchangePointer( (void **)&queue[i], NULL ))) continue;
            if ((p[0] >> 4) == 4 && (p[2] << 8 | p[3]) != PACKET_SIZE && (p[2] << 8 | p[3]) != 128)
                InterlockedIncrement( &bad_data );
            pReleaseReceivePacket( session, p );
            InterlockedIncrement( &released );
            found = 1;
        }
        if (ending == 2 && !found) return 0;
    }
}

static DWORD WINAPI receive_thread( void *arg )
{
    DWORD size;
    BYTE *p;
    int i = 0;

    while (!stop)
    {
        if (!(p = pReceivePacket( session, &size )))
        {
            WaitForSingleObject( read_event, 100 );
            continue;
        }
        InterlockedIncrement( &received );
        while (InterlockedCompareExchangePointer( (void **)&queue[i], p, NULL ) && stop != 2)
            i = (i + 1) % QUEUE_LEN;
        i = (i + 1) % QUEUE_LEN;
    }
    return 0;
}

static DWORD WINAPI send_thread( void *arg )
{
    BYTE *p;

    while (!stop)
    {
        if (!(p = pAllocateSendPacket( session, PACKET_SIZE ))) { Sleep( 0 ); continue; }
        fill_packet( p, PACKET_SIZE, 4999, 0 );
        pSendPacket( session, p );
        InterlockedIncrement( &sent );
    }
    return 0;
}

/* wait for the event, drain, wait again: the event has to come for every
 * packet that arrives after WintunReceivePacket said there are none */
static DWORD WINAPI wait_thread( void *arg )
{
    DWORD size;
    BYTE *p;

    while (!stop)
    {
        DWORD wait = WaitForSingleObject( read_event, 1000 );
        int count = 0;

        while ((p = pReceivePacket( session, &size )))
        {
            pReleaseReceivePacket( session, p );
            InterlockedIncrement( &received );
            count++;
        }
        if (wait == WAIT_TIMEOUT && count) InterlockedIncrement( &stalls );
    }
    return 0;
}

static void finish( HANDLE *threads, int count )
{
    WaitForMultipleObjects( count, threads, TRUE, INFINITE );
    while (count--) CloseHandle( threads[count] );
}

static int start( void *adapter )
{
    if (!(session = pStartSession( adapter, CAPACITY ))) { printf( "no session, err=%lu\n", GetLastError() ); return 0; }
    read_event = pGetReadWaitEvent( session );
    stop = received = released = sent = stalls = bad_data = 0;
    return 1;
}

int main( int argc, char **argv )
{
    HMODULE module;
    HANDLE threads[8];
    SOCKET out, in;
    WSADATA wsadata;
    void *adapter;
    int i, before, wait;
    DWORD number, last, order_errors, got, size;
    BYTE *a, *b, *p, buf[2048];
    FILE *f;

    setvbuf( stdout, NULL, _IONBF, 0 );
    if (argc < 2 || strcmp( argv[1], "--isolated" ))
    {
        printf( "this floods a network adapter: run it through wintun_threads.sh\n" );
        return 2;
    }
    if (argc > 2) seconds = atoi( argv[2] );
    WSAStartup( MAKEWORD( 2, 2 ), &wsadata );
    if (!(module = LoadLibraryA( "wintun.dll" ))) { printf( "no wintun.dll\n" ); return 1; }
#define LOAD(name) if (!(*(FARPROC *)&p##name = GetProcAddress( module, "Wintun" #name ))) { printf( "no " #name "\n" ); return 1; }
    LOAD( CreateAdapter ) LOAD( CloseAdapter ) LOAD( StartSession ) LOAD( EndSession ) LOAD( GetReadWaitEvent )
    LOAD( ReceivePacket ) LOAD( ReleaseReceivePacket ) LOAD( AllocateSendPacket ) LOAD( SendPacket )
#undef LOAD

    if (!(adapter = pCreateAdapter( L"thrprobe", L"Probe", NULL ))) { printf( "no adapter, err=%lu\n", GetLastError() ); return 1; }
    if ((f = fopen( "probe-ready", "wb" ))) fclose( f );
    for (i = 0; i < 300 && GetFileAttributesA( "go" ) == INVALID_FILE_ATTRIBUTES; i++) Sleep( 100 );
    out = udp_socket( "10.9.9.1", 0 );
    in = udp_socket( "10.9.9.1", 4998 );
    i = 500;
    setsockopt( in, SOL_SOCKET, SO_RCVTIMEO, (char *)&i, sizeof(i) );

    /* 1: one thread receives, three release */
    if (!start( adapter )) return 1;
    threads[0] = CreateThread( NULL, 0, receive_thread, NULL, 0, NULL );
    for (i = 1; i < 4; i++) threads[i] = CreateThread( NULL, 0, release_thread, NULL, 0, NULL );
    threads[4] = CreateThread( NULL, 0, generator, &out, 0, NULL );
    threads[5] = CreateThread( NULL, 0, generator, &out, 0, NULL );
    for (i = 0; i < seconds * 10; i++) Sleep( 100 );
    got = received;
    stop = 1;
    Sleep( 200 );
    stop = 2;
    finish( threads, 6 );
    printf( "receive/release: %s, damaged packets=%ld, all released=%s, still receives=%s\n",
            got > 1000 ? "ran" : "stopped early", bad_data, received == released ? "yes" : "no", receives( out ) ? "yes" : "no" );
    printf( "  (%lu packets)\n", got );
    pEndSession( session );

    /* 2: four threads allocate and send */
    if (!start( adapter )) return 1;
    before = count_free_packets();
    for (i = 0; i < 4; i++) threads[i] = CreateThread( NULL, 0, send_thread, NULL, 0, NULL );
    for (i = 0; i < seconds * 10; i++) Sleep( 100 );
    got = sent;
    stop = 1;
    finish( threads, 4 );
    i = count_free_packets();
    printf( "allocate/send: room afterwards=%s\n", i == before ? "same" : "different" );
    printf( "  (%lu packets, room %d then %d)\n", got, before, i );
    pEndSession( session );

    /* 3: wake-ups, with packets that arrive one by one */
    if (!start( adapter )) return 1;
    threads[0] = CreateThread( NULL, 0, wait_thread, NULL, 0, NULL );
    last = GetTickCount();
    for (number = 0; GetTickCount() - last < seconds * 1000; number++)
    {
        send_out( out, 100 );
        for (wait = 0; wait < (int)(number * 7 % 400); wait++) YieldProcessor();
        if (!(number % 64)) Sleep( 1 );
        if (!(number % 4096)) Sleep( 1200 );
    }
    stop = 1;
    finish( threads, 1 );
    printf( "wake-ups: missed=%s\n", stalls ? "yes" : "no" );
    printf( "  (%ld missed, %ld packets)\n", stalls, received );
    pEndSession( session );

    /* 4: does the event of a second session on the same adapter still work? */
    if (!start( adapter )) return 1;
    while (pReceivePacket( session, &size )) ;
    WaitForSingleObject( read_event, 300 );
    while (pReceivePacket( session, &size )) ;
    WaitForSingleObject( read_event, 300 );
    send_out( out, 100 );
    printf( "event in a later session: %s\n", WaitForSingleObject( read_event, 2000 ) ? "no" : "yes" );
    pEndSession( session );

    /* 5: the ring is full of packets that were not released */
    if (!start( adapter )) return 1;
    a = b = NULL;
    for (i = 0; i < 400; i++)
    {
        send_out( out, PACKET_SIZE - 28 );
        if (!(p = pReceivePacket( session, &size ))) { Sleep( 1 ); continue; }
        if (!a) a = p;
        b = p;
    }
    for (i = 0; i < 5; i++) { WaitForSingleObject( read_event, 100 ); pReceivePacket( session, &size ); }
    got = GetTickCount();
    for (i = 0, number = 0; GetTickCount() - got < 500; number++)
        if (!WaitForSingleObject( read_event, 50 )) { i++; if (pReceivePacket( session, &size )) i = -1000000; }
    printf( "full ring: receive=%s\n", i < 0 ? "packet" : "none" );
    printf( "  (%d wake-ups in 500 ms)\n", i );
    if (a) pReleaseReceivePacket( session, a );
    if (b && b != a) pReleaseReceivePacket( session, b );
    i = WaitForSingleObject( read_event, 2000 );
    p = pReceivePacket( session, &size );
    printf( "after a release: event=%s receive=%s\n", i ? "no" : "yes", p ? "packet" : "none" );
    pEndSession( session );

    /* 6: packets leave in the order of allocation */
    if (!start( adapter )) return 1;
    while (recv( in, (char *)buf, sizeof(buf), 0 ) > 0) ;
    a = pAllocateSendPacket( session, 60 );
    b = pAllocateSendPacket( session, 60 );
    if (a && b)
    {
        fill_packet( a, 60, 4998, 1 );
        fill_packet( b, 60, 4998, 2 );
        pSendPacket( session, b );
        i = recv( in, (char *)buf, sizeof(buf), 0 );
        printf( "second packet sent first: %s", i > 0 ? "delivered at once" : "held back" );
        pSendPacket( session, a );
        order_errors = 0;
        if (i > 0) memcpy( &last, buf, 4 );
        else last = 0;
        while (recv( in, (char *)buf, sizeof(buf), 0 ) > 0)
        {
            memcpy( &number, buf, 4 );
            if (number < last) order_errors++;
            last = number;
        }
        printf( "; order=%s\n", order_errors ? "changed" : "kept" );
    }

    /* 7: sizes that overflow */
    p = pAllocateSendPacket( session, 1000 );
    SetLastError( 0 );
    a = pAllocateSendPacket( session, 0xffffff00 );
    printf( "allocate 0xffffff00: %s err=%lu\n", a ? "packet" : "NULL", GetLastError() );
    if (p) { fill_packet( p, 1000, 4999, 0 ); pSendPacket( session, p ); }
    pEndSession( session );

    /* 8: the interface disappears during a session (the script deletes it) */
    if (!start( adapter )) return 1;
    if ((f = fopen( "delete-adapter", "wb" ))) fclose( f );
    for (i = 0; i < 50; i++)
    {
        while ((p = pReceivePacket( session, &size ))) pReleaseReceivePacket( session, p );
        if ((number = GetLastError()) != ERROR_NO_MORE_ITEMS) break;
        WaitForSingleObject( read_event, 100 );
    }
    printf( "interface deleted: receive err=%lu\n", number );
    {
        FILETIME t, k0, u0, k1, u1;
        GetProcessTimes( GetCurrentProcess(), &t, &t, &k0, &u0 );
        Sleep( 1000 );
        GetProcessTimes( GetCurrentProcess(), &t, &t, &k1, &u1 );
        i = (k1.dwLowDateTime - k0.dwLowDateTime + u1.dwLowDateTime - u0.dwLowDateTime) / 10000;
        printf( "  then idle: %s\n", i < 100 ? "yes" : "no, busy" );
    }
    pEndSession( session );

    pCloseAdapter( adapter );
    printf( "done\n" );
    return 0;
}
