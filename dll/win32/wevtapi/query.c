/*
 * PROJECT:     LiberNT wevtapi
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Structured queries, result sets and event objects
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 *
 * Query language: the XPath 1.0 subset the event log documents for event
 * selection, applied to the System part of classic records:
 *
 *   *  |  Event  |  *[expr]  |  Event/System[expr]  |  root-expr
 *   root-expr := root-term (('and' | 'or') root-term)*
 *   root-term := '(' root-expr ')' | 'System' ['[' expr ']' | '/' predicate]
 *              | 'Provider' ['[' '@Name' ('=' | '!=') string ']'] | unary
 *   expr := and-expr ('or' and-expr)*
 *   and-expr := unary ('and' unary)*
 *   unary := '(' expr ')' | 'System' '[' expr ']' | ['System/'] predicate
 *   predicate := field op number
 *              | 'Provider' '[' '@Name' ('=' | '!=') string ']'
 *              | 'TimeCreated' '[' 'timediff' '(' '@SystemTime' ')' op number ']'
 *              | 'band' '(' 'Keywords' ',' number ')'
 *   field := EventID | Level | Task | Keywords | EventRecordID
 *   op := '=' | '!=' | '<' | '<=' | '>' | '>='
 *
 * plus a QueryList, as Windows 11 reads it:
 *
 *   <QueryList> <Query [Id] [Path]> (<Select [Path]>xpath</Select> | <Suppress [Path]>xpath</Suppress>)+ </Query>+ </QueryList>
 *
 * A Select or Suppress without Path takes the Query's Path, else the path
 * argument of EvtQuery/EvtSubscribe. Per channel, a Query returns what one of
 * its Selects matches unless one of its Suppresses for that channel matches;
 * the result is the union of the Queries, each record once, and records of
 * several channels are merged by time. Element names are case-sensitive.
 * Malformed XML is ERROR_EVT_MALFORMED_XML_TEXT, a QueryList without a Query
 * is ERROR_INVALID_PARAMETER, anything else is ERROR_EVT_INVALID_QUERY. With
 * the tolerate flag a Select or Suppress whose XPath is invalid is dropped.
 * A root-expr, a path that starts at System or Provider, is valid but selects
 * nothing, as on Windows, where the root element of an event is Event. Windows
 * also accepts unknown element names in such a path; they are invalid here.
 */

#include "wevtapi_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(wevtapi);

enum filter_kind { F_TRUE, F_AND, F_OR, F_NOT, F_CMP, F_PROVIDER, F_TIMEDIFF, F_SYSTEMTIME, F_BAND, F_NEVER };
enum filter_op { OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE };
enum filter_field { FLD_EVENTID, FLD_LEVEL, FLD_TASK, FLD_KEYWORDS, FLD_RECORDID };

struct evt_filter
{
    enum filter_kind kind;
    enum filter_op op;
    enum filter_field field;
    ULONGLONG value;
    BOOL negative;
    WCHAR *str;
    struct evt_filter *left, *right;
};

/* Parsing, matching and freeing recurse over the tree: bound its depth and size */
#define EVT_MAX_QUERY_DEPTH  32
#define EVT_MAX_FILTER_NODES 512

struct parser
{
    const WCHAR *p;
    BOOL error;
    int depth;
    int nodes;
    BOOL time_created;
};

void evt_free_filter(struct evt_filter *f)
{
    if (!f) return;
    evt_free_filter(f->left);
    evt_free_filter(f->right);
    heap_free(f->str);
    heap_free(f);
}

static struct evt_filter *new_filter(struct parser *ps, enum filter_kind kind)
{
    struct evt_filter *f;

    if (++ps->nodes > EVT_MAX_FILTER_NODES)
    {
        ps->error = TRUE;
        return NULL;
    }
    f = heap_alloc_zero(sizeof(*f));
    if (!f) ps->error = TRUE;
    else f->kind = kind;
    return f;
}

static void skip_ws(struct parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\r' || *ps->p == '\n') ps->p++;
}

static BOOL is_name_char(WCHAR c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '@';
}

/* Consumes a keyword or punctuation; a word must not run into a longer name */
static BOOL match_tok(struct parser *ps, const WCHAR *tok)
{
    int len = lstrlenW(tok);

    skip_ws(ps);
    if (wcsncmp(ps->p, tok, len)) return FALSE;
    if (is_name_char(tok[len - 1]) && is_name_char(ps->p[len])) return FALSE;
    ps->p += len;
    return TRUE;
}

static void expect_tok(struct parser *ps, const WCHAR *tok)
{
    if (!match_tok(ps, tok)) ps->error = TRUE;
}

static BOOL parse_number(struct parser *ps, ULONGLONG *value)
{
    ULONGLONG v = 0;
    const WCHAR *start;

    skip_ws(ps);
    start = ps->p;
    if (ps->p[0] == '0' && (ps->p[1] == 'x' || ps->p[1] == 'X'))
    {
        ps->p += 2;
        start = ps->p;
        for (;;)
        {
            WCHAR c = *ps->p;
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else break;
            if (v >> 60) { ps->error = TRUE; return FALSE; }
            v = (v << 4) | d;
            ps->p++;
        }
    }
    else
    {
        while (*ps->p >= '0' && *ps->p <= '9')
        {
            if (v > (~(ULONGLONG)0 - 9) / 10) { ps->error = TRUE; return FALSE; }
            v = v * 10 + (*ps->p - '0');
            ps->p++;
        }
    }
    if (ps->p == start || is_name_char(*ps->p))
    {
        ps->error = TRUE;
        return FALSE;
    }
    *value = v;
    return TRUE;
}

static BOOL parse_op(struct parser *ps, enum filter_op *op)
{
    skip_ws(ps);
    if (match_tok(ps, L"!=")) *op = OP_NE;
    else if (match_tok(ps, L"<=")) *op = OP_LE;
    else if (match_tok(ps, L">=")) *op = OP_GE;
    else if (match_tok(ps, L"=")) *op = OP_EQ;
    else if (match_tok(ps, L"<")) *op = OP_LT;
    else if (match_tok(ps, L">")) *op = OP_GT;
    else { ps->error = TRUE; return FALSE; }
    return TRUE;
}

static WCHAR *parse_string(struct parser *ps)
{
    WCHAR quote, *str;
    const WCHAR *start;
    int len;

    skip_ws(ps);
    quote = *ps->p;
    if (quote != '\'' && quote != '"') { ps->error = TRUE; return NULL; }
    start = ++ps->p;
    while (*ps->p && *ps->p != quote) ps->p++;
    if (!*ps->p) { ps->error = TRUE; return NULL; }
    len = ps->p - start;
    ps->p++;
    if (!(str = heap_alloc((len + 1) * sizeof(WCHAR)))) { ps->error = TRUE; return NULL; }
    memcpy(str, start, len * sizeof(WCHAR));
    str[len] = 0;
    return str;
}

static struct evt_filter *parse_expr(struct parser *ps);

static BOOL time_digits(const WCHAR **text, unsigned int min, unsigned int max, WORD *value)
{
    unsigned int count = 0;
    WORD result = 0;

    while (count < max && **text >= L'0' && **text <= L'9')
    {
        result = result * 10 + *(*text)++ - L'0';
        count++;
    }
    *value = result;
    return count >= min;
}

