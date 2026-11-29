# Changelog

## 0.3.0-beta.2

- The card import note on Home gives an honest time in English, French, Spanish and Russian: a few minutes to about an hour on a first import, instead of about 5 minutes.
- The player readme in the download gives the same import time and no longer lists choice packs and the Captain card feature as limits; both work.
- The game engine and local server are the same as in 0.2.8.

## 0.3.0-beta.1

- Home offers a move to the show-pc launcher, the new launcher that will host this game and, later, other games. Nothing changes until you press Move to show-pc launcher.
- The move downloads the show-pc launcher, checks it the way launcher updates are checked and places it beside this launcher as show-pc.exe and a show-pc folder. Then it opens the show-pc launcher and closes this one, and the show-pc launcher brings over your settings.
- Your game install, saves and progress stay where they are. Nothing is copied or moved: both launchers use the same install folder.
- This launcher stays installed. To go back, close the show-pc launcher and open show23-pc.exe. Going back works until the show-pc launcher installs a newer engine and server and you play with them.
- The move waits while you play, import cards, set up, verify files or change the engine and server. It never replaces a show-pc launcher that is already beside this one; it offers to open that one instead.
- After the move, this launcher no longer recreates its desktop and Start menu shortcuts.
- The game engine and local server are the same as in 0.2.8.

## Unreleased

- Existing native installs can activate the game runtime from a launcher update without moving their saves or progress. Restore the previous runtime before the newer server starts.
- Updated the bundled local server's packs for the new-player flow.
- The native game engine ships in a fresh Windows portable download. Extract it into a new folder and choose a new game install. The previous release stays available separately.
- The game creates fresh saves and shows its first-launch tutorial. Preparing the first launch can take a few minutes.
- Setup and Windows command-line play use the bundled engine, server and their verified runtime slot.
- Added the Show 23 game page and setup input picker.
- Added release manifests, compatibility checks and four-part update status.
- Added local content pack management and verification of managed runtime files.
