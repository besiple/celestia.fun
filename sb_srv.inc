// Встроенный debug-сервер (HTTP, порт SB_SRV_PORT, auth sb:celestia)
// GET /info /log?n=&clear=1 /ls?p= /get?p= /espdbg | PUT /put?p= (body) | DELETE /del?p=&rec=1
//
// Безопасность: все файловые операции confined в data-контейнер (sb_runtime_home()).
// "../"-побег и абсолютные пути вне контейнера отклоняются (403). Пути нормализуются
// лексически (сворачиваются ".", "..", "//"). auth: Basic ИЛИ ?key=celestia.
// Зависимости: только POSIX Berkeley sockets + libc++ (без сторонних библиотек).
// compiles cleanly с -DNDEBUG / C++17 / arm64.

#ifndef SB_VERSION
#define SB_VERSION "v0.7.4"
#endif

// sb_esp_reset() определена в sb_esp.inc (инклудится ПОСЛЕ этого файла); форвард-
// декларация нужна для /espdbg (перевзвод one-shot ESP debug-дампа). Сигнатура должна
// совпадать с определением в sb_esp.inc: static void sb_esp_reset(void).
static void sb_esp_reset(void);

// sb_nick_http_get() определена в sb_nick.inc (инклудится ПОСЛЕ этого файла).
static std::string sb_nick_http_get(const std::map<std::string, std::string> &q);

// ---------------------------------------------------------------------------
// Live-state сервера
// ---------------------------------------------------------------------------
static std::atomic<long long> g_srv_t0(0);   // unix-time старта (для uptime в /info)
static std::atomic<int> g_srv_conns(0);      // активных обработчиков (soft-cap)
#define SB_SRV_MAX_CONN 32

// RAII-счётчик активных соединений: декремент на ЛЮБОМ пути выхода из обработчика.
struct SbConnGuard {
    std::atomic<int> &n_;
    explicit SbConnGuard(std::atomic<int> &n) : n_(n) { n_.fetch_add(1, std::memory_order_relaxed); }
    ~SbConnGuard() { n_.fetch_sub(1, std::memory_order_relaxed); }
    SbConnGuard(const SbConnGuard &) = delete;
    SbConnGuard &operator=(const SbConnGuard &) = delete;
};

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
        case 503: return "Service Unavailable";
        default:  return "Error";
    }
}

// Заголовки собираем в std::string (без фикс. буфера → нет over-read при длинном extra).
static void sb_http_text(int fd, int code, const std::string &body, const char *extra = "") {
    std::string hdr;
    hdr.reserve(192);
    hdr += "HTTP/1.1 ";
    hdr += std::to_string(code);
    hdr += ' ';
    hdr += sb_http_reason(code);
    hdr += "\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: ";
    hdr += std::to_string(body.size());
    hdr += "\r\n";
    if (extra && *extra) hdr += extra;
    hdr += "Connection: close\r\n\r\n";
    sb_write_all(fd, hdr.data(), hdr.size());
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

// Лексическая нормализация АБСОЛЮТНОГО пути: сворачивает ".", "..", "//".
// Входами ".." за корнем не выходят (корень клампится).
static std::string sb_path_norm_abs(const std::string &p) {
    std::vector<std::string> parts;
    size_t i = (p.size() && p[0] == '/') ? 1 : 0;
    size_t n = p.size();
    while (i < n) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = n;
        std::string seg = p.substr(i, j - i);
        if (seg.empty() || seg == ".") {
            // пропуск
        } else if (seg == "..") {
            if (!parts.empty()) parts.pop_back();
        } else {
            parts.push_back(seg);
        }
        i = j + 1;
    }
    std::string out = "/";
    for (size_t k = 0; k < parts.size(); k++) { out += parts[k]; out += '/'; }
    if (out.size() > 1) out.pop_back(); // trailing '/' (кроме корня)
    return out;
}

