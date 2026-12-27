# Why Windows may block a mod or the app

**Smart App Control** is a security feature of Windows 11. When it is on, it can stop a mod or the AnyAspectRatio app from loading, even when the same file worked a few days ago.

**You can skip this page** if you use Windows 10, a Mac, Linux or a Steam Deck, or if Smart App Control is off on your PC.

## What you may see

- The app does not open, or shows an error when it starts.
- The game starts normally, but without the mod.
- Windows says that part of an app has been blocked.

## What you can do

Open **Windows Security > App & browser control > Smart App Control settings** and choose **Off**.

This turns the protection off for every app on your PC, so it is your choice. Windows has no setting to allow a single file. On an up-to-date Windows 11 you can turn it back on later in the same place.

## Why it happens

Windows asks a Microsoft online service whether it trusts each file, and asks again from time to time. Files with a trusted signature pass more easily. My mods and the app are free and not signed, so they can be refused at any time, even though the files have not changed.

## What I measured

I tested on a clean Windows 11 26H2 with Smart App Control on and Windows Defender up to date (December 27, 2026). I made Windows ask the online service again ten times in 40 minutes.

| Files | Blocked at first | Blocked at the end |
|---|---|---|
| 23 files from other mods and tools, with a trusted signature | 0% | 0% |
| The same 23 files, signature removed | 48% | 100% |
| 18 of my mods, not signed | 77% | 100% |

Mods by other authors were blocked too, so this is not about one mod or one author.

## Windows Defender says "Trojan"

Windows Defender can also flag a file as `Trojan:Win32/Wacatac` with `!ml` at the end. That ending means the result comes from machine learning, not from a known virus. In my test this happened to a few of my mods and to version 2.5.0 of the Windows app. Later the same day, after a Windows Defender update, the same files were clean again. If you see this message, update Windows Defender and scan the file again.

You do not have to take my word for it. The source code is public. App files built after December 27, 2026 also carry a proof from GitHub that they were built from this code. You can check a file you downloaded with the [GitHub CLI](https://cli.github.com):

```
gh attestation verify <file> -R TLin-Y/SteamAnyAspectRatioMods
```
