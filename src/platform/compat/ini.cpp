/* ini.cpp - the Win32 profile functions over a portable INI reader /
 * writer (ini.h).  Not built for Windows. */
#ifndef _WIN32

#include "platform/compat/ini.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

/* A file as lines, kept as written (comments, blank lines, order), with
 * where each section and key is. */
struct Line {
    std::string text;
    int kind = 0;               /* 0 other, 1 [section], 2 key=value */
    std::string name;           /* the section's or the key's name, trimmed */
};

struct File {
    std::vector<Line> lines;
    bool crlf = true;           /* new files: as Windows writes them */
    long long mtime = -1;
    long long size = -1;
};

std::mutex g_lock;
std::map<std::string, File> g_files;

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t'))
        a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        b--;
    return s.substr(a, b - a);
}

bool same(const std::string &a, const char *b)
{
    return strcasecmp(a.c_str(), b) == 0;
}

void stat_of(const char *path, long long *mtime, long long *size)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        *mtime = (long long)st.st_mtime;
        *size = (long long)st.st_size;
    } else {
        *mtime = -1;
        *size = -1;
    }
}

void parse(File &f, const std::string &all)
{
    f.lines.clear();
    f.crlf = all.find("\r\n") != std::string::npos || all.empty();
    size_t pos = 0;
    /* a UTF-8 byte order mark is kept off the first name */
    if (all.size() >= 3 && (unsigned char)all[0] == 0xEF && (unsigned char)all[1] == 0xBB &&
        (unsigned char)all[2] == 0xBF)
        pos = 3;
    while (pos < all.size()) {
        size_t end = all.find('\n', pos);
        if (end == std::string::npos)
            end = all.size();
        Line l;
        l.text = all.substr(pos, end - pos);
        if (!l.text.empty() && l.text.back() == '\r')
            l.text.pop_back();
        const std::string t = trim(l.text);
        if (!t.empty() && t[0] == '[') {
            size_t close = t.find(']');
            l.kind = 1;
            l.name = trim(t.substr(1, close == std::string::npos ? std::string::npos : close - 1));
        } else if (!t.empty() && t[0] != ';') {
            size_t eq = t.find('=');
            if (eq != std::string::npos) {
                l.kind = 2;
                l.name = trim(t.substr(0, eq));
            }
        }
        f.lines.push_back(std::move(l));
        pos = end + 1;
    }
}

/* The file, read again when it changed on disk. */
File &load(const char *path)
{
    File &f = g_files[path];
    long long mtime, size;
    stat_of(path, &mtime, &size);
    if (mtime == f.mtime && size == f.size)
        return f;
    std::string all;
    if (FILE *fp = fopen(path, "rb")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
            all.append(buf, n);
        fclose(fp);
    }
    parse(f, all);
    f.mtime = mtime;
    f.size = size;
    return f;
}

bool save(const char *path, File &f)
{
    std::string all;
    for (const Line &l : f.lines) {
        all += l.text;
        all += f.crlf ? "\r\n" : "\n";
    }
    /* written whole to a temporary, then renamed over: a power cut leaves
     * the old file or the new, never half of one */
    const std::string tmp = std::string(path) + ".tmp";
    FILE *fp = fopen(tmp.c_str(), "wb");
    if (fp == nullptr)
        return false;
    const bool ok = fwrite(all.data(), 1, all.size(), fp) == all.size();
    if (fclose(fp) != 0 || !ok) {
        remove(tmp.c_str());
        return false;
    }
    remove(path);
    if (rename(tmp.c_str(), path) != 0)
        return false;
    stat_of(path, &f.mtime, &f.size);
    return true;
}

/* [begin, end) of the section's lines after its header; begin -1: none. */
void find_section(const File &f, const char *section, int *head, int *end)
{
    *head = -1;
    *end = (int)f.lines.size();
    for (int i = 0; i < (int)f.lines.size(); i++) {
        if (f.lines[i].kind != 1)
            continue;
        if (*head >= 0) {
            *end = i;
            return;
        }
        if (same(f.lines[i].name, section))
            *head = i;
    }
}

int find_key(const File &f, int head, int end, const char *key)
{
    for (int i = head + 1; i < end; i++)
        if (f.lines[i].kind == 2 && same(f.lines[i].name, key))
            return i;
    return -1;
}

std::string value_of(const Line &l)
{
    std::string v = trim(l.text.substr(l.text.find('=') + 1));
    if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0])
        v = v.substr(1, v.size() - 2);
    return v;
}

/* Copies a list of names, each with its 0, a final 0 (Windows' truncation:
 * the last name cut to fit, two 0s kept); the count without the last 0. */
