/*
 * PROJECT:     LiberNT HTTP Server
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bounded HTTP/1 request framing
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */
#pragma once

#include <stddef.h>

int HttpRouteMatches(const char *Prefix, size_t PrefixLength, const char *Target, size_t TargetLength);

#define HTTP_MAX_HEADER_BYTES 16384
#define HTTP_MAX_BODY_BYTES (1024 * 1024)
#define HTTP_MAX_FIELDS 100

typedef enum _HTTP_PARSE_STATUS
{
    HttpParseComplete,
    HttpParseIncomplete,
    HttpParseInvalid,
    HttpParseTooLarge,
    HttpParseUnsupported
} HTTP_PARSE_STATUS;

typedef struct _HTTP_FIELD
{
    unsigned short NameOffset;
    unsigned short NameLength;
    unsigned short ValueOffset;
    unsigned short ValueLength;
} HTTP_FIELD;

typedef struct _HTTP_FRAME
{
    size_t MethodLength;
    size_t TargetOffset;
    size_t TargetLength;
    size_t HostOffset;
    size_t HostLength;
    size_t HeaderBytes;
    size_t BodyBytes;
    unsigned int FieldCount;
    HTTP_FIELD Fields[HTTP_MAX_FIELDS];
} HTTP_FRAME;

HTTP_PARSE_STATUS
HttpParseFrame(const char *Buffer, size_t Size, HTTP_FRAME *Frame);
