/* What kind of file is this? Its bytes say it, never its name or what the browser claims; and under which ending it may be kept.
 * For the server (server/lyn_upload.c) and for the tests of an app (tests.c). */
#ifndef LYN_KINDS_H
#define LYN_KINDS_H
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

static bool kind_has(const uint8_t *d, size_t n, size_t at, const char *what, size_t l) { return n >= at + l && memcmp(d + at, what, l) == 0; }
static bool kind_finds(const uint8_t *d, size_t n, const char *what) {
    size_t l = strlen(what);
    for (size_t i = 0; i + l <= n; i++) if (strncasecmp((const char *)d + i, what, l) == 0) return true;
    return false;
}
/* Whole UTF-8 without the control characters that no text has? (The last character may be cut off when this isn't all.) */
static bool kind_text(const uint8_t *d, size_t n, bool all) {
    for (size_t i = 0; i < n; i++) {
        uint8_t c = d[i];
        if (c < 32 && !(c >= 7 && c <= 13) && c != 27) return false;
        if (c < 128) continue;
        int more = c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 0;
        if (!more) return false;
        for (; more; more--) { if (++i >= n) return !all; if ((d[i] & 0xC0) != 0x80) return false; }
    }
    return true;
}

static const char *lyn_kind_of(const uint8_t *d, size_t n) {
    static const struct { const char *head; size_t len; const char *kind; bool binary; } T[] = { /* binary: a text may begin so, too ("BMW") */
        {"\x89PNG\r\n\x1a\n", 8, "image/png", false}, {"\xFF\xD8\xFF", 3, "image/jpeg", false}, {"GIF87a", 6, "image/gif", false}, {"GIF89a", 6, "image/gif", false},
        {"BM", 2, "image/bmp", true}, {"II*\0", 4, "image/tiff", false}, {"MM\0*", 4, "image/tiff", false}, {"%PDF-", 5, "application/pdf", false},
        {"PK\x03\x04", 4, "application/zip", false}, {"PK\x05\x06", 4, "application/zip", false}, {"\x1F\x8B", 2, "application/gzip", false},
        {"7z\xBC\xAF\x27\x1C", 6, "application/x-7z-compressed", false}, {"Rar!", 4, "application/x-rar", true}, {"ID3", 3, "audio/mpeg", true}, {"fLaC", 4, "audio/flac", true},
        {"OggS", 4, "audio/ogg", true}, {"\x1A\x45\xDF\xA3", 4, "video/webm", false}, {"wOFF", 4, "font/woff", true}, {"wOF2", 4, "font/woff2", true},
        {"\x7F" "ELF", 4, "application/x-executable", false}, {"MZ", 2, "application/x-dosexec", true}, {"#!", 2, "text/x-shellscript", false},
    };
    if (!n) return "application/x-empty";
    size_t look = n < 65536 ? n : 65536;
    const bool text = kind_text(d, look, look == n);
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) if (kind_has(d, n, 0, T[i].head, T[i].len) && !(T[i].binary && text)) return T[i].kind;
    if (!text) {
        if (kind_has(d, n, 0, "RIFF", 4) && n >= 12) return kind_has(d, n, 8, "WEBP", 4) ? "image/webp" : kind_has(d, n, 8, "WAVE", 4) ? "audio/wav" : kind_has(d, n, 8, "AVI ", 4) ? "video/x-msvideo" : "application/octet-stream";
        if (kind_has(d, n, 4, "ftyp", 4)) {
            static const char *const B[][2] = {{"avif","image/avif"},{"avis","image/avif"},{"heic","image/heic"},{"heix","image/heic"},{"mif1","image/heif"},{"M4A ","audio/mp4"},{"qt  ","video/quicktime"}};
            for (size_t i = 0; i < sizeof(B) / sizeof(B[0]); i++) if (kind_has(d, n, 8, B[i][0], 4)) return B[i][1];
            return "video/mp4";
        }
        if (n >= 2 && d[0] == 0xFF && (d[1] & 0xE6) == 0xE2) return "audio/mpeg";
        return "application/octet-stream";
    }
    /* One that a browser would read as a page, or a server would run, isn't just a text */
    if (kind_finds(d, look, "<?php") || kind_finds(d, look, "<?=")) return "text/x-php";
    size_t i = kind_has(d, n, 0, "\xEF\xBB\xBF", 3) ? 3 : 0;
    while (i < look && isspace(d[i])) i++;
    const size_t head = look - i;
    if (i < look && d[i] == '<') {
        if (kind_finds(d + i, head, "<svg")) return "image/svg+xml";
        if (kind_finds(d + i, 5 < head ? 5 : head, "<?xml") && !kind_finds(d + i, head, "<html")) return "text/xml";
        return "text/html";
    }
    if (kind_finds(d + i, head < 1024 ? head : 1024, "<html") || kind_finds(d + i, head < 1024 ? head : 1024, "<script") || kind_finds(d + i, head < 1024 ? head : 1024, "<!doctype")) return "text/html";
    return "text/plain";
}

