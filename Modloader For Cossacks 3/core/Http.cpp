#include "pch.h"
#include "Http.h"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace Http
{
    namespace
    {
        std::mutex g_mu;
        std::string g_ua = "Cossacks3Modloader";
        std::set<std::string> g_testHosts; // "host:port"

        std::wstring Widen(const std::string& s)
        {
            if (s.empty())
                return {};
            int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring w(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
            return w;
        }

        std::string Narrow(const std::wstring& w)
        {
            if (w.empty())
                return {};
            int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<size_t>(n), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
            return s;
        }

        std::string Lower(std::string s)
        {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return s;
        }

        struct Raii
        {
            HINTERNET h = nullptr;
            explicit Raii(HINTERNET handle = nullptr) : h(handle) {}
            ~Raii()
            {
                if (h)
                    WinHttpCloseHandle(h);
            }
            Raii(const Raii&) = delete;
            Raii& operator=(const Raii&) = delete;
        };

        struct Url
        {
            bool secure = true;
            std::string host;
            int port = 443;
            std::string path; // с запросом
        };

        bool ParseUrl(const std::string& url, Url* out)
        {
            std::wstring w = Widen(url);
            URL_COMPONENTSW uc{};
            uc.dwStructSize = sizeof(uc);
            wchar_t host[256] = {}, path[2048] = {}, extra[2048] = {};
            uc.lpszHostName = host;
            uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
            uc.lpszUrlPath = path;
            uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));
            uc.lpszExtraInfo = extra;
            uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
            if (!WinHttpCrackUrl(w.c_str(), static_cast<DWORD>(w.size()), 0, &uc))
                return false;
            if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP)
                return false;
            out->secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
            out->host = Lower(Narrow(std::wstring(host, uc.dwHostNameLength)));
            out->port = static_cast<int>(uc.nPort);
            out->path = Narrow(std::wstring(path, uc.dwUrlPathLength)) + Narrow(std::wstring(extra, uc.dwExtraInfoLength));
            if (out->path.empty())
                out->path = "/";
            return !out->host.empty();
        }

        std::string ResolveRedirect(const Url& base, const std::string& location)
        {
            if (location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0)
                return location;
            std::string origin = std::string(base.secure ? "https://" : "http://") + base.host;
            if ((base.secure && base.port != 443) || (!base.secure && base.port != 80))
                origin += ":" + std::to_string(base.port);
            if (!location.empty() && location[0] == '/')
                return origin + location;
            size_t cut = base.path.find_last_of('/');
            return origin + base.path.substr(0, cut == std::string::npos ? 0 : cut + 1) + location;
        }

        std::wstring QueryHeader(HINTERNET req, DWORD info, const wchar_t* name = WINHTTP_HEADER_NAME_BY_INDEX)
        {
            DWORD size = 0;
            WinHttpQueryHeaders(req, info, name, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0)
                return {};
            // Запас на завершающий ноль: WinHTTP пишет его сверх возвращённой длины (иначе — порча кучи на 2 байта).
            std::wstring buf(size / sizeof(wchar_t) + 2, L'\0');
            DWORD capacity = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
            if (!WinHttpQueryHeaders(req, info, name, buf.data(), &capacity, WINHTTP_NO_HEADER_INDEX))
                return {};
            buf.resize(capacity / sizeof(wchar_t));
            return buf;
        }

        // Все заголовки ответа -> словарь (имена в нижнем регистре).
        void ReadHeaders(HINTERNET req, std::map<std::string, std::string>* out)
        {
            std::wstring raw = QueryHeader(req, WINHTTP_QUERY_RAW_HEADERS_CRLF);
            std::string text = Narrow(raw);
            size_t pos = 0;
            while (pos < text.size())
            {
                size_t eol = text.find("\r\n", pos);
                if (eol == std::string::npos)
                    eol = text.size();
                std::string line = text.substr(pos, eol - pos);
                pos = eol + 2;
                size_t colon = line.find(':');
                if (colon == std::string::npos)
                    continue;
                std::string key = Lower(line.substr(0, colon));
                std::string val = line.substr(colon + 1);
                while (!val.empty() && (val.front() == ' ' || val.front() == '\t'))
                    val.erase(val.begin());
                (*out)[key] = val;
            }
        }
    }

    void SetUserAgent(const std::string& ua)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_ua = ua;
    }

    void AllowTestHost(const std::string& host, int port)
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_testHosts.insert(Lower(host) + ":" + std::to_string(port));
    }

    bool HostAllowed(const std::string& hostIn, bool secure)
    {
        std::string host = Lower(hostIn);
        if (!secure)
            return false;
        static const char* const kExact[] = { "github.com", "api.github.com", "codeload.github.com", "raw.githubusercontent.com" };
        for (const char* e : kExact)
            if (host == e)
                return true;
        const std::string suffix = ".githubusercontent.com"; // release-assets, objects, user-images, camo, avatars...
        return host.size() > suffix.size() && host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    static bool UrlAllowed(const Url& u, std::string* why)
    {
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (g_testHosts.count(u.host + ":" + std::to_string(u.port)))
                return true;
        }
        if (!u.secure)
        {
            *why = "plain http is not allowed";
            return false;
        }
        if (!HostAllowed(u.host, true))
        {
            *why = "host '" + u.host + "' is not allowed (only GitHub)";
            return false;
        }
        return true;
    }

    Result Get(const std::string& urlIn, const Options& opt)
    {
        Result r;
        std::string url = urlIn;
        std::string ua;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            ua = g_ua;
        }

        Raii session(WinHttpOpen(Widen(ua).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.h)
            session.h = WinHttpOpen(Widen(ua).c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session.h)
        {
            r.error = "WinHttpOpen failed";
            return r;
        }
        WinHttpSetTimeouts(session.h, opt.timeoutMs, opt.timeoutMs, opt.timeoutMs, opt.timeoutMs);
        DWORD protocols = 0x00000800 /*TLS1.2*/ | 0x00002000 /*TLS1.3*/;
        WinHttpSetOption(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));

        for (int hop = 0; hop < 8; ++hop)
        {
            Url u;
            if (!ParseUrl(url, &u))
            {
                r.error = "bad URL";
                return r;
            }
            std::string why;
            if (!UrlAllowed(u, &why))
            {
                r.error = why;
                return r;
            }
            r.finalUrl = url;

            Raii conn(WinHttpConnect(session.h, Widen(u.host).c_str(), static_cast<INTERNET_PORT>(u.port), 0));
            if (!conn.h)
            {
                r.error = "cannot connect to " + u.host;
                return r;
            }
            Raii req(WinHttpOpenRequest(conn.h, L"GET", Widen(u.path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, u.secure ? WINHTTP_FLAG_SECURE : 0));
            if (!req.h)
            {
                r.error = "cannot create request";
                return r;
            }
            DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; // редиректы ведём сами и проверяем каждый
            WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));

            std::wstring headers = L"Accept: " + Widen(opt.accept) + L"\r\n";
            if (!opt.etag.empty() && hop == 0)
                headers += L"If-None-Match: " + Widen(opt.etag) + L"\r\n";
            if (u.host == "api.github.com")
            {
                headers += L"X-GitHub-Api-Version: 2022-11-28\r\n";
                if (!opt.token.empty())
                    headers += L"Authorization: Bearer " + Widen(opt.token) + L"\r\n";
            }
            if (!WinHttpSendRequest(req.h, headers.c_str(), static_cast<DWORD>(headers.size()), WINHTTP_NO_REQUEST_DATA,
                                    0, 0, 0) ||
                !WinHttpReceiveResponse(req.h, nullptr))
            {
                DWORD e = GetLastError();
                r.error = "request failed (WinHTTP error " + std::to_string(e) + ")";
                return r;
            }

            DWORD status = 0, sz = sizeof(status);
            WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            r.status = static_cast<int>(status);
            r.headers.clear();
            ReadHeaders(req.h, &r.headers);

            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
            {
                auto loc = r.headers.find("location");
                if (loc == r.headers.end() || loc->second.empty())
                {
                    r.error = "redirect without Location";
                    return r;
                }
                url = ResolveRedirect(u, loc->second);
                continue; // следующий прыжок проверит хост заново
            }

            r.etag = r.headers.count("etag") ? r.headers["etag"] : "";
            r.contentType = r.headers.count("content-type") ? r.headers["content-type"] : "";
            int64_t total = -1;
            if (r.headers.count("content-length"))
                total = _strtoi64(r.headers["content-length"].c_str(), nullptr, 10);
            if (total > opt.maxBytes)
            {
                r.error = "response is too large (" + std::to_string(total) + " bytes)";
                return r;
            }
            if (status == 304)
                return r; // кэш актуален

            FILE* out = nullptr;
            std::wstring part;
            if (!opt.saveTo.empty() && status >= 200 && status < 300)
            {
                std::error_code ec;
                fs::create_directories(fs::path(opt.saveTo).parent_path(), ec);
                part = opt.saveTo + L".part";
                if (_wfopen_s(&out, part.c_str(), L"wb") != 0 || !out)
                {
                    r.error = "cannot write " + Narrow(part);
                    return r;
                }
            }
            std::vector<char> buf(64 * 1024);
            bool failed = false;
            for (;;)
            {
                if (opt.cancel && opt.cancel->load())
                {
                    r.error = "cancelled";
                    failed = true;
                    break;
                }
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req.h, &avail))
                {
                    r.error = "connection lost (WinHTTP error " + std::to_string(GetLastError()) + ")";
                    failed = true;
                    break;
                }
                if (avail == 0)
                    break;
                DWORD got = 0;
                if (!WinHttpReadData(req.h, buf.data(), std::min<DWORD>(avail, static_cast<DWORD>(buf.size())), &got))
                {
                    r.error = "read failed (WinHTTP error " + std::to_string(GetLastError()) + ")";
                    failed = true;
                    break;
                }
                if (got == 0)
                    break;
                r.bytes += got;
                if (r.bytes > opt.maxBytes)
                {
                    r.error = "response is too large (more than " + std::to_string(opt.maxBytes) + " bytes)";
                    failed = true;
                    break;
                }
                if (out)
                    fwrite(buf.data(), 1, got, out);
                else
                    r.body.append(buf.data(), got);
                if (opt.progress)
                    opt.progress(r.bytes, total);
            }
            if (out)
            {
                fclose(out);
                if (failed)
                    DeleteFileW(part.c_str());
                else if (total >= 0 && r.bytes != total)
                {
                    r.error = "download is incomplete";
                    DeleteFileW(part.c_str());
                }
                else
                {
                    DeleteFileW(opt.saveTo.c_str());
                    if (!MoveFileW(part.c_str(), opt.saveTo.c_str()))
                        r.error = "cannot move the downloaded file into place";
                }
            }
            return r;
        }
        r.error = "too many redirects";
        return r;
    }

    // ---------- SHA-256 (CNG) ----------

    static std::string Hex(const unsigned char* d, size_t n)
    {
        static const char* kHex = "0123456789abcdef";
        std::string s;
        s.reserve(n * 2);
        for (size_t i = 0; i < n; ++i)
        {
            s += kHex[d[i] >> 4];
            s += kHex[d[i] & 15];
        }
        return s;
    }

    std::string Sha256Hex(const void* data, size_t size)
    {
        BCRYPT_ALG_HANDLE alg = nullptr;
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
            return {};
        unsigned char digest[32] = {};
        NTSTATUS st = BCryptHash(alg, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)),
                                 static_cast<ULONG>(size), digest, sizeof(digest));
        BCryptCloseAlgorithmProvider(alg, 0);
        return st < 0 ? std::string() : Hex(digest, sizeof(digest));
    }

    bool Sha256File(const std::wstring& path, std::string* hex, int64_t* sizeOut)
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f)
            return false;
        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_HASH_HANDLE h = nullptr;
        bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
                  BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) >= 0;
        int64_t total = 0;
        if (ok)
        {
            std::vector<unsigned char> buf(1 << 20);
            for (;;)
            {
                size_t n = fread(buf.data(), 1, buf.size(), f);
                if (n == 0)
                    break;
                total += static_cast<int64_t>(n);
                if (BCryptHashData(h, buf.data(), static_cast<ULONG>(n), 0) < 0)
                {
                    ok = false;
                    break;
                }
            }
        }
        unsigned char digest[32] = {};
        if (ok)
            ok = BCryptFinishHash(h, digest, sizeof(digest), 0) >= 0;
        if (h)
            BCryptDestroyHash(h);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
        fclose(f);
        if (!ok)
            return false;
        *hex = Hex(digest, sizeof(digest));
        if (sizeOut)
            *sizeOut = total;
        return true;
    }
}
