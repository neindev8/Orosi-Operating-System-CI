/*
 * PROJECT:     LiberNT host-native tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Native WiFi handshakes after many failed attempts
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "../../../drivers/network/nwifi/supplicant.c"
#include <rsna_eapol.h>
#include <rsna_hmac.h>
#include <rsna_kdf.h>
#include <rsna_sha1.h>

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define ATTEMPTS 64

static struct { NDIS_IO_WORKITEM_ROUTINE Routine; PVOID Context; } Queue[256];
static ULONG Queued, LinksUp, NonceCount;
static UCHAR Reply[256], Nonces[1024][RSNA_NONCE_LEN];
static ULONG ReplyLength;
static NWIFI_ADAPTER Adapter = { 1, { 2, 0, 0, 0, 0, 2 } };
static UCHAR ApMac[6] = { 2, 0, 0, 0, 0, 1 };
static NWIFI_MSM Msm;

PVOID NwifiAllocate(SIZE_T Size) { return calloc(1, Size); }
VOID NwifiFree(PVOID Buffer) { free(Buffer); }
VOID NwifiQueueNotification(ULONG Index, NWIFI_NOTIFICATION_CODE Code, NDIS_STATUS Status) { (void)Index; (void)Code; (void)Status; }
VOID NwifiMsmLinkUp(PNWIFI_MSM M, BOOLEAN Secure) { (void)M; CHECK(Secure); LinksUp++; }
VOID NwifiMsmCompleteWorkItem(PNWIFI_MSM M, NDIS_HANDLE Item) { (void)M; (void)Item; }
BOOLEAN NwifiMsmBssUsesSaeH2e(PNWIFI_MSM M, const UCHAR *Bssid) { (void)M; (void)Bssid; return FALSE; }

NDIS_STATUS NwifiDoRequest(PNWIFI_ADAPTER A, NDIS_REQUEST_TYPE Type, NDIS_OID Oid, PVOID Buffer, ULONG Length, PULONG Processed)
{
    (void)A; (void)Type; (void)Oid; (void)Buffer; (void)Length; (void)Processed;
    return NDIS_STATUS_SUCCESS;
}

NTSTATUS BCryptGenRandom(PVOID Algorithm, PUCHAR Buffer, ULONG Length, ULONG Flags)
{
    static uint64_t State = 1;

    (void)Algorithm; (void)Flags;
    CHECK(Msm.Lock == 0);
    while (Length--)
    {
        State = State * 6364136223846793005ULL + 1442695040888963407ULL;
        *Buffer++ = (UCHAR)(State >> 56);
    }
    return 0;
}

BOOLEAN NwifiMsmQueueWorkItem(PNWIFI_MSM M, NDIS_IO_WORKITEM_ROUTINE Routine, PVOID Context)
{
    CHECK(M->Lock == 0 && Queued < ARRAYSIZE(Queue));
    Queue[Queued].Routine = Routine;
    Queue[Queued++].Context = Context;
    return TRUE;
}

NDIS_STATUS NwifiInjectL2Frame(PNWIFI_ADAPTER A, PUCHAR Mac, USHORT Type, PUCHAR Payload, ULONG Length, BOOLEAN Plain)
{
    (void)A; (void)Mac; (void)Plain;
    CHECK(Type == EAPOL_ETHERTYPE && Length <= sizeof(Reply));
    memcpy(Reply, Payload, Length);
    ReplyLength = Length;
    return NDIS_STATUS_SUCCESS;
}

static void RunWorkItems(void)
{
    ULONG Index;

    for (Index = 0; Index < Queued; Index++)
        Queue[Index].Routine(Queue[Index].Context, NULL);
    Queued = 0;
}

static ULONG BuildFrame(PUCHAR Frame, USHORT Info, UCHAR Replay, UCHAR Anonce, const UCHAR *Kck, const UCHAR *Data, ULONG DataLength)
{
    PUCHAR Body = Frame + EAPOL_HDR_LEN;
    ULONG BodyLength = KEYDESC_FIXED_LEN + DataLength;
    UCHAR Mic[RSNA_SHA1_DIGEST_LEN];

    memset(Frame, 0, EAPOL_HDR_LEN + BodyLength);
    Frame[EAPOL_OFF_VERSION] = EAPOL_VERSION_2004;
    Frame[EAPOL_OFF_TYPE] = EAPOL_TYPE_KEY;
    Frame[EAPOL_OFF_LENGTH + 1] = (UCHAR)BodyLength;
    Body[KEYDESC_OFF_TYPE] = EAPOL_KEY_DESC_RSN;
    Body[KEYDESC_OFF_KEYINFO] = (UCHAR)(Info >> 8);
    Body[KEYDESC_OFF_KEYINFO + 1] = (UCHAR)Info;
    Body[KEYDESC_OFF_KEYLEN + 1] = 16;
    Body[KEYDESC_OFF_REPLAY + 7] = Replay;
    memset(&Body[KEYDESC_OFF_NONCE], Anonce, RSNA_NONCE_LEN);
    Body[KEYDESC_OFF_DATALEN + 1] = (UCHAR)DataLength;
    if (DataLength)
        memcpy(&Body[KEYDESC_OFF_DATA], Data, DataLength);
    if (Kck)
    {
        RsnaHmacSha1(Kck, RSNA_KCK_LEN, Frame, EAPOL_HDR_LEN + BodyLength, Mic);
        memcpy(&Body[KEYDESC_OFF_MIC], Mic, KEYDESC_MIC_LEN);
    }
    return EAPOL_HDR_LEN + BodyLength;
}

/* Returns FALSE when no message 2 answers this message 1. */
static BOOLEAN Message1(UCHAR Replay, UCHAR Anonce, PUCHAR Snonce)
{
    UCHAR Frame[256];
    ULONG Length = BuildFrame(Frame, KEYINFO_VER_HMAC_SHA1_AES | KEYINFO_KEY_TYPE | KEYINFO_KEY_ACK, Replay, Anonce, NULL, NULL, 0);

    ReplyLength = 0;
    NwifiSupplicantRxEapol(&Msm, Frame, Length, ApMac, Adapter.MacAddress);
    if (ReplyLength == 0)
        return FALSE;
    memcpy(Snonce, &Reply[EAPOL_HDR_LEN + KEYDESC_OFF_NONCE], RSNA_NONCE_LEN);
    return TRUE;
}

