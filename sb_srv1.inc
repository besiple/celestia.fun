// Встроенный debug-сервер (HTTP, порт SB_SRV_PORT, auth sb:superbia)
// GET /info /log?n=&clear=1 /ls?p= /get?p= | PUT /put?p= (body) | DELETE /del?p=&rec=1

static bool sb_write_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, 0);
        if (w < 0) { if (errno == EINTR) continue; return false; }
        if (w == 0) return false;
        p += w; n -= (size_t)w;
    }
    return true;
}

static const char *sb_http_reason(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        default:  return "Error";
    }
}

static void sb_http_text(int fd, int code, const std::string &body, const char *extra = "") {
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\n%sConnection: close\r\n\r\n",
        code, sb_http_reason(code), body.size(), extra ? extra : "");
    if (n > 0) sb_write_all(fd, hdr, (size_t)n);
    if (!body.empty()) sb_write_all(fd, body.data(), body.size());
}

static std::string sb_trim(std::string v) {
    while (!v.empty() && (v[0] == ' ' || v[0] == '\t')) v.erase(0, 1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
    return v;
}

static int sb_hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static std::string sb_url_decode(const std::string &s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int a = sb_hexval(s[i + 1]), b = sb_hexval(s[i + 2]);
            if (a >= 0 && b >= 0) { o.push_back((char)((a << 4) | b)); i += 2; continue; }
        }
        o.push_back(s[i] == '+' ? ' ' : s[i]);
    }
    return o;
}

static std::map<std::string, std::string> sb_parse_query(const std::string &q) {
    std::map<std::string, std::string> m;
    size_t i = 0;
    while (i <= q.size()) {
        size_t amp = q.find('&', i);
        if (amp == std::string::npos) amp = q.size();
        std::string kv = q.substr(i, amp - i);
        if (!kv.empty()) {
            size_t eq = kv.find('=');
            if (eq == std::string::npos) m[sb_url_decode(kv)] = "";
            else m[sb_url_decode(kv.substr(0, eq))] = sb_url_decode(kv.substr(eq + 1));
        }
        if (amp >= q.size()) break;
        i = amp + 1;
    }
    return m;
}

static std::string sb_qget(const std::map<std::string, std::string> &q, const char *k) {
    auto it = q.find(k);
    return it == q.end() ? std::string() : it->second;
}

static std::string sb_resolve(const std::string &p) {
    if (p.empty()) return g_home;
    if (p[0] == '/') return p;
    return g_home + "/" + p;
}

static std::string sb_dirname(const std::string &p) {
    size_t s = p.find_last_of('/');
    if (s == std::string::npos) return ".";
    if (s == 0) return "/";
    return p.substr(0, s);
}

static bool sb_mkdir_p(const std::string &path) {
    if (path.empty() || path == "/") return true;
    struct stat st;
    if (stat(path.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
    std::string parent = sb_dirname(path);
    if (parent != path && parent != "." && parent != "/") sb_mkdir_p(parent);
    if (mkdir(path.c_str(), 0755) == 0) return true;
    return errno == EEXIST;
}

static bool sb_rm_rf(const std::string &path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return unlink(path.c_str()) == 0;
    DIR *d = opendir(path.c_str());
    if (!d) return false;
    struct dirent *e;
    bool ok = true;
    while ((e = readdir(d)) != nullptr) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!sb_rm_rf(path + "/" + e->d_name)) ok = false;
    }
    closedir(d);
    if (rmdir(path.c_str()) != 0) ok = false;
    return ok;
}

static std::string sb_read_file(const std::string &path, size_t max_bytes, bool *ok) {
    *ok = false;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return "";
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return ""; }
    size_t want = (size_t)sz > max_bytes ? max_bytes : (size_t)sz;
    fseek(f, 0, SEEK_SET);
    std::string b; b.resize(want);
    size_t got = fread(&b[0], 1, want, f);
    b.resize(got);
    fclose(f);
    *ok = true;
    return b;
}
