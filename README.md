# FastDedup

Büyük dizin ağaçlarındaki birebir kopya dosyaları minimum disk I/O ile bulan C11 CLI aracı.

Dosyalar üç aşamada elenir: önce boyuta göre gruplanır, sonra ilk ve son 4 KiB'leri hash'lenir,
en son yalnızca hâlâ eşleşenlerin tamamının SHA-256'sı alınır. Hardlink'ler kopya sayılmaz;
symlink döngüleri ve OneDrive/bulut yer tutucuları güvenle ele alınır.

> Durum: **v0.1** — çok iş parçacıklı hash motoru (`-j`), güvenli `--delete` / `--hardlink`.
> Eylem bayrağı verilmedikçe diskte hiçbir şey değiştirilmez.
> Tasarım: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Derleme

Gereksinimler: CMake ≥ 3.20, C11 derleyici (Windows'ta MinGW-w64 GCC veya MSVC; Linux/macOS'ta
GCC veya Clang). Uyarılar varsayılan olarak hata sayılır (`-Wall -Wextra -Werror`).

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Kullanım

```sh
fastdedup [SEÇENEKLER] <yol>...

fastdedup D:\Fotograflar                       # insan okunur rapor
fastdedup -f json -o rapor.json D:\Arsiv E:\Yedek
fastdedup -f csv --min-size 1M ~/Downloads
fastdedup -j 2 E:\Yedek                          # HDD'de az thread daha hızlıdır
fastdedup --help
```

### Eylemler

```sh
fastdedup --delete D:\Fotograflar                         # her grup için hangi kopyanın kalacağını sorar
fastdedup --delete --keep oldest D:\Fotograflar           # en eskiyi önerir, yine sorar
fastdedup --delete --keep shortest --yes --dry-run D:\X   # ne silineceğini göster, dokunma
fastdedup --delete --keep shortest --yes D:\X             # sormadan uygula
fastdedup --hardlink --keep oldest --yes D:\X             # kopyaları hardlink'e çevir
```

- Bir gruptaki **en az bir kopya her zaman korunur**; tüm kopyaları kapsayan plan reddedilir.
- Silme **kalıcıdır** (Geri Dönüşüm Kutusu kullanılmaz). Önce `--dry-run` ile bakın.
- Her işlemden hemen önce hedef ve korunan dosyanın boyutu, mtime'ı ve dosya kimliği yeniden
  kontrol edilir; tarama sonrası değişen dosyalar atlanır (çıkış kodu `2`).
- `--hardlink` geçici bir link oluşturup atomik olarak yerine taşır; farklı disk/bölümdeki kopyalar
  atlanır. Hardlink'li dosyalar tek veridir: birini düzenlemek hepsini değiştirir.

Çıkış kodları: `0` kopya yok, `1` kopya bulundu, `2` bazı yollar okunamadı veya bir eylem
atlandı/başarısız oldu, `3` kullanım/ölümcül hata.

## Lisans

MIT — bkz. [LICENSE](LICENSE).
