/*
 * Probe three network interfaces that programs use to find their way around a
 * tunnel: which values IP_UNICAST_IF accepts, what DnsQueryConfig returns with
 * and without DNS_CONFIG_FLAG_ALLOC, and GetOwnerModuleFromUdp(6)Entry. It
 * only reads the configuration and opens local sockets. Run it on Windows and
 * under Wine and compare the outputs; addresses and names depend on the
 * machine and are only printed as properties.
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
#include <iphlpapi.h>
#include <windns.h>

#ifndef IP_UNICAST_IF
#define IP_UNICAST_IF 31
#endif

/* ---- IP_UNICAST_IF ---- */

static DWORD local_addr, local_index;

static void find_adapter(void)
{
    IP_ADAPTER_ADDRESSES *addrs, *a;
    ULONG size = 0;

    GetAdaptersAddresses( AF_INET, 0, NULL, NULL, &size );
    if (!(addrs = malloc( size )) || GetAdaptersAddresses( AF_INET, 0, NULL, addrs, &size )) return;
    for (a = addrs; a; a = a->Next)
    {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress) continue;
        local_addr = ((SOCKADDR_IN *)a->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr;
        local_index = a->IfIndex;
        break;
    }
    free( addrs );
}

static void test_unicast( const char *what, int type, DWORD value )
{
    SOCKET s = socket( AF_INET, type, 0 );
    struct sockaddr_in dst = {0}, src = {0};
    DWORD got = 0xdeadbeef, err;
    int len = sizeof(got), ret;

    WSASetLastError( 0 );
    ret = setsockopt( s, IPPROTO_IP, IP_UNICAST_IF, (char *)&value, sizeof(value) );
    err = WSAGetLastError();
    printf( "%s %s: set=%d err=%lu", type == SOCK_DGRAM ? "udp" : "tcp", what, ret, err );
    ret = getsockopt( s, IPPROTO_IP, IP_UNICAST_IF, (char *)&got, &len );
    printf( " get=%d %s", ret, !got ? "0" : got == local_index ? "index, host order" :
            got == htonl( local_index ) ? "index, network order" : got == value ? "value as set" : got < 256 ? "small number" : "other" );
    if (type == SOCK_DGRAM)
    {
        dst.sin_family = AF_INET;
        dst.sin_port = htons( 9 );
        dst.sin_addr.s_addr = htonl( 0xc6336401 ); /* 198.51.100.1, documentation range; connect sends nothing */
        WSASetLastError( 0 );
        ret = connect( s, (struct sockaddr *)&dst, sizeof(dst) );
        err = WSAGetLastError();
        len = sizeof(src);
        getsockname( s, (struct sockaddr *)&src, &len );
        printf( " connect=%d err=%lu source=%s", ret, err, src.sin_addr.s_addr == local_addr ? "adapter" :
                !src.sin_addr.s_addr ? "none" : "other" );
    }
    printf( "\n" );
    closesocket( s );
}

static void unicast_if(void)
{
    static const int types[] = { SOCK_DGRAM, SOCK_STREAM };
    int i;

    printf( "== IP_UNICAST_IF ==\n" );
    find_adapter();
    if (!local_index) { printf( "no adapter\n" ); return; }
    for (i = 0; i < 2; i++)
    {
        test_unicast( "0", types[i], 0 );
        test_unicast( "index, network order", types[i], htonl( local_index ) );
        test_unicast( "index, host order", types[i], local_index );
        test_unicast( "index that does not exist", types[i], htonl( 0xfffff0 ) );
        test_unicast( "address of the adapter", types[i], local_addr );
        test_unicast( "127.0.0.1", types[i], htonl( INADDR_LOOPBACK ) );
        test_unicast( "address that is not local", types[i], htonl( 0xc6336402 ) );
    }
}

/* ---- DnsQueryConfig ---- */

static const char *config_names[] =
{
    "PrimaryDomainName_W", "PrimaryDomainName_A", "PrimaryDomainName_UTF8",
    "AdapterDomainName_W", "AdapterDomainName_A", "AdapterDomainName_UTF8",
    "DnsServerList", "SearchList", "AdapterInfo", "PrimaryHostNameRegistrationEnabled",
    "AdapterHostNameRegistrationEnabled", "AddressRegistrationMaxCount",
    "HostName_W", "HostName_A", "HostName_UTF8",
    "FullHostName_W", "FullHostName_A", "FullHostName_UTF8", "NameServer",
};

/* describe a length by what it is derived from, so that machines compare */
static void print_len( int config, const void *data, DWORD len )
{
    int wide = config == 0 || config == 3 || config == 12 || config == 15;
    DWORD chars;

    if (config == 6)
    {
        const IP4_ARRAY *array = data;
        printf( " len=%s count=%s", len == FIELD_OFFSET( IP4_ARRAY, AddrArray[array->AddrCount] ) ? "exact" : "other",
                array->AddrCount ? "nonzero" : "0" );
        return;
    }
    if (config > 5 && config < 12) { printf( " len=%lu", len ); return; }
    chars = wide ? lstrlenW( data ) + 1 : lstrlenA( data ) + 1;
    printf( " len=%s%s", wide ? (len == chars * 2 ? "bytes" : len == chars ? "chars" : "other") :
            len == chars ? "bytes" : "other", chars == 1 ? " (empty)" : "" );
}