/* As Windows: FALSE is a string that matches no event, an impossible date is time 0 */
static BOOL parse_system_time(const WCHAR *text, ULONGLONG *value)
{
    SYSTEMTIME st = {0}, check;
    FILETIME ft;
    DWORD fraction = 0, scale = 1000000, digits = 0;

    while (*text == L' ') text++;
    if (!time_digits(&text, 4, 4, &st.wYear) || *text++ != L'-' ||
        !time_digits(&text, 1, 2, &st.wMonth) || *text++ != L'-' ||
        !time_digits(&text, 1, 2, &st.wDay) || *text++ != L'T' ||
        !time_digits(&text, 1, 2, &st.wHour) || *text++ != L':' ||
        !time_digits(&text, 1, 2, &st.wMinute) || *text++ != L':' ||
        !time_digits(&text, 1, 2, &st.wSecond))
        return FALSE;
    if (*text == L'.')
    {
        text++;
        while (*text >= L'0' && *text <= L'9')
        {
            if (++digits > 9) return FALSE;
            fraction += (*text++ - L'0') * scale;
            scale /= 10;
        }
        if (!digits) return FALSE;
    }
    if (*text != L'Z')
    {
        while (*text == L' ') text++;
        if (*text) return FALSE;
    }
    if (!SystemTimeToFileTime(&st, &ft) || !FileTimeToSystemTime(&ft, &check) ||
        st.wYear != check.wYear || st.wMonth != check.wMonth || st.wDay != check.wDay ||
        st.wHour != check.wHour || st.wMinute != check.wMinute || st.wSecond != check.wSecond)
        *value = 0;
    else
        *value = (((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) + fraction;
    return TRUE;
}

static struct evt_filter *parse_predicate(struct parser *ps)
{
    static const struct { const WCHAR *name; enum filter_field field; } fields[] =
    {
        { L"EventID", FLD_EVENTID }, { L"Level", FLD_LEVEL }, { L"Task", FLD_TASK },
        { L"Keywords", FLD_KEYWORDS }, { L"EventRecordID", FLD_RECORDID },
    };
    struct evt_filter *f;
    unsigned int i;

    if (ps->time_created)
    {
        if (match_tok(ps, L"@SystemTime"))
        {
            if (!(f = new_filter(ps, F_SYSTEMTIME))) return NULL;
            if (parse_op(ps, &f->op)) f->str = parse_string(ps);
            if (f->str && !parse_system_time(f->str, &f->value)) f->kind = F_NEVER;
            return f;
        }
        if (match_tok(ps, L"timediff"))
        {
            if (!(f = new_filter(ps, F_TIMEDIFF))) return NULL;
            expect_tok(ps, L"(");
            expect_tok(ps, L"@SystemTime");
            expect_tok(ps, L")");
            if (!ps->error) parse_op(ps, &f->op);
            if (!ps->error)
            {
                f->negative = match_tok(ps, L"-");
                parse_number(ps, &f->value);
                if (!f->value) f->negative = FALSE;
            }
            return f;
        }
        ps->error = TRUE;
        return NULL;
    }
    if (match_tok(ps, L"Provider"))
    {
        if (!(f = new_filter(ps, F_PROVIDER))) return NULL;
        expect_tok(ps, L"[");
        expect_tok(ps, L"@Name");
        if (!ps->error && parse_op(ps, &f->op) && f->op != OP_EQ && f->op != OP_NE) ps->error = TRUE;
        if (!ps->error) f->str = parse_string(ps);
        expect_tok(ps, L"]");
        return f;
    }
    if (match_tok(ps, L"TimeCreated"))
    {
        expect_tok(ps, L"[");
        ps->time_created = TRUE;
        f = parse_expr(ps);
        ps->time_created = FALSE;
        expect_tok(ps, L"]");
        return f;
    }
    if (match_tok(ps, L"band"))
    {
        if (!(f = new_filter(ps, F_BAND))) return NULL;
        expect_tok(ps, L"(");
        expect_tok(ps, L"Keywords");
        expect_tok(ps, L",");
        if (!ps->error) parse_number(ps, &f->value);
        expect_tok(ps, L")");
        return f;
    }
    for (i = 0; i < ARRAY_SIZE(fields); i++)
    {
        if (match_tok(ps, fields[i].name))
        {
            if (!(f = new_filter(ps, F_CMP))) return NULL;
            f->field = fields[i].field;
            if (parse_op(ps, &f->op)) parse_number(ps, &f->value);
            return f;
        }
    }
    ps->error = TRUE;
    return NULL;
}

static struct evt_filter *parse_unary(struct parser *ps)
{
    struct evt_filter *f;

    if (match_tok(ps, L"("))
    {
        f = parse_expr(ps);
        expect_tok(ps, L")");
        return f;
    }
    if (!ps->time_created && match_tok(ps, L"System"))
    {
        if (match_tok(ps, L"/"))
            return parse_predicate(ps);
        expect_tok(ps, L"[");
        f = parse_expr(ps);
        expect_tok(ps, L"]");
        return f;
    }
    return parse_predicate(ps);
}

static struct evt_filter *parse_binary(struct parser *ps, BOOL is_or)
{
    struct evt_filter *left, *node;

    left = is_or ? parse_binary(ps, FALSE) : parse_unary(ps);
    while (!ps->error && match_tok(ps, is_or ? L"or" : L"and"))
    {
        if (!(node = new_filter(ps, is_or ? F_OR : F_AND)))
            break;
        node->left = left;
        node->right = is_or ? parse_binary(ps, FALSE) : parse_unary(ps);
        left = node;
    }
    return left;
}

static struct evt_filter *parse_expr(struct parser *ps)
{
    struct evt_filter *f;

    if (++ps->depth > EVT_MAX_QUERY_DEPTH)
    {
        ps->error = TRUE;
        ps->depth--;
        return NULL;
    }
    f = parse_binary(ps, TRUE);
    ps->depth--;
    return f;
}

static void parse_root_expr(struct parser *ps);

/* A step of a path from System or Provider: bare, with its predicate, or System/predicate */
static void parse_root_term(struct parser *ps)
{
    const WCHAR *start;

    skip_ws(ps);
    start = ps->p;
    if (match_tok(ps, L"("))
    {
        parse_root_expr(ps);
        expect_tok(ps, L")");
    }
    else if (match_tok(ps, L"System"))
    {
        if (match_tok(ps, L"["))
        {
            evt_free_filter(parse_expr(ps));
            expect_tok(ps, L"]");
        }
        else if (match_tok(ps, L"/"))
            evt_free_filter(parse_predicate(ps));
    }
    else if (match_tok(ps, L"Provider"))
    {
        skip_ws(ps);
        if (*ps->p == '[')
        {
            ps->p = start;
            evt_free_filter(parse_predicate(ps));
        }
    }
    else
        evt_free_filter(parse_unary(ps));
}

/* Steps joined by and/or; such a path selects no event, so only its syntax matters */
static void parse_root_expr(struct parser *ps)
{
    if (++ps->depth > EVT_MAX_QUERY_DEPTH)
    {
        ps->error = TRUE;
        ps->depth--;
        return;
    }
    do parse_root_term(ps);
    while (!ps->error && (match_tok(ps, L"and") || match_tok(ps, L"or")));
    ps->depth--;
}

static BOOL parse_xpath(const WCHAR *query, struct evt_filter **out)
{
    struct parser ps;
    struct evt_filter *f = NULL;

    ps.p = query;
    ps.error = FALSE;
    ps.depth = 0;
    ps.nodes = 0;
    ps.time_created = FALSE;

    if (match_tok(&ps, L"*")) { }
    else if (match_tok(&ps, L"System") || match_tok(&ps, L"Provider"))
    {
        /* Checked with the predicate grammar, then never matches */
        ps.p = query;
        parse_root_expr(&ps);
        if (!ps.error)
            f = new_filter(&ps, F_NEVER);
    }
    else if (match_tok(&ps, L"Event"))
    {
        if (match_tok(&ps, L"/"))
        {
            expect_tok(&ps, L"System");
            expect_tok(&ps, L"[");
            f = parse_expr(&ps);
            expect_tok(&ps, L"]");
        }
    }
    else ps.error = TRUE;

    if (!ps.error && !f && match_tok(&ps, L"["))
    {
        f = parse_expr(&ps);
        expect_tok(&ps, L"]");
    }
    skip_ws(&ps);
    if (ps.error || *ps.p)
    {
        evt_free_filter(f);
        return FALSE;
    }
    if (!f && !(f = heap_alloc_zero(sizeof(*f))))
        return FALSE;   /* F_TRUE */
    *out = f;
    return TRUE;
}

/* XML text of a QueryList Select: undo the five predefined entities */
static WCHAR *xml_unescape(const WCHAR *start, int len)
{
    static const struct { const WCHAR *ent; WCHAR c; } ents[] =
    {
        { L"&lt;", '<' }, { L"&gt;", '>' }, { L"&amp;", '&' }, { L"&apos;", '\'' }, { L"&quot;", '"' },
    };
    WCHAR *out = heap_alloc((len + 1) * sizeof(WCHAR)), *q = out;
    const WCHAR *end = start + len;
    unsigned int i;

    if (!out) return NULL;
    while (start < end)
    {
        if (*start == '&')
        {
            for (i = 0; i < ARRAY_SIZE(ents); i++)
            {
                int el = lstrlenW(ents[i].ent);
                if (end - start >= el && !wcsncmp(start, ents[i].ent, el))
                {
                    *q++ = ents[i].c;
                    start += el;
                    break;
                }
            }
            if (i < ARRAY_SIZE(ents)) continue;
        }
        *q++ = *start++;
    }
    *q = 0;
    return out;
}

WCHAR *evt_xml_attr(const WCHAR *tag_start, const WCHAR *tag_end, const WCHAR *name)
{
    const WCHAR *p = tag_start + 1;   /* tag_start is the '<' */
    int len = lstrlenW(name);

    while (p < tag_end)
    {
        if (!wcsncmp(p, name, len) && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '\r'))
        {
            const WCHAR *v = p + len, *ve;
            WCHAR quote;
            while (*v == ' ') v++;
            if (*v++ != '=') return NULL;
            while (*v == ' ') v++;
            quote = *v;
            if (quote != '"' && quote != '\'') return NULL;
            ve = ++v;
            while (ve < tag_end && *ve != quote) ve++;
            if (ve >= tag_end) return NULL;
            return xml_unescape(v, ve - v);
        }
        p++;
    }
    return NULL;
}

/* --------------------------------------------------------------------------
 * QueryList
 * -------------------------------------------------------------------------- */

/* Select and Suppress elements of one QueryList, and element nesting */
#define EVT_MAX_QUERY_ITEMS 256
#define EVT_MAX_XML_DEPTH   16

struct ql_item
{
    int query;
    BOOL suppress;
    WCHAR *channel;
    struct evt_filter *filter;   /* NULL once moved into the plan */
};

struct ql_parser
{
    const WCHAR *p;
    DWORD error;                 /* the first error; ERROR_SUCCESS while fine */
    const WCHAR *path;           /* the path argument of the caller */
    BOOL tolerate;
    struct ql_item *items;
    DWORD count;
    int queries;
};

struct ql_tag
{
    const WCHAR *start;          /* the '<' */
    const WCHAR *end;            /* the '>' */
    const WCHAR *name;
    int name_len;
    BOOL closing;                /* </name> */
    BOOL empty;                  /* <name/> */
};

static void ql_fail(struct ql_parser *qp, DWORD error)
{
    if (!qp->error) qp->error = error;
}

static BOOL ql_is_space(WCHAR c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Whitespace, comments and processing instructions between elements */
static void ql_skip_misc(struct ql_parser *qp)
{
    const WCHAR *e;

    for (;;)
    {
        while (ql_is_space(*qp->p)) qp->p++;
        if (!wcsncmp(qp->p, L"<!--", 4))
            e = wcsstr(qp->p + 4, L"-->");
        else if (!wcsncmp(qp->p, L"<?", 2))
            e = wcsstr(qp->p + 2, L"?>");
        else
            return;
        if (!e)
        {
            ql_fail(qp, ERROR_EVT_MALFORMED_XML_TEXT);
            qp->p += lstrlenW(qp->p);
            return;
        }
        qp->p = e + (qp->p[1] == '!' ? 3 : 2);
    }
}

/* The tag at qp->p; FALSE (malformed) when there is none */
static BOOL ql_read_tag(struct ql_parser *qp, struct ql_tag *tag)
{
    const WCHAR *p = qp->p;
    WCHAR quote = 0;

    if (*p != '<')
    {
        ql_fail(qp, ERROR_EVT_MALFORMED_XML_TEXT);
        return FALSE;
    }
    tag->start = p++;
    tag->closing = (*p == '/');
    if (tag->closing) p++;
    tag->name = p;
    while (is_name_char(*p) || *p == '-' || *p == '.' || *p == ':') p++;
    tag->name_len = p - tag->name;
    if (!tag->name_len || (*p != '>' && *p != '/' && !ql_is_space(*p)))
    {
        ql_fail(qp, ERROR_EVT_MALFORMED_XML_TEXT);
        return FALSE;
    }
    for (; *p; p++)
    {
        if (quote) { if (*p == quote) quote = 0; }
        else if (*p == '"' || *p == '\'') quote = *p;
        else if (*p == '<' || *p == '>') break;
    }
    if (*p != '>')
    {
        ql_fail(qp, ERROR_EVT_MALFORMED_XML_TEXT);
        return FALSE;
    }
    tag->end = p;
    tag->empty = !tag->closing && p[-1] == '/';
    qp->p = p + 1;
    return TRUE;
}

static BOOL ql_same_name(const struct ql_tag *a, const struct ql_tag *b)
{
    return a->name_len == b->name_len && !wcsncmp(a->name, b->name, a->name_len);
}

static BOOL ql_is(const struct ql_tag *tag, const WCHAR *name)
{
    int len = lstrlenW(name);
    return tag->name_len == len && !wcsncmp(tag->name, name, len);
}

/* Well-formedness first: Windows reports malformed XML before it looks at the schema */
static BOOL ql_well_formed(const WCHAR *text)
{
    struct ql_parser qp;
    struct ql_tag tag, stack[EVT_MAX_XML_DEPTH];
    int depth = 0;
    BOOL root_done = FALSE;

    memset(&qp, 0, sizeof(qp));
    qp.p = text;
    for (;;)
    {
        ql_skip_misc(&qp);
        if (qp.error)
            return FALSE;
        if (!*qp.p)
            return !depth && root_done;
        if (*qp.p != '<')
        {
            if (!depth || !(qp.p = wcschr(qp.p, '<')))
                return FALSE;   /* text outside the root, or no end tag */
            continue;
        }
        if (!wcsncmp(qp.p, L"<![CDATA[", 9))
        {
            if (!depth || !(qp.p = wcsstr(qp.p + 9, L"]]>")))
                return FALSE;
            qp.p += 3;          /* text, which the schema does not allow */
            continue;
        }
        if (!ql_read_tag(&qp, &tag))
            return FALSE;
        if (tag.closing)
        {
            if (!depth || !ql_same_name(&stack[depth - 1], &tag))
                return FALSE;
            if (!--depth)
                root_done = TRUE;
        }
        else if (!depth && root_done)
            return FALSE;       /* a second root */
        else if (tag.empty)
        {
            if (!depth)
                root_done = TRUE;
        }
        else if (depth == EVT_MAX_XML_DEPTH)
            return FALSE;
        else
            stack[depth++] = tag;
    }
}

/* The next element inside QueryList or Query: text or CDATA there is outside the schema */
static BOOL ql_next_child(struct ql_parser *qp, struct ql_tag *tag)
{
    ql_skip_misc(qp);
    if (qp->error)
        return FALSE;
    if (*qp->p != '<' || !wcsncmp(qp->p, L"<![", 3))
    {
        ql_fail(qp, ERROR_EVT_INVALID_QUERY);
        return FALSE;
    }
    return ql_read_tag(qp, tag);
}

/* <Select> or <Suppress>: its XPath and the channel it applies to */
static void ql_parse_item(struct ql_parser *qp, const struct ql_tag *tag, BOOL suppress, const WCHAR *query_path)
{
    const WCHAR *text = qp->p, *text_end, *e;
    struct ql_tag close;
    struct ql_item *item;
    WCHAR *raw, *xpath, *w;

    if (tag->empty)
    {
        ql_fail(qp, ERROR_EVT_INVALID_QUERY);
        return;
    }
    /* The text up to the end tag; comments in it are dropped, as an XML parser does */
    if (!(raw = heap_alloc((lstrlenW(text) + 1) * sizeof(WCHAR))))
    {
        ql_fail(qp, ERROR_OUTOFMEMORY);
        return;
    }
    w = raw;
    for (;;)
    {
        if (!(text_end = wcschr(text, '<')))
            break;
        memcpy(w, text, (text_end - text) * sizeof(WCHAR));
        w += text_end - text;
        if (wcsncmp(text_end, L"<!--", 4) || !(e = wcsstr(text_end + 4, L"-->")))
            break;
        text = e + 3;
    }
    *w = 0;
    qp->p = text_end ? text_end : text + lstrlenW(text);
    if (!text_end || !wcsncmp(text_end, L"<![", 3) ||
        !ql_read_tag(qp, &close) || !close.closing || !ql_same_name(tag, &close) ||
        qp->count >= EVT_MAX_QUERY_ITEMS)
    {
        heap_free(raw);
        ql_fail(qp, ERROR_EVT_INVALID_QUERY);   /* an element or CDATA inside the XPath, or too many */
        return;
    }
    for (e = raw; ql_is_space(*e); e++) ;
    if (!*e)
    {
        heap_free(raw);
        ql_fail(qp, ERROR_INVALID_PARAMETER);   /* an empty Select or Suppress */
        return;
    }
    item = &qp->items[qp->count];
    item->query = qp->queries;
    item->suppress = suppress;
    item->filter = NULL;
    if (!(item->channel = evt_xml_attr(tag->start, tag->end, L"Path")) && (query_path || qp->path))
        item->channel = evt_strdupW(query_path ? query_path : qp->path);
    if (!item->channel)
    {
        heap_free(raw);
        ql_fail(qp, ERROR_EVT_INVALID_QUERY);   /* no Path anywhere */
        return;
    }
    xpath = xml_unescape(raw, w - raw);
    heap_free(raw);
    if (!xpath)
    {
        heap_free(item->channel);
        ql_fail(qp, ERROR_OUTOFMEMORY);
        return;
    }
    if (!parse_xpath(xpath, &item->filter))
    {
        heap_free(item->channel);
        heap_free(xpath);
        if (!qp->tolerate)
            ql_fail(qp, ERROR_EVT_INVALID_QUERY);
        return;
    }
    heap_free(xpath);
    qp->count++;
}

static void ql_parse_query(struct ql_parser *qp, const struct ql_tag *tag)
{
    WCHAR *query_path = evt_xml_attr(tag->start, tag->end, L"Path");
    struct ql_tag child;
    int selects = 0;

    while (!tag->empty && !qp->error)
    {
        if (!ql_next_child(qp, &child))
            break;
        if (child.closing)
            break;              /* </Query>: well-formedness checked the name */
        if (ql_is(&child, L"Select"))
        {
            selects++;
            ql_parse_item(qp, &child, FALSE, query_path);
        }
        else if (ql_is(&child, L"Suppress"))
            ql_parse_item(qp, &child, TRUE, query_path);
        else
            ql_fail(qp, ERROR_EVT_INVALID_QUERY);
    }
    if (!selects)
        ql_fail(qp, ERROR_EVT_INVALID_QUERY);   /* a Query needs a Select */
    qp->queries++;
    heap_free(query_path);
}

/* a and b joined by kind; either may be NULL. NULL with *oom set when out of memory. */
static struct evt_filter *ql_join(enum filter_kind kind, struct evt_filter *a, struct evt_filter *b, BOOL *oom)
{
    struct evt_filter *f;

    if (!a || !b)
        return a ? a : b;
    if (!(f = heap_alloc_zero(sizeof(*f))))
    {
        evt_free_filter(a);
        evt_free_filter(b);
        *oom = TRUE;
        return NULL;
    }
    f->kind = kind;
    f->left = a;
    f->right = b;
    return f;
}

/* One part per distinct channel of the Selects: the union over the Queries of
 * (any Select of the Query) and not (any Suppress of the Query) */
static BOOL ql_build_plan(struct ql_parser *qp, struct evt_query_plan *plan)
{
    BOOL oom = FALSE;
    DWORD i, c;
    int q;

    if (qp->count && !(plan->parts = heap_alloc_zero(qp->count * sizeof(*plan->parts))))
        return FALSE;
    for (i = 0; i < qp->count; i++)
    {
        if (qp->items[i].suppress)
            continue;
        for (c = 0; c < plan->count; c++)
            if (!lstrcmpiW(plan->parts[c].channel, qp->items[i].channel))
                break;
        if (c == plan->count)
        {
            if (!(plan->parts[c].channel = evt_strdupW(qp->items[i].channel)))
                return FALSE;
            plan->count++;
        }
    }
    for (c = 0; c < plan->count && !oom; c++)
    {
        struct evt_filter *channel_filter = NULL;

        for (q = 0; q < qp->queries && !oom; q++)
        {
            struct evt_filter *sel = NULL, *sup = NULL, *not;

            for (i = 0; i < qp->count; i++)
            {
                struct ql_item *item = &qp->items[i];
                if (item->query != q || !item->filter || lstrcmpiW(item->channel, plan->parts[c].channel))
                    continue;
                if (item->suppress)
                    sup = ql_join(F_OR, sup, item->filter, &oom);
                else
                    sel = ql_join(F_OR, sel, item->filter, &oom);
                item->filter = NULL;
            }
            if (!sel || oom)
            {
                evt_free_filter(sel);
                evt_free_filter(sup);
                continue;
            }
            if (sup)
            {
                if (!(not = heap_alloc_zero(sizeof(*not))))
                {
                    evt_free_filter(sel);
                    evt_free_filter(sup);
                    oom = TRUE;
                    break;
                }
                not->kind = F_NOT;
                not->left = sup;
                sel = ql_join(F_AND, sel, not, &oom);
            }
            channel_filter = ql_join(F_OR, channel_filter, sel, &oom);
        }
        plan->parts[c].filter = channel_filter;
    }
    return !oom;
}

static BOOL parse_query_list(const WCHAR *query, const WCHAR *path, BOOL tolerate, struct evt_query_plan *plan)
{
    struct ql_parser qp;
    struct ql_tag tag, child;
    DWORD i;

    if (!ql_well_formed(query))
    {
        SetLastError(ERROR_EVT_MALFORMED_XML_TEXT);
        return FALSE;
    }
    memset(&qp, 0, sizeof(qp));
    memset(&tag, 0, sizeof(tag));
    qp.p = query;
    qp.path = path;
    qp.tolerate = tolerate;
    if (!(qp.items = heap_alloc_zero(EVT_MAX_QUERY_ITEMS * sizeof(*qp.items))))
    {
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
    }

    ql_skip_misc(&qp);
    if (!ql_read_tag(&qp, &tag) || !ql_is(&tag, L"QueryList"))
        ql_fail(&qp, ERROR_EVT_INVALID_QUERY);
    while (!qp.error && !tag.empty)
    {
        if (!ql_next_child(&qp, &child) || child.closing)
            break;
        if (ql_is(&child, L"Query"))
            ql_parse_query(&qp, &child);
        else
            ql_fail(&qp, ERROR_EVT_INVALID_QUERY);
    }
    if (!qp.error && !qp.queries)
        qp.error = ERROR_INVALID_PARAMETER;     /* an empty QueryList */
    if (!qp.error && !ql_build_plan(&qp, plan))
        qp.error = ERROR_OUTOFMEMORY;

    for (i = 0; i < qp.count; i++)
    {
        heap_free(qp.items[i].channel);
        evt_free_filter(qp.items[i].filter);
    }
    heap_free(qp.items);
    if (qp.error)
    {
        evt_free_query_plan(plan);
        SetLastError(qp.error);
        return FALSE;
    }
    return TRUE;
}

void evt_free_query_plan(struct evt_query_plan *plan)
{
    DWORD i;

    for (i = 0; i < plan->count; i++)
    {
        heap_free(plan->parts[i].channel);
        evt_free_filter(plan->parts[i].filter);
    }
    heap_free(plan->parts);
    plan->parts = NULL;
    plan->count = 0;
}

BOOL evt_parse_query(const WCHAR *query, const WCHAR *path, BOOL tolerate, struct evt_query_plan *plan)
{
    const WCHAR *p = query;
    struct evt_filter *filter = NULL;

    memset(plan, 0, sizeof(*plan));
    if (query && *query)
    {
        while (ql_is_space(*p)) p++;
        if (*p == '<')
        {
            plan->query_list = TRUE;
            if (parse_query_list(p, path, tolerate, plan))
                return TRUE;
            WARN("unsupported or invalid query list %s (error %lu)\n", debugstr_w(query), GetLastError());
            return FALSE;
        }
        if (!parse_xpath(p, &filter))
        {
            WARN("unsupported or invalid query %s\n", debugstr_w(query));
            SetLastError(ERROR_EVT_INVALID_QUERY);
            return FALSE;
        }
    }
    else if (!(filter = heap_alloc_zero(sizeof(*filter))))     /* F_TRUE */
    {
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
    }
    if (!(plan->parts = heap_alloc_zero(sizeof(*plan->parts))) ||
        (path && !(plan->parts[0].channel = evt_strdupW(path))))
    {
        heap_free(plan->parts);
        plan->parts = NULL;
        evt_free_filter(filter);
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
    }
    plan->parts[0].filter = filter;
    plan->count = 1;
    return TRUE;
}

/* --------------------------------------------------------------------------
 * Classic record -> System values
 * -------------------------------------------------------------------------- */

BYTE evt_record_level(const EVENTLOGRECORD *r)
{
    switch (r->EventType)
    {
    case EVENTLOG_ERROR_TYPE:        return 2;
    case EVENTLOG_WARNING_TYPE:      return 3;
    case EVENTLOG_AUDIT_SUCCESS:
    case EVENTLOG_AUDIT_FAILURE:     return 0;
    default:                         return 4;
    }
}

BOOL evt_record_extra(const EVENTLOGRECORD *r, EVT_CHANNEL_EXTRA *extra)
{
    if (!r->DataLength || r->DataOffset < sizeof(*r)) return FALSE;
    /* the block is read from the end of the data, so the data must lie inside the record */
    if (r->DataOffset > r->Length || r->DataLength > r->Length - r->DataOffset) return FALSE;
    return EvtChannelRecordExtra((const BYTE *)r + r->DataOffset, r->DataLength, extra);
}

/* The record data without what the channel store appended (PID/TID and the modern fields) */
DWORD evt_record_data_length(const EVENTLOGRECORD *r)
{
    EVT_CHANNEL_EXTRA extra;

    if (!evt_record_extra(r, &extra) || r->DataLength < sizeof(extra) + 2 * sizeof(ULONG)) return r->DataLength;
    return r->DataLength - sizeof(extra) - 2 * sizeof(ULONG);
}

ULONGLONG evt_record_keywords(const EVENTLOGRECORD *r)
{
    EVT_CHANNEL_EXTRA extra;

    if (evt_record_extra(r, &extra)) return extra.Keywords;
    /* The classic keyword (bit 55), plus the audit outcome bits */
    if (r->EventType == EVENTLOG_AUDIT_SUCCESS) return 0x8020000000000000ULL;
    if (r->EventType == EVENTLOG_AUDIT_FAILURE) return 0x8010000000000000ULL;
    return 0x0080000000000000ULL;
}

ULONGLONG evt_record_filetime(const EVENTLOGRECORD *r)
{
    return EVT_FILETIME_1970 + (ULONGLONG)r->TimeGenerated * 10000000;
}

ULONGLONG evt_now_filetime(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static BOOL compare(ULONGLONG a, enum filter_op op, ULONGLONG b)
{
    switch (op)
    {
    case OP_EQ: return a == b;
    case OP_NE: return a != b;
    case OP_LT: return a < b;
    case OP_LE: return a <= b;
    case OP_GT: return a > b;
    default:    return a >= b;
    }
}

static BOOL filter_match_time(const struct evt_filter *f, const EVENTLOGRECORD *r,
                              ULONGLONG now, ULONGLONG time)
{
    ULONGLONG v;

    switch (f->kind)
    {
    case F_TRUE:
        return TRUE;
    case F_AND:
        return filter_match_time(f->left, r, now, time) && filter_match_time(f->right, r, now, time);
    case F_OR:
        return filter_match_time(f->left, r, now, time) || filter_match_time(f->right, r, now, time);
    case F_NOT:
        return !filter_match_time(f->left, r, now, time);
    case F_PROVIDER:
    {
        BOOL eq = !lstrcmpiW((const WCHAR *)(r + 1), f->str);
        return f->op == OP_EQ ? eq : !eq;
    }
    case F_NEVER:
        return FALSE;
    case F_SYSTEMTIME:
        return compare(time, f->op, f->value);
    case F_TIMEDIFF:
    {
        BOOL negative;

        v = now >= time ? (now - time) / 10000 : (time - now) / 10000;
        negative = time > now && v != 0;
        if (negative != f->negative) return compare(!negative, f->op, !f->negative);
        return negative ? compare(f->value, f->op, v) : compare(v, f->op, f->value);
    }
    case F_BAND:
        return (evt_record_keywords(r) & f->value) != 0;
    case F_CMP:
        switch (f->field)
        {
        case FLD_EVENTID:  v = r->EventID & 0xFFFF; break;
        case FLD_LEVEL:    v = evt_record_level(r); break;
        case FLD_TASK:     v = r->EventCategory; break;
        case FLD_KEYWORDS: v = evt_record_keywords(r); break;
        default:           v = r->RecordNumber; break;
        }
        return compare(v, f->op, f->value);
    }
    return FALSE;
}

BOOL evt_filter_match(const struct evt_filter *f, const EVENTLOGRECORD *r, ULONGLONG now)
{
    return filter_match_time(f, r, now, evt_record_filetime(r));
}

/* --------------------------------------------------------------------------
 * Event objects
 * -------------------------------------------------------------------------- */

EVT_HANDLE evt_create_event(const EVENTLOGRECORD *record, const WCHAR *channel, const WCHAR *xml)
{
    struct evt_event *event;

    if (!(event = evt_alloc_object(EVT_TYPE_EVENT, sizeof(*event))))
        return NULL;
    event->record = heap_alloc(record->Length);
    event->channel = evt_strdupW(channel);
    event->xml = xml ? evt_strdupW(xml) : NULL;
    if (!event->record || !event->channel || (xml && !event->xml))
    {
        heap_free(event->record);
        heap_free(event->channel);
        heap_free(event->xml);
        heap_free(event);
        SetLastError(ERROR_OUTOFMEMORY);
        return NULL;
    }
    memcpy(event->record, record, record->Length);
    return event;
}

void evt_free_event(struct evt_event *event)
{
    heap_free(event->record);
    heap_free(event->channel);
    heap_free(event->xml);
}

/* A record as read from the service: bounds-checked before any use */
BOOL evt_record_valid(const EVENTLOGRECORD *r, DWORD avail)
{
    if (avail < sizeof(*r) || r->Length < sizeof(*r) || r->Length > avail || (r->Length & 3))
        return FALSE;
    if (r->StringOffset > r->Length || r->UserSidOffset > r->Length ||
        r->UserSidLength > r->Length - r->UserSidOffset ||
        r->DataOffset > r->Length || r->DataLength > r->Length - r->DataOffset)
        return FALSE;
    /* Each insertion string takes at least its terminator */
    if (r->NumStrings && (r->StringOffset < sizeof(*r) || (r->StringOffset & 1) ||
                          r->NumStrings > (r->Length - r->StringOffset) / sizeof(WCHAR)))
        return FALSE;
    /* A SID is at least 8 bytes and DWORD aligned */
    if (r->UserSidLength && (r->UserSidLength < 8 || r->UserSidOffset < sizeof(*r) || (r->UserSidOffset & 3)))
        return FALSE;
    /* SourceName and ComputerName: two terminated strings right after the header */
    {
        const WCHAR *p = (const WCHAR *)(r + 1);
        const WCHAR *end = (const WCHAR *)((const BYTE *)r + r->Length);
        int found = 0;
        while (p < end && found < 2)
            if (!*p++) found++;
        if (found < 2)
            return FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------
 * Result sets
 * -------------------------------------------------------------------------- */

void evt_free_result_set(struct evt_result_set *set)
{
    DWORD i;

    if (set->classic) CloseEventLog(set->classic);
    evtx_free_log(set->evtx);
    heap_free(set->channel);
    heap_free(set->buffer);
    evt_free_filter(set->filter);
    for (i = 0; i < set->part_count; i++)
    {
        evt_free_result_set(set->parts[i]);
        heap_free(set->parts[i]);
    }
    heap_free(set->parts);
    heap_free((void *)set->pending);
    heap_free(set->drained);
    DeleteCriticalSection(&set->cs);
}

/* The reader of one channel; takes the part's channel and filter */
DWORD evt_open_reader(struct evt_result_set *set, struct evt_query_part *part, const WCHAR *server, BOOL is_file)
{
    set->channel = part->channel;
    set->filter = part->filter;
    part->channel = NULL;
    part->filter = NULL;
    if (is_file && set->channel && evtx_is_file(set->channel))
    {
        if (!(set->evtx = evtx_open(set->channel)))
            return GetLastError();
        return ERROR_SUCCESS;
    }
    if (!(set->classic = evt_open_classic(server, set->channel, is_file)))
        return GetLastError();
    return ERROR_SUCCESS;
}

/*
 * Several channels: one reader each, merged by time. With the tolerate flag a
 * channel that cannot be opened is left out (all of them: an empty set).
 */
DWORD evt_open_merged(struct evt_result_set *set, struct evt_query_plan *plan, const WCHAR *server, BOOL is_file,
                      BOOL tolerate)
{
    struct evt_result_set *part;
    DWORD i, err;

    set->merged = TRUE;
    if (plan->count &&
        (!(set->parts = heap_alloc_zero(plan->count * sizeof(*set->parts))) ||
         !(set->pending = heap_alloc_zero(plan->count * sizeof(*set->pending))) ||
         !(set->drained = heap_alloc_zero(plan->count * sizeof(*set->drained)))))
        return ERROR_OUTOFMEMORY;
    for (i = 0; i < plan->count; i++)
    {
        if (!(part = heap_alloc_zero(sizeof(*part))))
            return ERROR_OUTOFMEMORY;
        InitializeCriticalSection(&part->cs);
        part->reverse = set->reverse;
        if ((err = evt_open_reader(part, &plan->parts[i], server, is_file)))
        {
            evt_free_result_set(part);
            heap_free(part);
            if (tolerate)
            {
                TRACE("channel left out (error %lu)\n", err);
                continue;
            }
            return err;
        }
        set->parts[set->part_count++] = part;
    }
    return ERROR_SUCCESS;
}

EVT_HANDLE WINAPI EvtQuery(EVT_HANDLE session, const WCHAR *path, const WCHAR *query, DWORD flags)
{
    struct evt_result_set *set;
    struct evt_session *s = NULL;
    struct evt_query_plan plan;
    DWORD kind = flags & (EvtQueryChannelPath | EvtQueryFilePath);
    DWORD dir = flags & (EvtQueryForwardDirection | EvtQueryReverseDirection);
    BOOL tolerate = !!(flags & EvtQueryTolerateQueryErrors);
    const WCHAR *server;
    DWORD err;

    TRACE("(%p %s %s %#lx)\n", session, debugstr_w(path), debugstr_w(query), flags);

    if (session && !(s = evt_get_object(session, EVT_TYPE_SESSION)))
        return NULL;
    if ((kind != EvtQueryChannelPath && kind != EvtQueryFilePath) || dir == (EvtQueryForwardDirection | EvtQueryReverseDirection) ||
        (flags & ~(EvtQueryChannelPath | EvtQueryFilePath | EvtQueryForwardDirection | EvtQueryReverseDirection |
                   EvtQueryTolerateQueryErrors)))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (!evt_parse_query(query, path, tolerate, &plan))
        return NULL;
    if (!plan.query_list && !plan.parts[0].channel)
    {
        evt_free_query_plan(&plan);
        SetLastError(ERROR_EVT_INVALID_CHANNEL_PATH);
        return NULL;
    }
    if (!(set = evt_alloc_object(EVT_TYPE_RESULT_SET, sizeof(*set))))
    {
        evt_free_query_plan(&plan);
        return NULL;
    }
    InitializeCriticalSection(&set->cs);
    set->reverse = (dir == EvtQueryReverseDirection);
    server = s ? s->server : NULL;

    /* One channel (a plain XPath, or a QueryList naming one): a single reader, which can seek */
    if (plan.count == 1)
    {
        if (!(err = evt_open_reader(set, &plan.parts[0], server, kind == EvtQueryFilePath)))
            goto done;
        if (!(plan.query_list && tolerate))
            goto fail;
        /* tolerated: the channel is left out, which leaves nothing */
        heap_free(set->channel);
        evt_free_filter(set->filter);
        set->channel = NULL;
        set->filter = NULL;
        set->merged = TRUE;
        goto done;
    }
    if ((err = evt_open_merged(set, &plan, server, kind == EvtQueryFilePath, tolerate)))
        goto fail;

done:
    evt_free_query_plan(&plan);
    return set;

fail:
    evt_free_query_plan(&plan);
    evt_free_result_set(set);
    heap_free(set);
    SetLastError(err);
    return NULL;
}

/* The record range [oldest, oldest + count) of the log right now */
BOOL evt_log_range(HANDLE log, DWORD *oldest, DWORD *count)
{
    if (!GetNumberOfEventLogRecords(log, count))
        return FALSE;
    if (!*count)
    {
        *oldest = 0;
        return TRUE;
    }
    return GetOldestEventLogRecord(log, oldest);
}

/* Fills set->buffer starting at set->next. FALSE with ERROR_NO_MORE_ITEMS at the end. */
static BOOL fill_buffer(struct evt_result_set *set)
{
    DWORD oldest, count, read, needed;
    BYTE *grown;

    if (!evt_log_range(set->classic, &oldest, &count))
        return FALSE;
    if (!count)
    {
        SetLastError(ERROR_NO_MORE_ITEMS);
        return FALSE;
    }
    if (!set->started)
    {
        set->next = set->reverse ? oldest + count - 1 : oldest;
        set->started = TRUE;
    }
    if (set->reverse ? (set->next < oldest || set->next > oldest + count - 1)
                     : (set->next > oldest + count - 1))
    {
        SetLastError(ERROR_NO_MORE_ITEMS);
        return FALSE;
    }
    if (!set->reverse && set->next < oldest)
        set->next = oldest;   /* records were overwritten under us */

    if (!set->buffer)
    {
        set->buffer_size = 0x10000;
        if (!(set->buffer = heap_alloc(set->buffer_size)))
        {
            SetLastError(ERROR_OUTOFMEMORY);
            return FALSE;
        }
    }
    for (;;)
    {
        if (ReadEventLogW(set->classic, EVENTLOG_SEEK_READ |
                          (set->reverse ? EVENTLOG_BACKWARDS_READ : EVENTLOG_FORWARDS_READ),
                          set->next, set->buffer, set->buffer_size, &read, &needed))
            break;
        if (GetLastError() == ERROR_HANDLE_EOF)
        {
            SetLastError(ERROR_NO_MORE_ITEMS);
            return FALSE;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed <= set->buffer_size || needed > 0x1000000)
            return FALSE;
        if (!(grown = heap_realloc(set->buffer, needed)))
        {
            SetLastError(ERROR_OUTOFMEMORY);
            return FALSE;
        }
        set->buffer = grown;
        set->buffer_size = needed;
    }
    set->buffer_len = read;
    set->buffer_pos = 0;
    return TRUE;
}

/* A .evtx file set walks its loaded records by index */
static const EVENTLOGRECORD *evtx_reader_next(struct evt_result_set *set, ULONGLONG now)
{
    struct evtx_log *log = set->evtx;
    const EVENTLOGRECORD *r;
    DWORD index;

    for (;;)
    {
        if (set->cancelled)
        {
            set->cancelled = FALSE;
            SetLastError(ERROR_CANCELLED);
            return NULL;
        }
        if (!set->started)
        {
            set->next = set->reverse ? log->count - 1 : 0;
            set->started = TRUE;
        }
        if (!log->count || set->next >= log->count)
        {
            SetLastError(ERROR_NO_MORE_ITEMS);
            return NULL;
        }
        index = set->next;
        set->next = set->reverse ? index - 1 : index + 1;   /* wraps past 0 to "done" */
        r = log->records[index];
        set->record_channel = log->channels[index];
        set->record_xml = log->xmls[index];
        if (filter_match_time(set->filter, r, now, log->times[index]))
            return r;
    }
}

/* Next matching record of the set, or NULL with the error set */
const EVENTLOGRECORD *evt_reader_next(struct evt_result_set *set, ULONGLONG now)
{
    const EVENTLOGRECORD *r;

    if (set->evtx)
        return evtx_reader_next(set, now);
    for (;;)
    {
        if (set->cancelled)
        {
            set->cancelled = FALSE;
            SetLastError(ERROR_CANCELLED);
            return NULL;
        }
        if (set->buffer_pos >= set->buffer_len && !fill_buffer(set))
            return NULL;
        r = (const EVENTLOGRECORD *)(set->buffer + set->buffer_pos);
        if (!evt_record_valid(r, set->buffer_len - set->buffer_pos))
        {
            ERR("malformed record at offset %lu\n", set->buffer_pos);
            set->buffer_len = 0;
            SetLastError(ERROR_EVT_INVALID_EVENT_DATA);
            return NULL;
        }
        set->buffer_pos += r->Length;
        set->next = set->reverse ? r->RecordNumber - 1 : r->RecordNumber + 1;
        if (evt_filter_match(set->filter, r, now))
            return r;
    }
}

/*
 * Next matching record of a result set and the channel it came from. A merged
 * set returns the oldest pending record of its channels (forward) or the
 * newest (reverse); on a tie the channel named first in the query wins. The
 * record stays valid until the next call on the set.
 */
const EVENTLOGRECORD *evt_set_next(struct evt_result_set *set, ULONGLONG now, const WCHAR **channel)
{
    const EVENTLOGRECORD *r, *best = NULL;
    DWORD i, best_part = 0;

    if (!set->merged)
    {
        r = evt_reader_next(set, now);
        *channel = set->evtx ? set->record_channel : set->channel;
        return r;
    }
    if (set->cancelled)
    {
        set->cancelled = FALSE;
        SetLastError(ERROR_CANCELLED);
        return NULL;
    }
    for (i = 0; i < set->part_count; i++)
    {
        if (!set->pending[i] && !set->drained[i])
        {
            if ((r = evt_reader_next(set->parts[i], now)))
                set->pending[i] = r;
            else if (GetLastError() == ERROR_NO_MORE_ITEMS)
                set->drained[i] = TRUE;
            else
                return NULL;
        }
        r = set->pending[i];
        if (r && (!best || (set->reverse ? r->TimeGenerated > best->TimeGenerated
                                         : r->TimeGenerated < best->TimeGenerated)))
        {
            best = r;
            best_part = i;
        }
    }
    if (!best)
    {
        SetLastError(ERROR_NO_MORE_ITEMS);
        return NULL;
    }
    set->pending[best_part] = NULL;
    set->last_part = best_part;
    /* an evtx part has not read past its pending record, so record_channel is still that record's */
    *channel = set->parts[best_part]->evtx ? set->parts[best_part]->record_channel : set->parts[best_part]->channel;
    return best;
}

/* The stored Event element of the record evt_set_next returned last, if it came from a .evtx file */
const WCHAR *evt_set_last_xml(const struct evt_result_set *set)
{
    const struct evt_result_set *part = set->merged ? set->parts[set->last_part] : set;
    return part->evtx ? part->record_xml : NULL;
}

/* Puts back the record evt_set_next returned last: the next call returns it again */
void evt_set_unread(struct evt_result_set *set, const EVENTLOGRECORD *r)
{
    if (set->merged)
    {
        set->pending[set->last_part] = r;
        return;
    }
    if (set->evtx)
    {
        set->next = set->reverse ? set->next + 1 : set->next - 1;   /* back to the record's index */
        return;
    }
    set->next = r->RecordNumber;
    set->buffer_len = set->buffer_pos = 0;
}

/* A live reader (a subscription) looks again at channels that had nothing more */
void evt_set_refresh(struct evt_result_set *set)
{
    if (set->merged && set->part_count)
        memset(set->drained, 0, set->part_count * sizeof(*set->drained));
}

BOOL WINAPI EvtNext(EVT_HANDLE handle, DWORD size, EVT_HANDLE *events, DWORD timeout, DWORD flags, DWORD *returned)
{
    const WCHAR *channel;
    struct evt_object *obj;
    struct evt_result_set *set;
    const EVENTLOGRECORD *r;
    ULONGLONG now = evt_now_filetime();
    DWORD n = 0, err = ERROR_SUCCESS;

    TRACE("(%p %lu %p %lu %#lx %p)\n", handle, size, events, timeout, flags, returned);

    if (!events || !returned || !size || flags)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *returned = 0;
    if (!(obj = evt_get_object(handle, EVT_TYPE_ANY)))
        return FALSE;
    if (obj->type == EVT_TYPE_SUBSCRIPTION)
        return evt_subscription_next((struct evt_subscription *)obj, size, events, returned);
    if (obj->type != EVT_TYPE_RESULT_SET)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    set = (struct evt_result_set *)obj;

    EnterCriticalSection(&set->cs);
    while (n < size)
    {
        if (!(r = evt_set_next(set, now, &channel)))
        {
            err = GetLastError();
            break;
        }
        if (!(events[n] = evt_create_event(r, channel, evt_set_last_xml(set))))
        {
            /* Not consumed: the next call reads this record again */
            err = GetLastError();
            evt_set_unread(set, r);
            break;
        }
        n++;
        set->consumed++;
    }
    LeaveCriticalSection(&set->cs);

    *returned = n;
    if (n)
        return TRUE;
    SetLastError(err == ERROR_SUCCESS ? ERROR_NO_MORE_ITEMS : err);
    return FALSE;
}

/* Back to before the first result; the readers re-read the log from its start in the set's direction */
static void evt_set_rewind(struct evt_result_set *set)
{
    DWORD i;

    if (set->merged)
    {
        for (i = 0; i < set->part_count; i++)
            evt_set_rewind(set->parts[i]);
        memset(set->pending, 0, set->part_count * sizeof(*set->pending));
        memset(set->drained, 0, set->part_count * sizeof(*set->drained));
    }
    set->started = FALSE;
    set->buffer_len = set->buffer_pos = 0;
    set->consumed = 0;
}

/*
 * Positions count the results of the set (what its query matches, merged channels included) in the
 * direction of the set, as Windows 11 26100 does. A position past either end stops at that end.
 * A seek that lands at or after the cursor, without a whole-set pass, continues from it; any other rewinds first.
 */
BOOL WINAPI EvtSeek(EVT_HANDLE handle, LONGLONG position, EVT_HANDLE bookmark, DWORD timeout, DWORD flags)
{
    struct evt_result_set *set;
    struct evt_bookmark *bm = NULL;
    const EVENTLOGRECORD *r;
    const WCHAR *channel;
    ULONGLONG now = evt_now_filetime(), total = 0, found = 0;
    LONGLONG target = 0;
    BOOL bm_found = FALSE, scanned = FALSE;
    DWORD err = ERROR_SUCCESS, origin;

    TRACE("(%p %s %p %lu %#lx)\n", handle, wine_dbgstr_longlong(position), bookmark, timeout, flags);

    if (!(set = evt_get_object(handle, EVT_TYPE_RESULT_SET)))
        return FALSE;
    if ((flags & EvtSeekOriginMask) == EvtSeekRelativeToBookmark &&
        (!(bm = evt_get_object(bookmark, EVT_TYPE_BOOKMARK)) || !bm->valid))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    origin = flags & EvtSeekOriginMask;
    if ((flags & ~(EvtSeekOriginMask | EvtSeekStrict)) ||
        origin < (DWORD)EvtSeekRelativeToFirst || origin > (DWORD)EvtSeekRelativeToBookmark ||
        (origin == (DWORD)EvtSeekRelativeToFirst && position < 0) ||
        (origin == (DWORD)EvtSeekRelativeToLast && position > 0))
        err = ERROR_INVALID_PARAMETER;
    /* Anything this far cannot exist (and keeps the sums below exact) */
    if (err == ERROR_SUCCESS && (position > ((LONGLONG)1 << 40) || position < -((LONGLONG)1 << 40)))
        position = position > 0 ? ((LONGLONG)1 << 40) : -((LONGLONG)1 << 40);
    if (err != ERROR_SUCCESS)
    {
        SetLastError(err);
        return FALSE;
    }

    EnterCriticalSection(&set->cs);
    switch (flags & EvtSeekOriginMask)
    {
    case EvtSeekRelativeToFirst:
        target = position;
        break;
    case EvtSeekRelativeToCurrent:
        target = (LONGLONG)set->consumed + position;
        break;
    case EvtSeekRelativeToLast:
    case EvtSeekRelativeToBookmark:
        /* One pass over the whole set: its size, and where the bookmark's event is */
        scanned = TRUE;
        evt_set_rewind(set);
        while ((r = evt_set_next(set, now, &channel)))
        {
            if (bm && !bm_found && r->RecordNumber == bm->record_id &&
                (!bm->channel || !channel || !lstrcmpiW(bm->channel, channel)))
            {
                bm_found = TRUE;
                found = total;
            }
            total++;
        }
        err = GetLastError();
        if (err != ERROR_NO_MORE_ITEMS)
        {
            evt_set_rewind(set);
            LeaveCriticalSection(&set->cs);
            SetLastError(err);
            return FALSE;
        }
        if ((flags & EvtSeekOriginMask) == EvtSeekRelativeToBookmark)
        {
            if (!bm_found)
            {
                evt_set_rewind(set);
                LeaveCriticalSection(&set->cs);
                SetLastError(ERROR_NOT_FOUND);
                return FALSE;
            }
            target = (LONGLONG)found + position;
        }
        else
            target = (LONGLONG)total - 1 + position;
        break;
    }
    if (target < 0)
        target = 0;

    if (scanned || target < (LONGLONG)set->consumed)
        evt_set_rewind(set);
    while ((LONGLONG)set->consumed < target)
    {
        if (!(r = evt_set_next(set, now, &channel)))
        {
            err = GetLastError();
            if (err == ERROR_NO_MORE_ITEMS)
                break;
            LeaveCriticalSection(&set->cs);
            SetLastError(err);
            return FALSE;
        }
        set->consumed++;
    }
    LeaveCriticalSection(&set->cs);
    return TRUE;
}
