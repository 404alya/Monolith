# `tools/phone-shot.c`: pictures of an Android app

`tools/phone-shot.c` renders an Android export ([export.md](../export.md#on-android), [android-export.md](../android-export.md)) on a phone connected by USB, fetches the app's own pictures as PNGs, and prints the app's log. It is the only way an app is started on a phone in this repository. Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

## Usage

```
build/tools/phone-shot <export>/build/android/<map>.apk [--out <png>] [--view <n>] [--variation <n|name>]
build/tools/phone-shot <export>/build/android/<map>.apk --all [--out <folder>]
build/tools/phone-shot <export>/build/android-web/<map>.apk ...  (the web page as an app: the same options, no --time)
build/tools/phone-shot --package monolith.map.<name> ...    (an app that is installed already)
```

The phone needs USB debugging on and this computer allowed. Its screen must be on and unlocked.

| Option | Meaning |
|---|---|
| `--out <path>` | Where the picture goes. With several pictures a folder (created): `variation-<v>-view-<n>.png`, v = 0 for the map as written. Without it only the log and the checks. |
| `--all` | Every viewpoint of every variation in one start of the app. Not with `--view` or `--variation`; `--view all` or `--variation all` alone also work. |
| `--view <n>`, `--variation <n\|name>`, `--quality <preset>` | As the app's switches (default: viewpoint 1, `map`: the map as written, not the app's own default). `desktop-<preset>` is the preset of the same name on a computer: for comparing with `monolith --shot`. |
| `--size <w> <h>` | The picture in pixels, 64 to 8192 (default 1600 × 900, as `monolith --shot`). The phone's screen doesn't set it. |
| `--frames <n>` | Frames drawn before each picture is taken (default 30). |
| `--time <n>` | After each picture the app times `n` frames and logs the results, with the GPU passes when the phone's driver can count them. Only for an app made with `--android`: the web page can't wait for the GPU, so the tool refuses it there (exit 1). |
| `--effect-time <seconds>` | Where the clock of the map code's effects stands (default 0). |
| `--args <a\|b\|c>` | More start arguments for the app, separated by `\|`. No argument may contain `'`. |
| `--log <file>` | A copy of the log, with the driver's and the system's lines of the app's process, which the terminal doesn't get. |
| `--timeout <seconds>` | The limit for the app's run (default 180). |
| `--serial <phone>` | Which phone, when several are connected. |
| `--adb <program>` | Default: `$ADB`; else `adb` on `PATH`; else `$ANDROID_HOME/platform-tools/adb`. |
| `--uninstall` | Remove the app from the phone afterwards. |
| `--package <id>` | Instead of an APK: an installed app. |

With an APK, its package name is read with `aapt2`: the newest one in `$ANDROID_HOME/build-tools`, else the one on `PATH`.

## What it does

1. It reads the package name and refuses any that is not `monolith.map.*`.
2. It finds the phone (`adb devices`), and checks that the screen is on and the phone not locked.
3. With an APK it installs it (`adb install -r`, at most 120 s: a phone may ask its owner first). With `--package` it checks that the app is installed.
4. It stops an earlier run of the app and starts what a tap on its icon would open (`cmd package resolve-activity`: `NativeActivity`, or `monolith.WebApp` of an app that holds the web page) with `--shot <frames> --size <w> <h>` and the other switches (the text extra `args`).
5. It reads the log of the app's process only (`adb logcat`, by the app's user and process numbers). When the app is gone already, it reads the last 1000 lines of that user.
6. It prints the lines of the tags `viewer` and `raylib`. A line starts with `ERROR:` and counts as an error when it is one of these at error level, a count of GL errors, or the system's crash report (`Fatal signal`, `FATAL EXCEPTION`).
7. When the app logs `viewer: in the background` (its owner pressed Home, or a test put it there), the tool waits 2 s and starts it once more: that only brings the running app back to the front. If the phone is locked or its screen off by then, it starts nothing and ends with exit code 3.
8. The run ends when the app logs `viewer: shots done`, on a crash, at the timeout, after 10 s of silence that follow an error, when the app's process is gone, or on Ctrl+C.
9. It fetches the pictures named in the log (`adb pull` from `/sdcard/Android/data/<package>/files/shot/`), closes the app, and with `--uninstall` removes it.

The app's shot mode ([android-export.md](../android-export.md) §8) draws into a texture of the asked size, without the touch controls (the web page: a canvas of that size, [android-web-export.md](../android-web-export.md)). The map's own code is not updated: its effects stand at the clock given.

## What it never does

| Never | |
|---|---|
| Start, stop or remove an app | that is not `monolith.map.*` |
| Act on a phone | whose screen is off or locked; it never wakes or unlocks it |
| Change a setting | of the phone |
| Send a key or a touch | |
| Take a picture of the screen | only the app's own pictures are fetched |

It does leave on the phone: the installed app (without `--uninstall`), its unpacked files and its pictures.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | every picture arrived, no error in the log |
| 1 | no adb, no phone, a phone that hasn't allowed this computer, several phones without `--serial`, a package that is not one of ours, a failed install or start, an error in the app's log, a crash, a timeout, the app ended early, a picture that didn't arrive, or Ctrl+C |
| 2 | usage |
| 3 | the phone's screen is off, or it is locked |
