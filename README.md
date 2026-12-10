# FastDedup

Büyük dizin ağaçlarındaki birebir kopya dosyaları minimum disk I/O ile bulan,
çok iş parçacıklı bir C11 CLI aracı.

> Durum: **iskelet / tasarım aşaması.** Henüz kod yok. Tasarım için
> [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) dosyasına bakın.

## Derleme (planlanan)

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build
```

## Lisans

MIT — bkz. [LICENSE](LICENSE).
