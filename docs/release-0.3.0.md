**DirDuo opens your phone, and updates itself.**

### Moving over from 0.2.0

Paste this into Konsole, once. Your settings stay, and it's the last time you do this by hand.

```sh
flatpak uninstall --user -y com.monroeworld.DirDuo; flatpak install --user -y https://darkuni.github.io/dirduo/dirduo.flatpakref
```

New here? The second half is all you need, or open [the install page](https://darkuni.github.io/dirduo) and press **Install DirDuo**.

### New

- **Phones and tablets.** Opens the files of any device running [DirDuo for Android](https://github.com/darkuni/dirduo-android), over your own network, with no account. Go > Network and Servers > Android Devices... finds it, both screens show the same six digits, and both of you say yes. From then on it's a button on the drives bar
- **Updates.** New versions show up in Discover, and as a line at the bottom of DirDuo's window. Nothing installs until you say so. Help > Check for Updates... looks right away, and Preferences > General turns the daily look off

### Good to know

- Opening a file on a phone opens a read-only copy. Deleting there is permanent, and DirDuo says so first
- The Flatpaks appear below about 45 minutes after this release does: x86_64 for Steam Deck and PCs, aarch64 for Steam Frame. A copy installed from them gets updates too

It's a test release, so keep a backup of anything you can't replace.
