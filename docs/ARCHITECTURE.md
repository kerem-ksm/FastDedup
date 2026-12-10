# FastDedup — Mimari Tasarım

> Sürüm: 1.0 · Durum: v1 kararları kesinleşti (bkz. §11) · Hedef dil: C11 · Platformlar: Windows (MSVC/MinGW), Linux, macOS, *BSD

## 1. Amaç ve Kapsam

FastDedup, verilen bir veya daha fazla kök dizin altındaki **içerikçe birebir aynı** dosyaları tespit eder.
Temel tasarım hedefi: **okunan bayt sayısını ve rastgele erişimi (seek) en aza indirmek**. Bir dosyanın
tamamı ancak başka bir dosyayla eşleşme ihtimali hâlâ ayakta ise okunur.

Kapsam dışı (v1): bulanık/benzer dosya tespiti, blok düzeyinde dedup, ağ üzerinden dağıtık tarama.

### Tasarım ilkeleri

1. **Varsayılan güvenlidir.** Hiçbir bayrak verilmezse araç yalnızca rapor üretir; diske yazmaz.
2. **Metadata önce, içerik sonra.** `stat` bilgisi bedavaya yakındır; içerik okumak pahalıdır.
3. **Paylaşımsız sıcak yol.** İş parçacıkları kendi arena'larına yazar; kilitler yalnızca aşama sınırlarında.
4. **Platform kodu izole.** `src/platform/` dışında tek bir `#ifdef _WIN32` olmamalıdır.
5. **Sıfır harici bağımlılık.** SHA-256, hash tablosu, thread pool vb. projede yer alır;
   OpenSSL/BCrypt gibi sistem kripto kütüphaneleri de kullanılmaz (bkz. §11, D-1).

---

## 2. Genel Akış

```
            ┌───────────────────────────────────────────────────────────────┐
 kök(ler) ─▶│ Stage 0: Paralel dizin gezintisi (walker)                     │
            │  → FileEntry {path, size, mtime, attrs}  (içerik OKUNMAZ)     │
            └───────────────────────────────┬───────────────────────────────┘
                                            ▼
            ┌───────────────────────────────────────────────────────────────┐
            │ Stage 1: Boyuta göre gruplama        (I/O: 0 bayt)            │
            │  • tekil boyutlar elenir                                      │
            │  • kimlik (dev,ino / vol,fileid) çözülür → hardlink çökertme  │
            └───────────────────────────────┬───────────────────────────────┘
                                            ▼
            ┌───────────────────────────────────────────────────────────────┐
            │ Stage 2: Kısmi hash = H(ilk 4 KiB ‖ son 4 KiB)  (≤ 8 KiB/dosya)│
            │  • anahtar (size, partial) → tekiller elenir                  │
            │  • size ≤ 8 KiB ise kısmi hash = tam içerik → doğrudan sonuç   │
            └───────────────────────────────┬───────────────────────────────┘
                                            ▼
            ┌───────────────────────────────────────────────────────────────┐
            │ Stage 3: Paralel tam SHA-256 (thread pool, büyük ardışık okuma)│
            │  • anahtar (size, sha256) → ≥2 üyeli gruplar = duplicate      │
            │  • opsiyonel --paranoid: bayt-bayt karşılaştırma              │
            └───────────────────────────────┬───────────────────────────────┘
                                            ▼
                  Rapor (text/JSON/CSV)  ──▶  Eylem (yok / --delete / --hardlink)
```

Her aşama yalnızca bir önceki aşamada **en az 2 üyeli** kalan gruplar üzerinde çalışır. Bu, gerçek dünya
veri setlerinde (fotoğraf arşivleri, kaynak kod ağaçları, `node_modules`) Stage 3'e ulaşan dosya oranını
tipik olarak %1–10 aralığına indirir.

---

## 3. Aşamalar

### Stage 0 — Dizin gezintisi (walker)

- **Model:** paylaşılan bir *dizin iş kuyruğu* (MPMC, bounded) + N walker thread. Her thread bir dizini
  kuyruktan alır, girdilerini listeler, alt dizinleri kuyruğa iter, dosyaları **thread-local** bir
  `FileEntry` dizisine ekler. Sonlandırma, "bekleyen dizin sayacı" atomik olarak 0'a düştüğünde olur.
- **Toplanan bilgi:** yol (string pool'da), boyut, mtime, dosya tipi/öznitelikler. Bu aşamada dosya
  **açılmaz**:
  - Windows'ta `FindFirstFileExW` zaten boyut + öznitelik döndürür → dosya başına ek syscall yok.
  - POSIX'te `fstatat(dirfd, name, AT_SYMLINK_NOFOLLOW)` (yani `lstat` semantiği, ama yolu tekrar
    çözümlemeden) kullanılır.
- **Filtreler** burada uygulanır: `--min-size`, `--max-size`, `--exclude <glob>`, `--one-file-system`,
  gizli/sistem dosyaları, özel dosyalar (FIFO, soket, cihaz) — bkz. §6.

### Stage 1 — Boyuta göre gruplama

