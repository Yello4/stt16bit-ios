# Play Sonic Triple Trouble 16-Bit on your iPhone (experimental)

This guide is for you if you have an iPhone and want to try the STT16 iOS loader.
Take it slow, one step at a time. It takes about 30–45 minutes the first time.

> **Heads up:** this is an early, experimental test version. It may crash or
> not start at all yet. That's normal at this stage! When it goes wrong, the
> app writes a file called `log.txt`, and sending that file back is the most
> helpful thing you can do (see step 7).

---

## What you need

- An **iPhone** with **iOS 15 or newer** (iOS 17.4+ or iOS 26 is best).
- A **free Apple Account** (Apple ID). A second, "spare" account is a good idea.
- **Wi-Fi** (mobile data is not enough for the setup).
- **A computer, one time only.** SideStore's first install needs a Windows PC,
  Mac, Linux computer or Chromebook for about 10 minutes. Ask a parent, a
  friend, or use one at school/library. After that, everything happens on
  the iPhone.
- About **1 GB of free space** on the iPhone.

Good to know: a free Apple Account can only have **3 sideloaded apps** at the
same time, and SideStore counts as one. SideStore + StikDebug + STT16 = 3,
so that's exactly the limit. Apps from SideStore must be **refreshed every 7
days** (SideStore does this for you if you open it now and then).

---

## Step 1 — Install SideStore (needs the computer once)

SideStore is the app that installs other apps onto your iPhone.

1. Follow the official SideStore guide: **https://docs.sidestore.io/docs/installation/prerequisites**
   then **https://docs.sidestore.io/docs/installation/install**.
   In short: on the computer you install **iloader**, plug in the iPhone,
   tap **Trust** on the iPhone, sign in to iloader with your Apple Account and
   click **Install SideStore (Stable)**.
2. On the iPhone:
   - Settings → General → **VPN & Device Management** → tap your Apple Account
     under "Developer App" → **Trust**.
   - Settings → Privacy & Security → **Developer Mode** → turn it on. The
     iPhone restarts. After the restart, tap **Turn On**.
   - Install **LocalDevVPN** from the App Store (it's free).
   - Open LocalDevVPN and tap **Connect**.
   - Open SideStore and sign in with the **same** Apple Account.

You can put the computer away now. 🎉

## Step 2 — Install StikDebug (this turns on "JIT")

The game needs something called **JIT** to run. StikDebug switches it on.

- **iOS 17.4 or newer (including iOS 26):** in SideStore, add the source
  **stikdebug.xyz** and install **StikDebug** from it (or install the IPA from
  StikDebug's GitHub releases page). Only use those two places.
  StikDebug also needs a **pairing file**; iloader can place it for you
  (in iloader: **Manage Pairing File** → **Place** next to StikDebug). If you
  set up SideStore with iloader, do this at the same time, while the computer
  is still plugged in.
- **iOS 15 or 16:** you don't need StikDebug. SideStore can enable JIT itself
  (in SideStore → **My Apps**, long-press STT16 → **Enable JIT**).

## Step 3 — Install STT16

1. On the iPhone, open the project's GitHub page → **Releases** and download
   **STT16.ipa** (it goes to Files → Downloads).
   *(Testers who get a build from the "Actions" page: you download a `.zip`;
   open it in the Files app once and it turns into `STT16.ipa`.)*
2. Make sure **LocalDevVPN is connected**.
3. Open **SideStore** → **My Apps** → tap **+** → pick **STT16.ipa**.
4. Wait until STT16 shows up on your Home Screen.

## Step 4 — Get the game (the APK) from Game Jolt

The game is free, and you download it yourself from its official page.
This app does **not** include the game, and nobody will send it to you:
you must supply your own, legally obtained APK from the official page.
STT16 releases are test **pre-releases** that contain only this loader code.

1. In Safari, open **https://gamejolt.com/games/sonictripletrouble16bit/322794**
2. Tap **Download** and pick the **Android** version (if there is a choice,
   the **arm64-v8a** one). You get a file ending in
   **`.apk`** (it is big, so wait until it finishes).
3. It is saved in **Files → Downloads**. Don't open or unzip it.

## Step 5 — Put the APK into STT16

Pick **one** way:

- **Easiest:** open **STT16**, tap **Choose APK**, go to **Downloads** and tap
  the `.apk` file.
- **Or with the Files app:** long-press the `.apk` → **Move** →
  **On My iPhone** → **STT16** → **Move**.

The first time, STT16 unpacks the game (a progress bar shows). This happens
only once.

Picked the wrong file? While STT16 waits for JIT, tap **Choose another APK**
and pick the right one. STT16 unpacks it again.

## Step 6 — Turn on JIT and play

1. Connect to **Wi-Fi** and turn on **LocalDevVPN**.
2. Open **STT16**. If JIT is off, it shows a message called **"JIT is off"**.
3. Tap **Open StikDebug**. StikDebug opens and turns JIT on for STT16, then
   you go back to STT16.
   - **On iOS 26:** StikDebug must run the script called **`universal.js`**.
     The "Open StikDebug" button asks for it automatically. If you start JIT
     by hand inside StikDebug instead, pick STT16 and choose the script
     **universal.js** when it asks.
   - **On iOS 15/16:** use SideStore's **Enable JIT** (step 2) instead, then
     open STT16 again.
4. Back in STT16 the game starts by itself after a few seconds.
   You need to turn on JIT **every time** you open STT16 after it was closed.

Controls: touch the screen like on Android, or connect a Bluetooth game
controller (Xbox / PlayStation / MFi).

## Step 7 — If it doesn't work: send the log 📄

STT16 writes what it was doing into a file, step by step.

1. Open the **Files** app → **On My iPhone** → **STT16**.
2. You'll see **`log.txt`** (the newest run) and **`log-previous.txt`** (the
   run before that — after a crash, *this* one usually has the crash in it).
3. Long-press each file → **Share** → send both to the person helping you.

Please also say:
- your **iPhone model** and **iOS version** (Settings → General → About),
- **what you saw** last (a message? black screen? the app closed?),
- a **screenshot** if there was a message.

**Never send** the APK, `libyoyo.so` or any other game files — only the log
files.

---

## Quick fixes

| Problem | Try this |
|---|---|
| "JIT is off" doesn't go away | Wi-Fi on, LocalDevVPN connected, then tap **Open StikDebug** again. Restarting the iPhone and trying again helps too. |
| iOS 26: "needs StikDebug's universal.js script" | In StikDebug, enable JIT for STT16 and choose **universal.js** as the script. |
| STT16 is missing in StikDebug's list | Reinstall STT16 with **SideStore** (other signing services don't allow JIT). |
| StikDebug says "pairing file" or "heartbeat" error | Make sure LocalDevVPN is on. If it keeps happening, make a new pairing file with iloader (needs the computer again). |
| "This APK has no arm64-v8a…" | You downloaded the wrong file. Get the **Android** build from Game Jolt again. |
| The app expired / won't open after a week | Open SideStore with LocalDevVPN on and refresh your apps. |
| The game starts but there's no sound | Check the silent switch / volume and send the log. |

## Where things are stored

- `Files → On My iPhone → STT16` — your APK, `log.txt`, `log-previous.txt`,
  and the `save` folder (your save data).
- The unpacked game files are kept inside the app (you don't need to touch them).
- Optional, for testers only: a text file `jit_mode.txt` in the STT16 folder
  containing `classic` or `txm` forces a JIT method (default is automatic).

*This project is not made by or connected to SEGA, YoYo Games or the game's
authors. Sonic the Hedgehog is a trademark of SEGA.*
