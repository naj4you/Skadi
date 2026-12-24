# Changelog

## 1.1.0

- Skadi loses less often to an attack on its king. Late in the move list it used to skip all quiet moves. Now it still looks at
  those that give check or go to a square next to the enemy king (Meja King Hunt). Against itself, without this change, Skadi
  scored +15 Elo (between 0 and +30) in 1,000 games, and it had half as many sudden collapses.
- The last layers of the network are computed eight numbers at a time with AVX2. The numbers are exactly the same as before. Skadi
  became about 20 % faster on the PCs where I measured it.

Skadi now plays differently: `bench 12` is 651956.

## 1.0.2

- Skadi can start thinking at once. It used to build its endgame tables before it answered `isready`, which took a second or
  two on a PC and up to four seconds on a phone. Now the tables are built in the background. Thanks to Arzam for finding this.

Skadi plays exactly as 1.0.1: `bench 12` is still 572334.

## 1.0.1

- A program for 64-bit ARM (`Skadi_1.0.1_linux_arm64`), for Android and other ARM devices. It is built and tested on ARM
  by GitHub's own build. Thanks to Arzam for asking for it.
- The network code has a NEON version for ARM. It gives exactly the same numbers as before.
- The author line in UCI is now `Jan Nystrom`, without "ö", because some interfaces show that letter wrongly.

Skadi plays exactly as 1.0.0: `bench 12` is still 572334.

## 1.0.0

First public release. It plays move for move like Hel 0.2.70, the version of the development engine it was made from.