- Tüm thread-local diziler tek bir `entries[]` dizisinde birleştirilir (yalnızca indeks kopyası).
- Anahtar: `uint64_t size`. Open-addressing tablo (§4.2) her boyut için grup başını tutar; grup üyeleri
  `FileEntry.next` (uint32 indeks) ile **intrusive linked list** olarak bağlanır → grup başına ayrı
  allocation yok.
- 1 üyeli gruplar elenir. `size == 0` dosyalar ayrı ele alınır (§6.3).
- **Kimlik çözümleme (lazy):** yalnızca ≥2 üyeli boyut gruplarındaki dosyalar için dosya kimliği alınır
  (Windows'ta bu dosyayı açmayı gerektirir; bu yüzden tüm ağaç için değil, yalnızca adaylar için yapılır).
  Aynı kimliğe sahip girdiler **tek bir fiziksel dosyaya** çökertilir (§6.2).

### Stage 2 — Kısmi hash (ilk + son 4 KiB)

- Her aday için: `pread(off=0, 4 KiB)` ve `pread(off=size-4 KiB, 4 KiB)`.
  - `size ≤ 8 KiB` ise dosya **tek okumada tamamen** okunur; elde edilen hash tam içerik hash'idir ve
    dosya Stage 3'e gönderilmez (`ENTRY_FLAG_FULLY_HASHED`).
  - Baş ve son bloklar örtüşüyorsa (4 KiB < size < 8 KiB) tek okuma yapılır.
- Neden baş **ve** son? Birçok format (ZIP, MP4, PDF, ISO) aynı başlık şablonunu paylaşır ama sonları
  (index/trailer/moov) farklıdır; yalnızca baş kontrolü bu dosyaları Stage 3'e gereksiz yere taşır.
- Kısmi hash algoritması da **SHA-256**'dır (D-1): `SHA-256(ilk 4 KiB ‖ son 4 KiB)`. 8 KiB'lık veride
  hash maliyeti seek maliyetinin yanında önemsizdir.
- Anahtar: `(size, partial_hash)`. Thread pool ile paralel; iş parçacığı sayısı `-j` ile belirlenir
  (D-2). HDD'de düşük `-j` önerilir; otomatik disk türü tespiti v2'ye bırakıldı (§12).

### Stage 3 — Paralel tam SHA-256

- Kalan her aday tam olarak okunur: thread başına bir **1 MiB hizalı okuma tamponu**, ardışık okuma,
  `FILE_FLAG_SEQUENTIAL_SCAN` / `posix_fadvise(POSIX_FADV_SEQUENTIAL)`, Linux'ta `O_NOATIME` (izin varsa).
- **İş dağıtımı:** gruplar değil **dosyalar** iş birimidir; büyük dosyalar önce kuyruğa alınır
  (longest-job-first) → son aşamadaki "tek dev dosya bekleniyor" kuyruğu kısalır.
- **Erken çıkış:** bir grubun tüm üyeleri dışında kalan tek bir aday varsa okunmaz (zaten tekildir).
- Anahtar: `(size, sha256[32])`. ≥2 üyeli gruplar kesin duplicate kabul edilir.
- `--paranoid`: aynı SHA-256'ya sahip dosyalar ayrıca bayt-bayt karşılaştırılır (çakışma olasılığı
  pratikte sıfır, ama silme öncesi ek güvence isteyen kullanıcılar için).

### Sonuçların deterministik sıralanması

Thread zamanlamasından bağımsız aynı çıktı için gruplar `(size desc, ilk yol asc)`, grup içi yollar
`asc` sıralanır. Bu, testleri ve JSON çıktısının diff'lenebilirliğini kolaylaştırır.

---

## 4. Bellek Verimli Veri Yapıları

Hedef: 10 milyon dosyalık ağaçta **< 1 GiB** RSS.

### 4.1 Arena allocator (`arena.h`)

- Bump-pointer allocator; 1 MiB'lik bloklar zinciri (blok boyutu büyüyebilir).
- `arena_alloc(a, size, align)` O(1), `free` yok; arena bütün olarak `arena_destroy` ile serbest bırakılır.
- **Thread-local arena'lar:** her walker/hasher thread kendi arena'sına yazar → malloc kilit çekişmesi yok.
- Ömürler aşamalara bağlıdır: Stage 0 verisi program sonuna kadar yaşar; aşama içi geçici tamponlar
  "scratch arena"dan alınıp aşama sonunda `arena_reset` edilir.

### 4.2 Open-addressing hash tablosu (`hashtable.h`)

- **Robin Hood linear probing**, kapasite 2'nin kuvveti, maksimum yük faktörü 0.75 → `resize`.
- Slotlar `struct { uint64_t hash; uint32_t head; uint32_t count; }` — 16 bayt, cache-line'a 4 slot.
- Anahtarın kendisi slotta saklanmaz; `head` üzerinden `entries[]`'e gidilip tam karşılaştırma yapılır
  (size / partial / sha256). Slotta tutulan 64-bit hash, yanlış eşleşmeleri neredeyse her zaman
  `entries[]`'e dokunmadan eler.
- Silme gerekmez (aşamalar tabloyu baştan kurar) → tombstone karmaşıklığı yok.
- Aşamalar arası tablolar yeniden kullanılır (`ht_clear`, allocation tutulur).

### 4.3 Yol saklama: ağaç sıkıştırmalı string pool (`pathpool.h`)

