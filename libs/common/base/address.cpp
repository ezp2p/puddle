#include "base/address.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ipv4_valid(const char *h)
{
    int parts = 0;
    const char *p = h;
    while (1) {
        if (!isdigit((unsigned char)*p))
            return 0;
        int v = 0, digits = 0;
        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (*p - '0');
            if (++digits > 3 || v > 255)
                return 0;
            p++;
        }
        parts++;
        if (*p == '.') {
            p++;
            continue;
        }
        return *p == '\0' && parts == 4;
    }
}

static int ipv6_valid(const char *h)
{
    /* hex groups and colons, at most one "::", at most 8 groups; an embedded IPv4 tail is not accepted */
    size_t n = strlen(h);
    if (n < 2 || n > 45)
        return 0;
    int groups = 0, dbl = 0;
    size_t i = 0;
    if (h[0] == ':') {
        if (h[1] != ':')
            return 0;
        dbl = 1;
        i = 2;
    }
    while (i < n) {
        size_t start = i;
        while (i < n && isxdigit((unsigned char)h[i]))
            i++;
        if (i == start || i - start > 4)
            return 0;
        groups++;
        if (i == n)
            break;
        if (h[i] != ':')
            return 0;
        i++;
        if (i < n && h[i] == ':') {
            if (dbl)
                return 0;
            dbl = 1;
            i++;
            if (i == n)
                break;
        } else if (i == n) {
            return 0; /* a single trailing colon */
        }
    }
    return dbl ? groups <= 7 : groups == 8;
}

static int dns_valid(const char *h)
{
    size_t n = strlen(h);
    if (n == 0 || n > 253)
        return 0;
    size_t label = 0;
    for (size_t i = 0; i < n; i++) {
        char c = h[i];
        if (c == '.') {
            if (label == 0 || h[i - 1] == '-')
                return 0;
            label = 0;
        } else if (isalnum((unsigned char)c) || (c == '-' && label > 0)) {
            if (++label > 63)
                return 0;
        } else {
            return 0;
        }
    }
    return label > 0 && h[n - 1] != '-';
}

int puddle_address_parse(const char *text, puddle_address *out)
{
    if (!text || !*text || strlen(text) >= PUDDLE_ADDR_MAX)
        return -1;
    char host[PUDDLE_ADDR_MAX];
    const char *portp = NULL;
    int v6 = 0;
    if (text[0] == '[') {
        const char *close = strchr(text, ']');
        if (!close || close == text + 1)
            return -1;
        size_t hl = (size_t)(close - text - 1);
        memcpy(host, text + 1, hl);
        host[hl] = '\0';
        v6 = 1;
        if (close[1] == ':')
            portp = close + 2;
        else if (close[1] != '\0')
            return -1;
        if (!ipv6_valid(host))
            return -1;
    } else {
        const char *colon = strchr(text, ':');
        size_t hl = colon ? (size_t)(colon - text) : strlen(text);
        if (colon && strchr(colon + 1, ':'))
            return -1; /* a bare IPv6 literal: must be in brackets, or its last group looks like a port */
        memcpy(host, text, hl);
        host[hl] = '\0';
        if (colon)
            portp = colon + 1;
        int numeric = host[0] && isdigit((unsigned char)host[0]) && strspn(host, "0123456789.") == strlen(host);
        if (numeric ? !ipv4_valid(host) : !dns_valid(host))
            return -1;
    }
    unsigned port = PUDDLE_DEFAULT_PORT;
    if (portp) {
        size_t pl = strlen(portp);
        if (pl == 0 || pl > 5 || strspn(portp, "0123456789") != pl)
            return -1;
        port = (unsigned)atoi(portp);
        if (port < 1 || port > 65535)
            return -1;
    }
    memset(out, 0, sizeof *out);
    for (char *c = host; *c; c++)
        *c = (char)tolower((unsigned char)*c);
    snprintf(out->host, sizeof out->host, "%s", host);
    out->port = port;
    snprintf(out->address, sizeof out->address, v6 ? "[%s]:%u" : "%s:%u", host, port);
    return 0;
}