static void dns_config(void)
{
    char buf[2048];
    DWORD len, need;
    DNS_STATUS ret;
    void *ptr;
    int i;

    printf( "== DnsQueryConfig ==\n" );
    for (i = 0; i < 19; i++)
    {
        len = 0xdead;
        ret = DnsQueryConfig( i, 0, NULL, NULL, NULL, &len );
        printf( "%d %s: size query ret=%ld%s", i, config_names[i], ret, len == 0xdead ? " len untouched" : "" );
        need = len;

        memset( buf, 0xcc, sizeof(buf) );
        len = sizeof(buf);
        ret = DnsQueryConfig( i, 0, NULL, NULL, buf, &len );
        printf( "; buffer ret=%ld", ret );
        if (!ret) { print_len( i, buf, len ); printf( "%s", need == len ? "" : " differs from size query" ); }

        len = 1;
        ret = DnsQueryConfig( i, 0, NULL, NULL, buf, &len );
        printf( "; short ret=%ld%s", ret, len == need ? " len=needed" : len == 1 ? " len untouched" : "" );

        ptr = (void *)(ULONG_PTR)0xdeadbee0;
        len = sizeof(ptr);
        ret = DnsQueryConfig( i, 1, NULL, NULL, &ptr, &len );
        printf( "; alloc ret=%ld ptr=%s", ret, ptr == (void *)(ULONG_PTR)0xdeadbee0 ? "untouched" : ptr ? "set" : "NULL" );
        if (!ret && ptr && ptr != (void *)(ULONG_PTR)0xdeadbee0)
        {
            print_len( i, ptr, len );
            printf( " process heap=%s", HeapValidate( GetProcessHeap(), 0, ptr ) ? "yes" : "no" );
            printf( " LocalFree=%s", LocalFree( ptr ) ? "failed" : "ok" );
        }
        else printf( " len=%s", len == sizeof(ptr) ? "pointer" : !len ? "0" : "other" );
        printf( "\n" );
        fflush( stdout );
    }

    for (i = 0; i < 5; i++)
    {
        static const DWORD lens[] = { 0, 1, sizeof(void *) - 1, sizeof(void *) + 1, 4096 };
        static const char *names[] = { "0", "1", "one less than a pointer", "one more than a pointer", "4096" };

        ptr = (void *)(ULONG_PTR)0xdeadbee0;
        len = lens[i];
        ret = DnsQueryConfig( 6, 1, NULL, NULL, &ptr, &len );
        printf( "alloc, len %s: ret=%ld", names[i], ret );
        if (!ret) { print_len( 6, ptr, len ); LocalFree( ptr ); }
        else printf( " ptr=%s len=%s", ptr == (void *)(ULONG_PTR)0xdeadbee0 ? "untouched" : "changed",
                     len == sizeof(ptr) ? "pointer" : len == lens[i] ? "untouched" : "other" );
        printf( "\n" );
    }
    for (i = 6; i < 13; i += 5)
    {
        len = 0;
        ret = DnsQueryConfig( i, 1, NULL, NULL, NULL, &len );
        printf( "alloc, no buffer, config %d: ret=%ld len=%s\n", i, ret, len == sizeof(ptr) ? "pointer" : !len ? "0" : "other" );
    }
    ptr = NULL;
    ret = DnsQueryConfig( 6, 1, NULL, NULL, &ptr, NULL );
    printf( "alloc, no len: ret=%ld ptr=%s\n", ret, ptr ? "set" : "NULL" );
    ptr = NULL;
    len = sizeof(ptr);
    ret = DnsQueryConfig( 6, 0x80000001, NULL, NULL, &ptr, &len );
    printf( "flags 0x80000001: ret=%ld", ret );
    if (!ret) print_len( 6, ptr, len );
    printf( "\n" );
}

/* ---- GetOwnerModuleFromUdpEntry ---- */

static DWORD (WINAPI *pUdp)( void *, int, void *, DWORD * );
static DWORD (WINAPI *pUdp6)( void *, int, void *, DWORD * );
static DWORD (WINAPI *pTcp)( void *, int, void *, DWORD * );

typedef struct { WCHAR *name, *path; } MODULE_INFO;

static const char *base_name( const WCHAR *path )
{
    static char buf[MAX_PATH];
    const WCHAR *p = wcsrchr( path, '\\' );
    WideCharToMultiByte( CP_ACP, 0, p ? p + 1 : path, -1, buf, sizeof(buf), NULL, NULL );
    return buf;
}