Tam yolları ayrı ayrı saklamak (`/home/u/photos/2024/IMG_0001.jpg` × milyon) bellek israfıdır. Bunun
yerine:

```c
typedef struct {            /* dizin düğümü */
    uint32_t parent;        /* üst dizin indeksi, kök için UINT32_MAX */
    uint32_t name_off;      /* string pool içindeki ad ofseti */
} DirNode;

typedef struct {            /* ~48 bayt */
    uint64_t size;
    int64_t  mtime_ns;
    uint64_t file_id_lo, file_id_hi;   /* ino / FileId (128-bit ReFS uyumlu) */
    uint32_t dev;           /* cihaz/volume tablosu indeksi */
    uint32_t dir;           /* DirNode indeksi */
    uint32_t name_off;      /* string pool ofseti */
    uint32_t next;          /* grup içi intrusive link */
    uint32_t flags;         /* IDENTITY_RESOLVED, FULLY_HASHED, HARDLINK_ALIAS, ERROR... */
} FileEntry;
```

- String pool: arena üzerinde ardışık, NUL-sonlu UTF-8 adlar; yalnızca **ad bileşeni** saklanır.
- Tam yol yalnızca gerektiğinde (dosya açma, raporlama) `DirNode` zincirinden geri kurulur.
- Hash'ler (`partial`, `sha256`) `FileEntry` içinde değil, yalnızca o aşamaya ulaşan adaylar için ayrı
  paralel dizilerde tutulur → elenen milyonlarca dosya 32 bayt SHA-256 alanı taşımaz.
- `uint32_t` indeksler → üst sınır ~4 milyar dosya/dizin; v1 için yeterli, aşılırsa açık hata.

---

## 5. Platform Soyutlama Katmanı (`src/platform/`)

Çekirdek kod yalnızca `platform.h` arayüzünü görür. Tüm yollar arayüzde **UTF-8**'dir.

```c
/* Dizin gezintisi */
fd_dir   *fd_dir_open (const char *path_utf8, fd_err *err);
int       fd_dir_next (fd_dir *d, fd_dirent *out);   /* ad, tip, size, mtime, attrs */
void      fd_dir_close(fd_dir *d);

/* Kimlik ve metadata */
int       fd_stat_nofollow(const char *path, fd_stat *out);  /* size, mtime, type, nlink, id */
int       fd_file_identity(fd_file *f, fd_identity *out);    /* (dev, file_id 128-bit) */

/* Okuma */
fd_file  *fd_open_read(const char *path, unsigned hints, fd_err *err);  /* SEQUENTIAL | RANDOM */
int64_t   fd_pread    (fd_file *f, void *buf, size_t n, uint64_t off);
void      fd_close    (fd_file *f);

/* Eylemler */
int       fd_unlink      (const char *path);
int       fd_hardlink_replace(const char *target, const char *victim); /* atomik, §7.5 */
int       fd_same_volume (const char *a, const char *b);

/* Eşzamanlılık */
fd_thread / fd_mutex / fd_cond / fd_atomic_*  ve  fd_cpu_count()
```

### 5.1 Windows (`platform_win32.c`)

