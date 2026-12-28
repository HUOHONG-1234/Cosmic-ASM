/* v22.3 Invisible Full Moon — built-in HTTPS/TLS 1.3 client.
 *
 *   https_request(url [, method [, extra_headers [, body [, timeout_ms]]]])
 *
 * Returns a 5-field record: { ok, status, headers, body, error } — declare it as
 *   record HttpResponse { ok, status, headers, body, error }
 * and `https_request(...)` result fields line up positionally.
 * The connection is always authenticated: certificate chain, validity window
 * and host name are verified against the OS trust store (or the PEM bundle in
 * COSMIC_TLS_CAFILE). Plain "http://" URLs are rejected.
 *
 * v23 additions: redirects (301/302/303/307/308, max 5 hops), gzip/deflate
 * decoding, https_get / https_post / https_download, keep-alive sessions,
 * url_parse and gzip_compress / gzip_decompress. */
static Value https_record(Vm *vm, int ok, const HttpsResponse *r) {
    RecordVal *rec = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
    rec->nfields = 5;
    rec->fields = (Value *)gc_data_alloc(5 * sizeof(Value), 1);
    rec->fields[0] = v_int(ok ? 1 : 0);
    rec->fields[1] = v_int(ok ? r->status : 0);
    rec->fields[2] = vm_text(vm, (ok && r->headers) ? r->headers : "");
    if (ok && r->body && r->body_len > 0) {
        if (memchr(r->body, 0, r->body_len)) {
            BytesVal *b = (BytesVal *)gc_alloc(GC_KIND_BYTES, sizeof(BytesVal));
            b->len = r->body_len;
            b->cap = r->body_len;
            b->data = (unsigned char *)gc_data_alloc(r->body_len ? r->body_len : 1, 0);
            memcpy(b->data, r->body, r->body_len);
            rec->fields[3] = v_bytes(b);
        } else {
            rec->fields[3] = vm_text(vm, (const char *)r->body);
        }
    } else {
        rec->fields[3] = vm_text(vm, "");
    }
    rec->fields[4] = vm_text(vm, ok ? "" : r->error);
    return v_record(rec);
}

static int https_body_arg(Value *args, int argc, int i, const unsigned char **body, size_t *len) {
    *body = NULL;
    *len = 0;
    if (i >= argc) return 1;
    if (args[i].tag == V_TEXT) {
        *body = (const unsigned char *)args[i].u.s;
        *len = strlen(args[i].u.s);
        return 1;
    }
    if (args[i].tag == V_BYTES) {
        *body = args[i].u.bytes->data;
        *len = args[i].u.bytes->len;
        return 1;
    }
    return 0;
}

static Value bi_https_request(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "https_request expects at least 1 argument (url)");
    const char *url = arg_str(vm, args, argc, 0, "https_request");
    const char *method = (argc > 1 && args[1].tag == V_TEXT) ? args[1].u.s : NULL;
    const char *headers = (argc > 2 && args[2].tag == V_TEXT) ? args[2].u.s : NULL;
    const unsigned char *body = NULL;
    size_t body_len = 0;
    if (!https_body_arg(args, argc, 3, &body, &body_len))
        vm_fail(vm, "https_request body must be text or bytes");
    int timeout_ms = argc > 4 ? (int)arg_int(vm, args, argc, 4, "https_request") : 15000;
    HttpsResponse r;
    int ok = cosmic_https_request(url, method, headers, body, body_len, timeout_ms, &r);
    Value rec = https_record(vm, ok, &r);
    cosmic_https_response_free(&r);
    return rec;
}

static Value bi_https_get(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "https_get expects at least 1 argument (url)");
    const char *url = arg_str(vm, args, argc, 0, "https_get");
    const char *headers = (argc > 1 && args[1].tag == V_TEXT) ? args[1].u.s : NULL;
    int timeout_ms = argc > 2 ? (int)arg_int(vm, args, argc, 2, "https_get") : 15000;
    HttpsResponse r;
    int ok = cosmic_https_request_full(0, url, "GET", headers, NULL, 0, timeout_ms, 1, &r);
    Value rec = https_record(vm, ok, &r);
    cosmic_https_response_free(&r);
    return rec;
}

