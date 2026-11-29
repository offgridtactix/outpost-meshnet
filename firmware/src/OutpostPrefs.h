#pragma once
// OutpostPrefs — the subset of Arduino Preferences the Outpost code
// uses, portable across targets. Every target persists to a small
// key=value file on Meshtastic's cross-platform FS (LittleFS on ESP32,
// InternalFS on nRF52), so module state (profile, audiences, friends,
// room categories, check-in interval, UI prefs) survives reboots
// identically on every arch. This is the cross-platform storage shim
// the beta matrix requires before non-ESP32 ports.
//
// 0.9.26: ESP32 used to typedef this straight to the real NVS
// Preferences. That store lives in the NVS partition (offset 0x9000),
// which sits inside the merged factory image's head — and the image
// carries that whole partition as 0xFF, so every factory flash erased
// all Outpost-layer data (field-proven: a flashed deck's PROFILE read
// "No profile stored", its room categories reset to GENERAL) while
// Meshtastic's own config survived in the filesystem partition far
// beyond the image's end. The FS file lives in that same filesystem
// partition, where factory images cannot reach. The first begin()
// that finds no FS file on ESP32 imports the legacy NVS namespace
// once, typed (see importFromNVS), and flushes it to the FS file
// immediately — units updated by app-only esptool flash at 0x10000,
// whose NVS was never touched, keep their data; thereafter the FS
// store is the only one read or written.

#include <stddef.h>
#include <stdint.h>

#include "FSCommon.h" // FSCom: InternalFS on nRF52, LittleFS elsewhere
#include <stdlib.h>
#include <string.h>
#if defined(ARCH_ESP32)
#include <nvs.h> // one-time legacy NVS import (0.9.26)
#endif

class OutpostPrefs {
  public:
    bool begin(const char *ns, bool readOnly = false)
    {
        snprintf(path_, sizeof(path_), "/%s.kv", ns);
        strlcpy(ns_, ns, sizeof(ns_));
        readOnly_ = readOnly;
        dirty_ = false;
        count_ = 0;
        entries_ = (Entry *)malloc(sizeof(Entry) * kMaxEntries);
        if (!entries_)
            return false;
        FSBegin();
        File f = FSCom.open(path_, FILE_O_READ);
        if (!f) {
#if defined(ARCH_ESP32)
            // No FS store yet: one-time import of the legacy NVS
            // namespace, flushed straight to the FS file so it is
            // durable even when this session is read-only (0.9.26).
            if (importFromNVS(ns))
                flush();
#endif
            return true; // no store yet == empty prefs (Preferences semantics)
        }
        char line[288];
        size_t n = 0;
        int c;
        while ((c = f.read()) >= 0) {
            if (c == '\n' || n >= sizeof(line) - 1) {
                line[n] = '\0';
                parseLine(line);
                n = 0;
                if (c != '\n') { // overlong line: skip to its end
                    while ((c = f.read()) >= 0 && c != '\n')
                        ;
                }
            } else if (c != '\r')
                line[n++] = (char)c;
        }
        if (n)
            line[n] = '\0', parseLine(line);
        f.close();
        return true;
    }

    void end()
    {
        if (dirty_ && !readOnly_ && entries_)
            flush();
        free(entries_);
        entries_ = nullptr;
        count_ = 0;
    }

    uint8_t getUChar(const char *key, uint8_t def = 0)
    {
        const char *v = find(key);
        return v ? (uint8_t)atoi(v) : def;
    }

    bool putUChar(const char *key, uint8_t val)
    {
        char buf[8];
        snprintf(buf, sizeof(buf), "%u", val);
        return putString(key, buf) > 0;
    }

    // Bool accessors (0.9.23 — the friends-sharing flag "flsh" uses
    // them; the file shim stores "1"/"0" through the same key=value
    // path NVS Preferences used natively).
    bool getBool(const char *key, bool def = false)
    {
        const char *v = find(key);
        return v ? (atoi(v) != 0) : def;
    }

    bool putBool(const char *key, bool val) { return putString(key, val ? "1" : "0") > 0; }

    // Float accessors (temp-calibration offsets use putFloat; the
    // shim round-trips through text with full float precision).
    float getFloat(const char *key, float def = 0.0f)
    {
        const char *v = find(key);
        return v ? (float)atof(v) : def;
    }