| İhtiyaç | API |
|---|---|
| Dizin listeleme | `FindFirstFileExW(..., FindExInfoBasic, ..., FIND_FIRST_EX_LARGE_FETCH)` / `FindNextFileW` — 8.3 kısa ad üretimi kapalı, büyük toplu getirme |
| Boyut/öznitelik | `WIN32_FIND_DATAW` (ek syscall yok) |
| Kimlik | `CreateFileW(0 erişim, FILE_SHARE_READ\|WRITE\|DELETE, FILE_FLAG_BACKUP_SEMANTICS\|FILE_FLAG_OPEN_REPARSE_POINT)` + `GetFileInformationByHandle` → `dwVolumeSerialNumber` + `nFileIndexHigh/Low`, `nNumberOfLinks`. ReFS için `GetFileInformationByHandleEx(FileIdInfo)` ile 128-bit `FILE_ID_128` |
| Okuma | `CreateFileW(GENERIC_READ, FILE_FLAG_SEQUENTIAL_SCAN)`, `ReadFile` + `OVERLAPPED.Offset` (pread eşdeğeri) |
| Hardlink | `CreateHardLinkW` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` |
| Silme | `DeleteFileW` (kalıcı, D-3) |
| Thread | `CreateThread`, `SRWLOCK`, `CONDITION_VARIABLE`, `Interlocked*` |

- **UTF-16 ↔ UTF-8:** API sınırında `MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS)` /
  `WideCharToMultiByte(CP_UTF8)`. NTFS adlarında eşlenmemiş surrogate'ler olabileceğinden dönüşüm
  **WTF-8** kurallarıyla yapılır (kayıpsız gidiş-dönüş); raporlamada bu adlar `\uXXXX` ile kaçışlanır.
- **Uzun yollar:** tüm yollar dahili olarak `\\?\` (UNC için `\\?\UNC\`) önekiyle mutlak hale
  getirilir → `MAX_PATH` (260) sınırı yok. Konsol çıktısı için `SetConsoleOutputCP(CP_UTF8)`.
- **Reparse point'ler:** `FILE_ATTRIBUTE_REPARSE_POINT` taşıyan dizinler (symlink, junction, mount
  point) varsayılan olarak **izlenmez**.
- **Bulut yer tutucuları (OneDrive/Dropbox Files-On-Demand):** `FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS`,
  `FILE_ATTRIBUTE_RECALL_ON_OPEN` veya `FILE_ATTRIBUTE_OFFLINE` taşıyan dosyalar varsayılan olarak
  **atlanır** — okumak, dosyanın buluttan indirilmesini tetikler. `--include-cloud` ile açılabilir.

### 5.2 POSIX (`platform_posix.c`)

| İhtiyaç | API |
|---|---|
| Dizin listeleme | `openat` + `fdopendir` / `readdir`; `d_type` varsa dizinler için stat atlanabilir |
| Metadata | `fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW)` (`lstat` semantiği, yol yeniden çözülmez) |
| Kimlik | `st_dev` + `st_ino`, `st_nlink` |
| Okuma | `open(O_RDONLY\|O_CLOEXEC [\|O_NOATIME])`, `pread`, `posix_fadvise` (Linux), `F_RDAHEAD`/`F_NOCACHE` (macOS) |
| Hardlink | `link(target, tmp)` + `rename(tmp, victim)` (atomik) |
| Silme | `unlink` (kalıcı, D-3) |
| Thread | `pthread_*`, C11 `<stdatomic.h>` |

- Dosya adları POSIX'te keyfi bayt dizileridir; geçersiz UTF-8 adlar olduğu gibi taşınır, yalnızca
  JSON/CSV çıktısında kaçışlanır.
- Açık dosya tanımlayıcı limiti: walker derinliği `RLIMIT_NOFILE`'a göre sınırlanır; dizin fd'leri
  yalnızca listeleme süresince açık tutulur.

---

## 6. Kritik Dosya Sistemi Uç Durumları

### 6.1 Sembolik bağlar ve döngüler

- **Varsayılan:** symlink'ler (ve Windows junction/reparse point'leri) **izlenmez**; symlink'in
  kendisi ne dosya ne dizin olarak sayılır. Bu, döngüleri yapısal olarak imkânsız kılar.
- **`--follow-symlinks`:** walker, ziyaret edilen her dizinin kimliğini `(dev, ino)` bir eşzamanlı
  küme (open-addressing tablo + mutex shard'ları) içinde tutar. Zaten ziyaret edilmiş bir dizine
  ulaşılırsa dal kesilir ve `--verbose` modunda uyarı basılır. Bu hem döngüleri (`a → ..`) hem de aynı
  ağacın iki farklı yoldan iki kez taranmasını önler.
- Kırık (dangling) symlink'ler sessizce atlanır, sayaçta raporlanır.

### 6.2 Hardlink'ler (aynı inode / file index)

- Aynı `(dev, file_id)`'ye sahip iki yol **aynı fiziksel veridir** — duplicate değildir; birini silmek
  yer kazandırmaz, `--delete` ile "kopyayı" silmek ise beklenmedik sonuç doğurabilir.
- Stage 1 sonunda kimliği aynı girdiler tek bir "temsilci" altında çökertilir; diğer yollar
  `HARDLINK_ALIAS` olarak işaretlenir. Temsilci hash'lenir, alias'lar hiç okunmaz.
- Raporda bu yollar duplicate grubunun bir üyesi olarak değil, temsilcinin **alias listesi** olarak
  gösterilir; "geri kazanılabilir alan" hesabına dahil edilmez.
- Aynı mekanizma, kullanıcı örtüşen kökler verdiğinde (`fastdedup /data /data/photos`) aynı dosyanın
  iki kez sayılmasını da engeller.

### 6.3 0 baytlık dosyalar

- Tüm boş dosyalar tanım gereği aynıdır; bunları duplicate olarak raporlamak genellikle gürültüdür ve
  birçok uygulama boş dosyaları kilit/işaret olarak kullanır (silmek zarar verebilir).
- Varsayılan: `--min-size 1` → boş dosyalar dışlanır, yalnızca özet sayacında görünür.
- `--include-empty` ile tek bir grup olarak raporlanır; **hiçbir zaman** I/O yapılmaz.

### 6.4 Erişim reddi ve diğer G/Ç hataları

- `EACCES`/`EPERM` / `ERROR_ACCESS_DENIED` / `ERROR_SHARING_VIOLATION`: ilgili dizin veya dosya atlanır,
  stderr'e tek satır uyarı yazılır (`--quiet` ile bastırılır), hata sayacı artırılır. Tarama durmaz.
- Stage 2/3'te okunamayan dosya `ERROR` bayrağı alır ve gruptan çıkarılır (yanlış "tekil" kararı
  verilmez; dosya raporun `errors` bölümünde listelenir).
- **Çıkış kodları:** `0` = duplicate yok, `1` = duplicate bulundu, `2` = kısmi sonuç (bazı yollar
  okunamadı), `3+` = kullanım/ölümcül hata. Script'ler için `grep` benzeri anlamlı kodlar.

### 6.5 Tarama sırasında değişen dosyalar (TOCTOU)

- Stage 3 sonunda ve **her eylemden hemen önce** dosyanın `size` + `mtime` + kimliği yeniden doğrulanır.
  Değişmişse eylem o dosya için iptal edilir ve raporlanır.
- Okuma sırasında dosya kısalırsa (`pread` beklenenden az döndürürse) dosya `ERROR` olarak işaretlenir.

### 6.6 Diğer

- **Özel dosyalar** (FIFO, soket, karakter/blok cihaz): her zaman atlanır — FIFO'dan okumak bloklar.
- **Mount sınırları:** `--one-file-system` ile kökün cihazı dışına çıkılmaz (ör. `/proc`, ağ diskleri).
- **Sparse dosyalar:** mantıksal içerikleri karşılaştırılır (delikler sıfır okunur); hardlink'leme
  sparse yapıyı bozmaz çünkü veri kopyalanmaz.

---

## 7. Eylem Modları

| Mod | Bayrak | Diske yazar mı? |
|---|---|---|
| Raporlama (varsayılan) | — | Hayır |
| Eylem önizleme | `--delete`/`--hardlink` + `--dry-run` | Hayır (tüm kontroller yapılır, "would …" yazılır) |
| Makine okunur çıktı | `--format json\|csv\|text`, `--output <dosya>` | Yalnızca çıktı dosyası |
| Etkileşimli silme | `--delete` | Evet, her grup için onayla |
| Hardlink ile yer kazanma | `--hardlink` | Evet |

`--delete` ve `--hardlink` birbirini dışlar. Eylemler rapor tamamen yazıldıktan **sonra** çalışır;
istemler ve eylem günlüğü stderr'e gider. Atlanan (değişmiş, farklı volume) veya başarısız olan her
eylem çıkış kodunu `2` yapar.

### 7.1 Raporlama

Metin çıktısı insan içindir (boyutlar `KiB/MiB`, grup başına geri kazanılabilir alan, özet). Sonda:
taranan dosya/dizin, her aşamada elenen aday sayısı, okunan toplam bayt ve hata sayısı.
Raporlar süre içermez (aynı girdi + her `-j` → bayt bazında aynı rapor); geçen süre `-q` verilmedikçe
stderr'e yazılır.

### 7.2 JSON / CSV

```json
{
  "version": 1,
  "tool": "fastdedup 0.1.0",
  "roots": ["/data"],
  "summary": {
    "files_scanned": 1204331, "dirs_scanned": 50211, "bytes_scanned": 912345678901,
    "empty_skipped": 310, "size_filtered": 0, "symlinks_skipped": 12, "broken_symlinks": 0,
    "cloud_skipped": 0, "special_skipped": 0, "dirs_revisited": 0,
    "stage1_candidates": 402113, "hardlinks_collapsed": 7, "stage2_candidates": 402106,
    "stage2_final": 1830, "stage3_candidates": 4120, "bytes_read": 22010012000,
    "groups": 812, "duplicate_files": 2140, "reclaimable_bytes": 18234990011,
    "errors": 1
  },
  "groups": [
    {"size": 52428800, "sha256": "9f86d081…", "files": [
      {"path": "/data/a.iso", "mtime_ns": 1733788800000000000, "hardlinks": ["/data/link_to_a.iso"]},
      {"path": "/data/b/a.iso", "mtime_ns": 1733792400000000000, "hardlinks": []}
    ]}
  ],
  "errors": [ {"path": "/data/secret", "op": "open directory", "error": "permission denied"} ]
}
```

- `files[]` yalnızca **farklı fiziksel** dosyaları içerir; aynı dosyanın diğer yolları (hardlink) o
  dosyanın `hardlinks` dizisindedir ve `duplicate_files` / `reclaimable_bytes` hesabına girmez.
- Yollar UTF-8'dir; Windows'taki eşlenmemiş surrogate'ler `\uD8xx`, UTF-8 olmayan POSIX baytları
  `�` olarak yazılır.
- CSV: her satır bir yol — `group_id,size,sha256,path,is_hardlink_alias` (alias satırları `1`),
  CRLF satır sonu, RFC 4180 kaçışlaması.
- Rapor gruplar üzerinden doğrudan dosyaya yazılır; ayrıca bir JSON ağacı kurulmaz.

### 7.3 `--delete` (etkileşimli)

- Her grup için dosyalar numaralı listelenir; kullanıcı **tutulacak** dosyayı seçer (`1`, `2`, …),
  `s` = grubu atla, `q` = çık; `--keep` verilmişse Enter politikanın önerisini kabul eder. Geçersiz
  yanıt yeniden sorulur; **girdi sonu (EOF) `q` gibi ele alınır, asla onay sayılmaz.**
- **Değişmez kural:** bir grubun en az bir üyesi her zaman korunur. `fd_actions_apply_group` planı
  (silinecekler maskesi) hiçbir şeye dokunmadan önce `fd_plan_is_safe` ile denetler; tüm kopyaları
  kapsayan plan her derleme türünde reddedilir (`FD_E_INVAL`).
- **TOCTOU:** her silme/hardlink işleminden hemen önce hem hedefin hem korunan kopyanın türü, boyutu,
  mtime'ı ve dosya kimliği (dev + 128-bit file ID / inode) taramadaki değerlerle karşılaştırılır.
  Hedef değişmişse yalnızca o yol atlanır; korunan kopya değişmiş/silinmişse **grubun tamamı** atlanır
  (aksi halde son kopya silinebilirdi). mtime, NTFS dizin girdileri gecikebildiği için Stage 1'de
  handle üzerinden yenilenir.
- Silme **kalıcıdır** (`unlink` / `DeleteFileW`); Geri Dönüşüm Kutusu / Trash kullanılmaz (D-3).
  Etkileşimli modda ilk silmeden önce bu açıkça uyarılır.

### 7.4 Etkileşimsiz toplu silme: `--keep <politika> --yes`

Otomasyon ve testler için. `--keep` hangi kopyanın **korunacağını** belirler, geri kalanlar silinir:

| Politika | Korunan dosya | Eşitlik bozma |
|---|---|---|
| `oldest` | En küçük mtime | sonra en kısa yol, sonra sözlük sırası |
| `newest` | En büyük mtime | sonra en kısa yol, sonra sözlük sırası |
| `shortest` | En kısa tam yol (bayt) | sonra sözlük sırası |

- `--keep` verilip `--yes` verilmezse: politika her grup için **öneri** olarak gösterilir, onay yine sorulur.
- `--yes` yalnızca `--keep` ile birlikte geçerlidir; tek başına kullanım hatası (çıkış kodu 3).
- Eşitlik bozma tam deterministik olduğundan aynı girdi her zaman aynı dosyayı korur (testlenebilir).
- **Güvenlik kuralı her modda geçerlidir:** silme listesi, grubun tüm üyelerini kapsayamaz.
  `actions.c` içinde silme öncesi `kept_count >= 1` kontrolü başarısız olursa grup atlanır ve hata
  raporlanır (assert'e ek olarak release derlemede de etkin olan çalışma zamanı kontrolü).
- Hardlink alias'ları (§6.2) ayrı fiziksel kopya sayılmaz: korunan dosyanın alias'ı silinmez; silinecek
  bir kopyanın alias'ları da (her biri ayrı TOCTOU kontrolüyle) silinir. Alan, ancak fiziksel kopyanın
  **tüm** adları başarıyla işlendiyse "geri kazanıldı" sayılır.

### 7.5 `--hardlink`

- Gruptaki tutulan dosya *T*, diğerleri *V₁…Vₙ*. Her *Vᵢ* için:
  1. TOCTOU kontrolü (§7.3), *T* ile *Vᵢ*'nin aynı volume'da (`dev`) olduğunun kontrolü,
  2. *Vᵢ*'nin dizininde kısa geçici ad: `link(T, .fdtmp-<pid>-<n>)`,
  3. `fd_rename_replace(tmp, Vᵢ)` = POSIX `rename`, Windows `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`
     (`COPY_ALLOWED` olmadan) — atomik değiştirme; yarıda kesilirse *Vᵢ* ya eski haliyle ya da link
     olarak kalır, asla kaybolmaz. Rename başarısızsa geçici ad silinir, *Vᵢ* dokunulmamış kalır.
  4. Son koşul: *Vᵢ*'nin kimliği artık *T*'ninkiyle aynı olmalı; değilse hata raporlanır.
- Farklı volume'daki kopyalar (`EXDEV` / `ERROR_NOT_SAME_DEVICE` → `FD_E_NOTSUP`) temiz bir uyarıyla
  atlanır, işlem diğer dosyalarla devam eder. Hardlink desteklemeyen dosya sistemleri (FAT32, exFAT,
  bazı ağ paylaşımları) aynı şekilde atlanır.
- **Uyarı (kullanıcıya gösterilir):** hardlink sonrası dosyalar tek veridir — birini düzenlemek
  hepsini değiştirir; izinler/sahiplik/mtime *T*'ninkine dönüşür.

---

## 8. Eşzamanlılık Modeli

```
main: walker (tek thread) ──▶ Stage 1 (tek thread) ──▶
      fd_pool_run(Stage 2 işleri) ──barrier──▶ fd_pool_run(Stage 3 işleri) ──▶ rapor ──▶ eylemler
