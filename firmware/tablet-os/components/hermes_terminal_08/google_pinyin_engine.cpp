#include "google_pinyin_engine.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_vfs.h"
#include "pinyinime.h"

static const char *TAG = "gp_ime";

/* ---- 极简只读内存 VFS：把 PSRAM 中的 "dict" 分区副本暴露为 /ime/dict_pinyin.dat ----
 * quad flash 运行时 mmap 有 24-bit 地址门禁（仅前 16MB），dict 分区在 0x1200000(18MB)，
 * 故用 esp_partition_read 读入 PSRAM，不走 esp_partition_mmap。 */
namespace {

struct DictVfsState {
    uint8_t *data = nullptr;
    size_t size = 0;
    bool registered = false;
    struct OpenFile {
        bool used = false;
        off_t pos = 0;
    } fds[4];
};

static DictVfsState s_vfs;
static bool s_inited = false;
static bool s_ready = false;
static char s_cur_py[64] = "";
static char s_predicts[18][32] = {};
static size_t s_predict_cnt = 0;

static int vfs_open(void *, const char *path, int flags, int)
{
    if (!s_vfs.data || !path ||
        (strcmp(path, "/dict_pinyin.dat") != 0 && strcmp(path, "/ime/dict_pinyin.dat") != 0)) {
        errno = ENOENT;
        return -1;
    }
    if ((flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND)) != 0) {
        errno = EROFS;
        return -1;
    }
    for (int i = 0; i < 4; ++i) {
        if (!s_vfs.fds[i].used) {
            s_vfs.fds[i].used = true;
            s_vfs.fds[i].pos = 0;
            return i;
        }
    }
    errno = EMFILE;
    return -1;
}

static int vfs_close(void *, int fd)
{
    if (fd < 0 || fd >= 4 || !s_vfs.fds[fd].used) {
        errno = EBADF;
        return -1;
    }
    s_vfs.fds[fd].used = false;
    s_vfs.fds[fd].pos = 0;
    return 0;
}

static ssize_t vfs_read(void *, int fd, void *dst, size_t size)
{
    if (fd < 0 || fd >= 4 || !s_vfs.fds[fd].used || !s_vfs.data) {
        errno = EBADF;
        return -1;
    }
    auto &f = s_vfs.fds[fd];
    if ((size_t)f.pos >= s_vfs.size) return 0;
    size_t avail = s_vfs.size - (size_t)f.pos;
    if (size > avail) size = avail;
    memcpy(dst, s_vfs.data + f.pos, size);
    f.pos += (off_t)size;
    return (ssize_t)size;
}

static ssize_t vfs_pread(void *, int fd, void *dst, size_t size, off_t offset)
{
    if (fd < 0 || fd >= 4 || !s_vfs.fds[fd].used || !s_vfs.data) {
        errno = EBADF;
        return -1;
    }
    if (offset < 0 || (size_t)offset >= s_vfs.size) return 0;
    size_t avail = s_vfs.size - (size_t)offset;
    if (size > avail) size = avail;
    memcpy(dst, s_vfs.data + offset, size);
    return (ssize_t)size;
}

static off_t vfs_lseek(void *, int fd, off_t offset, int whence)
{
    if (fd < 0 || fd >= 4 || !s_vfs.fds[fd].used) {
        errno = EBADF;
        return -1;
    }
    off_t base = 0;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = s_vfs.fds[fd].pos;
    else if (whence == SEEK_END) base = (off_t)s_vfs.size;
    else { errno = EINVAL; return -1; }
    off_t next = base + offset;
    if (next < 0) { errno = EINVAL; return -1; }
    s_vfs.fds[fd].pos = next;
    return next;
}

static int vfs_fstat(void *, int fd, struct stat *st)
{
    if (fd < 0 || fd >= 4 || !s_vfs.fds[fd].used) {
        errno = EBADF;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)s_vfs.size;
    st->st_mode = S_IFREG | 0444;
    return 0;
}

static int vfs_stat(void *, const char *path, struct stat *st)
{
    if (!s_vfs.data || !path ||
        (strcmp(path, "/dict_pinyin.dat") != 0 && strcmp(path, "/ime/dict_pinyin.dat") != 0)) {
        errno = ENOENT;
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)s_vfs.size;
    st->st_mode = S_IFREG | 0444;
    return 0;
}

