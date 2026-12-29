**Your phone opens your Deck.**

If you have 0.3.0, DirDuo tells you about this one by itself, and so does Discover. New here? Open [the install page](https://darkuni.github.io/dirduo) and press **Install DirDuo**, or paste this into Konsole:

```sh
flatpak install --user -y https://darkuni.github.io/dirduo/dirduo.flatpakref
```

### New

- **Share this computer.** Go > Network and Servers > Paired Devices... now has a switch for it. Phones and tablets with [DirDuo for Android](https://github.com/darkuni/dirduo-android) then list your Deck as a place, and DirDuo Drive on Windows gives it a drive letter
- **Computers pair with each other.** Deck to Deck, Deck to Frame, Deck to desktop: same six digits
- **You decide per device:** everything, reading only, or nothing. Devices you paired before get nothing until you choose

### Good to know

- Sharing is off until you turn it on, and works while DirDuo is open and the Deck is awake
- It shares your home folder and your drives, not the system. SSH and GPG keys, wallets, web browser profiles and DirDuo's own key are left out
- Deleting from another device never follows links, so it can't reach your Steam library through `~/.steam`
- Your phone and PC need nothing new for this
- The Flatpaks appear below about 45 minutes after this release does

It's a test release, so keep a backup of anything you can't replace.