    size_t putFloat(const char *key, float val)
    {
        char buf[24];
        snprintf(buf, sizeof(buf), "%.9g", (double)val);
        return putString(key, buf);
    }

    size_t getString(const char *key, char *buf, size_t len)
    {
        const char *v = find(key);
        if (!v || len == 0)
            return 0;
        size_t n = strlen(v);
        if (n > len - 1)
            n = len - 1;
        memcpy(buf, v, n);
        buf[n] = '\0';
        return n;
    }

    size_t putString(const char *key, const char *val)
    {
        if (!entries_ || !key || !val || strchr(val, '\n') || strchr(val, '\r'))
            return 0;
        for (uint8_t i = 0; i < count_; i++) {
            if (strcmp(entries_[i].key, key) == 0) {
                if (strcmp(entries_[i].val, val) != 0) {
                    strlcpy(entries_[i].val, val, sizeof(entries_[i].val));
                    dirty_ = true;
                }
                return strlen(val);
            }
        }
        if (count_ >= kMaxEntries)
            return 0;
        strlcpy(entries_[count_].key, key, sizeof(entries_[count_].key));
        strlcpy(entries_[count_].val, val, sizeof(entries_[count_].val));
        count_++;
        dirty_ = true;
        return strlen(val);
    }

    bool remove(const char *key)
    {
        if (!entries_)
            return false;
        for (uint8_t i = 0; i < count_; i++) {
            if (strcmp(entries_[i].key, key) == 0) {
                memmove(&entries_[i], &entries_[i + 1], (count_ - i - 1) * sizeof(Entry));
                count_--;
                dirty_ = true;
                return true;
            }
        }
        return false;
    }

    // ---- Raw blob path (0.9.28) ----
    // Values that outgrow the entry table — multi-line, up to a few
    // KB — live as their own raw file /<ns>_<key>.blob, outside the
    // 256-byte value cap and the RAM table entirely. First user: the
    // Expansions installed-apps registry, whose blob is multi-line
    // and up to ~1 KB and so could not follow the registry's store
    // off NVS in 0.9.26. Written tmp+rename like the .kv store, so a
    // power cut mid-write keeps the previous blob. Independent of
    // begin()/end()'s entry-table session: safe to call standalone.
    bool putBlob(const char *key, const void *data, size_t len)
    {
        char bp[40], tmp[44];
        if (!key || (!data && len) || !blobPath(bp, sizeof(bp), key))
            return false;
        snprintf(tmp, sizeof(tmp), "%s.tmp", bp);
        FSBegin();
        File f = FSCom.open(tmp, FILE_O_WRITE);
        if (!f)
            return false;
        if (len)
            f.write((const uint8_t *)data, len);
        f.close();
        FSCom.remove(bp);
        return FSCom.rename(tmp, bp);
    }

    // Returns the bytes read (0 when absent). A blob longer than cap
    // is truncated — callers size cap to their format's hard max.
    size_t getBlob(const char *key, void *buf, size_t cap)
    {
        char bp[40];
        if (!key || !buf || !cap || !blobPath(bp, sizeof(bp), key))
            return 0;
        FSBegin();
        File f = FSCom.open(bp, FILE_O_READ);
        if (!f)
            return 0;
        size_t n = f.read((uint8_t *)buf, cap);
        f.close();
        return n;
    }

    bool hasBlob(const char *key)
    {
        char bp[40];
        if (!key || !blobPath(bp, sizeof(bp), key))
            return false;
        FSBegin();
        File f = FSCom.open(bp, FILE_O_READ);
        if (!f)
            return false;
        f.close();
        return true;
    }

    bool removeBlob(const char *key)
    {
        char bp[40];
        if (!key || !blobPath(bp, sizeof(bp), key))
            return false;
        FSBegin();
        return FSCom.remove(bp);
    }

  private:
    char ns_[16] = {0};

    bool blobPath(char *out, size_t n, const char *key)
    {
        // Key charset is the caller's own fixed names ("reg"); keep
        // the composed path inside the FS filename limits.
        int w = snprintf(out, n, "/%s_%s.blob", ns_, key);
        return w > 0 && (size_t)w < n;
    }
    // 0.9.26: raised 24 -> 40. The "outpost" namespace now also
    // carries the UI keys that used to be written as raw NVS
    // Preferences (night, wake_txt, chat_ch, alrtinit, tcal_*,
    // dash_*) — 30 keys in all. The table is malloc'd per begin()
    // and freed at end(), so the larger cap costs transient RAM
    // only; stored semantics on every target are unchanged.
    static constexpr uint8_t kMaxEntries = 40;
    struct Entry {
        char key[16];
        char val[256]; // longest stored value: a 207-char profile body
    };
    Entry *entries_ = nullptr;
    uint8_t count_ = 0;
    bool dirty_ = false;
    bool readOnly_ = false;
    char path_[24] = {0};

