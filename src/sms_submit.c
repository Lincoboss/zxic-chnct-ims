#include "sms_submit.h"
#include "sms_pdu.h"

#include <stdio.h>
#include <string.h>

#define MAX_DIGITS 20
#define MAX_CODEPOINTS 2048
#define SINGLE_SEPTETS 160
#define SINGLE_OCTETS 140
#define MULTI_SEPTETS 153
#define MULTI_OCTETS 134
#define UDH_LENGTH 6

/* Normalise a phone number to BCD digits, dropping separators. */
static int address(const char *number, char digits[MAX_DIGITS + 1],
                   size_t *count, int *international)
{
    const char *p = number;
    size_t n = 0;
    int plus = 0;
    if (!p || !*p) return -1;
    while (*p == ' ' || *p == '\t' || *p == '-' || *p == '(' || *p == ')') p++;
    if (*p == '+') { plus = 1; p++; }
    else if (p[0] == '0' && p[1] == '0') { plus = 1; p += 2; }
    for (; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '-' || *p == '(' || *p == ')') continue;
        if (*p < '0' || *p > '9') return -1;
        if (n == MAX_DIGITS) return -1;
        digits[n++] = *p;
    }
    if (!n) return -1;
    digits[n] = 0;
    *count = n;
    *international = plus;
    return 0;
}

static size_t bcd(const char *digits, size_t count, unsigned char *out)
{
    size_t i, bytes = (count + 1) / 2;
    for (i = 0; i < bytes; i++) {
        unsigned int low = (unsigned int)(digits[i * 2] - '0'), high = 0x0f;
        if (i * 2 + 1 < count) high = (unsigned int)(digits[i * 2 + 1] - '0');
        out[i] = (unsigned char)((high << 4) | low);
    }
    return bytes;
}

static int codepoint_next(const unsigned char **p, unsigned int *cp)
{
    const unsigned char *s = *p;
    unsigned int n, min, value, i;
    if (*s < 0x80) { *cp = *s; *p = s + 1; return 0; }
    else if ((*s & 0xe0) == 0xc0) { value = *s & 0x1f; n = 1; min = 0x80; }
    else if ((*s & 0xf0) == 0xe0) { value = *s & 0x0f; n = 2; min = 0x800; }
    else if ((*s & 0xf8) == 0xf0) { value = *s & 7; n = 3; min = 0x10000; }
    else return -1;
    s++;
    for (i = 0; i < n; i++) {
        if ((*s & 0xc0) != 0x80) return -1;
        value = (value << 6) | (*s++ & 0x3f);
    }
    if (value < min || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff))
        return -1;
    *cp = value; *p = s;
    return 0;
}

static unsigned int codepoint_units(unsigned int cp, int ucs2)
{
    unsigned char extension[2];
    if (!ucs2) return (unsigned int)sms_gsm7_septets(cp, extension);
    return cp >= 0x10000 ? 4 : 2;
}

static int pack_user(unsigned char *out, size_t capacity,
                     const unsigned char *udh, size_t udh_length,
                     const unsigned char *septets, size_t count)
{
    size_t bit_offset = udh_length ? udh_length * 8 + 1 : 0;
    size_t bits = bit_offset + count * 7, bytes = (bits + 7) / 8, i;
    if (bytes > capacity) return -1;
    memset(out, 0, bytes);
    if (udh_length) memcpy(out, udh, udh_length);
    for (i = 0; i < count; i++) {
        size_t bit = bit_offset + i * 7, pos = bit / 8, shift = bit % 8;
        out[pos] |= (unsigned char)(septets[i] << shift);
        if (shift > 1 && pos + 1 < bytes)
            out[pos + 1] |= (unsigned char)(septets[i] >> (8 - shift));
    }
    return (int)bytes;
}