static void RecordNewNonce(const UCHAR *Snonce)
{
    ULONG Index;

    for (Index = 0; Index < NonceCount; Index++)
        CHECK(memcmp(Nonces[Index], Snonce, RSNA_NONCE_LEN) != 0);
    CHECK(NonceCount < ARRAYSIZE(Nonces));
    memcpy(Nonces[NonceCount++], Snonce, RSNA_NONCE_LEN);
}

static void Message3(UCHAR Replay, UCHAR Anonce, const UCHAR *Snonce)
{
    UCHAR Gtk[24] = { 0xDD, 22, 0x00, 0x0F, 0xAC, 0x01, 0x01, 0x00, 0x55 };
    UCHAR Frame[256], AnonceBytes[RSNA_NONCE_LEN], Ptk[RSNA_PTK_CCMP_LEN];
    ULONG Length;

    memset(AnonceBytes, Anonce, sizeof(AnonceBytes));
    RsnaDerivePtk(Msm.Supplicant->Ctx.pmk, ApMac, Adapter.MacAddress, AnonceBytes, Snonce, Ptk, sizeof(Ptk));
    Length = BuildFrame(Frame, KEYINFO_VER_HMAC_SHA1_AES | KEYINFO_KEY_TYPE | KEYINFO_KEY_ACK | KEYINFO_KEY_MIC | KEYINFO_INSTALL | KEYINFO_SECURE,
                        Replay, Anonce, Ptk, Gtk, sizeof(Gtk));
    NwifiSupplicantRxEapol(&Msm, Frame, Length, ApMac, Adapter.MacAddress);
}

static void Connect(void)
{
    static UCHAR Passphrase[] = "test passphrase";

    if (Msm.Supplicant)
        NwifiSupplicantFree(&Msm);
    memset(&Msm, 0, sizeof(Msm));
    Msm.Adapter = &Adapter;
    memcpy(Msm.Connect.Ssid.ucSSID, "test", 4);
    Msm.Connect.Ssid.uSSIDLength = 4;
    Msm.Connect.AuthAlgorithm = DOT11_AUTH_ALGO_RSNA_PSK;
    Msm.Connect.UnicastCipher = DOT11_CIPHER_ALGO_CCMP;
    Msm.Connect.MulticastCipher = DOT11_CIPHER_ALGO_CCMP;
    CHECK(NwifiSupplicantSetPassphrase(&Msm, Passphrase, sizeof(Passphrase) - 1) == NDIS_STATUS_SUCCESS);
    CHECK(NwifiSupplicantStart(&Msm) == NDIS_STATUS_SUCCESS);
    LinksUp = 0;
}

static void GoodHandshake(void)
{
    UCHAR Snonce[RSNA_NONCE_LEN];

    NwifiSupplicantSetAssociation(&Msm, ApMac, NULL, 0);
    RunWorkItems();
    CHECK(Message1(1, 0xA0, Snonce));
    RecordNewNonce(Snonce);
    Message3(2, 0xA0, Snonce);
    RunWorkItems();
    CHECK(LinksUp == 1);
}

int main(int argc, char **argv)
{
    UCHAR Snonce[RSNA_NONCE_LEN], Again[RSNA_NONCE_LEN];
    ULONG Attempt;

    CHECK(argc == 2);
    Connect();
    if (!strcmp(argv[1], "failed-attempts"))
    {
        for (Attempt = 0; Attempt < ATTEMPTS; Attempt++)
        {
            NwifiSupplicantSetAssociation(&Msm, ApMac, NULL, 0);
            RunWorkItems();
            CHECK(Message1(1, (UCHAR)Attempt, Snonce));
            RecordNewNonce(Snonce);
            NwifiSupplicantResetSession(&Msm);
        }
    }
    else if (!strcmp(argv[1], "short-associations"))
    {
        /* The association is gone before its work item runs. */
        for (Attempt = 0; Attempt < ATTEMPTS; Attempt++)
        {
            NwifiSupplicantSetAssociation(&Msm, ApMac, NULL, 0);
            CHECK(Message1(1, (UCHAR)Attempt, Snonce));
            RecordNewNonce(Snonce);
            NwifiSupplicantResetSession(&Msm);
            RunWorkItems();
        }
    }
    else
    {
        CHECK(!strcmp(argv[1], "repeated-message1"));
        NwifiSupplicantSetAssociation(&Msm, ApMac, NULL, 0);
        CHECK(Message1(1, 0, Snonce));
        RecordNewNonce(Snonce);
        for (Attempt = 1; Attempt < 200; Attempt++)
        {
            CHECK(Message1((UCHAR)(Attempt + 1), 0, Again));
            CHECK(memcmp(Snonce, Again, sizeof(Snonce)) == 0);
        }
        NwifiSupplicantResetSession(&Msm);
    }
    GoodHandshake();
    NwifiSupplicantFree(&Msm);
    printf("%s: ok, %u nonces, none used twice\n", argv[1], NonceCount);
    return 0;
}
