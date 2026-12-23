#pragma once

/* The SAE message helpers need only the message header, not the WDI data path. */
typedef struct _WDI_MESSAGE_HEADER
{
    UINT16 PortId;
    UINT16 Reserved;
    NDIS_STATUS Status;
    UINT32 TransactionId;
    UINT32 IhvSpecificId;
} WDI_MESSAGE_HEADER;

#define OID_WDI_SET_SAE_AUTH_PARAMS 1