static void test_owner( const char *what, DWORD (WINAPI *func)( void *, int, void *, DWORD * ), void *row )
{
    union { MODULE_INFO info; char data[4096]; } buf;
    DWORD need = 0, len, ret;

    ret = func( row, 0, NULL, &need );
    printf( "%s: no buffer ret=%lu need=%s", what, ret, need ? "nonzero" : "0" );
    memset( &buf, 0, sizeof(buf) );
    len = sizeof(buf);
    ret = func( row, 0, &buf, &len );
    printf( "; ret=%lu", ret );
    if (!ret)
    {
        printf( " name=%s", base_name( buf.info.name ) );
        printf( " path ends in %s%s", base_name( buf.info.path ), wcschr( buf.info.path, '\\' ) ? "" : " (no directory)" );
        printf( " len=%s", len == need ? "needed" : len == sizeof(buf) ? "untouched" : "other" );
    }
    if (need)
    {
        len = need - 1;
        ret = func( row, 0, &buf, &len );
        printf( "; one byte short ret=%lu len=%s", ret, len == need ? "needed" : "other" );
    }
    printf( "\n" );
}

static void owner_module(void)
{
    HMODULE module = GetModuleHandleA( "iphlpapi.dll" );
    MIB_UDPTABLE_OWNER_MODULE *udp;
    MIB_UDP6TABLE_OWNER_MODULE *udp6;
    MIB_UDPROW_OWNER_MODULE row;
    struct sockaddr_in6 addr6 = {0};
    struct sockaddr_in addr = {0};
    char buf[1024];
    DWORD size, i, ret;
    int len;
    SOCKET s, s6;

    printf( "== GetOwnerModuleFromUdpEntry ==\n" );
    pTcp = (void *)GetProcAddress( module, "GetOwnerModuleFromTcpEntry" );
    pUdp = (void *)GetProcAddress( module, "GetOwnerModuleFromUdpEntry" );
    pUdp6 = (void *)GetProcAddress( module, "GetOwnerModuleFromUdp6Entry" );
    printf( "exports: tcp=%d udp=%d udp6=%d\n", !!pTcp, !!pUdp, !!pUdp6 );
    if (!pUdp || !pUdp6) return;

    s = socket( AF_INET, SOCK_DGRAM, 0 );
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
    bind( s, (struct sockaddr *)&addr, sizeof(addr) );
    len = sizeof(addr);
    getsockname( s, (struct sockaddr *)&addr, &len );
    size = 0;
    GetExtendedUdpTable( NULL, &size, FALSE, AF_INET, UDP_TABLE_OWNER_MODULE, 0 );
    udp = malloc( size += 4096 );
    ret = GetExtendedUdpTable( udp, &size, FALSE, AF_INET, UDP_TABLE_OWNER_MODULE, 0 );
    for (i = 0; !ret && i < udp->dwNumEntries; i++)
        if (udp->table[i].dwLocalPort == addr.sin_port) break;
    if (ret || i == udp->dwNumEntries) printf( "udp: own socket not in the table, ret=%lu\n", ret );
    else
    {
        printf( "udp row: pid=%s\n", udp->table[i].dwOwningPid == GetCurrentProcessId() ? "own" : "other" );
        test_owner( "udp", pUdp, &udp->table[i] );

        size = sizeof(buf);
        ret = pUdp( NULL, 0, buf, &size );
        printf( "udp no row: ret=%lu\n", ret );
        ret = pUdp( &udp->table[i], 0, buf, NULL );
        printf( "udp no size: ret=%lu\n", ret );
        ret = pUdp( &udp->table[i], 1, buf, &size );
        printf( "udp class 1: ret=%lu\n", ret );
        row = udp->table[i];
        row.dwOwningPid = 0;
        test_owner( "udp pid 0", pUdp, &row );
        row.dwOwningPid = 0x7ffffffc;
        test_owner( "udp pid that does not exist", pUdp, &row );
    }

    s6 = socket( AF_INET6, SOCK_DGRAM, 0 );
    addr6.sin6_family = AF_INET6;
    addr6.sin6_addr.s6_addr[15] = 1;
    bind( s6, (struct sockaddr *)&addr6, sizeof(addr6) );
    len = sizeof(addr6);
    getsockname( s6, (struct sockaddr *)&addr6, &len );
    size = 0;
    GetExtendedUdpTable( NULL, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_MODULE, 0 );
    udp6 = malloc( size += 4096 );
    ret = GetExtendedUdpTable( udp6, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_MODULE, 0 );
    for (i = 0; !ret && i < udp6->dwNumEntries; i++)
        if (udp6->table[i].dwLocalPort == addr6.sin6_port) break;
    if (ret || i == udp6->dwNumEntries) printf( "udp6: own socket not in the table, ret=%lu\n", ret );
    else test_owner( "udp6", pUdp6, &udp6->table[i] );
    closesocket( s );
    closesocket( s6 );
}

int main(void)
{
    WSADATA wsadata;

    setvbuf( stdout, NULL, _IONBF, 0 );
    WSAStartup( MAKEWORD( 2, 2 ), &wsadata );
    unicast_if();
    owner_module();
    dns_config();
    printf( "done\n" );
    return 0;
}
