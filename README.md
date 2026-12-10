# FastDedup

Büyük dizin ağaçlarındaki birebir kopya dosyaları minimum disk I/O ile bulan C11 CLI aracı.

Dosyalar üç aşamada elenir: önce boyuta göre gruplanır, sonra ilk ve son 4 KiB'leri hash'lenir,
en son yalnızca hâlâ eşleşenlerin tamamının SHA-256'sı alınır. Hardlink'ler kopya sayılmaz;
symlink döngüleri ve OneDrive/bulut yer tutucuları güvenle ele alınır.

> Durum: **v0.1 — yalnızca raporlama, tek iş parçacıklı çekirdek.** Diskte hiçbir şey
> değiştirilmez. Silme/hardlink eylemleri ve çok iş parçacıklı motor sonraki aşamalardadır.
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
fastdedup --help
```

Çıkış kodları: `0` kopya yok, `1` kopya bulundu, `2` bazı yollar okunamadı, `3` kullanım/ölümcül hata.

## Lisans

MIT — bkz. [LICENSE](LICENSE).