```

- Platform katmanı ortak `fd_thread` / `fd_mutex` / `fd_cond` sarmalayıcıları sunar: Win32'de
  `CreateThread` + `SRWLOCK` + `CONDITION_VARIABLE`, POSIX'te pthreads.
- **Sabit boyutlu işçi havuzu** (`threadpool.h`): `fd_pool_run(fn, arg, count)` bir "paralel for" işidir;
  işçiler indeksleri mutex altında artan sırada alır, görevi kilitsiz çalıştırır, son görev bitince ana
  thread uyandırılır. Havuz aşamalar arasında yeniden kullanılır. `-j 1` iken thread açılmaz, işler
  ana thread'de satır içi çalışır.
- **Kilitsiz veri yolu:** her dosyanın kendi sonuç yuvası (`digest`, `err`, `bytes_read`) vardır; işçiler
  yalnızca kendi yuvasına ve kendi işçi tamponuna (yol + 1 MiB okuma tamponu) yazar, tarama verisini
  yalnızca okur. İstatistikler ve hatalar iş bittikten sonra ana thread'de **giriş sırasıyla**
  toplanır; bu yüzden sıcak yolda kilit/atomik yoktur ve sonuç thread sayısından bağımsızdır.
- Stage 3 işleri büyükten küçüğe dağıtılır (en uzun iş önce, deterministik eşitlik bozma).
- **Determinizm:** gruplar, dosyalar, alias'lar ve hatalar sıralanır; rapor süre içermez.
  `tests/test_parallel.c` `-j 1/2/4/8` text/JSON/CSV çıktılarını bayt bazında karşılaştırır.
- Eylemler yalnızca ana thread'de çalışır.
- v2 (§12): TTY ilerleme göstergesi, `Ctrl+C` ile kontrollü iptal (eylem fazında grup sınırına kadar
  ertelenir), paralel walker.

---

## 9. Modül / Dosya Düzeni

Tüm modüller mevcuttur.

```
FastDedup/
├── CMakeLists.txt          # fastdedup_core (statik kütüphane) + fastdedup.exe + CTest
├── include/fastdedup/
│   ├── arena.h  pathpool.h  hashtable.h  sha256.h  utf.h
│   ├── platform.h  walker.h  pipeline.h  report.h  cli.h
│   └── threadpool.h  actions.h  version.h
├── src/
│   ├── main.c              # konsol/argv hazırlığı → fd_app_main()
│   ├── cli.c               # argüman ayrıştırma (getopt'suz) + fd_app_main orkestrasyonu
│   ├── arena.c             # §4.1
│   ├── pathpool.c          # §4.3 ağaç sıkıştırmalı yol havuzu ("string pool")
│   ├── hashtable.c         # §4.2 Robin Hood tablo
│   ├── sha256.c            # FIPS 180-4 (D-1); SHA-NI / ARMv8 v2'de (§12)
│   ├── utf.c               # UTF-16 ↔ WTF-8 (platformdan bağımsız, her yerde test edilir)
│   ├── walker.c            # Stage 0
│   ├── pipeline.c          # Stage 1–3
│   ├── report.c            # text / JSON / CSV
│   ├── threadpool.c        # §8 sabit boyutlu işçi havuzu
│   ├── actions.c           # §7.3–7.5 güvenli silme / hardlink
│   └── platform/
│       ├── platform_common.c   # fd_err_str
│       ├── platform_win32.c
│       └── platform_posix.c
├── tests/
│   ├── test_util.h         # bağımlılıksız CHECK/REQUIRE makroları
│   ├── fixture.h           # sistem temp dizininde geçici ağaçlar (yalnızca platform.h ile)
│   ├── test_arena.c  test_pathpool.c  test_hashtable.c
│   ├── test_sha256.c       # NIST FIPS 180-4 / CAVP vektörleri + blok sınırları
│   ├── test_utf8.c         # WTF-8 gidiş-dönüş, eşlenmemiş surrogate'ler
│   ├── test_platform.c     # listeleme, kimlik, hardlink, symlink, >260 karakter yollar
│   ├── test_pipeline.c     # uçtan uca hat senaryoları (§6)
│   ├── test_cli.c          # ayrıştırma, JSON/CSV kaçışlama, fd_app_main çıkış kodları
│   ├── test_threads.c      # thread/mutex/condvar sarmalayıcıları
│   ├── test_threadpool.c   # her indeks tam bir kez, işçi id'leri, havuzun yeniden kullanımı
│   ├── test_parallel.c     # -j 1 vs -j 2/4/8: bayt bazında aynı rapor + aynı istatistik
│   └── test_actions.c      # --keep, tüm kopya koruması, TOCTOU, hardlink kimliği, dry-run, istemler
└── docs/ARCHITECTURE.md
```

Testler bağımlılıksız minimal bir assert makrosu ile yazılır ve CTest ile çalıştırılır. Symlink
gerektiren testler, ortam symlink oluşturmaya izin vermiyorsa (Windows'ta Developer Mode kapalı ve
yönetici değil) "skipped" yazarak atlanır.

---

## 10. CLI

Mevcut: `-j`, `--min-size`, `--max-size`, `--include-empty`, `--follow-symlinks`, `--include-cloud`,
`-f`, `-o`, `--delete`, `--hardlink`, `--keep`, `--yes`, `--dry-run`, `-q`, `-v`, `-h`, `-V`.
`--exclude`, `--one-file-system`, `--paranoid` v2'dedir (§12).

Kullanım hataları (çıkış kodu 3): `--delete` ile `--hardlink` birlikte; eylem olmadan `--keep`/`--yes`;
`--keep` olmadan `--yes` (sessiz varsayılan korunan dosya yoktur).

```
fastdedup [SEÇENEKLER] <yol>...

  -j, --threads N          İşçi sayısı (varsayılan: min(çekirdek sayısı, 8); bkz. D-2)
      --min-size BOYUT     Varsayılan 1 (boş dosyalar hariç)
      --max-size BOYUT
      --include-empty      0 baytlık dosyaları tek grup olarak raporla
      --exclude GLOB       Tekrarlanabilir
      --follow-symlinks    Symlink/junction'ları izle (döngü korumalı)
      --one-file-system    Kök cihazının dışına çıkma
      --include-cloud      Bulut yer tutucu dosyaları da oku (indirme tetikler!)
      --paranoid           SHA-256 eşleşmesinden sonra bayt-bayt doğrula
  -f, --format FMT         text | json | csv
  -o, --output DOSYA
      --dry-run            Eylemle birlikte: ne yapılacağını göster, diske dokunma
      --delete             Kalıcı silme (varsayılan: her grup için etkileşimli onay)
      --keep POLİTİKA      oldest | newest | shortest — korunacak kopyayı seç
      --yes                --keep ile birlikte: onay sormadan uygula
      --hardlink           Kopyaları hardlink ile değiştir
  -q, --quiet / -v, --verbose
