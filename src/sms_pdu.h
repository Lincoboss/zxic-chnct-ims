#ifndef SMS_PDU_H
#define SMS_PDU_H

#include <stddef.h>

struct sms_deliver {
    unsigned char rp_reference;
    char sender[129];
    char utf16be_hex[1281];
    unsigned int concat_reference, sequence, total;
    int concat_16bit;
    int year, month, day, hour, minute, second, timezone_quarters;
    long long epoch;
};

/* Decode a network-to-MS RP-DATA containing one textual SMS-DELIVER. */
int sms_decode_rp_data(const unsigned char *data, size_t length, struct sms_deliver *out);

/* Encode one Unicode code point as 1 or 2 GSM 7-bit septets.
 * Returns the septet count, or 0 when the character is not in the alphabet. */
int sms_gsm7_septets(unsigned int codepoint, unsigned char out[2]);

#endif