static Value bi_https_post(Vm *vm, Value *args, int argc) {
    if (argc < 2) vm_fail(vm, "https_post expects at least 2 arguments (url, body)");
    const char *url = arg_str(vm, args, argc, 0, "https_post");
    const unsigned char *body = NULL;
    size_t body_len = 0;
    if (!https_body_arg(args, argc, 1, &body, &body_len))
        vm_fail(vm, "https_post body must be text or bytes");
    const char *headers = (argc > 2 && args[2].tag == V_TEXT) ? args[2].u.s : NULL;
    const char *ctype = (argc > 3 && args[3].tag == V_TEXT) ? args[3].u.s : "application/x-www-form-urlencoded";
    char hbuf[1024];
    snprintf(hbuf, sizeof(hbuf), "Content-Type: %s\r\n%s", ctype, headers ? headers : "");
    int timeout_ms = argc > 4 ? (int)arg_int(vm, args, argc, 4, "https_post") : 15000;
    HttpsResponse r;
    int ok = cosmic_https_request_full(0, url, "POST", hbuf, body, body_len, timeout_ms, 1, &r);
    Value rec = https_record(vm, ok, &r);
    cosmic_https_response_free(&r);
    return rec;
}

static Value bi_https_download(Vm *vm, Value *args, int argc) {
    if (argc < 2) vm_fail(vm, "https_download expects at least 2 arguments (url, path)");
    const char *url = arg_str(vm, args, argc, 0, "https_download");
    const char *path = arg_str(vm, args, argc, 1, "https_download");
    int timeout_ms = argc > 2 ? (int)arg_int(vm, args, argc, 2, "https_download") : 30000;
    int status = 0;
    size_t bytes = 0;
    char err[256];
    err[0] = 0;
    int ok = cosmic_https_download(url, path, timeout_ms, &status, &bytes, err, sizeof(err));
    RecordVal *rec = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
    rec->nfields = 4;
    rec->fields = (Value *)gc_data_alloc(4 * sizeof(Value), 1);
    rec->fields[0] = v_int(ok ? 1 : 0);
    rec->fields[1] = v_int(status);
    rec->fields[2] = v_int((int64_t)bytes);
    rec->fields[3] = vm_text(vm, ok ? "" : err);
    return v_record(rec);
}

static Value bi_https_session_new(Vm *vm, Value *args, int argc) {
    (void)vm; (void)args; (void)argc;
    return v_int(cosmic_https_session_new());
}

static Value bi_https_session_request(Vm *vm, Value *args, int argc) {
    if (argc < 2) vm_fail(vm, "https_session_request expects at least 2 arguments (session, url)");
    int sid = (int)arg_int(vm, args, argc, 0, "https_session_request");
    const char *url = arg_str(vm, args, argc, 1, "https_session_request");
    const char *method = (argc > 2 && args[2].tag == V_TEXT) ? args[2].u.s : NULL;
    const char *headers = (argc > 3 && args[3].tag == V_TEXT) ? args[3].u.s : NULL;
    const unsigned char *body = NULL;
    size_t body_len = 0;
    if (!https_body_arg(args, argc, 4, &body, &body_len))
        vm_fail(vm, "https_session_request body must be text or bytes");
    int timeout_ms = argc > 5 ? (int)arg_int(vm, args, argc, 5, "https_session_request") : 15000;
    HttpsResponse r;
    int ok = cosmic_https_session_request(sid, url, method, headers, body, body_len, timeout_ms, &r);
    Value rec = https_record(vm, ok, &r);
    cosmic_https_response_free(&r);
    return rec;
}

static Value bi_https_session_free(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "https_session_free expects 1 argument (session)");
    cosmic_https_session_free((int)arg_int(vm, args, argc, 0, "https_session_free"));
    return v_int(0);
}