uint32_t copy_list(const std::vector<std::string> &items, char *out, uint32_t size)
{
    if (out == nullptr || size == 0)
        return 0;
    if (size < 2) {
        out[0] = 0;
        return 0;
    }
    uint32_t n = 0;
    for (const std::string &s : items) {
        for (char c : s) {
            if (n + 2 >= size) {
                out[n] = 0;
                out[n + 1] = 0;
                return size - 2;
            }
            out[n++] = c;
        }
        if (n + 2 >= size) {
            out[n] = 0;
            out[n + 1] = 0;
            return size - 2;
        }
        out[n++] = 0;
    }
    out[n] = 0;
    return n;
}

uint32_t copy_value(const std::string &v, char *out, uint32_t size)
{
    if (out == nullptr || size == 0)
        return 0;
    uint32_t n = (uint32_t)v.size();
    if (n > size - 1)
        n = size - 1;
    memcpy(out, v.data(), n);
    out[n] = 0;
    return n;
}

} // namespace

extern "C" {

uint32_t GetPrivateProfileStringA(const char *section, const char *key, const char *def,
                                  char *out, uint32_t size, const char *file)
{
    std::lock_guard<std::mutex> lk(g_lock);
    File &f = load(file);
    if (section == nullptr) {
        std::vector<std::string> names;
        for (const Line &l : f.lines)
            if (l.kind == 1)
                names.push_back(l.name);
        return copy_list(names, out, size);
    }
    int head, end;
    find_section(f, section, &head, &end);
    if (key == nullptr) {
        std::vector<std::string> names;
        if (head >= 0)
            for (int i = head + 1; i < end; i++)
                if (f.lines[i].kind == 2)
                    names.push_back(f.lines[i].name);
        return copy_list(names, out, size);
    }
    int k = head >= 0 ? find_key(f, head, end, key) : -1;
    if (k >= 0)
        return copy_value(value_of(f.lines[k]), out, size);
    /* Windows trims the default's trailing blanks */
    return copy_value(trim(def != nullptr ? def : ""), out, size);
}

uint32_t GetPrivateProfileIntA(const char *section, const char *key, int def, const char *file)
{
    char buf[64];
    if (GetPrivateProfileStringA(section, key, "\x01", buf, sizeof(buf), file) == 1 && buf[0] == 1)
        return (uint32_t)def;
    /* as Windows: a leading decimal number (a sign allowed), else 0 */
    return (uint32_t)strtol(buf, nullptr, 10);
}

uint32_t GetPrivateProfileSectionA(const char *section, char *out, uint32_t size, const char *file)
{
    std::lock_guard<std::mutex> lk(g_lock);
    File &f = load(file);
    int head, end;
    find_section(f, section, &head, &end);
    std::vector<std::string> lines;
    if (head >= 0)
        for (int i = head + 1; i < end; i++)
            if (f.lines[i].kind == 2)
                lines.push_back(f.lines[i].name + "=" + value_of(f.lines[i]));
    return copy_list(lines, out, size);
}

int WritePrivateProfileStringA(const char *section, const char *key, const char *value, const char *file)
{
    if (section == nullptr)
        return 0;
    std::lock_guard<std::mutex> lk(g_lock);
    File &f = load(file);
    int head, end;
    find_section(f, section, &head, &end);
    if (key == nullptr) {                       /* the section deleted */
        if (head < 0)
            return 1;
        f.lines.erase(f.lines.begin() + head, f.lines.begin() + end);
        return save(file, f) ? 1 : 0;
    }
    int k = head >= 0 ? find_key(f, head, end, key) : -1;
    if (value == nullptr) {                     /* the key deleted */
        if (k < 0)
            return 1;
        f.lines.erase(f.lines.begin() + k);
        return save(file, f) ? 1 : 0;
    }
    Line l;
    l.kind = 2;
    l.name = key;
    l.text = std::string(key) + "=" + value;
    if (k >= 0) {
        f.lines[k] = std::move(l);
    } else if (head >= 0) {
        /* after the section's last key (its trailing blank lines kept after) */
        int at = end;
        while (at > head + 1 && trim(f.lines[at - 1].text).empty())
            at--;
        f.lines.insert(f.lines.begin() + at, std::move(l));
    } else {
        Line h;
        h.kind = 1;
        h.name = section;
        h.text = "[" + std::string(section) + "]";
        f.lines.push_back(std::move(h));
        f.lines.push_back(std::move(l));
    }
    return save(file, f) ? 1 : 0;
}

void pc_ini_flush_cache(void)
{
    std::lock_guard<std::mutex> lk(g_lock);
    g_files.clear();
}

} // extern "C"

#endif /* !_WIN32 */
