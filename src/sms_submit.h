#ifndef SMS_SUBMIT_H
#define SMS_SUBMIT_H

#include "sip_message.h"
#include <stddef.h>

/* Debug queue watched by the daemon: one "number<TAB>text" line per message. */
#define SMS_SUBMIT_OUTBOX "/mnt/userdata/smsims/outbox"
#define SMS_SUBMIT_MAX_SEGMENTS 5
#define SMS_SUBMIT_SEGMENT_SIZE 224

struct sms_submit_segment {
    unsigned char data[SMS_SUBMIT_SEGMENT_SIZE];
    size_t length;
};

/* Encode an SMS into one or more RP-DATA messages (MS to network).
 * sca is the service centre number, destination the recipient.
 * Long text is split with an 8-bit concatenation header.
 * Returns 0 on success, -1 for invalid input, -2 when the text needs more
 * than max_segments segments. */
int sms_encode_submit(const char *sca, const char *destination, const char *text,
                      unsigned int first_rp_reference, unsigned int first_tp_reference,
                      struct sms_submit_segment *segments, int max_segments,
                      int *count, int *ucs2);

struct sms_message_request {
    const char *target, *identity, *contact, *local_address;
    const char *call_id, *tag, *branch;
    const struct sip_slice *security_verify, *service_route;
    unsigned int local_port, cseq;
};

/* Build the SIP MESSAGE that carries one RP message for SMS over IMS. */
int sms_message_build(const struct sms_message_request *request,
                      const unsigned char *rp, size_t rp_length,
                      char *output, size_t capacity, size_t *length);

#endif