/* url_parse(text) -> { ok, scheme, host, port, path, query }. */
static Value bi_url_parse(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "url_parse expects 1 argument (url)");
    const char *url = arg_str(vm, args, argc, 0, "url_parse");
    char scheme[32] = "", host[256] = "", path[1024] = "/", query[1024] = "";
    int ok = 0, port = 0;
    const char *sep = strstr(url, "://");
    if (sep && sep > url && (size_t)(sep - url) < sizeof(scheme)) {
        memcpy(scheme, url, (size_t)(sep - url));
        scheme[sep - url] = 0;
        const char *p = sep + 3;
        const char *slash = strchr(p, '/');
        const char *q = strchr(p, '?');
        if (!slash || (q && q < slash)) slash = q;
        size_t hl = slash ? (size_t)(slash - p) : strlen(p);
        if (hl > 0 && hl < sizeof(host)) {
            memcpy(host, p, hl);
            host[hl] = 0;
            char *colon = strrchr(host, ':');
            if (colon) {
                *colon = 0;
                port = atoi(colon + 1);
            }
            if (port == 0) {
                if (strcmp(scheme, "https") == 0) port = 443;
                else if (strcmp(scheme, "http") == 0) port = 80;
            }
            if (slash) {
                const char *hash = strchr(slash, '#');
                size_t tail = hash ? (size_t)(hash - slash) : strlen(slash);
                const char *qm = memchr(slash, '?', tail);
                if (qm) {
                    size_t pl = (size_t)(qm - slash);
                    if (pl >= sizeof(path)) pl = sizeof(path) - 1;
                    memcpy(path, slash, pl); path[pl] = 0;
                    size_t ql = tail - pl - 1;
                    if (ql >= sizeof(query)) ql = sizeof(query) - 1;
                    memcpy(query, qm + 1, ql); query[ql] = 0;
                } else if (tail < sizeof(path)) {
                    memcpy(path, slash, tail); path[tail] = 0;
                }
            }
            if (host[0]) ok = 1;
        }
    }
    RecordVal *rec = (RecordVal *)gc_alloc(GC_KIND_RECORD, sizeof(RecordVal));
    rec->nfields = 6;
    rec->fields = (Value *)gc_data_alloc(6 * sizeof(Value), 1);
    rec->fields[0] = v_int(ok);
    rec->fields[1] = vm_text(vm, scheme);
    rec->fields[2] = vm_text(vm, host);
    rec->fields[3] = v_int(port);
    rec->fields[4] = vm_text(vm, path);
    rec->fields[5] = vm_text(vm, query);
    return v_record(rec);
}

/* v23: gzip (RFC 1952) compress/decompress.  gzip_decompress also accepts
 * zlib (RFC 1950) streams; failures return empty bytes. */
static Value bi_gzip_compress(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "gzip_compress expects at least 1 argument (bytes)");
    BinArg d = bin_arg(vm, args, argc, 0, "gzip_compress", 1);
    int level = argc > 1 ? (int)arg_int(vm, args, argc, 1, "gzip_compress") : 6;
    unsigned char *out = NULL;
    size_t olen = 0;
    int rc = cosmic_gzip_compress(d.data, d.len, &out, &olen, level);
    bin_release(&d);
    if (rc != 0) vm_fail(vm, "gzip_compress failed");
    Value v = bytes_new(out, olen);
    free(out);
    return v;
}

static Value bi_gzip_decompress(Vm *vm, Value *args, int argc) {
    if (argc < 1) vm_fail(vm, "gzip_decompress expects 1 argument (bytes)");
    BinArg d = bin_arg(vm, args, argc, 0, "gzip_decompress", 1);
    unsigned char *out = NULL;
    size_t olen = 0;
    int rc = cosmic_inflate_alloc(d.data, d.len, &out, &olen, 64u * 1024u * 1024u);
    bin_release(&d);
    if (rc != 0) return bytes_new((const unsigned char *)"", 0);
    Value v = bytes_new(out, olen);
    free(out);
    return v;
}
