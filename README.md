# Masa Paneli

Eski telefonunu Windows bilgisayarın için masa paneline çevirir. Telefona uygulama kurulmaz, panel tarayıcıda açılır.

*Turns an old phone into a desk panel for a Windows PC: stats, media keys, volume, audio output switching and shortcuts. One small C program, no install, no cloud. The interface is in Turkish.*

## Özellikler

- RAM ve işlemci kullanımı, en çok RAM kullanan üç program
- Sistem ısısı (Windows'un bildirdiği en sıcak bölge) ve NVIDIA ekran kartı ısısı
- Oynat/duraklat, önceki ve sonraki şarkı
- Ses düzeyi, sessize alma, kulaklık ve hoparlör arasında geçiş
- Program, klasör ve site kısayolları
- Bilgisayar ekranında küçük bir istatistik kutusu

## Durum

İlk sürüm. Ses düzeyi, ses çıkışı değiştirme, müzik tuşları ve kısayollar gerçek bir Windows bilgisayarda denendi ve çalışıyor. Şimdilik tek bir bilgisayarda denendi, sorun yaşarsan [bildir](https://github.com/5ilverm3n/masa-paneli/issues).

Ses çıkışını değiştirmek için Windows'un belgelenmemiş `IPolicyConfig` arayüzü kullanılır. Bir Windows güncellemesi bunu bozabilir.

## İndirme

[MasaPaneli.zip](https://github.com/5ilverm3n/masa-paneli/releases/latest/download/MasaPaneli.zip) dosyasını indir ve ayıkla. Program imzasız olduğu için Windows SmartScreen uyarı gösterebilir.

## Derleme

mingw-w64 gerekir (Ubuntu/Debian: `sudo apt install gcc-mingw-w64-x86-64`).

```sh
./build.sh
```

## Kullanım

1. `MasaPaneli.exe` dosyasını Windows 10/11 (x64) bilgisayarda aç. Güvenlik duvarı sorarsa **Özel ağlar** için izin ver.
2. Açılan penceredeki adresi, aynı Wi-Fi ağındaki telefonun tarayıcısında aç.
3. Penceredeki 6 haneli kodu gir. Kod yalnızca pencere açıkken geçerlidir.

Bilgisayardaki kutuya sağ tıklayınca telefon bağlama, kısayolları düzenleme, bağlı telefonları çıkarma ve Windows ile başlatma seçenekleri çıkar. Kısayollar `%LOCALAPPDATA%\MasaPaneli\kisayollar.txt` dosyasındadır.

## Güvenlik

- 8777 numaralı bağlantı noktasını dinler, yalnızca yerel ağ adreslerine yanıt verir.
- Telefon yalnızca kısayolun adını gönderir. Neyin açılacağı bilgisayardaki dosyadan okunur.
- Beş yanlış denemeden sonra kod geçersiz olur.
- Bağlantı şifresizdir (HTTP). Yalnızca güvendiğin ev ağında kullan, bağlantı noktasını internete açma.

## Lisans

[MIT](LICENSE)