// Разрешает запрос в абсолютный путь ВНУТРИ data-контейнера.
//  * ok=false при побеге («..») или абсолютном пути вне контейнера;
//  * пустой p → корень контейнера (ok=true);
//  * абсолютный путь внутри контейнера разрешён (обратно совместимо).
// Проверка префикса строго с учётом '/' → «/data/xyz» не проходит под home «/data/x».
static std::string sb_resolve(const std::string &p, bool *ok) {
    *ok = false;
    if (p.find('\0') != std::string::npos) return std::string();
    std::string home = sb_runtime_home();
    while (home.size() > 1 && home.back() == '/') home.pop_back();
    if (home.empty()) return std::string(); // контейнер не определён — ничего не разрешаем
    std::string joined;
    if (p.empty())      joined = home;
    else if (p[0] == '/') joined = p;
    else                joined = home + "/" + p;
    std::string norm = sb_path_norm_abs(joined);
    if (norm == home) { *ok = true; return norm; }
    if (norm.size() > home.size() &&
        norm.compare(0, home.size(), home) == 0 &&
        norm[home.size()] == '/') { *ok = true; return norm; }
    return std::string(); // побег из контейнера — отклонено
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
    if (!S_ISDIR(st.st_mode)) return unlink(path.c_str()) == 0; // symlink → удаляем сам линк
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

// Читает ХВОСТ файла (последние max_bytes), а не голову — надёжный /log даже при
// разросшемся логе. Если файл длиннее окна, отбрасываем первую (возможно обрезанную)
// строку, чтобы не вернуть кусок строки. ok=false только если файл не открыть.
static std::string sb_read_file_tail(const std::string &path, size_t max_bytes, bool *ok) {
    *ok = false;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return "";
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return ""; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return ""; }
    long start = 0;
    bool partial = false;
    if (max_bytes > 0 && sz > (long)max_bytes) { start = sz - (long)max_bytes; partial = true; }
    if (fseek(f, start, SEEK_SET) != 0) { fclose(f); return ""; }
    std::string b;
    size_t want = (size_t)(sz - start);
    if (want > 0) {
        b.resize(want);
        size_t got = fread(&b[0], 1, want, f);
        b.resize(got);
    }
    fclose(f);
    *ok = true;
    if (partial) {
        size_t nl = b.find('\n');
        if (nl != std::string::npos) b.erase(0, nl + 1);
    }
    return b;
}

