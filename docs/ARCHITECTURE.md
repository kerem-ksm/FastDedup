# FastDedup — Mimari Tasarım

> Sürüm: 0.1 (taslak) · Durum: onay bekliyor · Hedef dil: C11 · Platformlar: Windows (MSVC/MinGW), Linux, macOS, *BSD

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
5. **Sıfır harici bağımlılık.** SHA-256, hash tablosu, thread pool vb. projede yer alır (bkz. Open Questions #1).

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
- Anahtar: `(size, partial_hash)`. Thread pool ile paralel; ancak I/O deseni rastgele erişim olduğundan
  HDD'de thread sayısı düşük tutulur (Open Questions #2).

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

### 4.3 Yol saklama: ağaç sıkıştırmalı string pool (`strpool.h`)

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
int       fd_hardlink_replace(const char *target, const char *victim); /* atomik, §7.4 */
int       fd_same_volume (const char *a, const char *b);

/* Eşzamanlılık */
fd_thread / fd_mutex / fd_cond / fd_atomic_*  ve  fd_cpu_count(), fd_is_rotational(path)
```

### 5.1 Windows (`platform_win32.c`)

| İhtiyaç | API |
|---|---|
| Dizin listeleme | `FindFirstFileExW(..., FindExInfoBasic, ..., FIND_FIRST_EX_LARGE_FETCH)` / `FindNextFileW` — 8.3 kısa ad üretimi kapalı, büyük toplu getirme |
| Boyut/öznitelik | `WIN32_FIND_DATAW` (ek syscall yok) |
| Kimlik | `CreateFileW(0 erişim, FILE_SHARE_READ\|WRITE\|DELETE, FILE_FLAG_BACKUP_SEMANTICS\|FILE_FLAG_OPEN_REPARSE_POINT)` + `GetFileInformationByHandle` → `dwVolumeSerialNumber` + `nFileIndexHigh/Low`, `nNumberOfLinks`. ReFS için `GetFileInformationByHandleEx(FileIdInfo)` ile 128-bit `FILE_ID_128` |
| Okuma | `CreateFileW(GENERIC_READ, FILE_FLAG_SEQUENTIAL_SCAN)`, `ReadFile` + `OVERLAPPED.Offset` (pread eşdeğeri) |
| Hardlink | `CreateHardLinkW` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` |
| Thread | `CreateThread`, `SRWLOCK`, `CONDITION_VARIABLE`, `Interlocked*` |
| Dönen disk tespiti | `IOCTL_STORAGE_QUERY_PROPERTY` / `StorageDeviceSeekPenaltyProperty` |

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
| Thread | `pthread_*`, C11 `<stdatomic.h>` |
| Dönen disk tespiti | Linux: `/sys/dev/block/<maj>:<min>/queue/rotational`; diğerleri: bilinmiyor → SSD varsay |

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
| Raporlama (varsayılan) | `--dry-run` (örtük) | Hayır |
| Makine okunur çıktı | `--format json\|csv\|text`, `--output <dosya>` | Yalnızca çıktı dosyası |
| Etkileşimli silme | `--delete` | Evet, her grup için onayla |
| Hardlink ile yer kazanma | `--hardlink` | Evet |

`--delete` ve `--hardlink` birbirini dışlar.

### 7.1 Raporlama

Metin çıktısı insan içindir (boyutlar `KiB/MiB`, grup başına geri kazanılabilir alan, özet). Sonda:
taranan dosya/dizin, her aşamada elenen aday sayısı, okunan toplam bayt, süre ve hata sayısı.

### 7.2 JSON / CSV

```json
{
  "version": 1,
  "roots": ["/data"],
  "summary": { "files_scanned": 1204331, "groups": 812, "duplicate_files": 2140,
               "reclaimable_bytes": 18234990011, "bytes_read": 2201001200, "errors": 3 },
  "groups": [
    { "size": 52428800, "sha256": "9f86d0…", "files": ["/data/a.iso", "/data/b/a.iso"],
      "hardlink_aliases": { "/data/a.iso": ["/data/link_to_a.iso"] } }
  ],
  "errors": [ { "path": "/data/secret", "error": "permission denied" } ]
}
```

CSV: her satır bir dosya — `group_id,size,sha256,path,is_hardlink_alias`. RFC 4180 kaçışlaması.
JSON çıktısı akış (streaming) halinde yazılır; tüm rapor bellekte tutulmaz.

### 7.3 `--delete` (etkileşimli)

- Her grup için dosyalar numaralı listelenir; kullanıcı **tutulacak** dosyayı seçer (`1`, `2`, …),
  `s` = grubu atla, `q` = çık.
- **Değişmez kural:** bir grubun en az bir üyesi her zaman korunur; bu, kod düzeyinde bir assert ile
  de garanti altına alınır.
- Silmeden önce §6.5 doğrulaması yapılır.
- Etkileşimsiz kullanım (`--keep oldest|newest|shortest-path|first` + `--yes`) Open Questions #3'e bağlı.

### 7.4 `--hardlink`

- Gruptaki tutulan dosya *T*, diğerleri *V₁…Vₙ*. Her *Vᵢ* için:
  1. Aynı dizinde geçici ad: `link(T, Vᵢ.fdtmp.XXXX)`,
  2. `rename(tmp, Vᵢ)` (Windows: `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`) — atomik değiştirme;
     yarıda kesilirse *Vᵢ* ya eski haliyle ya da link olarak kalır, asla kaybolmaz.
- Farklı volume'daki dosyalar hardlink'lenemez → grup volume'a göre alt gruplara ayrılır.
- Dosya sistemi hardlink desteklemiyorsa (FAT32, exFAT, bazı ağ paylaşımları) o grup atlanır.
- **Uyarı (kullanıcıya gösterilir):** hardlink sonrası dosyalar tek veridir — birini düzenlemek
  hepsini değiştirir; izinler/sahiplik/mtime *T*'ninkine dönüşür.

---

## 8. Eşzamanlılık Modeli

```
main ──▶ walker pool (N_walk) ──barrier──▶ Stage1 (tek thread, hızlı) ──▶
         hash pool (N_io) : Stage2 işleri ──barrier──▶ Stage3 işleri ──barrier──▶ rapor/eylem (main)
```

- Tek bir genel amaçlı **thread pool** (`threadpool.h`): bounded MPMC kuyruk, mutex + condvar.
  İş birimleri küçük (dizin / dosya) olduğundan kuyruk kilidi darboğaz değildir; gerekirse batch'leme.
- Aşamalar arası **barrier**: Stage 2, Stage 1 tamamen bitmeden başlamaz (gruplama global bilgi ister).
  Gelecekte boyut grupları tamamlandıkça akış (pipelining) yapılabilir; v1'de basitlik tercih edildi.
- Paylaşılan durum: yalnızca atomik sayaçlar (ilerleme, hata) ve aşama sonunda tek thread'de
  birleştirilen thread-local sonuç dizileri.
- İlerleme göstergesi: TTY ise stderr'e ~10 Hz güncellenen tek satır; değilse kapalı.
- `Ctrl+C`: atomik iptal bayrağı → işçiler mevcut işi bitirip çıkar; o ana kadarki kısmi rapor yazılır,
  **hiçbir eylem yarıda bırakılmaz** (eylem fazında sinyal, grup sınırına kadar ertelenir).

---

## 9. Modül / Dosya Düzeni (planlanan)

```
FastDedup/
├── CMakeLists.txt
├── include/fastdedup/      # modüller arası başlıklar
│   ├── arena.h  strpool.h  hashtable.h  threadpool.h
│   ├── sha256.h  walker.h  pipeline.h  report.h  actions.h  cli.h
│   └── platform.h
├── src/
│   ├── main.c              # yalnızca cli → pipeline → report → actions orkestrasyonu
│   ├── cli.c               # argüman ayrıştırma (getopt'a bağımlı değil, taşınabilir)
│   ├── arena.c  strpool.c  hashtable.c  threadpool.c
│   ├── sha256.c            # taşınabilir referans; ileride SHA-NI / ARMv8 hızlandırma
│   ├── walker.c            # Stage 0
│   ├── pipeline.c          # Stage 1–3
│   ├── report.c            # text / JSON / CSV
│   ├── actions.c           # --delete / --hardlink
│   └── platform/
│       ├── platform_win32.c
│       └── platform_posix.c
├── tests/
│   ├── test_arena.c  test_hashtable.c  test_sha256.c (NIST vektörleri)
│   ├── test_strpool.c  test_utf8.c (WTF-8 gidiş-dönüş)
│   └── test_pipeline.c     # çalışma anında geçici ağaç kurar: kopyalar, hardlink, symlink döngüsü,
│                           #  0 bayt, aynı başlık/farklı son, erişimi reddedilen dizin
└── docs/ARCHITECTURE.md
```

Testler bağımlılıksız minimal bir assert makrosu ile yazılır ve CTest ile çalıştırılır.

---

## 10. CLI Taslağı

```
fastdedup [SEÇENEKLER] <yol>...

  -j, --threads N          İşçi sayısı (varsayılan: otomatik, bkz. Open Questions #2)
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
      --dry-run            Yalnızca raporla (varsayılan)
      --delete             Etkileşimli silme
      --hardlink           Kopyaları hardlink ile değiştir
  -q, --quiet / -v, --verbose
```

---

## 11. Open Questions

Aşağıdaki kararlar uygulamaya başlamadan önce netleşmeli:

### OQ-1: Hash algoritmaları ve bağımlılık politikası

- **Seçenek A (önerilen):** Her iki aşamada da projeye gömülü kendi **SHA-256** implementasyonumuz;
  sıfır bağımlılık. Stage 2'de hash maliyeti 8 KiB/dosya olduğu için algoritma hızı önemsizdir — maliyet
  seek'tir. Stage 3 için ileride x86 SHA-NI / ARMv8 SHA2 yolları eklenir (~2 GB/s, çoğu diskten hızlı).
- **Seçenek B:** Stage 2 ve opsiyonel olarak Stage 3 için **XXH3-128** (vendored, tek başlık),
  SHA-256 yalnızca raporda kriptografik özet isteyenler için (`--sha256`). Daha hızlı CPU yolu, ama
  ek bir 3. parti kod ve "rapordaki hash ne?" sorusu.
- Karar: A mı B mi? Ayrıca OpenSSL/BCrypt gibi sistem kütüphanelerine izin var mı?

### OQ-2: I/O eşzamanlılığı — HDD ve SSD için varsayılan thread sayısı

- SSD/NVMe'de yüksek kuyruk derinliği (`N = 2×çekirdek`) verimi artırır; **dönen diskte (HDD) paralel
  okuma seek fırtınasına yol açar** ve tek thread'den yavaş olabilir.
- **Öneri:** Kök başına cihaz türünü otomatik tespit et (§5), cihaz başına ayrı I/O kuyruğu: HDD → 1–2
  okuyucu ve Stage 3'te dosyaları fiziksel sıraya yakın (inode / dizin sırası) işleme; SSD → N okuyucu.
  `-j` her zaman bunu ezer.
- Karar: otomatik tespit + cihaz başına kuyruk v1'e girsin mi, yoksa v1 sadece `-j` (varsayılan =
  çekirdek sayısı) ile mi çıksın?

### OQ-3: `--delete` semantiği

- Silme **kalıcı** (`unlink` / `DeleteFileW`) mı olsun, yoksa **Geri Dönüşüm Kutusu / Trash**'e mi
  taşınsın (Windows `IFileOperation`, freedesktop Trash spec, macOS `NSFileManager trashItem`)? İkincisi
  daha güvenli ama COM/Objective-C bağımlılığı ve platform başına ek kod getirir.
- Etkileşimsiz toplu silme (`--keep <politika> --yes`) v1'de olsun mu, yoksa silme yalnızca
  etkileşimli mi kalsın?
