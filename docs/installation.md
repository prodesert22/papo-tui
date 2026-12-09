# Installation

Choose **x86_64** for 64-bit Intel/AMD computers or **ARM64** for AArch64
computers. Download the package for your system from
[Releases](https://github.com/prodesert22/papo-tui/releases). If the release
provides `SHA256SUMS`, use it to verify the download. The [build comparison](builds.md) lists
the distribution versions targeted by each package.

To compile the program instead, see [BUILD.md](../BUILD.md).

## Linux

Use a UTF-8 terminal. Release packages include the application's private
libraries; the package manager installs their declared system dependencies.
The commands below install runtime requirements, not compiler toolchains.

### Debian and Ubuntu

Choose the matching Debian or Ubuntu DEB. In its download folder, run:

```sh
sudo apt update
sudo apt install ca-certificates ncurses-base fontconfig fonts-noto-color-emoji
sudo apt install ./papo-tui-*.deb
papo-tui
```

Keep only the chosen application DEB in that folder when using the wildcard.

### Fedora

The release RPM targets **Fedora 44**. Install it with DNF so its runtime
requirements are resolved:

```sh
sudo dnf install ca-certificates ncurses-base fontconfig alsa-lib google-noto-color-emoji-fonts
sudo dnf install ./papo-tui-*-fedora-*.rpm
papo-tui
```

### RHEL

On RHEL, install Flatpak and use the downloaded **Flatpak** package with the
[commands below](#flatpak):

```sh
sudo dnf install flatpak
```

The Fedora RPM targets a different distribution and glibc baseline; it is not
a RHEL package. For a native build on RHEL 10, see [BUILD.md](../BUILD.md#rhel-10).
The current AppImage requires **glibc 2.39+**, so it cannot run on RHEL 8 or 9.
See Red Hat's [Flatpak installation instructions](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/9/html/administering_the_system_using_the_gnome_desktop_environment/assembly_installing-applications-using-flatpak_administering-the-system-using-the-gnome-desktop-environment).

### Arch Linux and Arch Linux ARM

Update the system, then install the downloaded package for its architecture:

```sh
sudo pacman -Syu --needed ca-certificates ncurses fontconfig alsa-lib libva noto-fonts-emoji
sudo pacman -U ./papo-tui-*-arch-*.pkg.tar.zst
papo-tui
```

The release package is downloaded from Releases; these commands do not require
an AUR helper. Keep only the matching application package in the folder.

### Optional clipboard and session support

For copying or pasting files/images through the local Linux clipboard, install
**wl-clipboard** on Wayland or **xclip** on X11. Text paste through the terminal
and file selection with 📎 or Ctrl+O remain available without these helpers.

| System | Wayland | X11 |
| --- | --- | --- |
| Debian/Ubuntu | `sudo apt install wl-clipboard` | `sudo apt install xclip` |
| Fedora | `sudo dnf install wl-clipboard` | `sudo dnf install xclip` |
| Arch | `sudo pacman -S --needed wl-clipboard` | `sudo pacman -S --needed xclip` |

To remember sessions, unlock your desktop's Secret Service or KWallet credential
store. Without an available store, the application asks you to sign in again.

### Graphics card

To decode video and prepare shared screens on the graphics card, the
application uses VA-API. The DEB, RPM and Arch packages take the VA-API library
from the system, where the package manager installs it with them (`libva`), and
the Flatpak takes its runtime's. The graphics driver for VA-API is the
system's own as well: your distribution's Mesa or Intel driver package for it.
Without a driver, or with **Aceleração por hardware** unchecked in the
application's [settings](usage/settings.md#hardware-acceleration), the
processor does that work.

### AppImage

```sh
chmod +x PapoTUI-*.AppImage
./PapoTUI-*.AppImage
```

Without FUSE, extract the file with `--appimage-extract` and run
`./squashfs-root/AppRun`. Administrator installation is not required.

The AppImage uses the system's VA-API library (`libva`) when the system has one
at least as recent as its own copy, and then the graphics card can be used; with
its own copy the processor decodes video.

### Flatpak

Install **flatpak** with your system's package manager: `sudo apt install flatpak`
on Debian/Ubuntu, `sudo dnf install flatpak` on Fedora/RHEL, or
`sudo pacman -S --needed flatpak` on Arch. Add Flathub to obtain the required
Freedesktop runtime, then install the downloaded application bundle:

```sh
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user ./papo-tui-*-flatpak-*.flatpak
flatpak run io.github.prodesert22.PapoTUI
```

The downloaded file is the application package. Its data is stored in the
application's isolated directory; it does not automatically share profiles
with other builds.

## Android / Termux

Use the **Termux ARM64 DEB** on Android 9 or newer with the standard
`com.termux` application. Download it from Releases and, from its folder in
Termux, run:

```sh
pkg update
apt install ./papo-tui-*-termux-aarch64.deb
papo-tui
```

APT installs the required Termux libraries. The Unicode text segmentation
library is included in the package, so no extra library is required. The
Ubuntu/Debian packages use a different runtime and cannot be installed in
Termux. This build uses the terminal file picker and asks you to sign in each
time; desktop credential storage and desktop notification popups are
unavailable. Voice calls are also unavailable, because the GStreamer WebRTC
stack is not published for Android. Use Light mode if your terminal does not
display graphics correctly.

If APT reports that a dependency cannot be installed, run `pkg update` and
check that Termux uses the standard repository:

```sh
apt edit-sources
```

The entry must point to the main Termux repository
(`deb https://packages-cf.termux.dev/apt/termux-main/ stable main`). Older
mirrors carry fewer packages and cannot satisfy every dependency.

## Windows

Use **Windows 11** and a terminal with UTF-8 support. Install
[Windows Terminal](https://learn.microsoft.com/en-us/windows/terminal/install)
from Microsoft Store if it is not already present, or run in PowerShell:

```powershell
winget install --id Microsoft.WindowsTerminal --exact
```

Download the **installer** or **portable ZIP** for x86_64 or ARM64. The installer
supports the current user and creates a Start menu shortcut. With the default
installation folder, you can also run it from PowerShell:

```powershell
& "$env:LOCALAPPDATA\Programs\Papo TUI\papo-tui.exe"
```

Use your chosen folder if you changed it during installation. The installer
does not add the executable to PATH.

To use the portable ZIP, extract **all** its contents and run `papo-tui.exe`
from the terminal. Do not move only the executable: it uses the included DLLs,
resources and the media helper in `papo-backends`. MSYS2 is not required to run
the package. The package also contains its font and terminal data; you do not
need CMake, Python or a separate development environment to use it.

From PowerShell in the extracted ZIP folder, run:

```powershell
.\papo-tui.exe
```

## macOS

Use **macOS 15** or later on a Mac with **Apple Silicon** (M1 or newer) and any
terminal; images use terminal graphics in kitty, Ghostty, WezTerm and iTerm2,
and colored characters in Terminal.

1. Open `papo-tui-<version>-macos-aarch64.dmg` and drag **Papo TUI** to
   **Applications**.
2. Apple has not notarized the app, so macOS refuses to open it the first time.
   Run this once in Terminal, or open the app and then choose **Open Anyway** in
   System Settings → Privacy & Security:

   ```sh
   xattr -dr com.apple.quarantine "/Applications/Papo TUI.app"
   ```

3. Double-click **Papo TUI**: it opens in the terminal macOS uses for
   command-line programs. The first time, it offers to install the `papo-tui`
   command, which macOS confirms with your administrator password; then
   `papo-tui` runs it from any terminal. To add the command by hand:

   ```sh
   sudo mkdir -p /usr/local/bin
   sudo ln -sf "/Applications/Papo TUI.app/Contents/Resources/papo-tui/bin/papo-tui" \
       /usr/local/bin/papo-tui
   ```

macOS asks for some permissions the first time a feature needs them, for your
terminal application or for Papo TUI:

- **Notifications** for Papo TUI, so that its notifications appear in
  Notification Center and a click opens the conversation;
- **Microphone** for the terminal, for voice calls;
- **Screen Recording** for the terminal, to share your screen and its sound;
  reopen the terminal after allowing it.

Sessions are kept in the login keychain. The keyboard on a Mac is described in
[Keyboard on macOS](usage/macos-keyboard.md).

## Updating

Each package updates by installing the newer one over the old one; your
profiles, sessions and settings are kept.

The program tells you when a newer version exists and can fetch the right file
for you: open **Configurações** (Settings, Ctrl+S), choose **Atualizações** (Updates)
and select **Baixar atualização** (Download update). It saves the package where
you choose, after checking its size and SHA-256 against the ones GitHub
publishes, and shows the command below for your installation. See
[Download the new version](usage/updates.md#download-the-new-version).

| Installed from | Install the new file with |
| --- | --- |
| DEB (Ubuntu, Debian) | `sudo apt install ./papo-tui-*.deb` |
| RPM (Fedora) | `sudo dnf install ./papo-tui-*.rpm` |
| Arch package | `sudo pacman -U ./papo-tui-*.pkg.tar.zst` |
| Flatpak bundle | `flatpak install --user ./papo-tui-*.flatpak` |
| Termux | `apt install ./papo-tui-*-termux-aarch64.deb` |
| AppImage | **Baixar e instalar** in **Atualizações** replaces the file for you; by hand, `chmod +x` the new file and run it instead of the old one |
| Portable archive | **Baixar e instalar** replaces the folder for you; by hand, extract the new archive and use its folder |
| Windows installer | Close the program and run the new `-setup.exe` |
| Windows ZIP | Close the program and extract the new ZIP over the folder |
| macOS disk image | Close the program and drag the new **Papo TUI** to Applications, replacing the old one; the program does not download it for you there |

**Baixar e instalar** (Download and install) appears for an AppImage and for a
folder unpacked from the portable archive, when you can write to the place
that holds it; see
[Let the program install the new version](usage/updates.md#let-the-program-install-the-new-version).

Both ways only accept a release whose list of checksums is signed with the
project's key; see
[How a download is trusted](usage/updates.md#how-a-download-is-trusted).

Close the program before installing. To verify a download yourself, use the
`SHA256SUMS` file and the signatures of the release, as its notes describe.

## Build from source

[BUILD.md](../BUILD.md) lists development packages and complete build/run commands
for Debian/Ubuntu, Fedora, RHEL 10, Arch Linux and Windows, including native
x86_64 and ARM64 environments. It also covers optional tests and packaging.

## Data and removal

On Linux, profiles are stored in `$XDG_CONFIG_HOME/papo-tui` or `~/.config/papo-tui`;
public state is stored in `$XDG_STATE_HOME/papo-tui` or `~/.local/state/papo-tui`.
On Windows, they are stored in `%LOCALAPPDATA%\papo-tui`, with state in the `state`
subfolder. On macOS they are in `~/.config/papo-tui` and `~/.local/state/papo-tui`,
as on Linux. Persistent cookies are stored exclusively in the system credential store:
on macOS the login keychain, as **Papo TUI** items in Keychain Access.

Remove the package with the manager used to install it. For ZIP/AppImage, remove
the downloaded folder/file; for Flatpak, run `flatpak uninstall io.github.prodesert22.PapoTUI`.
On macOS, drag **Papo TUI** from Applications to the Trash and remove the command
with `sudo rm /usr/local/bin/papo-tui` if you installed it.
Uninstalling preserves personal data. To disable session recovery, sign out
through the application before uninstalling.
