#include "../src/ims_runtime.c"
#include <assert.h>

static int sent, stored;
static enum ims_flow sent_flow;
static char seen_identity[256];

int ims_socket_send(int fd, struct ims_transport *transport, enum ims_flow flow,
                    const void *sip, size_t length)
{
    (void)fd; (void)transport; (void)sip; (void)length;
    sent++; sent_flow = flow;
    return 0;
}

int sms_incoming_process(sqlite3 *db, const void *packet, size_t packet_length,
                         sqlite3_int64 now, const char *response_tag,
                         const struct sms_report_request *config,
                         struct sms_incoming_result *result)
{
    struct sms_report_request request = *config;
    const unsigned char ack[] = {2, 7, 0x41, 2, 0, 0};
    (void)db; (void)packet; (void)packet_length; (void)now; (void)response_tag;
    stored++;
    snprintf(seen_identity, sizeof(seen_identity), "%s", config->identity);
    request.target = "sip:smsc@example.com";
    memset(result, 0, sizeof(*result));
    memcpy(result->sip_response, "SIP/2.0 200 OK", 14);
    result->sip_response_length = 14;
    return sms_report_build(&request, ack, sizeof(ack), result->report_message,
                            sizeof(result->report_message), &result->report_message_length);
}

static void response(struct runtime *r, int code, const char *id)
{
    char data[256]; struct sip_message parsed;
    int n = snprintf(data, sizeof(data), "SIP/2.0 %d Test\r\nCall-ID: %s\r\nCSeq: 1 MESSAGE\r\nContent-Length: 0\r\n\r\n", code, id);
    assert(n > 0 && sip_parse(data, (size_t)n, &parsed) == 0);
    assert(report_response(r, &parsed) == 1);
}

static void submit_test(struct runtime *r, unsigned char type, unsigned char reference,
                        const char *in_reply_to)
{
    char data[512];
    struct sip_message parsed;
    int n = snprintf(data, sizeof(data),
        "MESSAGE sip:user@example.com SIP/2.0\r\n"
        "Via: SIP/2.0/UDP host;branch=z9hG4bKtest\r\n"
        "From: <sip:smsc@example.com>;tag=r\r\nTo: <sip:user@example.com>\r\n"
        "Call-ID: submit-report\r\nCSeq: 1 MESSAGE\r\nIn-Reply-To: %s\r\n"
        "Content-Type: application/vnd.3gpp.sms\r\nContent-Length: 4\r\n\r\n", in_reply_to);
    assert(n > 0 && (size_t)n + 4 <= sizeof(data));
    data[n++] = (char)type;
    data[n++] = (char)reference;
    data[n++] = 1;
    data[n++] = 21;
    assert(sip_parse(data, (size_t)n, &parsed) == 0);
    assert(submit_report(r, &parsed, IMS_FLOW_SERVER) == 1);
}