/* Build one TP-SUBMIT for the code point range [begin, end). */
static int build_tpdu(const char *digits, size_t digit_count, int international,
                      const unsigned int *codepoints, size_t begin, size_t end,
                      int ucs2, const unsigned char *udh, size_t udh_length,
                      unsigned int tp_reference, unsigned char *out,
                      size_t capacity, size_t *length)
{
    unsigned char user[160], extension[2];
    size_t pos = 0, i, udl = 0, bcd_bytes = (digit_count + 1) / 2;
    int bytes;
    if (!ucs2) {
        unsigned char septets[SINGLE_SEPTETS];
        size_t count = 0;
        for (i = begin; i < end; i++) {
            int n = sms_gsm7_septets(codepoints[i], extension);
            if (!n || count + (size_t)n > sizeof(septets)) return -1;
            septets[count++] = extension[0];
            if (n == 2) septets[count++] = extension[1];
        }
        bytes = pack_user(user, sizeof(user), udh, udh_length, septets, count);
        if (bytes < 0) return -1;
        udl = (udh_length ? 7 : 0) + count;
    } else {
        size_t octets = udh_length;
        if (udh_length) memcpy(user, udh, udh_length);
        for (i = begin; i < end; i++) {
            unsigned int unit = codepoints[i];
            if (unit >= 0x10000) {
                unsigned int high = 0xd800 + ((unit - 0x10000) >> 10);
                unsigned int low = 0xdc00 + ((unit - 0x10000) & 0x3ff);
                if (octets + 4 > sizeof(user)) return -1;
                user[octets++] = (unsigned char)(high >> 8); user[octets++] = (unsigned char)high;
                user[octets++] = (unsigned char)(low >> 8); user[octets++] = (unsigned char)low;
            } else {
                if (octets + 2 > sizeof(user)) return -1;
                user[octets++] = (unsigned char)(unit >> 8); user[octets++] = (unsigned char)unit;
            }
        }
        bytes = (int)octets;
        udl = octets;
    }
    if (pos + 2 + 2 + bcd_bytes + 4 + (size_t)bytes > capacity) return -1;
    out[pos++] = (unsigned char)(udh_length ? 0x51 : 0x11); /* SMS-SUBMIT */
    out[pos++] = (unsigned char)(tp_reference & 0xff);
    out[pos++] = (unsigned char)digit_count;
    out[pos++] = (unsigned char)(international ? 0x91 : 0x81);
    pos += bcd(digits, digit_count, out + pos);
    out[pos++] = 0x00;                     /* TP-PID */
    out[pos++] = (unsigned char)(ucs2 ? 0x08 : 0x00);
    out[pos++] = 0xa7;                     /* TP-VP: 24 hours */
    out[pos++] = (unsigned char)udl;
    memcpy(out + pos, user, (size_t)bytes);
    pos += (size_t)bytes;
    *length = pos;
    return 0;
}

static int write_rp(unsigned char *out, size_t capacity, size_t *length,
                    const unsigned char *sca_bcd, size_t sca_bcd_length, int sca_international,
                    unsigned int rp_reference, const unsigned char *tpdu, size_t tpdu_length)
{
    size_t pos = 0;
    if (pos + 6 + sca_bcd_length + tpdu_length > capacity) return -1;
    out[pos++] = 0x00;                     /* RP-DATA, MS to network */
    out[pos++] = (unsigned char)(rp_reference & 0xff);
    out[pos++] = 0x00;                     /* empty RP-Originator-Address */
    out[pos++] = (unsigned char)(1 + sca_bcd_length);
    out[pos++] = (unsigned char)(sca_international ? 0x91 : 0x81);
    memcpy(out + pos, sca_bcd, sca_bcd_length);
    pos += sca_bcd_length;
    out[pos++] = (unsigned char)tpdu_length;
    memcpy(out + pos, tpdu, tpdu_length);
    pos += tpdu_length;
    *length = pos;
    return 0;
}

