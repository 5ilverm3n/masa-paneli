# Masa Paneli

[Türkçe](README.md) · **English**

Turns an old phone into a desk panel for a Windows PC. Nothing is installed on the phone, the panel opens in its browser.

## Features

- RAM and CPU usage, and the three programs using the most RAM
- System temperature (the hottest zone Windows reports) and NVIDIA GPU temperature
- Play/pause, previous and next track
- Volume, mute, and switching between headphones and speakers
- Shortcuts to programs, folders and web sites
- A small stats box on the PC screen
- Turkish and English interface (v0.2.0 and later)

## Status

Early version. Volume, audio output switching, media keys and shortcuts were tested on one real Windows PC and work. If you have a problem, [open an issue](https://github.com/5ilverm3n/masa-paneli/issues).

Switching the audio output uses `IPolicyConfig`, an undocumented Windows interface. A Windows update may break it.

## Download

Download and extract [MasaPaneli.zip](https://github.com/5ilverm3n/masa-paneli/releases/latest/download/MasaPaneli.zip). The program is not signed, so Windows SmartScreen may show a warning.

## Build

Needs mingw-w64 (Ubuntu/Debian: `sudo apt install gcc-mingw-w64-x86-64`).

```sh
./build.sh
```

## Use

1. Open `MasaPaneli.exe` on a Windows 10/11 (x64) PC and choose a language. If the firewall asks, allow **private networks**.
2. Open the address it shows in the browser of a phone on the same Wi-Fi.
3. Enter the 6-digit code. It only works while that window is open.

Right-click the box on the PC to connect a phone, edit shortcuts, remove connected phones, change the language or start with Windows. Shortcuts are kept in `%LOCALAPPDATA%\MasaPaneli\kisayollar.txt`.

## Security

- Listens on port 8777 and answers only local network addresses.
- The phone sends only the name of a shortcut. What it opens is read from the file on the PC.
- Five wrong tries make the code invalid.
- The connection is not encrypted (HTTP). Use it only on a home network you trust, and never open the port to the internet.

## License

[MIT](LICENSE)
