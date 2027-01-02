/*
 * PROJECT:     LiberNT HTTP Server
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Frame origin-form requests without allocating or modifying input
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include "frame.h"

int
HttpRouteMatches(const char *Prefix, size_t PrefixLength, const char *Target, size_t TargetLength)
{
    size_t Index, Segment = 1;

    if (!PrefixLength)
        return 1;
    if (TargetLength < PrefixLength || Prefix[0] != '/' || Prefix[PrefixLength - 1] != '/')
        return 0;
    for (Index = 0; Index < TargetLength; Index++)
    {
        char Ch = Target[Index];
        if (Ch == '?')
            break;
        if (Ch >= 'A' && Ch <= 'Z')
            Ch += 'a' - 'A';
        if (Index < PrefixLength && Ch != Prefix[Index])
            return 0;
        if (Ch == '/')
        {
            if (Index && (Segment == Index || Target[Index - 1] == '.'))
                return 0;
            Segment = Index + 1;
        }
        else if (!(Ch >= 'a' && Ch <= 'z') && !(Ch >= '0' && Ch <= '9') &&
                 Ch != '-' && Ch != '_' && Ch != '.' && Ch != '~')
            return 0;
    }
    return Index >= PrefixLength && Target[Index - 1] != '.';
}

static int
HttpToken(char Ch)
{
    const char *Extra = "!#$%&'*+-.^_`|~";

    if ((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9'))
        return 1;
    while (*Extra)
        if (*Extra++ == Ch)
            return 1;
    return 0;
}

static int
HttpMatches(const char *Text, size_t Length, const char *Lower)
{
    while (Length && *Lower)
    {
        char Ch = *Text++;
        if (Ch >= 'A' && Ch <= 'Z')
            Ch += 'a' - 'A';
        if (Ch != *Lower++)
            return 0;
        Length--;
    }
    return !Length && !*Lower;
}

static HTTP_PARSE_STATUS
HttpRequestLine(const char *Line, size_t End, HTTP_FRAME *Frame, int *RequireHost)
{
    size_t Index = 0;
    const char *Prefix = "HTTP/1.";

    while (Index < End && HttpToken(Line[Index]))
        Index++;
    if (!Index || Index == End || Line[Index] != ' ')
        return HttpParseInvalid;
    Frame->MethodLength = Index;
    Frame->TargetOffset = ++Index;
    if (Index == End || Line[Index] != '/')
        return HttpParseInvalid;
    while (Index < End && Line[Index] != ' ')
    {
        unsigned char Ch = Line[Index++];
        if (Ch < 0x21 || Ch > 0x7e || Ch == '#' || Ch == '\\')
            return HttpParseInvalid;
    }
    Frame->TargetLength = Index - Frame->TargetOffset;
    if (End - Index != 9)
        return HttpParseInvalid;
    Index++;
    while (*Prefix)
        if (Line[Index++] != *Prefix++)
            return HttpParseInvalid;
    if (Line[Index] != '0' && Line[Index] != '1')
        return HttpParseUnsupported;
    *RequireHost = Line[Index] == '1';
    return HttpParseComplete;
}

HTTP_PARSE_STATUS
HttpParseFrame(const char *Buffer, size_t Size, HTTP_FRAME *Frame)
{
    HTTP_FRAME Result = {0};
    size_t Start = 0, End, Index, NameLength, Value, Limit;
    unsigned int Fields = 0;
    int HasLength = 0, RequireHost = 0;
    HTTP_PARSE_STATUS Status;

    if (!Buffer || !Frame)
        return HttpParseInvalid;
    Limit = Size < HTTP_MAX_HEADER_BYTES ? Size : HTTP_MAX_HEADER_BYTES;
    while (Start < Limit)
    {
        for (End = Start; End < Limit && Buffer[End] != '\r'; End++)
        {
            unsigned char Ch = Buffer[End];
            if ((Ch < 32 && Ch != '\t') || Ch == 127)
                return HttpParseInvalid;
        }
        if (End + 1 >= Limit)
            break;
        if (Buffer[End + 1] != '\n')
            return HttpParseInvalid;

        if (!Start)
        {
            Status = HttpRequestLine(Buffer, End, &Result, &RequireHost);
            if (Status != HttpParseComplete)
                return Status;
            Start = End + 2;
            continue;
        }
        if (End == Start)
        {
            if (RequireHost && !Result.HostLength)
                return HttpParseInvalid;
            Result.HeaderBytes = End + 2;
            if (Size - Result.HeaderBytes < Result.BodyBytes)
                return HttpParseIncomplete;
            *Frame = Result;
            return HttpParseComplete;
        }
        if (++Fields > HTTP_MAX_FIELDS)
            return HttpParseTooLarge;
        for (Index = Start; Index < End && HttpToken(Buffer[Index]); Index++)
            ;
        if (Index == Start || Index == End || Buffer[Index] != ':')
            return HttpParseInvalid;
        NameLength = Index - Start;
        Value = Index + 1;
        Index = End + 2;
        while (Value < End && (Buffer[Value] == ' ' || Buffer[Value] == '\t'))
            Value++;
        while (End > Value && (Buffer[End - 1] == ' ' || Buffer[End - 1] == '\t'))
            End--;
        Result.Fields[Fields - 1].NameOffset = (unsigned short)Start;
        Result.Fields[Fields - 1].NameLength = (unsigned short)NameLength;
        Result.Fields[Fields - 1].ValueOffset = (unsigned short)Value;
        Result.Fields[Fields - 1].ValueLength = (unsigned short)(End - Value);
        Result.FieldCount = Fields;

        if (HttpMatches(Buffer + Start, NameLength, "host"))
        {
            if (Result.HostLength || Value == End)
                return HttpParseInvalid;
            Result.HostOffset = Value;
            Result.HostLength = End - Value;
            while (Value < End)
            {
                unsigned char Ch = Buffer[Value++];
                if (Ch <= 32 || Ch >= 127 || Ch == ',' || Ch == '/' || Ch == '\\' ||
                    Ch == '?' || Ch == '#' || Ch == '@')
                    return HttpParseInvalid;
            }
        }
        else if (HttpMatches(Buffer + Start, NameLength, "content-length"))
        {
            if (HasLength || Value == End)
                return HttpParseInvalid;
            HasLength = 1;
            while (Value < End)
            {
                unsigned int Digit = (unsigned char)Buffer[Value++] - '0';
                if (Digit > 9)
                    return HttpParseInvalid;
                if (Result.BodyBytes > (HTTP_MAX_BODY_BYTES - Digit) / 10)
                    return HttpParseTooLarge;
                Result.BodyBytes = Result.BodyBytes * 10 + Digit;
            }
        }
        else if (HttpMatches(Buffer + Start, NameLength, "transfer-encoding") ||
                 HttpMatches(Buffer + Start, NameLength, "upgrade") ||
                 HttpMatches(Buffer + Start, NameLength, "expect"))
            return HttpParseUnsupported;
        Start = Index;
    }
    return Limit == HTTP_MAX_HEADER_BYTES ? HttpParseTooLarge : HttpParseIncomplete;
}