int sms_encode_submit(const char *sca, const char *destination, const char *text,
                      unsigned int first_rp_reference, unsigned int first_tp_reference,
                      struct sms_submit_segment *segments, int max_segments,
                      int *count, int *ucs2)
{
    char sca_digits[MAX_DIGITS + 1], dest_digits[MAX_DIGITS + 1];
    unsigned char sca_bcd[MAX_DIGITS / 2 + 1], tpdu[192];
    size_t sca_count = 0, dest_count = 0, sca_bcd_length, used = 0, i;
    unsigned int codepoints[MAX_CODEPOINTS];
    const unsigned char *p = (const unsigned char *)text;
    size_t starts[SMS_SUBMIT_MAX_SEGMENTS], ends[SMS_SUBMIT_MAX_SEGMENTS];
    int sca_international = 0, dest_international = 0, total = 0, single = 0;
    if (first_rp_reference > 255 || first_tp_reference > 255 ||
        max_segments < 1 || max_segments > SMS_SUBMIT_MAX_SEGMENTS) return -1;
    if (address(sca, sca_digits, &sca_count, &sca_international) ||
        address(destination, dest_digits, &dest_count, &dest_international)) return -1;
    if (!p || !*p) return -1;
    while (*p) {
        unsigned int cp;
        if (used == MAX_CODEPOINTS || codepoint_next(&p, &cp)) return -1;
        codepoints[used++] = cp;
    }
    *count = 0; *ucs2 = 0;
    for (i = 0; i < used; i++) {
        unsigned char extension[2];
        if (!sms_gsm7_septets(codepoints[i], extension)) { *ucs2 = 1; break; }
    }
    /* Does everything fit into one segment without a concatenation header? */
    {
        size_t units = 0;
        for (i = 0; i < used; i++) units += codepoint_units(codepoints[i], *ucs2);
        single = units <= (size_t)(*ucs2 ? SINGLE_OCTETS : SINGLE_SEPTETS);
        if (single) {
            starts[0] = 0; ends[0] = used; total = 1;
        } else {
            size_t begin = 0, capacity = *ucs2 ? MULTI_OCTETS : MULTI_SEPTETS;
            while (begin < used) {
                size_t end = begin, units_used = 0;
                while (end < used) {
                    unsigned int unit = codepoint_units(codepoints[end], *ucs2);
                    if (end > begin && units_used + unit > capacity) break;
                    units_used += unit; end++;
                }
                if (total == max_segments) return -2;
                starts[total] = begin; ends[total] = end; total++;
                begin = end;
            }
        }
    }
    sca_bcd_length = bcd(sca_digits, sca_count, sca_bcd);
    for (i = 0; i < (size_t)total; i++) {
        unsigned char udh[UDH_LENGTH], *u = NULL;
        size_t udh_length = 0, tpdu_length = 0;
        if (!single) {
            udh[0] = 0x05; udh[1] = 0x00; udh[2] = 0x03;
            udh[3] = (unsigned char)(first_rp_reference & 0xff);
            udh[4] = (unsigned char)total;
            udh[5] = (unsigned char)(i + 1);
            u = udh; udh_length = UDH_LENGTH;
        }
        if (build_tpdu(dest_digits, dest_count, dest_international, codepoints,
                       starts[i], ends[i], *ucs2, u, udh_length,
                       (first_tp_reference + (unsigned int)i) & 0xff,
                       tpdu, sizeof(tpdu), &tpdu_length)) return -1;
        if (write_rp(segments[i].data, sizeof(segments[i].data), &segments[i].length,
                     sca_bcd, sca_bcd_length, sca_international,
                     (first_rp_reference + (unsigned int)i) & 0xff,
                     tpdu, tpdu_length)) return -1;
    }
    *count = total;
    return 0;
}

static int safe(const char *s)
{
    return s && !strchr(s, '\r') && !strchr(s, '\n');
}

static int add_slice(char *out, size_t capacity, size_t *used,
                     const char *name, const struct sip_slice *value)
{
    int n;
    if (!value) return 0;
    if (value->length > 2048 || memchr(value->data, '\r', value->length) ||
        memchr(value->data, '\n', value->length)) return -1;
    n = snprintf(out + *used, capacity - *used, "%s: %.*s\r\n", name,
                 (int)value->length, value->data);
    if (n < 0 || (size_t)n >= capacity - *used) return -1;
    *used += (size_t)n;
    return 0;
}

int sms_message_build(const struct sms_message_request *r,
                      const unsigned char *rp, size_t rp_length,
                      char *output, size_t capacity, size_t *length)
{
    size_t used;
    int n;
    if (!safe(r->target) || !safe(r->identity) || !safe(r->contact) ||
        !safe(r->local_address) || !safe(r->call_id) || !safe(r->tag) ||
        !safe(r->branch) || !r->local_port || !r->cseq) return -1;
    n = snprintf(output, capacity,
        "MESSAGE %s SIP/2.0\r\nVia: SIP/2.0/UDP [%s]:%u;branch=%s;rport\r\n"
        "Max-Forwards: 70\r\nFrom: <%s>;tag=%s\r\nTo: <%s>\r\n"
        "Call-ID: %s\r\nCSeq: %u MESSAGE\r\nP-Preferred-Identity: <%s>\r\n"
        "P-Preferred-Service: +g.3gpp.smsip\r\n"
        "Accept-Contact: *;+g.3gpp.smsip;require;explicit\r\n"
        "Contact: %s\r\nRequest-Disposition: no-fork\r\n",
        r->target, r->local_address, r->local_port, r->branch, r->identity,
        r->tag, r->target, r->call_id, r->cseq, r->identity, r->contact);
    if (n < 0 || (size_t)n >= capacity) return -1;
    used = (size_t)n;
    if (add_slice(output, capacity, &used, "Security-Verify", r->security_verify) ||
        add_slice(output, capacity, &used, "Route", r->service_route)) return -1;
    n = snprintf(output + used, capacity - used,
        "Content-Type: application/vnd.3gpp.sms\r\nContent-Transfer-Encoding: binary\r\n"
        "Content-Length: %zu\r\n\r\n", rp_length);
    if (n < 0 || (size_t)n >= capacity - used) return -1;
    used += (size_t)n;
    if (rp_length > capacity - used) return -1;
    memcpy(output + used, rp, rp_length);
    *length = used + rp_length;
    return 0;
}
