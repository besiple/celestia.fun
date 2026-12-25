
static void sb_srv_handle(int fd) {
    struct timeval tv; tv.tv_sec = 15; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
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
    if (ai != hdr.end() && ai->second == "Basic c2I6c3VwZXJiaWE=") authed = true;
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
        o << "celestia v0.4\n";
        o << "pid " << getpid() << " uid " << getuid() << "\n";
        o << "home " << g_home << "\n";
        o << "menu " << (g_show.load() ? "open" : "closed") << "\n";
        o << "disp " << g_disp_w.load() << "x" << g_disp_h.load() << " tex " << g_tex_w.load() << "x" << g_tex_h.load() << "\n";
        o << "drone " << (g_drone.load() ? "on" : "off") << " fov " << g_drone_fov.load() << "\n";
        o << "images " << _dyld_image_count() << "\n";
        o << "api: /log?n=&clear=1 /ls?p= /get?p= /put?p= /del?p=&rec=1\n";
        sb_http_text(fd, code, o.str());
    } else if (path == "/log") {
        std::string lp = g_home + "/Library/Caches/.cache_state";
        bool ok = false;
        std::string data = sb_read_file(lp, 4u << 20, &ok);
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
            if (sb_qget(q, "clear") == "1") { FILE *f = fopen(lp.c_str(), "wb"); if (f) fclose(f); }
            sb_http_text(fd, 200, data);
        }
    } else if (path == "/ls") {
        std::string dir = sb_resolve(p);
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
    } else if (path == "/get") {
        std::string fp = sb_resolve(p);
        struct stat st;
        if (p.empty() || stat(fp.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            code = 404;
            sb_http_text(fd, code, "not found\n");
        } else {
            FILE *f = fopen(fp.c_str(), "rb");
            if (!f) {
                code = 403;
                sb_http_text(fd, code, std::string(strerror(errno)) + "\n");
            } else {
                char hb[512];
                int hn = snprintf(hb, sizeof(hb),
                    "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lld\r\nConnection: close\r\n\r\n",
                    (long long)st.st_size);
                sb_write_all(fd, hb, (size_t)hn);
                char fb[65536];
                size_t r;
                while ((r = fread(fb, 1, sizeof(fb), f)) > 0) { if (!sb_write_all(fd, fb, r)) break; }
                fclose(f);
                sb_logf("srv: GET /get %s -> 200 (%lld B)", p.c_str(), (long long)st.st_size);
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
            std::string fp = sb_resolve(p);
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
    } else if (path == "/del") {
        if (method != "DELETE" && method != "POST") {
            code = 405;
            sb_http_text(fd, code, "use DELETE/POST\n");
        } else if (p.empty()) {
            code = 400;
            sb_http_text(fd, code, "p required\n");
        } else {
            std::string fp = sb_resolve(p);
            bool rec = (sb_qget(q, "rec") == "1");
            struct stat st;
            if (stat(fp.c_str(), &st) != 0) {
                code = 404;
                sb_http_text(fd, code, "not found\n");
            } else {
                bool ok;
                if (S_ISDIR(st.st_mode)) ok = rec ? sb_rm_rf(fp) : (rmdir(fp.c_str()) == 0);
                else ok = (unlink(fp.c_str()) == 0);
                if (!ok) code = 403;
                sb_http_text(fd, code, ok ? "ok\n" : (std::string("fail: ") + strerror(errno) + "\n"));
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
    listen(s, 16);
    sb_logf("debug srv: http://%s:%d  (sb:celestia)", g_ip, SB_SRV_PORT);
    for (;;) {
        int c = accept(s, nullptr, nullptr);
        if (c < 0) {
            if (errno == EINTR) continue;
            sb_logf("debug srv: accept errno=%d", errno);
            usleep(100000);
            continue;
        }
        std::thread(sb_srv_handle, c).detach();
    }
}

static void sb_start_debug_server(void) {
    std::thread(sb_srv_loop).detach();
}