static void test_submit_reports(struct runtime *r)
{
    static const char accepted[] =
        "SIP/2.0 202 Accepted\r\nCall-ID: submit\r\nCSeq: 1 MESSAGE\r\nContent-Length: 0\r\n\r\n";
    struct sip_message parsed;
    char tag[8], json[128], smsc[32];

    assert(!parse_csca("\r\n+CSCA: \"+8613800000000\",145\r\nOK\r\n", smsc));
    assert(!strcmp(smsc, "+8613800000000"));
    assert(!parse_csca("+CSCA: \"8613800000000\",145", smsc));
    assert(!strcmp(smsc, "+8613800000000"));
    assert(parse_csca("+CSCA: \"\",129\r\nOK\r\n", smsc) == -1);
    assert(sms_store_open(&r->db, ":memory:") == SQLITE_OK);
    r->mo.db_id = sms_store_outgoing(r->db, "10000", "test", "7", 123456);
    assert(r->mo.db_id > 0);
    assert(api_query(r, r->mo.db_id, json, sizeof(json)) == 200 && strstr(json, "failed"));
    r->mo.count = 1;
    r->mo.active = 1;
    r->mo.current_reference = 7;
    strcpy(r->mo.call_id, "submit");
    assert(api_query(r, r->mo.db_id, json, sizeof(json)) == 200 && strstr(json, "sending"));
    assert(sip_parse(accepted, sizeof(accepted) - 1, &parsed) == 0);
    assert(mo_response(r, &parsed) == 1 && r->mo.active && r->mo.report_deadline);
    submit_test(r, 3, 7, "another-submit");
    submit_test(r, 3, 8, "submit");
    assert(r->mo.active && !r->mo.index);
    assert(sms_store_tag(r->db, r->mo.db_id, tag, sizeof(tag)) == 0 && !strcmp(tag, "0"));
    submit_test(r, 5, 7, "submit");
    assert(!r->mo.active && sms_store_tag(r->db, r->mo.db_id, tag, sizeof(tag)) == 0 &&
           !strcmp(tag, "3"));

    r->mo.active = 1;
    submit_test(r, 3, 7, "submit");
    assert(!r->mo.active && sms_store_tag(r->db, r->mo.db_id, tag, sizeof(tag)) == 0 &&
           !strcmp(tag, "2"));

    r->mo.active = 1;
    assert(mo_tick(r, r->mo.report_deadline) == 0);
    assert(!r->mo.active && sms_store_tag(r->db, r->mo.db_id, tag, sizeof(tag)) == 0 &&
           !strcmp(tag, "3"));
    sqlite3_close(r->db);
}

int main(void)
{
    static const char inbound[] =
        "MESSAGE sip:user@example.com SIP/2.0\r\nVia: SIP/2.0/UDP host;branch=z9hG4bKin\r\n"
        "From: <sip:smsc@example.com>;tag=r\r\nTo: <sip:user@example.com>\r\n"
        "Call-ID: incoming\r\nCSeq: 7 MESSAGE\r\nP-Asserted-Identity: <sip:smsc@example.com>\r\n"
        "Content-Length: 0\r\n\r\n";
    struct runtime r = {0}; struct sip_message parsed;
    struct report_slot *slot = &r.reports[0];
    char primary[64], fallback[64];
    strcpy(r.call_id, "test-call"); strcpy(r.tag, "test-tag"); strcpy(r.branch, "z9hG4bKtest");
    strcpy(r.identity.public_identity, "sip:old@example.com");
    strcpy(r.registration.associated_uri, "sip:new@example.com");
    strcpy(r.local_address, "2001:db8::1"); r.registration.request.security.port_server = 4001;
    assert(sip_parse(inbound, sizeof(inbound) - 1, &parsed) == 0);
    assert(receive_sms(&r, (const unsigned char *)inbound, sizeof(inbound) - 1, &parsed, IMS_FLOW_SERVER) == 0);
    assert(stored == 1 && sent_flow == IMS_FLOW_CLIENT && !strcmp(seen_identity, "sip:new@example.com"));
    assert(slot->fallback_length && strstr(slot->fallback_packet, "sip:old@example.com"));
    strcpy(primary, slot->call_id); strcpy(fallback, slot->fallback_call_id);
    assert(strcmp(primary, fallback));
    assert(receive_sms(&r, (const unsigned char *)inbound, sizeof(inbound) - 1, &parsed, IMS_FLOW_SERVER) == 0);
    assert(stored == 1 && sent_flow == IMS_FLOW_SERVER);
    response(&r, 403, primary);
    assert(slot->fallback_active && !strcmp(slot->call_id, fallback));
    assert(sent == 2);
    response(&r, 200, fallback);
    assert(r.sms_legacy && !r.queue_count);
    assert(receive_sms(&r, (const unsigned char *)inbound, sizeof(inbound) - 1, &parsed, IMS_FLOW_SERVER) == 0);
    assert(!strcmp(seen_identity, "sip:old@example.com") && sent_flow == IMS_FLOW_SERVER);
    test_submit_reports(&r);
    puts("ims_sms_fallback: ok");
    return 0;
}
