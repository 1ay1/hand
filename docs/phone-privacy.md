# Privacy on the phone

What the Android app hand (`ai.xibe.hand`) does with what is yours.

**Nobody collects anything.** There is no account, no server of ours, no
analytics, no advertising and no tracking. The app talks to the computers you
add, and to nothing else.

## What is kept on the phone

In the app's own folder, which other apps cannot read:

- The computers you added: names, addresses, users, and the keys by which they
  are known again.
- This phone's ssh key, and keys you gave it. They are encrypted with a key that
  Android's keystore holds. If the keystore fails, they are kept in that folder
  as they are.
- How the app looks, and a copy of the settings of hand on your computers.
- Files on their way to another app. They are removed when hand next starts.

Passwords and passphrases are never written down. They are remembered while the
app runs, to connect again.

None of it goes into a backup or to a new phone.

## What leaves the phone

- To your computers, over ssh: what you type, and the files you send. A computer
  you go through on the way sees only that you go through it.
- To a computer you let use this phone's key: signatures, each of which you are
  asked for. The key itself stays here.
- To other apps: only what you copy, share, save or open.

If you agree to have hand installed on a computer, that computer downloads it
from GitHub. Links open in your browser. Both then see what any visitor shows
them.

If you have the app from Google Play, Google counts installs and may collect
crash reports, as your phone's own settings allow. That is between you and
Google; the app adds nothing to it.

## What it asks Android for

| | |
| --- | --- |
| Network | to reach your computers |
| Notifications | for finished commands and bells, and to say that it is connected. You can refuse |
| Running in the background | so that your sessions stay open while you use another app |
| Vibration | for the keys |

Files are reached only when you pick them or share them to hand.

## To be rid of it

Remove a computer in the app, and what is known of it goes. Uninstall the app,
and all of it goes, unless you tell Android to keep its data. What you put on
your computers stays there: this phone's key is a line in
`~/.ssh/authorized_keys`.

Questions: <https://github.com/1ay1/hand/issues>.
