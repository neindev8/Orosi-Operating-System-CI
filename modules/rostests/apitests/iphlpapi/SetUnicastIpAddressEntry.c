/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     SetUnicastIpAddressEntry changes an existing IPv4 address
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>

#define TEST_ADDRESS_V4     0x0a4d0008  /* 10.77.0.8, host order */
#define ABSENT_ADDRESS_V4   0x0a4d00f8  /* 10.77.0.248, never created */
/* 10.77.0.11: its low two bits are set, so a /30 makes it that network's
   directed broadcast. The address above can never be one, whatever the
   prefix, because its lowest bit is clear. */
#define BCAST_PROBE_V4      0x0a4d000b
#define TEST_PREFIX_V4      24
/* 10.77.0.24, on the same /24 as the address above, and 10.77.0.0 itself */
#define NEIGHBOUR_ADDRESS_V4 0x0a4d0018
#define TEST_NETWORK_V4     0x0a4d0000
/* Wide enough that 10.77.0.0/24 is no longer the address's own network */
#define WIDE_PREFIX_V4      16

/* Lifetimes to write. Both are finite and distinguishable from the infinite
   value the initializer leaves, so a read-back cannot pass by accident. */
#define TEST_PREFERRED      1200
#define TEST_VALID          2400
#define SHORT_ADDRESS_V4    0x0a4d0009  /* 10.77.0.9, used for the expiry */
#define SHORT_VALID         3           /* seconds, short enough to watch */
#define EXPIRY_GRACE        12000       /* ms to wait before calling it stuck */

static NET_LUID TestLuid;