    const char *find(const char *key)
    {
        if (!entries_)
            return nullptr;
        for (uint8_t i = 0; i < count_; i++)
            if (strcmp(entries_[i].key, key) == 0)
                return entries_[i].val;
        return nullptr;
    }

    void parseLine(const char *line)
    {
        const char *eq = strchr(line, '='); // split on FIRST '=' — values contain '='
        if (!eq || eq == line || count_ >= kMaxEntries)
            return;
        size_t kl = (size_t)(eq - line);
        if (kl >= sizeof(entries_[0].key))
            return;
        memcpy(entries_[count_].key, line, kl);
        entries_[count_].key[kl] = '\0';
        strlcpy(entries_[count_].val, eq + 1, sizeof(entries_[count_].val));
        count_++;
    }

    // Write the entry table to the FS file (tmp + rename, so a
    // power cut mid-write keeps the previous store).
    bool flush()
    {
        if (!entries_)
            return false;
        char tmp[sizeof(path_) + 4];
        snprintf(tmp, sizeof(tmp), "%s.tmp", path_);
        File f = FSCom.open(tmp, FILE_O_WRITE);
        if (!f)
            return false;
        for (uint8_t i = 0; i < count_; i++) {
            f.print(entries_[i].key);
            f.print('=');
            f.print(entries_[i].val);
            f.print('\n');
        }
        f.close();
        FSCom.remove(path_);
        FSCom.rename(tmp, path_);
        dirty_ = false;
        return true;
    }

#if defined(ARCH_ESP32)
    // One-time typed import of a legacy NVS Preferences namespace
    // (0.9.26). Mirrors Arduino Preferences' typing exactly: strings
    // are NVS strings, bool/uchar are U8, float/double are raw blobs
    // (Preferences::putFloat is putBytes over nvs_set_blob). Other
    // integer widths were never written by Outpost code and are
    // skipped. Returns true when at least one entry was imported.
    bool importFromNVS(const char *ns)
    {
        // Iterator API as this SDK's nvs.h declares it: find/next
        // return the iterator (NULL at the end), info fills in place.
        nvs_iterator_t it = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_ANY);
        if (!it)
            return false;
        nvs_handle_t h = 0;
        bool opened = nvs_open_from_partition(NVS_DEFAULT_PART_NAME, ns, NVS_READONLY, &h) == ESP_OK;
        bool any = false;
        while (it) {
            nvs_entry_info_t info;
            nvs_entry_info(it, &info);
            if (opened) {
                char val[sizeof(entries_[0].val)];
                bool have = false;
                if (info.type == NVS_TYPE_STR) {
                    size_t len = sizeof(val);
                    have = nvs_get_str(h, info.key, val, &len) == ESP_OK;
                } else if (info.type == NVS_TYPE_U8) {
                    uint8_t v = 0;
                    if (nvs_get_u8(h, info.key, &v) == ESP_OK) {
                        snprintf(val, sizeof(val), "%u", v);
                        have = true;
                    }
                } else if (info.type == NVS_TYPE_BLOB) {
                    double dv = 0;
                    size_t len = sizeof(dv);
                    if (nvs_get_blob(h, info.key, &dv, &len) == ESP_OK) {
                        if (len == sizeof(float)) {
                            float fv;
                            memcpy(&fv, &dv, sizeof(float));
                            snprintf(val, sizeof(val), "%.9g", (double)fv);
                            have = true;
                        } else if (len == sizeof(double)) {
                            snprintf(val, sizeof(val), "%.17g", dv);
                            have = true;
                        }
                    }
                }
                if (have && putString(info.key, val) > 0)
                    any = true;
            }
            it = nvs_entry_next(it);
        }
        nvs_release_iterator(it); // it is nullptr here; NULL is allowed
        if (opened)
            nvs_close(h);
        return any;
    }
#endif
};