static void sb_srv_handle(int fd) {
    SbConnGuard _cg(g_srv_conns);
    struct timeval tv; tv.tv_sec = 15; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)); // не виснем на send к мёртвому клиенту
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));

    std::string raw;
    char buf[16384];
    size_t hdr_end = std::string::npos;
    while ((hdr_end = raw.find("\r\n\r\n")) == std::string::npos) {
        ssize_t r = recv(fd, buf, sizeof(buf), 0);
        if (r <= 0) { close(fd); return; }
        raw.append(buf, (size_t)r);
        if (raw.size() > 131072) { sb_http_text(fd, 400, "header too large\n"); close(fd); return; }
    }
    std::string head = raw.substr(0, hdr_end);
    std::string body = raw.substr(hdr_end + 4);

    std::istringstream hs(head);
    std::string line;
    std::getline(hs, line);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::istringstream rl(line);
    std::string method, target, ver;
    rl >> method >> target >> ver;
    (void)ver;
    if (method.empty() || target.empty()) { sb_http_text(fd, 400, "bad request\n"); close(fd); return; }

    std::map<std::string, std::string> hdr;
    while (std::getline(hs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t c = line.find(':');
        if (c == std::string::npos) continue;
        std::string k = line.substr(0, c);
        for (char &ch : k) ch = (char)tolower((unsigned char)ch);
        hdr[k] = sb_trim(line.substr(c + 1));
    }

    size_t need = 0;
    auto cl = hdr.find("content-length");
    if (cl != hdr.end()) need = (size_t)strtoull(cl->second.c_str(), nullptr, 10);
    if (need > (128u << 20)) { sb_http_text(fd, 413, "body too large\n"); close(fd); return; }
    while (body.size() < need) {
        size_t want = std::min(sizeof(buf), need - body.size());
        ssize_t r = recv(fd, buf, want, 0);
        if (r <= 0) break;
        body.append(buf, (size_t)r);
    }
    if (body.size() > need) body.resize(need);

    std::string path = target, query;
    size_t qm = target.find('?');
    if (qm != std::string::npos) { path = target.substr(0, qm); query = target.substr(qm + 1); }
    std::map<std::string, std::string> q = sb_parse_query(query);

    bool authed = false;
    auto ai = hdr.find("authorization");
    if (ai != hdr.end() && ai->second == "Basic c2I6Y2VsZXN0aWE=") authed = true; // sb:celestia
    if (sb_qget(q, "key") == "celestia") authed = true;
    if (!authed) {
        sb_http_text(fd, 401, "auth required: sb:celestia\n", "WWW-Authenticate: Basic realm=\"celestia\"\r\n");
        close(fd);
        return;
    }

    std::string p = sb_qget(q, "p");
    if (p.empty()) p = sb_qget(q, "path");
    int code = 200;

    if (path == "/" || path == "/info") {
        std::ostringstream o;
        o << "celestia.fun " << SB_VERSION << "\n";
        o << "pid " << getpid() << " uid " << getuid() << "\n";
        long long t0 = g_srv_t0.load();
        long long up = t0 ? (long long)time(NULL) - t0 : 0;
        if (up < 0) up = 0;
        o << "up " << up << "s\n";
        o << "home " << sb_runtime_home() << "\n";
        o << "menu " << (g_show.load() ? "open" : "closed") << "\n";
        o << "esp " << (g_esp.load() ? "on" : "off") << "\n";
        o << "disp " << g_disp_w.load() << "x" << g_disp_h.load() << " tex " << g_tex_w.load() << "x" << g_tex_h.load() << "\n";
        o << "drone " << (g_drone.load() ? "on" : "off") << " fov " << g_drone_fov.load() << "\n";
        o << "images " << _dyld_image_count() << "\n";
        o << "conn " << g_srv_conns.load() << "\n";
        o << "api: /log?n=&clear=1 /ls?p= /get?p= /put?p= /del?p=&rec=1 /espdbg /nick\n";
        sb_http_text(fd, code, o.str());
    } else if (path == "/nick") {
        sb_http_text(fd, code, sb_nick_http_get(q));
    } else if (path == "/log") {
        std::string lp = sb_runtime_log_path();
        bool ok = false;
        std::string data = sb_read_file_tail(lp, 4u << 20, &ok);
        if (!ok) {
            code = 404;
            sb_http_text(fd, code, "no log yet\n");
        } else {
            int n = atoi(sb_qget(q, "n").c_str());
            if (n > 0) {
                std::vector<std::string> lines;
                std::istringstream is(data);
                std::string l;
                while (std::getline(is, l)) lines.push_back(l);
                std::ostringstream o;
                size_t from = lines.size() > (size_t)n ? lines.size() - (size_t)n : 0;
                for (size_t i = from; i < lines.size(); i++) o << lines[i] << "\n";
                data = o.str();
            }
            if (sb_qget(q, "clear") == "1") {
                std::lock_guard<std::mutex> lk(g_log_mu); // атомарно относительно sb_logf()
                FILE *f = fopen(lp.c_str(), "wb");
                if (f) fclose(f);
            }
            sb_http_text(fd, 200, data);
        }
    } else if (path == "/espdbg") {
        // Перевзвод one-shot дамп-а ESP-тика: sb_esp_reset() выставляет g_esp_dbg_left=1,
        // следующий стабильный тик пишет полный дамп сущностей в лог → читать /log?n=40.
        // Полезно для отладки краша/рендера ESP без тыканья в экран устройства.
        if (!g_esp.load()) {
            code = 409;
            sb_http_text(fd, code, "ESP is off; enable ESP in the menu first\n");
        } else {
            sb_esp_reset();
            sb_http_text(fd, 200, "esp debug armed: next ESP tick dumps to log; fetch /log?n=40\n");
        }
    } else if (path == "/ls") {
        bool ok = false;
        std::string dir = sb_resolve(p, &ok);
        if (!ok) {
            code = 403;
            sb_http_text(fd, code, "path outside container\n");
        } else {
            DIR *d = opendir(dir.c_str());
            if (!d) {
                code = 404;
                sb_http_text(fd, code, std::string("opendir: ") + strerror(errno) + " " + dir + "\n");
            } else {
                struct Ent { std::string name; bool isdir; long long size; };
                std::vector<Ent> ents;
                struct dirent *e;
                while ((e = readdir(d))) {
                    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                    struct stat st;
                    std::string fp = dir + "/" + e->d_name;
                    if (lstat(fp.c_str(), &st) != 0) continue;
                    ents.push_back({e->d_name, S_ISDIR(st.st_mode), (long long)st.st_size});
                }
                closedir(d);
                std::sort(ents.begin(), ents.end(), [](const Ent &a, const Ent &b) { return a.name < b.name; });
                std::ostringstream o;
                for (auto &en : ents)
                    o << (en.isdir ? "d" : "f") << "\t" << (en.isdir ? -1 : en.size) << "\t" << en.name << "\n";
                sb_http_text(fd, 200, o.str());
            }
        }
    } else if (path == "/get") {
        bool ok = false;
        std::string fp = sb_resolve(p, &ok);
        struct stat st;
        if (!ok) {
            code = 403;
            sb_http_text(fd, code, "path outside container\n");
        } else if (stat(fp.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            code = 404;
            sb_http_text(fd, code, "not found\n");
        } else {
            FILE *f = fopen(fp.c_str(), "rb");
            if (!f) {
                code = 403;
                sb_http_text(fd, code, std::string(strerror(errno)) + "\n");
            } else {
                std::string hb = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: " +
                    std::to_string((long long)st.st_size) + "\r\nConnection: close\r\n\r\n";
                sb_write_all(fd, hb.data(), hb.size());
                char fb[65536];
                long long sent = 0, total = (long long)st.st_size;
                size_t r;
                while (sent < total && (r = fread(fb, 1, sizeof(fb), f)) > 0) {
                    if ((long long)r > total - sent) r = (size_t)(total - sent); // не больше Content-Length
                    if (!sb_write_all(fd, fb, r)) break;
                    sent += (long long)r;
                }
                fclose(f);
                sb_logf("srv: GET /get %s -> 200 (%lld B)", p.c_str(), sent);
                close(fd);
                return;
            }
        }
    } else if (path == "/put") {
        if (method != "PUT" && method != "POST") {
            code = 405;
            sb_http_text(fd, code, "use PUT/POST\n");
        } else if (p.empty()) {
            code = 400;
            sb_http_text(fd, code, "p required\n");
        } else {
            bool ok = false;
            std::string fp = sb_resolve(p, &ok);
            if (!ok) {
                code = 403;
                sb_http_text(fd, code, "path outside container\n");
            } else {
                struct stat st;
                if (stat(fp.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                    code = 409;
                    sb_http_text(fd, code, "is a directory\n");
                } else {
                    sb_mkdir_p(sb_dirname(fp));
                    FILE *f = fopen(fp.c_str(), "wb");
                    if (!f) {
                        code = 403;
                        sb_http_text(fd, code, std::string("open: ") + strerror(errno) + "\n");
                    } else {
                        size_t w = body.empty() ? 0 : fwrite(body.data(), 1, body.size(), f);
                        fclose(f);
                        sb_http_text(fd, 200, "ok " + std::to_string(w) + " bytes -> " + fp + "\n");
                    }
                }
            }
        }
    } else if (path == "/del") {
        if (method != "DELETE" && method != "POST") {
            code = 405;
            sb_http_text(fd, code, "use DELETE/POST\n");
        } else if (p.empty()) {
            code = 400;
            sb_http_text(fd, code, "p required\n");
        } else {
            bool ok = false;
            std::string fp = sb_resolve(p, &ok);
            if (!ok) {
                code = 403;
                sb_http_text(fd, code, "path outside container\n");
            } else {
                bool rec = (sb_qget(q, "rec") == "1");
                struct stat st;
                if (stat(fp.c_str(), &st) != 0) {
                    code = 404;
                    sb_http_text(fd, code, "not found\n");
                } else {
                    bool done;
                    if (S_ISDIR(st.st_mode)) done = rec ? sb_rm_rf(fp) : (rmdir(fp.c_str()) == 0);
                    else done = (unlink(fp.c_str()) == 0);
                    if (!done) code = 403;
                    sb_http_text(fd, code, done ? "ok\n" : (std::string("fail: ") + strerror(errno) + "\n"));
                }
            }
        }
    } else {
        code = 404;
        sb_http_text(fd, code, "unknown endpoint; try /\n");
    }

    if (path != "/log" || code != 200)
        sb_logf("srv: %s %s -> %d", method.c_str(), path.c_str(), code);
    close(fd);
}

static void sb_find_ip(void) {
    for (int pass = 0; pass < 2; pass++) {
        struct ifaddrs *ifa = nullptr;
        if (getifaddrs(&ifa) != 0) return;
        for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            if (p->ifa_flags & IFF_LOOPBACK) continue;
            if (pass == 0 && strcmp(p->ifa_name, "en0") != 0) continue;
            char b[INET_ADDRSTRLEN];
            struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
            if (inet_ntop(AF_INET, &sin->sin_addr, b, sizeof(b))) {
                snprintf(g_ip, sizeof(g_ip), "%s", b);
                freeifaddrs(ifa);
                return;
            }
        }
        freeifaddrs(ifa);
    }
}

static void sb_srv_loop(void) {
    signal(SIGPIPE, SIG_IGN);
    g_srv_t0.store((long long)time(NULL));
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { sb_logf("debug srv: socket fail errno=%d", errno); return; }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)SB_SRV_PORT);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        sb_logf("debug srv: bind %d fail errno=%d", SB_SRV_PORT, errno);
        close(s);
        return;
    }
    if (listen(s, 16) != 0) {
        sb_logf("debug srv: listen fail errno=%d", errno);
        close(s);
        return;
    }
    sb_logf("debug srv: http://%s:%d  (sb:celestia)", g_ip, SB_SRV_PORT);
    int consec_err = 0;
    for (;;) {
        int c = accept(s, nullptr, nullptr);
        if (c < 0) {
            if (errno == EINTR) continue;
            // Не спамим лог при постоянной ошибке (EMFILE и т.п.): редем редко, пауза растёт.
            if (consec_err == 0 || (consec_err & 63) == 0)
                sb_logf("debug srv: accept errno=%d", errno);
            consec_err++;
            usleep(consec_err < 8 ? 100000 : 1000000);
            continue;
        }
        consec_err = 0;
        if (g_srv_conns.load(std::memory_order_relaxed) >= SB_SRV_MAX_CONN) {
            sb_http_text(c, 503, "busy\n"); // soft-cap: не плодим потоки без конца
            close(c);
            continue;
        }
        try {
            std::thread(sb_srv_handle, c).detach();
        } catch (...) { // исчерпание ресурсов потоков — не роняем сервер
            sb_logf("debug srv: thread spawn fail errno=%d", errno);
            close(c);
        }
    }
}

static void sb_start_debug_server(void) {
    std::thread(sb_srv_loop).detach();
}