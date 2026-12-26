/* v22.3 Invisible Full Moon — built-in HTTPS/TLS 1.3 client.
 *
 *   https_request(url [, method [, extra_headers [, body [, timeout_ms]]]])
 *
 * Returns a 5-field record: { ok, status, headers, body, error } — declare it as
 *   record HttpResponse { ok, status, headers, body, error }
 * and `https_request(...)` result fields line up positionally.
 * The connection is always authenticated: certificate chain, validity window
 * and host name are verified against the OS trust store (or the PEM bundle in
 * COSMIC_TLS_CAFILE). Plain "http://" URLs are rejected. */
static Value bi_https_request(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "https_request expects at least 1 argument (url)");
    const char *url = arg_str(vm, args, argc, 0, "https_request");
    const char *method = (argc > 1 && args[1].tag == V_TEXT) ? args[1].u.s : NULL;
    const char *headers = (argc > 2 && args[2].tag == V_TEXT) ? args[2].u.s : NULL;
    const unsigned char *body = NULL;
    size_t body_len = 0;
    if (argc > 3) {
        if (args[3].tag == V_TEXT) {
            body = (const unsigned char *)args[3].u.s;
            body_len = strlen(args[3].u.s);
        } else if (args[3].tag == V_BYTES) {
            body = args[3].u.bytes->data;
            body_len = args[3].u.bytes->len;
        }
    }
    int timeout_ms = argc > 4 ? (int)arg_int(vm, args, argc, 4, "https_request") : 15000;
    HttpsResponse r;
    int ok = cosmic_https_request(url, method, headers, body, body_len, timeout_ms, &r);
    RecordVal *rec = (RecordVal *)xcalloc(1, sizeof(RecordVal));
    rec->nfields = 5;
    rec->fields = (Value *)xcalloc(5, sizeof(Value));
    rec->fields[0] = v_int(ok ? 1 : 0);
    rec->fields[1] = v_int(ok ? r.status : 0);
    rec->fields[2] = vm_text(vm, (ok && r.headers) ? r.headers : "");
    if (ok && r.body && r.body_len > 0) {
        if (memchr(r.body, 0, r.body_len)) {
            BytesVal *b = (BytesVal *)xcalloc(1, sizeof(BytesVal));
            b->len = r.body_len;
            b->cap = r.body_len;
            b->data = (unsigned char *)xmalloc(r.body_len);
            memcpy(b->data, r.body, r.body_len);
            rec->fields[3] = v_bytes(b);
        } else {
            rec->fields[3] = vm_text(vm, (const char *)r.body);
        }
    } else {
        rec->fields[3] = vm_text(vm, "");
    }
    rec->fields[4] = vm_text(vm, ok ? "" : r.error);
    cosmic_https_response_free(&r);
    return v_record(rec);
}