static size_t utf16_to_utf8(const ime_pinyin::char16 *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0) return 0;
    size_t w = 0;
    for (size_t i = 0; src[i] != 0; ++i) {
        uint32_t cp = src[i];
        if (cp < 0x80) {
            if (w + 1 >= cap) break;
            dst[w++] = (char)cp;
        } else if (cp < 0x800) {
            if (w + 2 >= cap) break;
            dst[w++] = (char)(0xC0 | (cp >> 6));
            dst[w++] = (char)(0x80 | (cp & 0x3F));
        } else {
            if (w + 3 >= cap) break;
            dst[w++] = (char)(0xE0 | (cp >> 12));
            dst[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[w++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    dst[w] = '\0';
    return w;
}

} // namespace

bool gp_ime_init(void)
{
    if (s_inited) return s_ready;
    s_inited = true;

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x82, "dict");
    if (!part) {
        ESP_LOGW(TAG, "partition 'dict' (subtype 0x82) not found");
        return false;
    }

    /* quad flash mmap 仅限前 16MB（24-bit 门禁），dict 在 18MB ⇒ 读进 PSRAM */
    uint8_t *buf = static_cast<uint8_t *>(heap_caps_malloc(part->size, MALLOC_CAP_SPIRAM));
    if (!buf) {
        ESP_LOGE(TAG, "PSRAM alloc %u bytes for dict failed", (unsigned)part->size);
        return false;
    }
    esp_err_t err = esp_partition_read(part, 0, buf, part->size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_partition_read('dict') failed: %s", esp_err_to_name(err));
        heap_caps_free(buf);
        return false;
    }

    /* 剥除分区尾部擦除态 0xFF 填充 */
    size_t payload = part->size;
    while (payload > 0 && buf[payload - 1] == 0xFF) --payload;
    if (payload < 100000) {
        ESP_LOGW(TAG, "dict partition appears empty (%u bytes)", (unsigned)payload);
        heap_caps_free(buf);
        return false;
    }
    /* 收缩到实际词典大小，少占 PSRAM；失败则保留整块，不致命 */
    uint8_t *shrunk = static_cast<uint8_t *>(heap_caps_realloc(buf, payload, MALLOC_CAP_SPIRAM));
    if (shrunk) buf = shrunk;

    s_vfs.data = buf;
    s_vfs.size = payload;

    static const esp_vfs_t vfs = {
        .flags = ESP_VFS_FLAG_CONTEXT_PTR,
        .write_p = nullptr,
        .lseek_p = vfs_lseek,
        .read_p = vfs_read,
        .pread_p = vfs_pread,
        .pwrite_p = nullptr,
        .open_p = vfs_open,
        .close_p = vfs_close,
        .fstat_p = vfs_fstat,
        .stat_p = vfs_stat,
    };
    err = esp_vfs_register("/ime", &vfs, &s_vfs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_vfs_register('/ime') failed: %s", esp_err_to_name(err));
        heap_caps_free(buf);
        s_vfs.data = nullptr;
        return false;
    }
    s_vfs.registered = true;

    if (!ime_pinyin::im_open_decoder("/ime/dict_pinyin.dat", "")) {
        ESP_LOGE(TAG, "im_open_decoder failed");
        ime_pinyin::im_close_decoder();
        esp_vfs_unregister("/ime");
        s_vfs.registered = false;
        heap_caps_free(buf);
        s_vfs.data = nullptr;
        s_vfs.size = 0;
        return false;
    }
    /* im_open_decoder 已将词典数据载入内部结构并 fclose，立即卸载 VFS 释放 1.02 MB PSRAM 副本 */
    esp_vfs_unregister("/ime");
    s_vfs.registered = false;
    heap_caps_free(s_vfs.data);
    s_vfs.data = nullptr;
    s_vfs.size = 0;
    ime_pinyin::im_set_max_lens(48, 24);
    ime_pinyin::im_enable_shm_as_szm(true);
    s_ready = true;
    ESP_LOGI(TAG, "libgooglepinyin ready (dict=%u bytes)", (unsigned)payload);
    return true;
}

bool gp_ime_ready(void)
{
    return s_ready;
}

void gp_ime_reset(void)
{
    s_cur_py[0] = '\0';
    if (s_ready) ime_pinyin::im_reset_search();
}

size_t gp_ime_search(const char *pinyin)
{
    if (!s_ready || !pinyin || !*pinyin) {
        gp_ime_reset();
        return 0;
    }
    snprintf(s_cur_py, sizeof(s_cur_py), "%s", pinyin);
    ime_pinyin::im_reset_search();
    size_t n = ime_pinyin::im_search(s_cur_py, strlen(s_cur_py));
    return n > 60 ? 60 : n;
}

bool gp_ime_get_candidate(size_t idx, char *out_utf8, size_t out_cap)
{
    if (!s_ready || !out_utf8 || out_cap == 0) return false;
    ime_pinyin::char16 u16[48];
    if (!ime_pinyin::im_get_candidate(idx, u16, 48)) return false;
    return utf16_to_utf8(u16, out_utf8, out_cap) > 0;
}

void gp_ime_get_segmented(char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return;
    out[0] = '\0';
    if (!s_ready || !s_cur_py[0]) {
        snprintf(out, out_cap, "%s", s_cur_py);
        return;
    }
    const ime_pinyin::uint16 *spl_start = nullptr;
    size_t spl_cnt = ime_pinyin::im_get_spl_start_pos(spl_start);
    if (!spl_start || spl_cnt == 0) {
        snprintf(out, out_cap, "%s", s_cur_py);
        return;
    }
    size_t py_len = strlen(s_cur_py);
    size_t w = 0;
    for (size_t i = 0; i < spl_cnt && w + 2 < out_cap; ++i) {
        if (i > 0) out[w++] = '\'';
        size_t a = spl_start[i];
        size_t b = spl_start[i + 1];
        if (b > py_len) b = py_len;
        for (size_t k = a; k < b && w + 1 < out_cap; ++k) {
            out[w++] = s_cur_py[k];
        }
    }
    if (spl_start[spl_cnt] < py_len && w + 2 < out_cap) {
        out[w++] = '\'';
        for (size_t k = spl_start[spl_cnt]; k < py_len && w + 1 < out_cap; ++k) {
            out[w++] = s_cur_py[k];
        }
    }
    out[w] = '\0';
}

bool gp_ime_choose(size_t idx, char *committed_utf8, size_t committed_cap,
                   char *remaining_py, size_t remaining_cap)
{
    if (committed_utf8 && committed_cap) committed_utf8[0] = '\0';
    if (remaining_py && remaining_cap) remaining_py[0] = '\0';
    if (!s_ready || !s_cur_py[0]) return false;

    /* 1. 先取出候选词文本 */
    char chosen[128] = "";
    if (!gp_ime_get_candidate(idx, chosen, sizeof(chosen))) return false;

    /* 2. 通知引擎选词并判断是否消耗了全部音节 */
    ime_pinyin::im_choose(idx);
    const ime_pinyin::uint16 *spl_start = nullptr;
    size_t spl_cnt = ime_pinyin::im_get_spl_start_pos(spl_start);
    size_t fixed_len = ime_pinyin::im_get_fixed_len();

    if (committed_utf8 && committed_cap) {
        snprintf(committed_utf8, committed_cap, "%s", chosen);
    }

    size_t py_len = strlen(s_cur_py);
    if (spl_start && fixed_len > 0 && fixed_len <= spl_cnt && spl_start[fixed_len] < py_len) {
        const char *rest = s_cur_py + spl_start[fixed_len];
        if (remaining_py && remaining_cap) {
            snprintf(remaining_py, remaining_cap, "%s", rest);
        }
        char next_py[64];
        snprintf(next_py, sizeof(next_py), "%s", rest);
        gp_ime_search(next_py);
    } else {
        gp_ime_reset();
    }
    return true;
}

static size_t utf8_to_utf16(const char *src, ime_pinyin::char16 *dst, size_t cap)
{
    if (!src || !dst || cap == 0) return 0;
    size_t w = 0;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(src);
    while (*p && w + 1 < cap) {
        uint32_t cp = 0;
        if ((*p & 0x80) == 0) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((*p & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            p += 4;
            continue;   /* 跳过非 BMP 字符 */
        } else {
            p++;
            continue;
        }
        if (cp <= 0xFFFF) dst[w++] = static_cast<ime_pinyin::char16>(cp);
    }
    dst[w] = 0;
    return w;
}

size_t gp_ime_predict(const char *history_utf8)
{
    s_predict_cnt = 0;
    if (!s_ready || !history_utf8 || !*history_utf8) return 0;
    ime_pinyin::char16 hist[64];
    size_t hlen = utf8_to_utf16(history_utf8, hist, 64);
    if (hlen == 0) return 0;
    /* 取末尾最多 2 个汉字做词联想（libgooglepinyin 联想窗口最有效范围） */
    const ime_pinyin::char16 *start = (hlen > 2) ? (hist + hlen - 2) : hist;
    ime_pinyin::char16 (*pre_buf)[ime_pinyin::kMaxPredictSize + 1] = nullptr;
    size_t n = ime_pinyin::im_get_predicts(start, pre_buf);
    if (!pre_buf || n == 0) return 0;
    for (size_t i = 0; i < n && s_predict_cnt < 18; ++i) {
        if (utf16_to_utf8(pre_buf[i], s_predicts[s_predict_cnt], sizeof(s_predicts[0])) > 0) {
            s_predict_cnt++;
        }
    }
    return s_predict_cnt;
}

bool gp_ime_get_predict(size_t idx, char *out_utf8, size_t out_cap)
{
    if (idx >= s_predict_cnt || !out_utf8 || out_cap == 0) return false;
    snprintf(out_utf8, out_cap, "%s", s_predicts[idx]);
    return out_utf8[0] != '\0';
}