/* The ending that fits the kind; else the one that the visitor's name has, unless a server could run such a file, or a browser
 * open it as a page of this site: then "bin" */
static void lyn_kind_ending(const char *kind, const char *name, char out[12]) {
    static const char *const T[][2] = { /* of several the first is the usual one; the visitor's stays when it is among them */
        {"image/png","png"},{"image/jpeg","jpg jpeg jpe"},{"image/gif","gif"},{"image/webp","webp"},{"image/avif","avif"},{"image/heic","heic"},{"image/heif","heif"},
        {"image/bmp","bmp"},{"image/tiff","tif tiff"},{"application/pdf","pdf"},{"application/zip","zip docx xlsx pptx odt ods odp epub"},{"application/gzip","gz tgz"},
        {"application/x-7z-compressed","7z"},{"application/x-rar","rar"},{"text/plain","txt log md csv tsv json yaml yml"},{"audio/mpeg","mp3"},{"audio/wav","wav"},
        {"audio/ogg","ogg oga opus ogv"},{"audio/flac","flac"},{"audio/mp4","m4a"},{"video/mp4","mp4 m4v"},{"video/webm","webm mkv weba"},{"video/quicktime","mov"},
        {"video/x-msvideo","avi"},{"font/woff","woff"},{"font/woff2","woff2"},
    };
    static const char RUNS[] = " php phtml phar pht phps inc htaccess htpasswd ini shtml shtm stm cgi pl py rb sh asp aspx ashx asmx cer jsp jspx cfm html htm xhtml xht mht"
                               " mhtml svg svgz xml xsl xslt js mjs css swf hta exe dll bat cmd com so dylib env lyn lynb lblood blood ";
    const char *dot = strrchr(name, '.');
    const size_t n = dot ? strlen(dot + 1) : 0;
    char mine[14] = " ";
    bool fine = n > 0 && n <= 10;
    for (size_t i = 0; fine && i < n; i++) { char c = (char)tolower((unsigned char)dot[1 + i]); fine = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'); mine[1 + i] = c; mine[2 + i] = ' '; }
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        if (strcmp(T[i][0], kind) != 0) continue;
        size_t l = strcspn(T[i][1], " ");
        for (const char *p = T[i][1]; fine && *p; p += strcspn(p, " "), p += *p == ' ') if (strcspn(p, " ") == n && !memcmp(p, mine + 1, n)) { memcpy(out, p, n); out[n] = 0; return; }
        memcpy(out, T[i][1], l); out[l] = 0;
        return;
    }
    strcpy(out, "bin");
    if (!fine || strcmp(kind, "application/octet-stream") != 0 || !strncmp(mine + 1, "php", 3) || !strncmp(mine + 1, "pht", 3) || strstr(RUNS, mine)) return;
    memcpy(out, mine + 1, n); out[n] = 0;
}
#endif
