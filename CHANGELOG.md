# Changelog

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