static BOOLEAN FindTestInterface(VOID)
{
    PMIB_IF_TABLE2 Table = NULL;
    ULONG i;
    BOOLEAN Found = FALSE;

    if (GetIfTable2(&Table) != NO_ERROR || Table == NULL)
    {
        skip("GetIfTable2 failed, no interface to test on\n");
        return FALSE;
    }

    for (i = 0; i < Table->NumEntries; i++)
    {
        MIB_IF_ROW2 *Row = &Table->Table[i];

        if (Row->Type == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        if (Row->OperStatus != IfOperStatusUp)
            continue;

        TestLuid = Row->InterfaceLuid;
        Found = TRUE;
        trace("testing on interface %lu\n", (ULONG)Row->InterfaceIndex);
        break;
    }

    FreeMibTable(Table);

    if (!Found)
        skip("no interface that is up and not loopback\n");

    return Found;
}

static VOID FillRow(_Out_ PMIB_UNICASTIPADDRESS_ROW Row, _In_ ULONG HostAddress)
{
    InitializeUnicastIpAddressEntry(Row);
    Row->InterfaceLuid = TestLuid;
    Row->Address.si_family = AF_INET;
    Row->Address.Ipv4.sin_family = AF_INET;
    Row->Address.Ipv4.sin_addr.s_addr = htonl(HostAddress);
}

/* Whether this interface has exactly this route: the network, the prefix
   length it was given with, and nothing else standing in for it. The length
   matters as much as the address here - widening 10.77.0.8 from /24 to /16
   produces 10.77.0.0/16, the same base address as the /24 it left, so an
   address-only check would be satisfied by the very route whose arrival is
   the thing in question. */
static BOOLEAN HasRoute(_In_ ULONG HostNetwork, _In_ UINT8 PrefixLength)
{
    MIB_IPFORWARD_TABLE2 *Routes = NULL;
    BOOLEAN Found = FALSE;
    ULONG i;

    if (GetIpForwardTable2(AF_INET, &Routes) != NO_ERROR)
        return FALSE;
    for (i = 0; i < Routes->NumEntries; i++)
    {
        const MIB_IPFORWARD_ROW2 *Route = &Routes->Table[i];

        if (Route->InterfaceLuid.Value == TestLuid.Value &&
            Route->DestinationPrefix.Prefix.si_family == AF_INET &&
            Route->DestinationPrefix.PrefixLength == PrefixLength &&
            Route->DestinationPrefix.Prefix.Ipv4.sin_addr.s_addr == htonl(HostNetwork))
        {
            Found = TRUE;
            break;
        }
    }
    FreeMibTable(Routes);
    return Found;
}

START_TEST(SetUnicastIpAddressEntry)
{
    MIB_UNICASTIPADDRESS_ROW Row, Read;
    WSADATA WsaData;
    DWORD Error;
    UINT8 PrefixBefore;

    if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
    {
        skip("WSAStartup failed\n");
        return;
    }

    if (!FindTestInterface())
    {
        WSACleanup();
        return;
    }

    /* Setting an address that is not there cannot be confused with setting
       one that is, so it is checked first and on its own. Whatever the error
       is, it must not be success: a caller that is told nothing went wrong
       will believe the address it named now holds what it asked for. */
    FillRow(&Row, ABSENT_ADDRESS_V4);
    Row.PreferredLifetime = TEST_PREFERRED;
    Row.ValidLifetime = TEST_VALID;
    Error = SetUnicastIpAddressEntry(&Row);
    ok(Error != NO_ERROR,
       "set on an address that was never created returned success\n");

    /* Everything below needs an address that exists, and creating it is not
       what is under test, so a failure here is reported as a skip rather
       than as a failure of the set. */
    FillRow(&Row, TEST_ADDRESS_V4);
    DeleteUnicastIpAddressEntry(&Row);

    FillRow(&Row, TEST_ADDRESS_V4);
    Row.OnLinkPrefixLength = TEST_PREFIX_V4;
    Error = CreateUnicastIpAddressEntry(&Row);
    if (Error != NO_ERROR)
    {
        skip("could not create the address to set: %lu\n", Error);
        WSACleanup();
        return;
    }

    FillRow(&Read, TEST_ADDRESS_V4);
    if (GetUnicastIpAddressEntry(&Read) != NO_ERROR)
    {
        skip("could not read the address back after creating it\n");
        FillRow(&Row, TEST_ADDRESS_V4);
        DeleteUnicastIpAddressEntry(&Row);
        WSACleanup();
        return;
    }
    PrefixBefore = Read.OnLinkPrefixLength;

    /* The call under test. The lifetimes are changed and the prefix length
       is left at the "unchanged" value, because a set that quietly writes
       255 into the prefix while reporting success is the failure mode most
       likely to go unnoticed. */
    FillRow(&Row, TEST_ADDRESS_V4);
    Row.PreferredLifetime = TEST_PREFERRED;
    Row.ValidLifetime = TEST_VALID;
    Error = SetUnicastIpAddressEntry(&Row);
    ok(Error == NO_ERROR,
       "SetUnicastIpAddressEntry on an IPv4 address returned %lu\n", Error);

    /* Returning success is not the same as having done anything, which is
       exactly how the create path misled me, so the change is read back
       rather than trusted. */
    FillRow(&Read, TEST_ADDRESS_V4);
    Error = GetUnicastIpAddressEntry(&Read);
    ok(Error == NO_ERROR, "GetUnicastIpAddressEntry after the set: %lu\n", Error);
    if (Error == NO_ERROR)
    {
        ok(Read.PreferredLifetime == TEST_PREFERRED,
           "PreferredLifetime read back as %lu, expected %lu\n",
           Read.PreferredLifetime, (ULONG)TEST_PREFERRED);
        ok(Read.ValidLifetime == TEST_VALID,
           "ValidLifetime read back as %lu, expected %lu\n",
           Read.ValidLifetime, (ULONG)TEST_VALID);
        ok(Read.OnLinkPrefixLength == PrefixBefore,
           "the prefix length was changed to %u by a set that did not ask "
           "for it, expected %u\n",
           Read.OnLinkPrefixLength, PrefixBefore);
    }

    /* A prefix length the address does not have now.
       Measured on Windows 11 26100, in
       win11-26100-setunicastipaddressentry-prefix-change.txt run j107: the
       call returns NO_ERROR and the address reads back with the prefix
       that was asked for, on a static address and on a DHCP lease alike. Reporting
       success and leaving the old prefix in place is the silent success
       this suite exists to catch. */
    {
        UINT8 NewPrefix = (PrefixBefore == 24) ? 16 : 24;

        FillRow(&Row, TEST_ADDRESS_V4);
        Row.PreferredLifetime = TEST_PREFERRED;
        Row.ValidLifetime = TEST_VALID;
        Row.OnLinkPrefixLength = NewPrefix;
        Error = SetUnicastIpAddressEntry(&Row);
        ok(Error == NO_ERROR,
           "a changed prefix length gave %lu, where Windows applies it and "
           "returns NO_ERROR\n", Error);

        if (Error == NO_ERROR)
        {
            Read.OnLinkPrefixLength = 0;
            FillRow(&Read, TEST_ADDRESS_V4);
            if (GetUnicastIpAddressEntry(&Read) != NO_ERROR)
            {
                ok(0, "the address could not be read back after its prefix "
                      "length was set\n");
            }
            else
            {
                ok(Read.OnLinkPrefixLength == NewPrefix,
                   "the set reported success for prefix length %u but the "
                   "address has %u\n", NewPrefix,
                   Read.OnLinkPrefixLength);
            }

            /* Put it back, so that what follows sees the address the rest of
               this file was written against. */
            FillRow(&Row, TEST_ADDRESS_V4);
            Row.PreferredLifetime = TEST_PREFERRED;
            Row.ValidLifetime = TEST_VALID;
            Row.OnLinkPrefixLength = PrefixBefore;
            SetUnicastIpAddressEntry(&Row);
        }
    }

    /* A prefix longer than the family has. Measured in the same run: 33 is
       refused with ERROR_INVALID_PARAMETER and the address keeps what it
       had, which is the one refusal that run found in this field. */
    {
        FillRow(&Row, TEST_ADDRESS_V4);
        Row.PreferredLifetime = TEST_PREFERRED;
        Row.ValidLifetime = TEST_VALID;
        Row.OnLinkPrefixLength = 33;
        Error = SetUnicastIpAddressEntry(&Row);
        ok(Error == ERROR_INVALID_PARAMETER,
           "prefix length 33 on an IPv4 address gave %lu, where Windows "
           "refuses it with ERROR_INVALID_PARAMETER\n", Error);

        Read.OnLinkPrefixLength = 0;
        FillRow(&Read, TEST_ADDRESS_V4);
        if (GetUnicastIpAddressEntry(&Read) == NO_ERROR)
        {
            ok(Read.OnLinkPrefixLength == PrefixBefore,
               "a refused prefix length left the address on %u, where it "
               "should still have %u\n", Read.OnLinkPrefixLength,
               PrefixBefore);
        }
    }

    /* A prefix the address cannot take, asked for together with new
       lifetimes. Whether Windows refuses a prefix that would make the
       address its own network's broadcast is not measured, so this does not
       say which answer is right: it says the answer has to be all of one or
       all of the other. A refusal that has already written the lifetimes is
       the partial success this suite exists to catch, and it reads back as
       a failed call on an address that quietly changed. */
    {
        MIB_UNICASTIPADDRESS_ROW Probe;

        FillRow(&Probe, BCAST_PROBE_V4);
        DeleteUnicastIpAddressEntry(&Probe);

        FillRow(&Probe, BCAST_PROBE_V4);
        Probe.OnLinkPrefixLength = TEST_PREFIX_V4;
        if (CreateUnicastIpAddressEntry(&Probe) != NO_ERROR)
        {
            skip("could not create the address for the broadcast case\n");
        }
        else
        {
            FillRow(&Probe, BCAST_PROBE_V4);
            Probe.PreferredLifetime = TEST_PREFERRED;
            Probe.ValidLifetime = TEST_VALID;
            Probe.OnLinkPrefixLength = 30;
            Error = SetUnicastIpAddressEntry(&Probe);

            FillRow(&Read, BCAST_PROBE_V4);
            if (GetUnicastIpAddressEntry(&Read) != NO_ERROR)
            {
                ok(0, "the broadcast-case address could not be read back\n");
            }
            else if (Error == NO_ERROR)
            {
                ok(Read.OnLinkPrefixLength == 30,
                   "the set was accepted but the address has prefix %u\n",
                   Read.OnLinkPrefixLength);
            }
            else
            {
                ok(Read.ValidLifetime != TEST_VALID ||
                   Read.PreferredLifetime != TEST_PREFERRED,
                   "the set was refused with %lu, yet the lifetimes it "
                   "carried were applied: preferred %lu valid %lu\n",
                   Error, Read.PreferredLifetime, Read.ValidLifetime);
            }

            FillRow(&Probe, BCAST_PROBE_V4);
            DeleteUnicastIpAddressEntry(&Probe);
        }
    }

    /* A valid lifetime shorter than the preferred one is not a thing an
       address can be, so it has to be refused rather than stored. */
    FillRow(&Row, TEST_ADDRESS_V4);
    Row.PreferredLifetime = TEST_VALID;
    Row.ValidLifetime = TEST_PREFERRED;
    Error = SetUnicastIpAddressEntry(&Row);
    ok(Error != NO_ERROR,
       "set with a valid lifetime shorter than the preferred one was "
       "accepted\n");

    FillRow(&Row, TEST_ADDRESS_V4);
    Error = DeleteUnicastIpAddressEntry(&Row);
    ok(Error == NO_ERROR, "DeleteUnicastIpAddressEntry returned %lu\n", Error);

    /* A lifetime asked for at create has to be honoured there too. The create
       path takes no lifetime of its own, so this is the check that it does not
       quietly drop what the caller asked for. */
    FillRow(&Row, TEST_ADDRESS_V4);
    Row.PreferredLifetime = TEST_PREFERRED;
    Row.ValidLifetime = TEST_VALID;
    Error = CreateUnicastIpAddressEntry(&Row);
    ok(Error == NO_ERROR, "create with lifetimes returned %lu\n", Error);
    if (Error == NO_ERROR)
    {
        FillRow(&Read, TEST_ADDRESS_V4);
        Error = GetUnicastIpAddressEntry(&Read);
        ok(Error == NO_ERROR, "reading back the created address returned %lu\n", Error);
        if (Error == NO_ERROR)
        {
            /* Read back as what is left rather than what was asked for, so a
               second or two may already have gone. Anything near the asked-for
               value is right; the constants are far enough apart that a
               dropped lifetime shows up as 0xFFFFFFFF, not as a small drift. */
            ok(Read.PreferredLifetime <= TEST_PREFERRED &&
               Read.PreferredLifetime > TEST_PREFERRED - 60,
               "PreferredLifetime after create read back as %lu, expected about %lu\n",
               Read.PreferredLifetime, (ULONG)TEST_PREFERRED);
            ok(Read.ValidLifetime <= TEST_VALID && Read.ValidLifetime > TEST_VALID - 60,
               "ValidLifetime after create read back as %lu, expected about %lu\n",
               Read.ValidLifetime, (ULONG)TEST_VALID);
        }
        FillRow(&Row, TEST_ADDRESS_V4);
        DeleteUnicastIpAddressEntry(&Row);
    }

    /* A valid lifetime that runs out has to take the address with it. A stored
       lifetime that is reported but never acted on is the same defect as a
       create that did nothing: the caller is told something that is not so. */
    FillRow(&Row, SHORT_ADDRESS_V4);
    Row.PreferredLifetime = SHORT_VALID;
    Row.ValidLifetime = SHORT_VALID;
    Error = CreateUnicastIpAddressEntry(&Row);
    ok(Error == NO_ERROR, "create with a short lifetime returned %lu\n", Error);
    if (Error == NO_ERROR)
    {
        ULONG Waited = 0;
        DWORD ReadError;

        /* The address has to be there to begin with. Without this check the
           loop below would end at once on an address that was never visible,
           and report that as a working expiry. */
        FillRow(&Read, SHORT_ADDRESS_V4);
        ReadError = GetUnicastIpAddressEntry(&Read);
        ok(ReadError == NO_ERROR,
           "the short-lived address was not readable right after it was "
           "created, GetUnicastIpAddressEntry returned %lu, so its expiry "
           "cannot be told from it never having been there\n", ReadError);

        /* Poll rather than sleep the whole grace period, so a working expiry
           costs about its own lifetime and only a broken one costs the wait. */
        while (ReadError == NO_ERROR)
        {
            if (Waited >= EXPIRY_GRACE)
                break;
            Sleep(500);
            Waited += 500;
            FillRow(&Read, SHORT_ADDRESS_V4);
            ReadError = GetUnicastIpAddressEntry(&Read);
        }

        ok(ReadError != NO_ERROR,
           "the address was still there %lu ms after a %u second valid "
           "lifetime, GetUnicastIpAddressEntry returned %lu\n",
           Waited, (unsigned)SHORT_VALID, ReadError);

        if (ReadError == NO_ERROR)
        {
            /* It outlived its lifetime, so clean it up by hand rather than
               leave it on the interface for whatever runs next. */
            FillRow(&Row, SHORT_ADDRESS_V4);
            DeleteUnicastIpAddressEntry(&Row);
        }
    }


    /* Two addresses on one network, and the one holding its on-link route
       moves off it. The other is still on 10.77.0.0/24, so that route has
       to stay behind for it: an address leaving a network it shares does
       not take the network away from what is left. Nothing else exercises
       this path, which is why it is here. */
    {
        MIB_UNICASTIPADDRESS_ROW Owner, Neighbour;
        DWORD OwnerError, NeighbourError;

        /* Whatever ran before this, start from a clean pair. */
        FillRow(&Owner, TEST_ADDRESS_V4);
        DeleteUnicastIpAddressEntry(&Owner);
        FillRow(&Neighbour, NEIGHBOUR_ADDRESS_V4);
        DeleteUnicastIpAddressEntry(&Neighbour);

        FillRow(&Owner, TEST_ADDRESS_V4);
        Owner.OnLinkPrefixLength = TEST_PREFIX_V4;
        OwnerError = CreateUnicastIpAddressEntry(&Owner);

        FillRow(&Neighbour, NEIGHBOUR_ADDRESS_V4);
        Neighbour.OnLinkPrefixLength = TEST_PREFIX_V4;
        NeighbourError = CreateUnicastIpAddressEntry(&Neighbour);

        if (OwnerError != NO_ERROR || NeighbourError != NO_ERROR)
        {
            skip("two addresses on one network could not be set up: %lu and %lu\n",
                 OwnerError, NeighbourError);
        }
        else
        {
            /* Before anything moves. Without this, a tree that never had the
               /24 at all would look the same afterwards as one that lost it,
               and the check below would be about nothing. */
            ok(HasRoute(TEST_NETWORK_V4, TEST_PREFIX_V4),
               "two addresses are on 10.77.0.0/24 and there is no route for it\n");

            FillRow(&Owner, TEST_ADDRESS_V4);
            Error = GetUnicastIpAddressEntry(&Owner);
            ok(Error == NO_ERROR, "reading back the address just created: %lu\n", Error);
            Owner.OnLinkPrefixLength = WIDE_PREFIX_V4;
            Error = SetUnicastIpAddressEntry(&Owner);
            ok(Error == NO_ERROR, "widening the prefix to /%u: %lu\n",
               (unsigned)WIDE_PREFIX_V4, Error);

            /* The address that moved takes its new network with it. */
            ok(HasRoute(TEST_NETWORK_V4, WIDE_PREFIX_V4),
               "10.77.0.8 was widened to /%u and got no route for that network\n",
               (unsigned)WIDE_PREFIX_V4);

            /* And leaves the old one behind for the address still on it. */
            ok(HasRoute(TEST_NETWORK_V4, TEST_PREFIX_V4),
               "the 10.77.0.0/24 route went with the address that moved off that "
               "network, and 10.77.0.24 is still on it\n");
        }

        if (NeighbourError == NO_ERROR)
        {
            FillRow(&Neighbour, NEIGHBOUR_ADDRESS_V4);
            DeleteUnicastIpAddressEntry(&Neighbour);
        }
        if (OwnerError == NO_ERROR)
        {
            FillRow(&Owner, TEST_ADDRESS_V4);
            DeleteUnicastIpAddressEntry(&Owner);
        }
    }

    WSACleanup();
}
