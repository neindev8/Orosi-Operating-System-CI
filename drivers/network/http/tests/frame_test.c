/*
 * PROJECT:     LiberNT HTTP Server tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     HTTP framing limits and malformed input
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include "../frame.h"
#include <stdio.h>
#include <string.h>

#define CHECK(Expression) \
    do { if (!(Expression)) { printf("frame_test.c:%d failed\n", __LINE__); return 1; } } while (0)
#define PARSE(Text) HttpParseFrame(Text, sizeof(Text) - 1, &Frame)
#define HEAD "POST /a HTTP/1.1\r\nHost: example.test\r\n"

int main(void)
{
    const char Request[] = HEAD "Content-Length: 3\r\n\r\nX\0Y";
    char Long[HTTP_MAX_HEADER_BYTES];
    size_t Index, Used;
    HTTP_FRAME Frame = {0};

    for (Index = 0; Index < sizeof(Request) - 1; Index++)
        CHECK(HttpParseFrame(Request, Index, &Frame) == HttpParseIncomplete);
    CHECK(PARSE(Request) == HttpParseComplete);
    CHECK(Frame.BodyBytes == 3 && Frame.HeaderBytes == sizeof(Request) - 4);
    CHECK(Frame.HostLength == 12 && Frame.MethodLength == 4 && Frame.TargetLength == 2);
    CHECK(PARSE("GET / HTTP/1.0\r\n\r\nnext") == HttpParseComplete);
    CHECK(Frame.HeaderBytes == 18);
    CHECK(PARSE("GET / HTTP/1.1\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE("GET / HTTP/1.1\n\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD "host: b\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD " Bad: a\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD "Bad : a\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD "Bad: \0\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD "Content-Length: 0\r\ncontent-length: 1\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD "Content-Length: -1\r\n\r\n") == HttpParseInvalid);
    CHECK(PARSE(HEAD "Content-Length: 999999999999999999999\r\n\r\n") == HttpParseTooLarge);
    CHECK(PARSE(HEAD "Content-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n") == HttpParseUnsupported);
    CHECK(HttpRouteMatches("/api/", 5, "/API/item?x=1", 13));
    CHECK(HttpRouteMatches("/api/", 5, "/api/", 5));
    CHECK(!HttpRouteMatches("/api/", 5, "/api", 4));
    CHECK(!HttpRouteMatches("/api/", 5, "/apis/", 6));
    CHECK(!HttpRouteMatches("/api/", 5, "/api/../b", 9));
    CHECK(!HttpRouteMatches("/api/", 5, "/api/%2f", 8));
    CHECK(!HttpRouteMatches("/api/", 5, "/api//b", 7));
    CHECK(!HttpRouteMatches("/api/", 5, "/api/..", 7));
    memset(Long, 'A', sizeof(Long));
    CHECK(HttpParseFrame(Long, sizeof(Long), &Frame) == HttpParseTooLarge);
    memcpy(Long, HEAD, sizeof(HEAD) - 1);
    Used = sizeof(HEAD) - 1;
    for (Index = 0; Index < HTTP_MAX_FIELDS; Index++)
    {
        memcpy(Long + Used, "X: 1\r\n", 6);
        Used += 6;
    }
    CHECK(HttpParseFrame(Long, Used, &Frame) == HttpParseTooLarge);
    return 0;
}