```

---

## 11. v1 Kararları (Decision Log)

İlk taslaktaki açık sorular aşağıdaki şekilde kapatıldı.

### D-1: Hash algoritması — her iki aşamada SHA-256, sıfır bağımlılık

- Stage 2 (`SHA-256(ilk 4 KiB ‖ son 4 KiB)`) ve Stage 3 (tam içerik) **aynı, projeye ait SHA-256**
  implementasyonunu kullanır (`src/sha256.c`, FIPS 180-4). OpenSSL, BCrypt/CNG, CommonCrypto vb.
  sistem kütüphaneleri ve vendored 3. parti kod (xxHash vb.) **kullanılmaz**.
- Doğrulama: NIST FIPS 180-4 / CAVP test vektörleri (boş mesaj, `"abc"`, 448-bit ve 896-bit mesajlar,
  1 000 000 × `'a'`) ve blok sınırı (55/56/63/64/65 bayt) testleri; artımlı (streaming) besleme ile tek
  seferde besleme aynı özeti üretmelidir.
- Raporda gösterilen özet her zaman tam içeriğin SHA-256'sıdır (≤ 8 KiB dosyalarda Stage 2 özeti zaten
  tam içeriktir; > 8 KiB dosyalarda kısmi özet raporlanmaz).

### D-2: I/O eşzamanlılığı — yalnızca `-j <N>`

- v1'de disk türü tespiti **yoktur**. İş parçacığı sayısı `-j/--threads N` ile verilir.
- Varsayılan: `min(fd_cpu_count(), 8)`. Üst sınır 8'dir çünkü bu iş I/O bağımlıdır; daha fazla thread
  SSD'de getiri sağlamaz, HDD'de ise seek fırtınasını büyütür. `-j` ile verilen değer 1–256 aralığında
  kabul edilir; dışındaki değerler kullanım hatasıdır.
- HDD kullanıcıları için dokümantasyon önerisi: `-j 1` veya `-j 2`.
- Uygulama sırası: çekirdek motor önce **tek iş parçacıklı** yazıldı ve doğrulandı; işçi havuzu (§8)
  aynı arayüzün arkasına sonradan eklendi. `-j 1` çıktısı çok iş parçacıklı sürüm için referans
  (oracle) olarak testlerde kullanılır.

### D-3: `--delete` — kalıcı silme, etkileşimli varsayılan, `--keep` + `--yes` toplu mod

- Silme kalıcıdır: POSIX `unlink`, Windows `DeleteFileW`. Geri Dönüşüm Kutusu / Trash entegrasyonu
  v1 kapsamında değildir.
- `--delete` tek başına: her grup için etkileşimli onay (§7.3).
- `--delete --keep <oldest|newest|shortest> [--yes]`: deterministik politika ile toplu silme (§7.4).
- Bir gruptaki tüm kopyaların silinmesini engelleyen güvenlik kuralı **her modda** ve release
  derlemede de etkindir.

---

## 12. Future Work (v2)

- **Disk türü (HDD/SSD) otomatik tespiti ve cihaz başına I/O kuyrukları.**
  - Windows: `IOCTL_STORAGE_QUERY_PROPERTY` + `StorageDeviceSeekPenaltyProperty`.
  - Linux: `/sys/dev/block/<maj>:<min>/queue/rotational`; diğer POSIX: bilinmiyor → SSD varsay.
  - HDD → kök/cihaz başına 1–2 okuyucu ve Stage 3'te dosyaları fiziksel sıraya yakın (inode / dizin
    sırası, mümkünse `FIEMAP` / `FSCTL_GET_RETRIEVAL_POINTERS`) işleme; SSD → `-j` kadar okuyucu.
  - `-j` her zaman otomatik değeri ezer.
- **Donanım hızlandırmalı SHA-256:** x86 SHA-NI ve ARMv8 SHA2 yolları, çalışma zamanında CPUID ile seçim.
- **Geri Dönüşüm Kutusu / Trash desteği** (`--trash`): Windows `IFileOperation`, freedesktop Trash spec,
  macOS `trashItemAtURL`.
- **Aşamalar arası akış (pipelining):** boyut grupları tamamlandıkça Stage 2'ye beslenmesi.
- **Önbellek:** `(dev, file_id, size, mtime) → sha256` kalıcı önbelleği ile tekrarlanan taramaların hızlanması.
- **İlerleme göstergesi ve `Ctrl+C` ile kontrollü iptal** (eylem fazında grup sınırına kadar ertelenir).
- **Paralel walker** (çok kök / ağ paylaşımları için dizin listeleme paralelliği).
- **`--exclude`, `--one-file-system`, `--paranoid`** (SHA-256 sonrası bayt-bayt doğrulama).
