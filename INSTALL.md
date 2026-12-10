# Install Chimes on an FM-1

Download the firmware package from [Chimes releases](https://github.com/adamcharleswilsonmusic-code/chimes/releases). The USB identity for 1.4.12 is `FM-1_8810412`. To build the package yourself, follow the [build guide](BUILDING.md). Before updating, keep a copy of the firmware you use now and note any settings you want to keep.

## Install over USB

1. Connect the FM-1 with a USB **data** cable and close any software using its MIDI ports. If you have several FM-1s, leave just the one you want to update connected through the restart.

2. Set up Python 3.9 or newer. On macOS or Linux, run these commands from the project folder.

   ```sh
   python3 -m venv .venv
   . .venv/bin/activate
   python -m pip install -r requirements-install.txt
   ```

   On Windows, open **Command Prompt** and run the following instead.

   ```bat
   py -3 -m venv .venv
   .venv\Scripts\activate.bat
   python -m pip install -r requirements-install.txt
   ```

3. Read the identity of the connected instrument. The command displays its current firmware and MIDI port.

   ```sh
   python tools/fm1_install.py --info
   ```

4. Once you have identified your FM-1, start the update. The installer displays the package and device and asks for confirmation. Enter `y` to proceed.

   ```sh
   python tools/fm1_install.py /path/to/chimes-1.4.12.fwsc
   ```

   Keep USB connected while the instrument checks the package, enters update mode, writes the firmware, and restarts. Wait for **`done: the FM-1 runs FM-1_8810412`**. Once the chime set appears, press a key to strike a chime. [Quick-start guide](QUICKSTART.md)

## If the update stops

| What you see | What to do |
| --- | --- |
| `FM-1 not found` | Check the data cable and close MIDI applications. Run `--info` again. If the listed input has an unexpected name, add `--port "part of the name"` to both the info and install commands. |
| The loader did not appear, or the write was interrupted | Once the installer has stopped, reconnect USB and run the same install command again. If the device reports an `ota-` identity, the installer recognizes the waiting loader and writes the package. |
| The write finished but the FM-1 did not return | After the installer times out, power-cycle the FM-1 and run `--info`. The expected running identity is `FM-1_8810412`. |
| The screen says **CHIMES SAFE MODE** | Two failed starts can open this screen. USB-MIDI stays available for reinstalling with the same command. Press **PLAY** if you want to retry the installed instrument first. |

## Switch firmware

Use a package supported by the FM-1 update loader and keep USB connected through the restart. Back up presets when your current firmware provides a backup option. To return to stock, use the official recovery procedure. [Firmware Hub recovery guide](https://thefirmwarehub.com/kb/#back-to-the-official-firmware)
